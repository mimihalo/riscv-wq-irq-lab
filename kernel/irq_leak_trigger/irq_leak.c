// SPDX-License-Identifier: GPL-2.0
/*
 * irq_leak.c - IRQ State Leak Reproducer for Workqueue Debugging
 *
 * Reproduces the worker_thread "exit with irq disabled" BUG_ON in a
 * controlled environment. Controlled via debugfs.
 *
 * WARNING: mode=2 (TRIGGER_ACTUAL_LEAK) intentionally causes a kernel BUG.
 *          Use only in QEMU or a throwaway test VM.
 *
 * Usage:
 *   insmod irq_leak.ko mode=0    # safe: reads and prints IRQ state
 *   insmod irq_leak.ko mode=1    # simulate: detects and recovers from a leak
 *   insmod irq_leak.ko mode=2    # dangerous: real IRQ leak → kernel BUG (QEMU only)
 */

#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/workqueue.h>
#include <linux/debugfs.h>
#include <linux/spinlock.h>
#include <linux/delay.h>
#include <linux/slab.h>

#define DRIVER_NAME "irq_leak_trigger"

static int mode = 0;
module_param(mode, int, 0644);
MODULE_PARM_DESC(mode, "0=safe, 1=simulate, 2=dangerous(QEMU only)");

static struct workqueue_struct *test_wq;
static struct work_struct safe_work;
static struct work_struct leak_work;
static struct dentry *debugfs_dir;
static DEFINE_SPINLOCK(test_lock);

/* =====================================================================
 * Mode 0: safe — read and print sstatus, demonstrate correct irqsave
 * ===================================================================== */

static void read_sstatus_work(struct work_struct *work)
{
	unsigned long flags;
	unsigned long sstatus_before, sstatus_after;

#ifdef CONFIG_RISCV
	asm volatile ("csrr %0, sstatus" : "=r"(sstatus_before));
	pr_info("[%s] sstatus before lock: 0x%016lx (SIE=%ld, SPIE=%ld, SPP=%ld)\n",
		DRIVER_NAME,
		sstatus_before,
		(sstatus_before >> 1) & 1,  /* SIE */
		(sstatus_before >> 5) & 1,  /* SPIE */
		(sstatus_before >> 8) & 1); /* SPP */
#else
	pr_info("[%s] IRQ state before lock: %s\n",
		DRIVER_NAME, irqs_disabled() ? "DISABLED" : "ENABLED");
#endif

	/* Correct usage: irqsave preserves previous state */
	spin_lock_irqsave(&test_lock, flags);

#ifdef CONFIG_RISCV
	asm volatile ("csrr %0, sstatus" : "=r"(sstatus_after));
	pr_info("[%s] sstatus inside lock: 0x%016lx (SIE=%ld)\n",
		DRIVER_NAME,
		sstatus_after,
		(sstatus_after >> 1) & 1);
#endif

	pr_info("[%s] irqs_disabled() = %d (should be 1)\n",
		DRIVER_NAME, irqs_disabled());

	spin_unlock_irqrestore(&test_lock, flags);

	pr_info("[%s] IRQ state after unlock: %s (should be ENABLED)\n",
		DRIVER_NAME, irqs_disabled() ? "DISABLED" : "ENABLED");
}

/* =====================================================================
 * Mode 1: simulate — trigger a leak, then detect and recover
 * ===================================================================== */

static void simulate_leak_work(struct work_struct *work)
{
	pr_info("[%s] simulate_leak: starting work (irqs=%s)\n",
		DRIVER_NAME, irqs_disabled() ? "off" : "on");

	/* Simulate buggy code: lock acquired but error path skips unlock */
	spin_lock_irq(&test_lock);

	pr_info("[%s] simulate_leak: inside lock (irqs=%s)\n",
		DRIVER_NAME, irqs_disabled() ? "off" : "on");

	/* Simulate hitting an error condition */
	if (1 /* error_condition */) {
		pr_warn("[%s] simulate_leak: error path — detecting IRQ state leak...\n",
			DRIVER_NAME);

		if (irqs_disabled()) {
			pr_warn("[%s] simulate_leak: IRQ leak detected, recovering...\n",
				DRIVER_NAME);
			spin_unlock_irq(&test_lock);
			pr_info("[%s] simulate_leak: recovered (irqs=%s)\n",
				DRIVER_NAME, irqs_disabled() ? "off" : "on");
		}
		return;
	}

	spin_unlock_irq(&test_lock);
}

/* =====================================================================
 * Mode 2: dangerous — real IRQ leak → kernel BUG_ON (QEMU only)
 * ===================================================================== */

#ifdef CONFIG_EXPERT
static void real_leak_work(struct work_struct *work)
{
	pr_warn("[%s] real_leak: INTENTIONALLY leaking IRQ state!\n",
		DRIVER_NAME);
	pr_warn("[%s] This WILL crash the kernel. QEMU only!\n",
		DRIVER_NAME);

	/*
	 * Intentionally return with interrupts disabled.
	 * worker_thread will detect this and fire BUG_ON.
	 *
	 * Equivalent buggy code pattern:
	 *
	 *   spin_lock_irq(&lock);
	 *   return;   // missing spin_unlock_irq
	 */
	local_irq_disable();
}
#endif

/* =====================================================================
 * debugfs: sstatus read, trigger write
 * ===================================================================== */

static ssize_t sstatus_read(struct file *file, char __user *ubuf,
			     size_t count, loff_t *ppos)
{
	char buf[256];
	int len = 0;

#ifdef CONFIG_RISCV
	unsigned long sstatus;
	asm volatile ("csrr %0, sstatus" : "=r"(sstatus));

	len = scnprintf(buf, sizeof(buf),
		"sstatus:  0x%016lx\n"
		"  SIE    (bit 1):  %ld  [current interrupt enable]\n"
		"  SPIE   (bit 5):  %ld  [interrupt state before trap]\n"
		"  SPP    (bit 8):  %ld  [previous privilege: 0=U 1=S]\n"
		"  FS   (bit14-13): %ld  [FPU state]\n"
		"  VS   (bit10-9):  %ld  [vector state]\n",
		sstatus,
		(sstatus >> 1) & 1,
		(sstatus >> 5) & 1,
		(sstatus >> 8) & 1,
		(sstatus >> 13) & 3,
		(sstatus >> 9) & 3);
#else
	len = scnprintf(buf, sizeof(buf),
		"[non-RISC-V] irqs_disabled: %d\n",
		irqs_disabled());
#endif

	return simple_read_from_buffer(ubuf, count, ppos, buf, len);
}

static ssize_t trigger_write(struct file *file, const char __user *ubuf,
			      size_t count, loff_t *ppos)
{
	char cmd[16];
	size_t n = min(count, sizeof(cmd) - 1);

	if (copy_from_user(cmd, ubuf, n))
		return -EFAULT;
	cmd[n] = '\0';

	if (cmd[0] == '0') {
		pr_info("[%s] queueing safe work (sstatus read)\n", DRIVER_NAME);
		queue_work(test_wq, &safe_work);
	} else if (cmd[0] == '1') {
		pr_info("[%s] queueing simulate leak work\n", DRIVER_NAME);
		queue_work(test_wq, &leak_work);
#ifdef CONFIG_EXPERT
	} else if (cmd[0] == '2') {
		struct work_struct *dangerous;
		if (mode != 2) {
			pr_err("[%s] mode=2 required to trigger real leak\n",
				DRIVER_NAME);
			return -EPERM;
		}
		pr_warn("[%s] queueing REAL leak work — will crash!\n",
			DRIVER_NAME);
		dangerous = kmalloc(sizeof(*dangerous), GFP_KERNEL);
		if (!dangerous)
			return -ENOMEM;
		INIT_WORK(dangerous, real_leak_work);
		queue_work(test_wq, dangerous);
#endif
	}

	return count;
}

static const struct file_operations sstatus_fops = {
	.owner = THIS_MODULE,
	.read  = sstatus_read,
};

static const struct file_operations trigger_fops = {
	.owner = THIS_MODULE,
	.write = trigger_write,
};

/* =====================================================================
 * Module init / exit
 * ===================================================================== */

static int __init irq_leak_init(void)
{
	test_wq = alloc_workqueue("irq_leak_wq",
				  WQ_UNBOUND | WQ_MEM_RECLAIM, 1);
	if (!test_wq)
		return -ENOMEM;

	INIT_WORK(&safe_work, read_sstatus_work);
	INIT_WORK(&leak_work, simulate_leak_work);

	debugfs_dir = debugfs_create_dir(DRIVER_NAME, NULL);
	debugfs_create_file("sstatus", 0444, debugfs_dir, NULL, &sstatus_fops);
	debugfs_create_file("trigger", 0200, debugfs_dir, NULL, &trigger_fops);

	pr_info("[%s] loaded (mode=%d)\n", DRIVER_NAME, mode);
	pr_info("[%s] debugfs: /sys/kernel/debug/%s/\n",
		DRIVER_NAME, DRIVER_NAME);
	pr_info("[%s] trigger: echo 0 > /sys/kernel/debug/%s/trigger\n",
		DRIVER_NAME, DRIVER_NAME);

	return 0;
}

static void __exit irq_leak_exit(void)
{
	debugfs_remove_recursive(debugfs_dir);
	flush_workqueue(test_wq);
	destroy_workqueue(test_wq);
	pr_info("[%s] unloaded\n", DRIVER_NAME);
}

module_init(irq_leak_init);
module_exit(irq_leak_exit);

MODULE_LICENSE("GPL v2");
MODULE_AUTHOR("riscv-wq-irq-lab");
MODULE_DESCRIPTION("IRQ State Leak Reproducer for Workqueue Debugging");
