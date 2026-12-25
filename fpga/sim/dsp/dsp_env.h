#pragma once
#include "types.h"
#include "gc/dsp/dsp_lle.h"
#include "gc/dsp/dsp_isa.h"
#include <string.h>

//what a run of the c++ dsp core got from outside , for a replay (docs/fpga/DSP.md 5) : dsp_rec writes it from the
//emulator , dsp_tb and dsp_stat read it . such a file holds the ucode , ram and audio of whatever ran : local only

//a header , the state , iram , dram , irom , coef rom (u16) , 16 mb of aram , then events till DR_END
#define DR_MAGIC 0x31525344
struct dr_head
{
	u32 magic, state_n;
	u32 cmb, cmb_valid, dmb, dmb_valid;
};
enum
{
	DR_END,
	DR_CMB,//the cpu's mail , a = value
	DR_DMB,//the cpu took ours
	DR_INT,//the cpu's interrupt
	DR_DMA,//a dma : a = main memory address , b = DSCR's 2 bits << 16 | bytes , the bytes follow
	DR_ARAM,//written by the cpu's dma : a = address , b = bytes , they follow
	DR_AID,//an ai dma buffer starts
};
struct dr_ev
{
	u32 kind, a, b, pad;
	u64 n;//instructions run before it , idle turns not counted
};

//the instruction count w/o the turns of idle loops : a backward jump that finds everything as at the last one , no
//store or accelerator access between (as lle_run) . the replay's polls take other numbers of turns
struct dr_idle
{
	dsp_lle_state seen;
	u64 n = 0, seen_n = 0, side = 0, seen_side = 0;
	u64 idle = 0;//instructions
	u32 seen_v = 0;
	bool have = false;
	//after an instruction that was at pc . v : the mailboxes' valid bits . returns the instructions to take back
	u64 step(const dsp_lle_state& s, u16 pc, u32 v)
	{
		n++;
		if (s.pc > pc || s.rep)
			return 0;
		u64 r = 0;
		if (have && seen_side == side && seen_v == v && memcmp(&seen, &s, offsetof(dsp_lle_state, ifx)) == 0)
		{
			r = n - seen_n;
			n = seen_n;
			idle += r;
		}
		memcpy(&seen, &s, sizeof(s));
		seen_n = n;
		seen_side = side;
		seen_v = v;
		have = true;
		return r;
	}
};
//an access that isn't a poll (a store , the accelerator , a mail taken)
static INLINE bool dr_side(const dsp_lle_state& was, const dsp_lle_state& s)
{
	return memcmp(was.ifx + 0xD8, s.ifx + 0xD8, 10) != 0 || was.acc_ready != s.acc_ready || was.acc_stop != s.acc_stop;
}
