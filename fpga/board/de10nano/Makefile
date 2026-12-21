#clipper-load for the DE10-Nano's ARM (cortex-a9 , hard float) , static : make [CROSS=prefix] [OUT=path]
#the mister toolchain (arm 10.2-2020.11 , what the mister kernel is built w/ , as polly2-rtl and cmake/toolchains/armhf-mister.cmake)
#from ~/toolchains or /opt when it's there , else the distro's
TC = gcc-arm-10.2-2020.11-x86_64-arm-none-linux-gnueabihf
MISTER_TC = $(firstword $(foreach d,$(HOME)/toolchains /opt,$(if $(wildcard $(d)/$(TC)/bin/arm-none-linux-gnueabihf-gcc),$(d)/$(TC)/bin/arm-none-linux-gnueabihf-)))
CROSS ?= $(if $(MISTER_TC),$(MISTER_TC),arm-linux-gnueabihf-)
CC = $(CROSS)gcc
OUT ?= clipper-load
#static by default (bring-up , any image) ; mister/make-dist.sh passes LDSTATIC= (glibc dynamic , as nullGC_headless)
LDSTATIC ?= -static
CFLAGS ?= -O2 -mcpu=cortex-a9 -marm -mfpu=neon -mfloat-abi=hard

$(OUT): clipper-load.c
	$(CC) $(CFLAGS) -std=gnu11 -Wall -Wextra $(LDSTATIC) -o $@ clipper-load.c

clean:
	rm -f $(OUT)
.PHONY: clean
