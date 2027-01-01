#clipper-dumpload for the DE10-Nano's ARM (cortex-a9 , hard float) , static : make [CROSS=prefix] [OUT=path]
#the mister toolchain (arm 10.2-2020.11 , what the mister kernel is built w/ , as polly2-rtl and cmake/toolchains/armhf-mister.cmake)
#from ~/toolchains or /opt when it's there , else the distro's
TC = gcc-arm-10.2-2020.11-x86_64-arm-none-linux-gnueabihf
MISTER_TC = $(firstword $(foreach d,$(HOME)/toolchains /opt,$(if $(wildcard $(d)/$(TC)/bin/arm-none-linux-gnueabihf-gcc),$(d)/$(TC)/bin/arm-none-linux-gnueabihf-)))
CROSS ?= $(if $(MISTER_TC),$(MISTER_TC),arm-linux-gnueabihf-)
CXX = $(CROSS)g++
ROOT = ../..
OUT ?= clipper-dumpload
SRCS = main.cpp dumpload.cpp clipper.cpp clipper_drv.cpp clipper_hw.cpp $(ROOT)/fpga/common/gold_read.cpp
HDRS = clipper.h clipper_drv.h clipper_regs.h $(ROOT)/fpga/common/gold_read.h $(ROOT)/src/gc/gx/setup/compact.h $(ROOT)/src/gc/gx/sw/sw_gold_fmt.h $(ROOT)/fpga/sim/board/board_vi.h
CXXFLAGS ?= -O2 -mcpu=cortex-a9 -marm -mfpu=neon -mfloat-abi=hard
CPPFLAGS = -I. -I$(ROOT)/fpga/common -I$(ROOT)/src -I$(ROOT)/fpga/sim

$(OUT): $(SRCS) $(HDRS)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -std=c++17 -Wall -Wextra -static -o $@ $(SRCS)

clean:
	rm -f $(OUT)
.PHONY: clean
