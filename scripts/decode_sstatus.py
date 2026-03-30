#!/usr/bin/env python3
"""
decode_sstatus.py - RISC-V sstatus CSR decoder

Decodes a sstatus value from a kernel oops/panic log and diagnoses
IRQ state issues.

Usage:
    python3 decode_sstatus.py 0x0000000200000120
    python3 decode_sstatus.py 0x100      # triggers IRQ leak warning
    python3 decode_sstatus.py --oops-log kernel_oops.txt
"""

import sys
import re
import argparse


# RISC-V sstatus field definitions
FIELDS = [
    # (name,  bit_high, bit_low, description)
    ("SIE",    1,  1,  "Supervisor Interrupt Enable"),
    ("SPIE",   5,  5,  "Supervisor Previous Interrupt Enable"),
    ("UBE",    6,  6,  "User-mode Big Endian"),
    ("SPP",    8,  8,  "Supervisor Previous Privilege"),
    ("VS",    10,  9,  "Vector Status"),
    ("FS",    14, 13,  "Floating-point Status"),
    ("XS",    16, 15,  "User Extension Status"),
    ("SUM",   18, 18,  "Supervisor User Memory access"),
    ("MXR",   19, 19,  "Make eXecutable Readable"),
    ("UXL",   33, 32,  "User XLEN"),
    ("SD",    63, 63,  "State Dirty"),
]

EXT_STATE = ["Off", "Initial", "Clean", "Dirty"]

PRIV_MODE = {0: "U-mode (user)", 1: "S-mode (kernel)"}
XLEN_MAP  = {0: "N/A", 1: "RV32", 2: "RV64", 3: "RV128"}


def extract_field(val: int, hi: int, lo: int) -> int:
    mask = (1 << (hi - lo + 1)) - 1
    return (val >> lo) & mask


def decode(val: int, verbose: bool = True) -> dict:
    result = {}
    for name, hi, lo, desc in FIELDS:
        result[name] = extract_field(val, hi, lo)

    if verbose:
        print(f"\nsstatus = 0x{val:016x}")
        print(f"{'='*50}")

        print("\n[Interrupt Control]")
        sie  = result['SIE']
        spie = result['SPIE']
        print(f"  SIE   [bit  1] = {sie}  {'Interrupts ENABLED' if sie else 'Interrupts DISABLED'}")
        print(f"  SPIE  [bit  5] = {spie}  Before trap: interrupts were {'ON' if spie else 'OFF'}")

        print("\n[Privilege State]")
        spp = result['SPP']
        print(f"  SPP   [bit  8] = {spp}  Trapped from {PRIV_MODE.get(spp, '?')}")

        print("\n[Extension State]")
        vs = result['VS']
        fs = result['FS']
        xs = result['XS']
        sd = result['SD']
        print(f"  VS  [bit10-9]  = {vs}  Vector: {EXT_STATE[vs]}")
        print(f"  FS  [bit14-13] = {fs}  FPU: {EXT_STATE[fs]}")
        print(f"  XS  [bit16-15] = {xs}  Ext: {EXT_STATE[xs]}")
        print(f"  SD  [bit   63] = {sd}  {'State dirty (ctx switch needed)' if sd else 'Clean'}")

        uxl = result['UXL']
        print(f"\n[User XLEN]")
        print(f"  UXL [bit33-32] = {uxl}  {XLEN_MAP.get(uxl, '?')}")

        print("\n[Memory Access]")
        print(f"  SUM [bit  18] = {result['SUM']}  "
              f"{'S-mode CAN read U-mode pages' if result['SUM'] else 'S-mode BLOCKED from U-mode pages'}")
        print(f"  MXR [bit  19] = {result['MXR']}  "
              f"{'Execute-only pages readable' if result['MXR'] else 'Execute-only pages not readable'}")

        print(f"\n{'='*50}")
        print("[IRQ Leak Diagnosis]")
        if not sie and not spie:
            print("  *** WARNING: SIE=0 AND SPIE=0 ***")
            print("  Interrupts were ALREADY DISABLED before the trap.")
            print("  This is a strong indicator of IRQ state leak in a work function.")
            print("  → Audit spin_lock_irq / local_irq_disable pairing in the work function.")
            print("  → Check all error paths (goto, early return) for missing unlock.")
        elif not sie and spie:
            print("  [INFO] SIE=0, SPIE=1: Interrupts disabled by entering trap (normal).")
            print("  The hardware disabled IRQs when entering the exception/interrupt.")
            print("  This is expected behavior during trap handling.")
        elif sie:
            print("  [OK] SIE=1: Interrupts currently enabled. No obvious IRQ state leak.")
        print()

    return result


def parse_oops_log(filepath: str):
    """Extract and decode all status values from a kernel oops log file."""
    status_pattern = re.compile(r'status\s*:\s*(0x[0-9a-fA-F]+|[0-9a-fA-F]{8,})')
    epc_pattern    = re.compile(r'epc\s*:\s*(0x[0-9a-fA-F]+|[0-9a-fA-F]{8,})')

    try:
        with open(filepath) as f:
            content = f.read()
    except FileNotFoundError:
        print(f"ERROR: file not found: {filepath}", file=sys.stderr)
        sys.exit(1)

    epc_matches    = epc_pattern.findall(content)
    status_matches = status_pattern.findall(content)

    if not status_matches:
        print(f"No 'status:' field found in {filepath}", file=sys.stderr)
        sys.exit(1)

    print(f"=== Oops log: {filepath} ===")
    for i, status_str in enumerate(status_matches):
        print(f"\n--- Oops #{i+1} ---")
        if i < len(epc_matches):
            print(f"epc: {epc_matches[i]}")
        val_str = status_str if status_str.startswith('0x') else '0x' + status_str
        decode(int(val_str, 16))


def main():
    parser = argparse.ArgumentParser(
        description='RISC-V sstatus CSR decoder',
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog="""
Examples:
  %(prog)s 0x0000000200000120    # decode a hex value
  %(prog)s 0x100                 # SPIE=0 → triggers IRQ leak warning
  %(prog)s --oops-log crash.txt  # parse all status values from a log file
        """
    )
    parser.add_argument('value', nargs='?', help='sstatus hex value (e.g. 0x0000000200000120)')
    parser.add_argument('--oops-log', metavar='FILE', help='parse status values from a kernel oops log')

    args = parser.parse_args()

    if args.oops_log:
        parse_oops_log(args.oops_log)
    elif args.value:
        try:
            val = int(args.value, 0)
        except ValueError:
            print(f"ERROR: invalid value '{args.value}' — use hex (e.g. 0x120)", file=sys.stderr)
            sys.exit(1)
        decode(val)
    else:
        parser.print_help()
        print("\nExamples:")
        print("  python3 decode_sstatus.py 0x0000000200000120")
        print("  python3 decode_sstatus.py 0x100   # IRQ leak warning")


if __name__ == '__main__':
    main()
