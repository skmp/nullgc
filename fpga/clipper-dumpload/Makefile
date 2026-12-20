#clipper-dumpload for the DE10-Nano's ARM (cortex-a9 , hard float) , static : make [CROSS=prefix] [OUT=path]
CROSS ?= arm-linux-gnueabihf-
CXX = $(CROSS)g++
ROOT = ../..
OUT ?= clipper-dumpload
SRCS = main.cpp dumpload.cpp clipper.cpp clipper_hw.cpp $(ROOT)/fpga/common/gold_read.cpp
HDRS = clipper.h clipper_regs.h $(ROOT)/fpga/common/gold_read.h $(ROOT)/fpga/sim/board/board_vi.h
CXXFLAGS ?= -O2 -mcpu=cortex-a9 -marm -mfpu=neon -mfloat-abi=hard
CPPFLAGS = -I. -I$(ROOT)/fpga/common -I$(ROOT)/src -I$(ROOT)/fpga/sim

$(OUT): $(SRCS) $(HDRS)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -std=c++17 -Wall -Wextra -static -o $@ $(SRCS)

clean:
	rm -f $(OUT)
.PHONY: clean
