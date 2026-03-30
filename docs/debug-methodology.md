# Debug Methodology: Workqueue IRQ State Leak

## Decision Tree

```
worker_thread BUG_ON "exit with irq disabled"
              │
              ▼
     Locate the work function in the Call Trace
              │
              ▼
     Read the sstatus value from the oops
              │
         ┌────┴────┐
      SPIE=0     SPIE=1
         │           │
         ▼           ▼
  Interrupts were  BUG fired inside
  off before the   a trap handler
  trap → work fn   → inspect trap
  logic problem      handler code
         │
         ▼
  Audit the work function:
  lock / irq pairing on all paths
         │
         ▼
  Enable lockdep + ftrace
  to pinpoint the exact line
```

---

## Step 1: Locate the Work Function

```
Typical call trace structure:

[<ffffffff800a1234>] ebreak                    ← BUG_ON trigger point
[<ffffffff802c3456>] my_bad_work_fn+0x...      ← the culprit
[<ffffffff800b5678>] process_one_work+0x...
[<ffffffff800b6789>] worker_thread+0x...
[<ffffffff800f9abc>] kthread+0x...
```

If the work function is missing (tail-call optimization):

```bash
# Resolve the address to a symbol
riscv64-linux-gnu-addr2line -e vmlinux -f 0xffffffff802c3456

# Search by address range
riscv64-linux-gnu-nm -n vmlinux | grep -A5 -B5 "802c3"
```

---

## Step 2: Decode sstatus to Identify Root Cause

```bash
python3 scripts/decode_sstatus.py 0x0000000200000100
```

Manual calculation:

```python
SIE  = (status >> 1) & 1   # bit 1: current interrupt enable
SPIE = (status >> 5) & 1   # bit 5: interrupt state before trap
SPP  = (status >> 8) & 1   # bit 8: previous privilege level

if SPIE == 0:
    print("Interrupts were already off before the trap → work function bug")
elif SPIE == 1:
    print("Interrupts were on before the trap → look at trap handler")
```

---

## Step 3: Disassemble to Find the Exact Line

```bash
# Disassemble the work function
riscv64-linux-gnu-objdump -d vmlinux | grep -A 20 "<my_bad_work_fn>"

# Map address to source line
riscv64-linux-gnu-addr2line -e vmlinux -f -i 0xffffffff802c3456

# For a loadable module
riscv64-linux-gnu-objdump -d my_driver.ko | less
```

RISC-V `BUG()` / `BUG_ON()` compiles to:

```asm
ebreak              # breakpoint exception — this is the BUG() site
# sometimes followed by:
lui  a0, ...
addi a0, a0, ...   # load panic message pointer
call panic
```

---

## Step 4: Enable Kernel Tracing

### Lockdep (CONFIG_PROVE_LOCKING=y)

Lockdep fires immediately when IRQ state becomes inconsistent — before the work function returns — giving a much earlier warning than the BUG_ON.

```bash
# Verify lockdep is enabled
zcat /proc/config.gz | grep PROVE_LOCKING

# Check for lockdep warnings (usually appear before the BUG)
dmesg | grep -A 30 "possible irq lock inversion"
dmesg | grep -A 30 "inconsistent lock state"
```

Example lockdep output:

```
WARNING: possible irq lock inversion dependency detected
my_driver/1234 just changed the state of lock:
...
but this lock was taken by another, HARDIRQ-safe lock in the past:
...
and interrupts could create inverse lock ordering between them.
```

### CONFIG_DEBUG_WORKQUEUE=y

```bash
zcat /proc/config.gz | grep DEBUG_WORKQUEUE
dmesg | grep -i workqueue
```

### ftrace Workqueue Tracing

```bash
# Using the wrapper script
sudo ./scripts/ftrace_workqueue.sh start
# ... reproduce the bug ...
sudo ./scripts/ftrace_workqueue.sh dump

# Manual setup
echo workqueue:workqueue_execute_start > /sys/kernel/debug/tracing/set_event
echo workqueue:workqueue_execute_end   >> /sys/kernel/debug/tracing/set_event
echo 1 > /sys/kernel/debug/tracing/tracing_on
cat /sys/kernel/debug/tracing/trace | tail -50
```

Example output with IRQ-off work item:

```
kworker/0:1-23    [000] ....  1234.567890: workqueue_execute_start: work struct 0xffff... function my_bad_work_fn
kworker/0:1-23    [000] d...  1234.567900: workqueue_execute_end:   work struct 0xffff...
                              ^
                              'd' = IRQ disabled (trace flags: d=irq-off, n=need-resched, h=hardirq, s=softirq)
```

### ftrace Function Graph Tracer

```bash
# Trace the full call graph of the suspect function
echo function_graph            > /sys/kernel/debug/tracing/current_tracer
echo my_bad_work_fn            > /sys/kernel/debug/tracing/set_graph_function
echo 1                         > /sys/kernel/debug/tracing/tracing_on
```

---

## Step 5: Source Code Audit Checklist

Review the work function with these checks:

- [ ] Every `spin_lock_irq()` has a matching `spin_unlock_irq()` on **all** return paths, including error paths and `goto` labels
- [ ] `spin_lock_irqsave()` / `spin_unlock_irqrestore()` use the **same** `flags` variable
- [ ] No nested `spin_lock_irq()` call inside a function already holding an `irqsave` lock
- [ ] Every `local_irq_disable()` has a matching `local_irq_enable()`
- [ ] `raw_spin_lock_irq` usage is intentional and correct (relevant for PREEMPT_RT)
- [ ] `mutex_lock()` is not called with IRQs disabled (mutex can sleep)

---

## Key Kernel Symbols

```c
/* IRQ state queries */
irqs_disabled()              /* returns bool: are IRQs off on this CPU? */
local_irq_count()            /* nesting depth of irq_disable on this CPU */

/* RISC-V architecture */
arch/riscv/include/asm/irqflags.h
arch/riscv/kernel/traps.c           /* do_trap_break → BUG() */
arch/riscv/kernel/entry.S           /* handle_exception → checks sstatus */

/* Workqueue */
kernel/workqueue.c: process_one_work()
kernel/workqueue.c: worker_thread()
```
