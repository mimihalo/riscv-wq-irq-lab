obj-m := sstatus_dump.o

KDIR ?= /lib/modules/$(shell uname -r)/build
ARCH ?= riscv
CROSS_COMPILE ?= riscv64-linux-gnu-

all:
	$(MAKE) -C $(KDIR) M=$(PWD) \
		ARCH=$(ARCH) CROSS_COMPILE=$(CROSS_COMPILE) \
		modules

clean:
	$(MAKE) -C $(KDIR) M=$(PWD) clean

native:
	$(MAKE) -C $(KDIR) M=$(PWD) modules

.PHONY: all clean native
