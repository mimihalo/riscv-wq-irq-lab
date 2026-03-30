KDIR         ?= /lib/modules/$(shell uname -r)/build
ARCH         ?= riscv
CROSS_COMPILE ?= riscv64-linux-gnu-

MODULES     := kernel/irq_leak_trigger kernel/sstatus_inspector
KO_LEAK     := kernel/irq_leak_trigger/irq_leak.ko
KO_INSPECT  := kernel/sstatus_inspector/sstatus_dump.ko

.PHONY: all clean native test-decode load unload help

all:
	@for m in $(MODULES); do \
		echo "==> Building $$m"; \
		$(MAKE) -C $$m KDIR=$(KDIR) ARCH=$(ARCH) CROSS_COMPILE=$(CROSS_COMPILE); \
	done

native:
	@for m in $(MODULES); do \
		echo "==> Building $$m (native x86)"; \
		$(MAKE) -C $$m KDIR=$(KDIR) native; \
	done

clean:
	@for m in $(MODULES); do \
		$(MAKE) -C $$m clean; \
	done

load: $(KO_LEAK) $(KO_INSPECT)
	@echo "==> Loading sstatus_inspector"
	sudo insmod $(KO_INSPECT)
	@echo "==> Loading irq_leak_trigger (mode=0 safe)"
	sudo insmod $(KO_LEAK) mode=0
	@echo "Modules loaded. Trigger: echo 0 > /sys/kernel/debug/irq_leak_trigger/trigger"

unload:
	@echo "==> Unloading modules"
	-sudo rmmod irq_leak || true
	-sudo rmmod sstatus_dump || true
	@echo "Modules unloaded."

test-decode:
	@echo "=== decode_sstatus.py test ==="
	@echo "--- Normal (SIE=1, SPIE=1) ---"
	python3 scripts/decode_sstatus.py 0x0000000200000122
	@echo ""
	@echo "--- IRQ Leak (SIE=0, SPIE=0) ---"
	python3 scripts/decode_sstatus.py 0x0000000200000100
	@echo ""
	@echo "--- Normal trap entry (SIE=0, SPIE=1) ---"
	python3 scripts/decode_sstatus.py 0x0000000200000120

help:
	@echo "riscv-wq-irq-lab - Workqueue IRQ State Leak Debug Toolkit"
	@echo ""
	@echo "Targets:"
	@echo "  all          - cross-compile all kernel modules (RISC-V)"
	@echo "  native       - native x86 build (syntax check only)"
	@echo "  clean        - remove build artifacts"
	@echo "  load         - insmod both modules (mode=0 safe)"
	@echo "  unload       - rmmod both modules"
	@echo "  test-decode  - test sstatus decoder against three scenarios"
	@echo ""
	@echo "Scripts:"
	@echo "  scripts/ftrace_workqueue.sh start       - start ftrace workqueue tracing"
	@echo "  scripts/decode_sstatus.py <hex>         - decode a sstatus value"
	@echo "  scripts/analyze_oops.sh examples/sample_oops.log"
	@echo ""
	@echo "Kernel modules:"
	@echo "  kernel/irq_leak_trigger/   - IRQ leak reproducer (mode 0/1/2)"
	@echo "  kernel/sstatus_inspector/  - live per-CPU sstatus reader"
