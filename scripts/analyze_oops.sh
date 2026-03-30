#!/bin/bash
# analyze_oops.sh - Quick parser for RISC-V kernel oops output
#
# Usage:
#   sudo dmesg | ./scripts/analyze_oops.sh
#   ./scripts/analyze_oops.sh < kernel_crash.log
#   ./scripts/analyze_oops.sh kernel_crash.log

set -euo pipefail

INPUT=""
if [ $# -ge 1 ] && [ -f "$1" ]; then
    INPUT="$1"
fi

if [ -n "$INPUT" ]; then
    LOG=$(cat "$INPUT")
else
    LOG=$(cat -)
fi

echo "=== RISC-V Kernel Oops Analysis ==="
echo ""

# Extract key fields (|| true: grep returns 1 on no match; pipefail would abort otherwise)
EPC=$(echo "$LOG" | grep -oP 'epc\s*:\s*\K[0-9a-fA-Fx]+' | head -1 || true)
RA=$(echo "$LOG" | grep -oP '\bra\s*:\s*\K[0-9a-fA-Fx]+' | head -1 || true)
STATUS=$(echo "$LOG" | grep -oP 'status\s*:\s*\K[0-9a-fA-Fx]+' | head -1 || true)
CAUSE=$(echo "$LOG" | grep -oP 'cause\s*:\s*\K[0-9a-fA-Fx]+' | head -1 || true)
TVAL=$(echo "$LOG" | grep -oP 'tval\s*:\s*\K[0-9a-fA-Fx]+' | head -1 || true)

# ---- Basic info ----
echo "[Basic Info]"
[ -n "$EPC"    ] && echo "  epc    : $EPC   (fault PC)"
[ -n "$RA"     ] && echo "  ra     : $RA    (return address)"
[ -n "$STATUS" ] && echo "  status : $STATUS"
[ -n "$CAUSE"  ] && echo "  cause  : $CAUSE"
[ -n "$TVAL"   ] && echo "  tval   : $TVAL  (bad address)"
echo ""

# ---- sstatus decode ----
if [ -n "$STATUS" ]; then
    # Normalize: bare hex string → 0x-prefixed
    STATUS_HEX="${STATUS#0x}"
    STATUS_0X="0x${STATUS_HEX}"

    # Use decode_sstatus.py when available (handles 64-bit values correctly)
    SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
    if command -v python3 >/dev/null 2>&1 && [ -f "$SCRIPT_DIR/decode_sstatus.py" ]; then
        echo "[sstatus Decode]"
        python3 "$SCRIPT_DIR/decode_sstatus.py" "$STATUS_0X"
    else
        # Fallback: bash arithmetic (64-bit bash only)
        STATUS_INT=$(printf '%d' "$STATUS_0X" 2>/dev/null || echo "0")
        SIE=$(( (STATUS_INT >> 1) & 1 ))
        SPIE=$(( (STATUS_INT >> 5) & 1 ))
        SPP=$(( (STATUS_INT >> 8) & 1 ))
        echo "[sstatus Decode]"
        printf "  SIE  (bit 1) = %d  [interrupts: %s]\n" $SIE "$([ $SIE -eq 1 ] && echo 'enabled' || echo 'disabled')"
        printf "  SPIE (bit 5) = %d  [before trap: %s]\n" $SPIE "$([ $SPIE -eq 1 ] && echo 'enabled (normal)' || echo 'disabled (leak!)')"
        printf "  SPP  (bit 8) = %d  [prior mode: %s]\n"  $SPP "$([ $SPP -eq 1 ] && echo 'S-mode (kernel)' || echo 'U-mode (user)')"
        echo ""
        echo "[IRQ Leak Diagnosis]"
        if [ $SIE -eq 0 ] && [ $SPIE -eq 0 ]; then
            echo "  *** SPIE=0: interrupts were already off before the trap — IRQ state leak ***"
            echo "  Audit spin_lock_irq / local_irq_disable pairing in the work function."
        elif [ $SIE -eq 0 ] && [ $SPIE -eq 1 ]; then
            echo "  [OK] SPIE=1: interrupts were on before trap. Normal hardware behavior."
        else
            echo "  [OK] No obvious IRQ state leak."
        fi
        echo ""
    fi
fi

# ---- Cause decode ----
if [ -n "$CAUSE" ]; then
    echo "[Cause]"
    CAUSE_INT=$(printf '%d' "$CAUSE" 2>/dev/null || echo "-1")
    case $CAUSE_INT in
        0)  echo "  Instruction address misaligned" ;;
        1)  echo "  Instruction access fault" ;;
        2)  echo "  Illegal instruction" ;;
        3)  echo "  *** Breakpoint (ebreak) — BUG() / BUG_ON() trigger ***" ;;
        4)  echo "  Load address misaligned" ;;
        5)  echo "  Load access fault" ;;
        6)  echo "  Store/AMO address misaligned" ;;
        7)  echo "  Store/AMO access fault" ;;
        8)  echo "  Environment call from U-mode (syscall)" ;;
        9)  echo "  Environment call from S-mode" ;;
        12) echo "  Instruction page fault" ;;
        13) echo "  Load page fault" ;;
        15) echo "  Store/AMO page fault" ;;
        *)  echo "  Unknown cause: $CAUSE_INT" ;;
    esac
    echo ""
fi

# ---- Call trace ----
echo "[Call Trace]"
echo "$LOG" | grep -E '^\[.*\] (Call Trace|<[0-9a-f]+>|\s+[a-z_].*\+0x)' | head -30 || \
echo "$LOG" | grep -E 'Call Trace|worker_thread|process_one_work' | head -15 || \
echo "  (no call trace found — ensure input is from kernel log)"
echo ""

# ---- Next steps ----
echo "[Next Steps]"
if [ -n "$EPC" ]; then
    echo "  1. Decode fault PC:"
    echo "     riscv64-linux-gnu-addr2line -e vmlinux -f -i $EPC"
    echo "     riscv64-linux-gnu-objdump -d vmlinux | grep -A 20 '${EPC#0x}:'"
fi
echo "  2. Start ftrace tracing:"
echo "     sudo ./scripts/ftrace_workqueue.sh start"
echo "  3. Full sstatus decode:"
[ -n "$STATUS" ] && echo "     python3 scripts/decode_sstatus.py $STATUS"
echo "  4. Check lockdep output:"
echo "     dmesg | grep -A 30 'possible irq lock inversion'"
