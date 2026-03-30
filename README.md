# riscv-wq-irq-lab

Debugging toolkit for **RISC-V workqueue IRQ state leak** — the `worker_thread` BUG_ON / `exit with irq disabled` failure class.

---

## Problem

```
kernel BUG at kernel/workqueue.c:2985!
[...]
Call Trace:
 worker_thread+0x...
 kthread+0x...
 ret_from_fork+0x...
```

A work function returns with interrupts disabled. `worker_thread` detects this and fires `BUG_ON`. The sstatus register tells you *why*.

---

## Two Root Causes

| Root Cause | Signature | Tool |
|------------|-----------|------|
| Work function IRQ state leak | `sstatus.SPIE=0` (interrupts were already off before the trap) | `decode_sstatus.py` |
| RISC-V trap handler bug | `sstatus.SPIE=1` but handler logic is wrong | `objdump` + `addr2line` |

### Reading the sstatus from an oops

```
[  123.456789] epc : ffffffff800a1234 ra : ffffffff800a5678
[  123.456790] status: 0000000200000100   <-- this is sstatus
```

| status value | SPIE | Diagnosis |
|---|---|---|
| `...000120` | 1 | Normal — trap mechanism disabled IRQs. Check trap handler. |
| `...000100` | 0 | **IRQ leak** — interrupts were disabled *before* the trap. Audit the work function. |

---

## Quick Start

```bash
# Decode a status value from a crash log
python3 scripts/decode_sstatus.py 0x0000000200000100

# Pipe dmesg through the oops analyzer
sudo dmesg | ./scripts/analyze_oops.sh

# Analyze a saved crash log
./scripts/analyze_oops.sh examples/sample_oops.log

# Start ftrace workqueue tracing
sudo ./scripts/ftrace_workqueue.sh start
# ... reproduce the bug ...
sudo ./scripts/ftrace_workqueue.sh dump
```

---

## Directory Structure

```
riscv-wq-irq-lab/
├── docs/
│   ├── irq-state-leak.md       # Root cause analysis and code patterns
│   ├── sstatus-analysis.md     # sstatus CSR field reference
│   └── debug-methodology.md   # Step-by-step debug workflow
├── examples/
│   └── sample_oops.log        # Realistic RISC-V oops for offline tool testing
├── kernel/
│   ├── irq_leak_trigger/      # Reproducer module (safe / simulate / dangerous)
│   └── sstatus_inspector/     # Live per-CPU sstatus read and decode via debugfs
├── scripts/
│   ├── decode_sstatus.py      # sstatus hex decoder
│   ├── analyze_oops.sh        # Kernel oops quick-parser
│   └── ftrace_workqueue.sh    # ftrace workqueue event tracing
└── Makefile
```

---

## Tools

### decode_sstatus.py

Decodes any sstatus value extracted from a crash log.

```bash
python3 scripts/decode_sstatus.py 0x0000000200000100
# SIE=0, SPIE=0 → WARNING: IRQ state leak

python3 scripts/decode_sstatus.py 0x0000000200000120
# SIE=0, SPIE=1 → normal trap behavior

python3 scripts/decode_sstatus.py --oops-log examples/sample_oops.log
```

### analyze_oops.sh

Parses a dmesg oops: extracts epc/ra/status/cause, decodes sstatus, identifies cause type, prints call trace, and suggests next steps.

```bash
sudo dmesg | ./scripts/analyze_oops.sh
./scripts/analyze_oops.sh examples/sample_oops.log
```

### ftrace_workqueue.sh

Traces workqueue execution with IRQ-state flags. Work items that run with IRQs off show a `d....` flag in the trace.

```bash
sudo ./scripts/ftrace_workqueue.sh start
sudo ./scripts/ftrace_workqueue.sh dump
sudo ./scripts/ftrace_workqueue.sh callgraph my_bad_work_fn
sudo ./scripts/ftrace_workqueue.sh reset
```

### irq_leak_trigger module

Reproduces the bug in a controlled environment via debugfs.

```bash
# Build (cross-compile for RISC-V)
make

# Load in safe mode (reads and prints sstatus, correct irqsave pattern)
insmod kernel/irq_leak_trigger/irq_leak.ko mode=0
echo 0 > /sys/kernel/debug/irq_leak_trigger/trigger

# Simulate a leak (detects and auto-recovers)
insmod kernel/irq_leak_trigger/irq_leak.ko mode=1
echo 1 > /sys/kernel/debug/irq_leak_trigger/trigger

# Dangerous mode: real IRQ leak → kernel BUG_ON (QEMU only)
insmod kernel/irq_leak_trigger/irq_leak.ko mode=2
echo 2 > /sys/kernel/debug/irq_leak_trigger/trigger
```

### sstatus_inspector module

Reads live sstatus from every CPU and provides an in-kernel decode of any pasted value.

```bash
insmod kernel/sstatus_inspector/sstatus_dump.ko

# Per-CPU snapshot
cat /sys/kernel/debug/sstatus_inspector/all_cpus

# Decode a value from an oops log
echo 0x0000000200000100 > /sys/kernel/debug/sstatus_inspector/decode
cat /sys/kernel/debug/sstatus_inspector/decode
```

---

## Build

```bash
# Cross-compile for RISC-V (default)
make

# Native x86 build for syntax checking
make native

# Test the sstatus decoder against three scenarios
make test-decode

# Remove build artifacts
make clean

# Load both modules (safe mode)
make load

# Unload both modules
make unload
```

Override defaults:

```bash
make KDIR=/path/to/riscv-linux/build CROSS_COMPILE=riscv64-unknown-linux-gnu-
```

---

## sstatus Quick Reference

| Bit | Name | Meaning |
|-----|------|---------|
| 1   | SIE  | Current interrupt enable (0 = disabled) |
| 5   | SPIE | Interrupt state *before* the trap — key diagnostic bit |
| 8   | SPP  | Previous privilege: 0=U-mode, 1=S-mode |
| 9–10 | VS  | Vector extension state |
| 13–14 | FS | FPU state |
| 18  | SUM  | S-mode access to U-mode pages |
| 19  | MXR  | Make execute-only pages readable |
| 63  | SD   | Dirty state (FS/VS/XS) |

**SPIE=0 in a crash log means interrupts were disabled before entering the trap** — the work function never re-enabled them.

---

## x86 vs RISC-V IRQ Handling

| | x86 | RISC-V |
|---|---|---|
| IRQ flag | `EFLAGS.IF` (bit 9) | `sstatus.SIE` (bit 1) |
| Saved on trap entry | Hardware clears IF | Hardware: `SPIE ← SIE`, `SIE ← 0` |
| Read current state | `pushf` | `csrr a0, sstatus` |
| `irqs_disabled()` | reads EFLAGS | reads sstatus |

---

## See Also

- RISC-V Privileged Spec §4.1 (sstatus CSR)
- `kernel/workqueue.c`: `process_one_work()`, `worker_thread()`
- `arch/riscv/include/asm/irqflags.h`
