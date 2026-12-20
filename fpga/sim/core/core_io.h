#pragma once
#include "clipper_drv.h"
#include "tb.h"
#include "tb_ddr3.h"
#include "Vcrl_core.h"

//the verilated crl_core as the ARM sees it (out of core_tb.cpp) : the hps ddr3 in c (tb_ddr3 on av_*) , the register port ,
//the io (clipper_drv.h : crl_core's registers , crl_board's not there : writes dropped , reads 0) . core_sim and
//nullGC_clipsim (nullGC w/ --clipper-io sim) . the core moves only in the io's calls (a register access , wait)

extern Vcrl_core* core_v;
extern tb<Vcrl_core>* core_t;
extern tb_ddr3* core_d;
//the lines' prefix (a register access that never answers : a line , exit 1)
extern const char* core_who;
//each clock after the eval , the outputs settled (core_sim's counts and traces)
extern void (*core_step_hook)();

//the model , the ddr3 , 16 clocks of reset ; argc / argv : the context's (+verilator+...) , 0 none
void core_init(int argc, char** argv, const tb_ddr3::cfg& dc);
void core_term();
void core_step();
void core_clocks(u32 n);
//the register port (word index)
u32 core_reg_rd(u32 a);
void core_reg_wr(u32 a, u32 v);
//the io
clipper_io* core_io();
