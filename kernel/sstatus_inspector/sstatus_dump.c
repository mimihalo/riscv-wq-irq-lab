// SPDX-License-Identifier: GPL-2.0
/*
 * sstatus_dump.c - RISC-V sstatus CSR Inspector
 *
 * Reads sstatus on each CPU and decodes all fields. Also provides an
 * in-kernel decoder so you can paste a status value from a crash log
 * directly into debugfs and get a full field breakdown.
 *
 * Usage:
 *   insmod sstatus_dump.ko
 *   cat /sys/kernel/debug/sstatus_inspector/all_cpus
 *   echo 0x0000000200000100 > /sys/kernel/debug/sstatus_inspector/decode
 *   cat /sys/kernel/debug/sstatus_inspector/decode
 */

#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/debugfs.h>
#include <linux/smp.h>
#include <linux/percpu.h>
#include <linux/seq_file.h>

#define DRIVER_NAME "sstatus_inspector"

/* RISC-V sstatus field definitions (RISC-V Privileged Spec 1.12) */
#define SSTATUS_SIE    BIT(1)      /* Supervisor Interrupt Enable */
#define SSTATUS_SPIE   BIT(5)      /* Supervisor Previous Interrupt Enable */
#define SSTATUS_UBE    BIT(6)      /* User-mode Big Endian */
#define SSTATUS_SPP    BIT(8)      /* Supervisor Previous Privilege */
#define SSTATUS_VS     (3UL << 9)  /* Vector Status */
#define SSTATUS_FS     (3UL << 13) /* Floating-point Status */
#define SSTATUS_XS     (3UL << 15) /* User-mode eXtension Status */
#define SSTATUS_SUM    BIT(18)     /* Supervisor User Memory access */
#define SSTATUS_MXR    BIT(19)     /* Make eXecutable Readable */
#define SSTATUS_UXL    (3UL << 32) /* User XLEN */
#define SSTATUS_SD     BIT(63)     /* State Dirty (FS/VS/XS any Dirty) */

static const char * const ext_state[] = {
	"Off", "Initial", "Clean", "Dirty"
};

static struct dentry *debugfs_dir;
static unsigned long decode_val;

static void decode_sstatus_to_buf(unsigned long val, char *buf, int buflen)
{
	int len = 0;

	len += scnprintf(buf + len, buflen - len,
		"sstatus = 0x%016lx\n\n", val);

	len += scnprintf(buf + len, buflen - len,
		"=== Interrupt Control ===\n");
	len += scnprintf(buf + len, buflen - len,
		"  SIE   [bit  1] = %d  %s\n",
		!!(val & SSTATUS_SIE),
		(val & SSTATUS_SIE) ? "Interrupts ENABLED" : "Interrupts DISABLED");
	len += scnprintf(buf + len, buflen - len,
		"  SPIE  [bit  5] = %d  %s\n",
		!!(val & SSTATUS_SPIE),
		(val & SSTATUS_SPIE)
			? "Before trap: interrupts were ON (normal)"
			: "Before trap: interrupts were OFF (IRQ leak?)");

	len += scnprintf(buf + len, buflen - len,
		"\n=== Privilege State ===\n");
	len += scnprintf(buf + len, buflen - len,
		"  SPP   [bit  8] = %d  Trapped from %s-mode\n",
		!!(val & SSTATUS_SPP),
		(val & SSTATUS_SPP) ? "S (kernel)" : "U (user)");

	len += scnprintf(buf + len, buflen - len,
		"\n=== Extension State ===\n");
	len += scnprintf(buf + len, buflen - len,
		"  VS  [bit10-9]  = %ld  Vector: %s\n",
		(val & SSTATUS_VS) >> 9,
		ext_state[(val & SSTATUS_VS) >> 9]);
	len += scnprintf(buf + len, buflen - len,
		"  FS  [bit14-13] = %ld  FPU: %s\n",
		(val & SSTATUS_FS) >> 13,
		ext_state[(val & SSTATUS_FS) >> 13]);
	len += scnprintf(buf + len, buflen - len,
		"  XS  [bit16-15] = %ld  Ext: %s\n",
		(val & SSTATUS_XS) >> 15,
		ext_state[(val & SSTATUS_XS) >> 15]);
	len += scnprintf(buf + len, buflen - len,
		"  SD   [bit 63]  = %d  %s\n",
		!!(val & SSTATUS_SD),
		(val & SSTATUS_SD) ? "State dirty (context switch needed)" : "Clean");

	len += scnprintf(buf + len, buflen - len,
		"\n=== Memory Access ===\n");
	len += scnprintf(buf + len, buflen - len,
		"  SUM  [bit 18] = %d  %s\n",
		!!(val & SSTATUS_SUM),
		(val & SSTATUS_SUM)
			? "S-mode CAN access U-mode pages"
			: "S-mode CANNOT access U-mode pages");
	len += scnprintf(buf + len, buflen - len,
		"  MXR  [bit 19] = %d  %s\n",
		!!(val & SSTATUS_MXR),
		(val & SSTATUS_MXR)
			? "Execute-only pages readable"
			: "Execute-only pages NOT readable");

	/* IRQ leak diagnosis */
	len += scnprintf(buf + len, buflen - len,
		"\n=== IRQ Leak Diagnosis ===\n");
	if (!(val & SSTATUS_SIE) && !(val & SSTATUS_SPIE)) {
		len += scnprintf(buf + len, buflen - len,
			"  [WARNING] SIE=0 and SPIE=0:\n"
			"  Interrupts were ALREADY DISABLED before the trap!\n"
			"  Strong indicator of IRQ state leak in a work function.\n"
			"  Check spin_lock_irq / local_irq_disable pairing.\n");
	} else if (!(val & SSTATUS_SIE) && (val & SSTATUS_SPIE)) {
		len += scnprintf(buf + len, buflen - len,
			"  [INFO] SIE=0, SPIE=1:\n"
			"  Interrupts disabled by entering the trap (normal).\n"
			"  Hardware saved the prior IRQ-enabled state in SPIE.\n");
	} else {
		len += scnprintf(buf + len, buflen - len,
			"  [OK] SIE=%d SPIE=%d: No obvious IRQ state leak.\n",
			!!(val & SSTATUS_SIE), !!(val & SSTATUS_SPIE));
	}
}

/* =====================================================================
 * Per-CPU sstatus snapshot
 * ===================================================================== */

static DEFINE_PER_CPU(unsigned long, cpu_sstatus);

static void read_sstatus_on_cpu(void *info)
{
#ifdef CONFIG_RISCV
	unsigned long val;
	asm volatile ("csrr %0, sstatus" : "=r"(val));
	this_cpu_write(cpu_sstatus, val);
#else
	this_cpu_write(cpu_sstatus, irqs_disabled() ? 0 : SSTATUS_SIE);
#endif
}

static int all_cpus_show(struct seq_file *m, void *v)
{
	int cpu;

	on_each_cpu(read_sstatus_on_cpu, NULL, 1);

	seq_puts(m, "Per-CPU sstatus snapshot:\n");
	seq_puts(m, "========================================\n");

	for_each_online_cpu(cpu) {
		unsigned long val = per_cpu(cpu_sstatus, cpu);
		seq_printf(m, "CPU%d: sstatus=0x%016lx SIE=%d SPIE=%d SPP=%d\n",
			cpu, val,
			!!(val & SSTATUS_SIE),
			!!(val & SSTATUS_SPIE),
			!!(val & SSTATUS_SPP));
	}

	return 0;
}

static int all_cpus_open(struct inode *inode, struct file *file)
{
	return single_open(file, all_cpus_show, NULL);
}

static const struct file_operations all_cpus_fops = {
	.owner   = THIS_MODULE,
	.open    = all_cpus_open,
	.read    = seq_read,
	.llseek  = seq_lseek,
	.release = single_release,
};

/* =====================================================================
 * Paste a status value from an oops log to decode it
 * ===================================================================== */

static ssize_t decode_write(struct file *file, const char __user *ubuf,
			     size_t count, loff_t *ppos)
{
	char buf[32];
	size_t n = min(count, sizeof(buf) - 1);

	if (copy_from_user(buf, ubuf, n))
		return -EFAULT;
	buf[n] = '\0';

	if (kstrtoul(buf, 0, &decode_val)) {
		pr_err("[%s] invalid value — use hex: echo 0x0000000200000120 > decode\n",
			DRIVER_NAME);
		return -EINVAL;
	}

	return count;
}

static ssize_t decode_read(struct file *file, char __user *ubuf,
			    size_t count, loff_t *ppos)
{
	char buf[1024];

	decode_sstatus_to_buf(decode_val, buf, sizeof(buf));
	return simple_read_from_buffer(ubuf, count, ppos, buf, strlen(buf));
}

static const struct file_operations decode_fops = {
	.owner = THIS_MODULE,
	.read  = decode_read,
	.write = decode_write,
};

/* =====================================================================
 * Module init / exit
 * ===================================================================== */

static int __init sstatus_dump_init(void)
{
	debugfs_dir = debugfs_create_dir(DRIVER_NAME, NULL);

	debugfs_create_file("all_cpus", 0444, debugfs_dir,
			    NULL, &all_cpus_fops);
	debugfs_create_file("decode", 0644, debugfs_dir,
			    NULL, &decode_fops);

	pr_info("[%s] loaded\n", DRIVER_NAME);
	pr_info("[%s] cat /sys/kernel/debug/%s/all_cpus\n",
		DRIVER_NAME, DRIVER_NAME);
	pr_info("[%s] echo 0x0000000200000100 > /sys/kernel/debug/%s/decode\n",
		DRIVER_NAME, DRIVER_NAME);
	pr_info("[%s] cat /sys/kernel/debug/%s/decode\n",
		DRIVER_NAME, DRIVER_NAME);

	return 0;
}

static void __exit sstatus_dump_exit(void)
{
	debugfs_remove_recursive(debugfs_dir);
	pr_info("[%s] unloaded\n", DRIVER_NAME);
}

module_init(sstatus_dump_init);
module_exit(sstatus_dump_exit);

MODULE_LICENSE("GPL v2");
MODULE_AUTHOR("riscv-wq-irq-lab");
MODULE_DESCRIPTION("RISC-V sstatus CSR Inspector with IRQ Leak Diagnosis");
