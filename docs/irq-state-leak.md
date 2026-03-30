# IRQ State Leak in Workqueue: Root Cause Analysis

## Problem

`worker_thread` fires `BUG_ON` with the message "exit with irq disabled":

```
kernel BUG at kernel/workqueue.c:2985!
[...]
Call Trace:
 worker_thread+0x...
 kthread+0x...
 ret_from_fork+0x...
```

A work function returned with interrupts disabled. The kernel detects this at the end of `process_one_work` and panics.

---

## Root Cause 1: IRQ State Leak in the Work Function

The work function returned without restoring the interrupt state it disabled.

### Typical bad pattern

```c
/* BAD: error path skips spin_unlock_irq */
static void bad_work_fn(struct work_struct *work)
{
    spin_lock_irq(&my_lock);   /* disables interrupts */

    if (some_error_condition)
        return;                /* BUG: returns with lock held and IRQs off */

    spin_unlock_irq(&my_lock); /* only reached on the happy path */
}
```

### Correct pattern

```c
static void good_work_fn(struct work_struct *work)
{
    spin_lock_irq(&my_lock);

    if (some_error_condition) {
        spin_unlock_irq(&my_lock);  /* every return path must unlock */
        return;
    }

    spin_unlock_irq(&my_lock);
}
```

### Common irqsave pitfall: nested functions

```c
/* BAD: inner function uses spin_lock_irq while outer holds irqsave lock */
void outer_fn(void)
{
    unsigned long flags;
    spin_lock_irqsave(&lock, flags);
    inner_fn();                       /* inner_fn also touches the lock */
    spin_unlock_irqrestore(&lock, flags);
}

void inner_fn(void)
{
    spin_lock_irq(&lock);             /* re-locks an already-held lock */
    spin_unlock_irq(&lock);
    /* IRQs are now restored to their state before inner's lock,
     * but outer's flags snapshot still reflects IRQs-off — mismatch */
}
```

---

## Root Cause 2: RISC-V sstatus Corruption

A trap handler or architecture code incorrectly modifies `sstatus`, leaving the interrupt mask in an inconsistent state.

### Key sstatus fields

| Bit | Name  | Description |
|-----|-------|-------------|
| 1   | SIE   | Current interrupt enable (1=on, 0=off) |
| 5   | SPIE  | Interrupt state *before* the trap — saved by hardware |
| 8   | SPP   | Previous privilege level (0=U-mode, 1=S-mode) |

### Diagnosis

Read `SPIE` from the oops `status` field:

```
status: 0x00000120
         bit8=1 (SPP=S-mode)
         bit5=1 (SPIE=1: interrupts were ON before trap → normal)
         bit1=0 (SIE=0: currently disabled — hardware did this on trap entry)
```

```
status: 0x00000100
         bit8=1 (SPP=S-mode)
         bit5=0 (SPIE=0: interrupts were ALREADY OFF before trap → IRQ leak)
         bit1=0 (SIE=0: currently disabled)
         → confirms the work function left interrupts disabled before BUG() fired
```

---

## Workqueue IRQ State Check Points

The kernel checks IRQ state at several points after a work function returns:

```c
/* kernel/workqueue.c */
static int worker_thread(void *__worker)
{
    ...
    process_one_work(worker, work);
    /* after process_one_work returns, lockdep's IRQ consistency
     * check fires if IRQs are still off */
    ...
}
```

```c
/* kernel/exit.c */
void __noreturn do_exit(long code)
{
    ...
    WARN_ON(irqs_disabled());   /* or BUG_ON depending on kernel version */
    ...
}
```

---

## x86 vs RISC-V IRQ Handling

| Aspect | x86 | RISC-V |
|--------|-----|--------|
| IRQ flag | `EFLAGS.IF` (bit 9) | `sstatus.SIE` (bit 1) |
| Saved on trap entry | Hardware clears IF | Hardware: `SPIE ← SIE`, `SIE ← 0` |
| Read current state | `pushf` + read EFLAGS | `csrr a0, sstatus` |
| `irqs_disabled()` | reads EFLAGS | reads sstatus |
| Lockdep integration | reads EFLAGS | reads sstatus |
