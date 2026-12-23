#pragma once
#include "types.h"
#include "dsp_state.h"

//lle dsp core : an interpreter of the dsp , docs/hw/DSP.md (what is documented , measured , assumed)
//dsp_exec.cpp : the instructions , dsp_lle.cpp : memories , hardware registers , dma , accelerator , boot , time
//it follows the hardware one instruction at a time , it isn't fast

#define DSP_CLOCK 81000000
#define DSP_CYC (GEKKO_CLOCK / DSP_CLOCK)//gekko cycles a dsp cycle

//memories , words , outside the context
#define DSP_IRAM_N 0x1000
#define DSP_DRAM_N 0x1000
#define DSP_IROM_N 0x1000
#define DSP_COEF_N 0x800
extern u16 dsp_iram[DSP_IRAM_N];
extern u16 dsp_dram[DSP_DRAM_N];

//exceptions , vector n is at 2n
enum
{
	DEXC_STOVF = 1,//a stack over / underflow
	DEXC_ACRROV = 3,//accelerator raw read past the end
	DEXC_ACRWOV = 4,//raw write
	DEXC_ACSOV = 5,//sample read
	DEXC_INT = 7,//csr PIINT , from the cpu
};

//dsp_exec.cpp
//runs one instruction (the exception check before it included) , returns its cycles
u32 dsp_exec(dsp_lle_state& s);
//a return
u16 dsp_pop_pc(dsp_lle_state& s);
//$acX.m the way a store sees it : saturated in 40 bit mode
u16 dsp_acm_sat(const dsp_lle_state& s, u32 i);
s64 dsp_prod(const dsp_lle_state& s);

//dsp_lle.cpp
//address of the running instruction , for the log
extern u16 dsp_op_pc;
//instruction memory
u16 dsp_imem_rd(u16 a);
//data memory , hardware registers included (w/ their side effects)
u16 dsp_dmem_rd(dsp_lle_state& s, u16 a);
void dsp_dmem_wr(dsp_lle_state& s, u16 a, u16 v);
//the pc is in the rom , no user rom loaded : what our replacement does there , returns the cycles
u32 dsp_rom_run(dsp_lle_state& s);
//the halt instruction
void dsp_lle_halt();
void dsp_lle_unknown(const dsp_lle_state& s, u16 op);
//accelerator , for the tests
u16 dsp_acc_sample(dsp_lle_state& s);

//registers as after a boot of a ucode
void dsp_lle_regs_reset(dsp_lle_state& s);
void dsp_lle_term();

//statistics , not part of the state
struct dsp_lle_stats
{
	u64 dma_wait;//of idle_cyc , loops that waited for a dma
	u64 n;//instructions , those of skipped idle loops too
	u64 cyc;//cycles
	u64 idle_n, idle_cyc;//of these in loops that only waited (nothing changed from one turn to the next)
	u64 op[0x100];//by dsp_isa.h's DOP_* , w/o the skipped ones
	u64 ext[0x20];
	u64 dma_n[4], dma_bytes[4];//by DSCR's low 2 bits
	u64 acc_samp, acc_raw_rd, acc_raw_wr;
	u64 acc_words;//16 bit aram words behind them
	u64 exc[8];
	u32 mails_in, mails_out, irqs;
	u32 depth[4];//deepest of each stack
	u8 iram[DSP_IRAM_N];//1 ran , 2 loaded
	u8 dram[DSP_DRAM_N];//1 read , 2 written , 4 dma
	u8 coef[DSP_COEF_N];//1 read
};
extern dsp_lle_stats dsp_stats;
