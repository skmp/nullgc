#pragma once
#include "clipper_drv.h"
#include "tb.h"
#include "tb_ddr3.h"
#include "Vcrl_ff.h"
#include <deque>

//crl_ff (the renderer and the audio dsp , each on its F2SDRAM port) as the ARM sees it : the registers over the lightweight
//bridge , one ddr3 for both ports (tb_ddr3 : the dsp's beats come out of the renderer's budget) , four clocks . the
//simulation moves only in the io's calls (a register access , wait)

struct ff_cfg
{
	tb_ddr3::cfg ddr;
	u32 d_min = 20, d_max = 40;//the dsp's port : clocks of 90 MHz from a read taken to its first beat , w/o what the budget adds
	u32 d_wait = 10;//its waitrequest , %
	bool video = true;//the hdmi and audio clocks run
	bool sig = false;//its interrupts as signals only (an older mem_wc.ko)
};

extern const char* ff_who;
extern tb_ddr3* ff_d;
//the clocks so far : 100 MHz , 90 MHz
extern u64 ff_clk, ff_dclk;
//the dsp port as the bench sees it : reads , clocks to their first beats (sum , max) , clocks a command waited , beats , bytes written
//outside [ff_wlo , ff_whi) and aram
struct ff_port_stats
{
	u64 reads, lat, max, wait, beats, stray;
};
extern ff_port_stats ff_p;
extern u32 ff_wlo, ff_whi;

void ff_init(int argc, char** argv, const ff_cfg& c);
void ff_term();
void ff_step();
//resets at any moment : the board's (all of it , the memory goes on) , the core's (its clock's switch : rst_core only)
void ff_reset(bool all, u32 clocks);
clipper_io* ff_io();
