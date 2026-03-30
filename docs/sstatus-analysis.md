# RISC-V sstatus Register Reference

## Register Layout (RV64, Supervisor mode)

```
Bit:  63      34 33 32 31    20 19  18  17 16 15 14 13 12 11 10  9   8   7  6   5   4 3 2  1   0
     ┌─────────┬────┬─────────┬───┬───┬───┬────┬────┬───┬────┬───┬───┬───┬───┬───┬─────┬───┬───┐
     │   UXL   │WPRI│  WPRI   │MXR│SUM│WPRI│ XS │ FS │WPRI│ VS │SPP│WPRI│UBE│SPIE│WPRI│SIE│ 0 │
     └─────────┴────┴─────────┴───┴───┴───┴────┴────┴───┴────┴───┴───┴───┴───┴───┴─────┴───┴───┘
         [63:34] [33:32]        19   18        [16:15][14:13]    [10:9]  8         6    5         1

Key fields for IRQ debugging:
  bit  1  →  SIE   (current interrupt enable)
  bit  5  →  SPIE  (interrupt state saved on trap entry)  ← most important
  bit  8  →  SPP   (privilege level before trap)
```

## Field Reference

| Bits  | Name  | Description |
|-------|-------|-------------|
| 0     | —     | Reserved (WPRI) |
| 1     | SIE   | Supervisor Interrupt Enable. 1=enabled, 0=disabled (masks all S-mode interrupts) |
| 4:2   | —     | Reserved (WPRI) |
| 5     | SPIE  | Previous SIE value, saved by hardware on trap entry |
| 7:6   | —     | Reserved (WPRI) |
| 8     | SPP   | Previous privilege mode. 0=U-mode, 1=S-mode |
| 10:9  | VS    | Vector extension state (Off/Initial/Clean/Dirty) |
| 14:13 | FS    | Floating-point extension state |
| 16:15 | XS    | User extension state |
| 17    | —     | Reserved in sstatus (MPRV lives in mstatus) |
| 18    | SUM   | Supervisor User Memory — allows S-mode to access U-mode pages |
| 19    | MXR   | Make eXecutable Readable — allows reads from execute-only pages |
| 33:32 | UXL   | User XLEN: 0=N/A, 1=RV32, 2=RV64, 3=RV128 |
| 63    | SD    | State Dirty — set if any of FS/VS/XS is Dirty |

---

## Decoding sstatus from a Kernel Oops

The oops register dump looks like:

```
[  123.456789] epc : ffffffff800a1234 ra : ffffffff800a5678
[  123.456790] status: 0000000200000120 badaddr: 0000000000000000
               ^^^^^^^^^^^^^^^^^^^^^^^^
               64-bit sstatus value
```

### Example: Normal trap (SPIE=1)

```
status = 0x0000000200000120

Lower 32 bits in binary:
  0000 0000 0000 0000 0000 0001 0010 0000
                                   ^   ^
                               bit5=1  bit1=0

bit  1 (SIE)  = 0  — interrupts currently disabled (we are inside a trap)
bit  5 (SPIE) = 1  — interrupts were ON before the trap (hardware saved this)
bit  8 (SPP)  = 1  — trapped from S-mode (kernel)
bit 33 (UXL)  = 1  — RV64

Conclusion: normal. The trap hardware disabled IRQs and saved the prior state in SPIE.
```

### Example: IRQ state leak (SPIE=0)

```
status = 0x0000000200000100

bit  1 (SIE)  = 0  — interrupts currently disabled
bit  5 (SPIE) = 0  — interrupts were ALREADY OFF before the trap  ← key
bit  8 (SPP)  = 1  — trapped from S-mode

Conclusion: IRQ leak. Interrupts were disabled inside the work function
before the BUG() fired. Check spin_lock_irq / local_irq_disable pairing.
```

---

## Hardware Behavior on Trap Entry and Exit

```
On trap entry (ecall / exception / interrupt):
  SPIE ← SIE       // save current interrupt enable state
  SIE  ← 0         // disable interrupts (prevent nested traps)
  SPP  ← mode      // save current privilege level
  sepc ← pc        // save faulting PC

On sret:
  SIE  ← SPIE      // restore interrupt state
  SPIE ← 1         // reset for next trap
  SPP  ← U-mode    // return to user mode (unless explicitly set otherwise)
  pc   ← sepc      // jump back to saved PC
```

---

## Linux Kernel Usage

```c
/* arch/riscv/include/asm/irqflags.h */
static inline void arch_local_irq_enable(void)
{
    csr_set(CSR_STATUS, SR_IE);   /* CSR_STATUS = sstatus, SR_IE = bit 1 */
}

static inline void arch_local_irq_disable(void)
{
    csr_clear(CSR_STATUS, SR_IE);
}

static inline unsigned long arch_local_save_flags(void)
{
    return csr_read(CSR_STATUS);
}

static inline int arch_irqs_disabled_flags(unsigned long flags)
{
    return !(flags & SR_IE);      /* check SIE bit */
}
```

---

## SPIE: The Key Diagnostic Bit

| SPIE | SIE | Meaning |
|------|-----|---------|
| 1    | 0   | Normal: hardware disabled IRQs on trap entry; they were on before |
| 0    | 0   | **IRQ leak**: interrupts were already disabled before the trap fired |
| 1    | 1   | Unusual: interrupts are on inside a trap (re-enabled by the handler) |

**SPIE=0 in a crash log is the definitive fingerprint of an IRQ state leak** in the work function that preceded the BUG().
