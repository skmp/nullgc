#pragma once
#include "types.h"

//the clipper backend (be_clipper.cpp , gx_be_clipper in backend.h , docs/de10/DE10.md 4) : clipper-rtl-lite on the
//de10-nano's fpga as the gx backend . --clipper-io picks the io (gc_cfg.clipper_io) :
//  hw         the board (/dev/mem , fpga/clipper-dumpload/clipper_hw.cpp) , linux ; the default on arm
//  sim        the verilated core + the ddr3 model (fpga/sim/core/core_io.cpp) , nullGC_clipsim only
//  tape:file  no core : the command stream as a golden vector file (header , a zero INIT , MEM / SEGINFO / DDR / CMD , END)
//--clipper-mem (gc_cfg.clipper_mem) : guest ram mirrored in the window (uploads , read backs) or the window's own (hw
//w/ nullGC's mem_wc.ko , sim) , be_clipper.cpp

//the sim io , set (before gc_init) by nullGC_clipsim (fpga/sim/core/clipsim.cpp) , 0 elsewhere . returns a clipper_io
//(fpga/clipper-dumpload/clipper_drv.h) or 0
extern void* (*gx_clipper_sim_open)();

//tests : the copy destinations not read back yet ; guest ram in the window (--clipper-mem , DE10.md 3.1)
u32 gx_clipper_owned();
bool gx_clipper_window();
//the io it talks to the core through (a clipper_io) , 0 : none open or a tape : the audio dsp's too (dsp/dsp_fpga.cpp)
void* gx_clipper_io();
