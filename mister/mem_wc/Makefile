#mem_wc.ko out of tree (build.sh sets it up : the MiSTer kernel , its defconfig , modules_prepare)
#  make KDIR=<a prepared Linux-Kernel_MiSTer tree>
obj-m := mem_wc.o
#build : the sources' hash (the launcher compares the loaded one's)
MEM_WC_BUILD = $(shell cat $(src)/mem_wc.c $(src)/mem_wc_abi.h | sha256sum | cut -c1-16)
ccflags-y = -I$(src) -DMEM_WC_BUILD='"$(MEM_WC_BUILD)"'

KDIR ?= /lib/modules/$(shell uname -r)/build
ARCH ?= arm
CROSS_COMPILE ?= /opt/gcc-arm-10.2-2020.11-x86_64-arm-none-linux-gnueabihf/bin/arm-none-linux-gnueabihf-

all:
	$(MAKE) -C $(KDIR) M=$(CURDIR) ARCH=$(ARCH) CROSS_COMPILE=$(CROSS_COMPILE) modules

clean:
	$(MAKE) -C $(KDIR) M=$(CURDIR) ARCH=$(ARCH) CROSS_COMPILE=$(CROSS_COMPILE) clean

.PHONY: all clean
