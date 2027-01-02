#pragma once
#include "types.h"

//dsp core interface : the dsp interface (dsp.cpp , the cpu side regs) drives the core through a
//dsp_core , the core talks back through the dspif_* calls , so an hle core , an lle interpreter
//or an fpga bridge can be swapped in w/o touching the interface
//all of it runs on the emulation thread
struct dsp_core
{
	const char* name;
	//RES written , the core goes back to its reset state (no mails , not running)
	void (*reset)();
	//the dsp starts running : after RES , boot_rom tells which way it boots
	//(csr bit 11 set : the irom boot loader , clear : the init code copied from aram)
	void (*start)(bool boot_rom);
	//HALT changed after the start (true = halted)
	void (*halt)(bool halted);
	//the cpu wrote the lo half of its mailbox
	void (*cpu_mail)();
	//the cpu read the lo half of the dsp mailbox (it is free again)
	void (*dsp_mail_read)();
	//the cpu read the hi half of the dsp mailbox and found it empty (it polls for a mail)
	void (*dsp_mail_poll)();
	//csr PIINT , the cpu interrupts the dsp
	void (*cpu_int)();
	//0 where a core has no use for them (it runs from events , in this process' memory) :
	//the cpu is about to read a mailbox's hi half or the csr (off , w -1) , or to write w to the csr
	void (*sync)(u32 off, s32 w);
	//the cpu's side wrote aram [a , a + n)
	void (*aram_wr)(u32 a, u32 n);
	//an ai dma buffer starts , how long it plays (gekko cycles)
	void (*aid)(u64 cyc);
};

//the mails that tell the rom's loader where a ucode is : this in the hi half
#define DSP_BOOT_MAIL 0x80F30000

//the cores , --dsp hle|lle|fpga picks one (gc_cfg.dsp_lle , dsp_fpga)
extern const dsp_core dsp_core_hle;//answers for the ucodes , none runs (dsp_hle.cpp)
extern const dsp_core dsp_core_lle;//an interpreter that runs them (dsp_lle.cpp)
extern const dsp_core dsp_core_fpga;//the one in clipper's bitstream runs them (dsp_fpga.cpp)

//core -> interface
//dsp side of the cpu mailbox : peek w/o reading , take = the dsp read the lo half (valid drops)
bool dspif_cpu_mail_valid();
u32 dspif_cpu_mail_take();
//dsp mailbox to the cpu , false (nothing posted) if the cpu has not read the last one
bool dspif_mail_post(u32 mail);
bool dspif_mail_busy();
//the registers as the dsp has them : the cpu's mail w/o taking it (bit 31 = valid) , a mail over whatever is there
u32 dspif_cpu_mail_peek();
u32 dspif_mail_peek();
void dspif_mail_set(u32 mail);
//the dsp stopped itself (its halt instruction)
void dspif_halt();
//DSPINT to the cpu
void dspif_raise_int();
//started and not halted , the core runs only then
bool dspif_running();
//aram , for the init code boot
const u8* dspif_aram();
//an ai dma buffer starts , for --dsp-stats only
void dsp_lle_stats_aid();
//the accelerator's writes
u8* dspif_aram_rw();

//the fpga's (dsp_fpga.cpp) : finds it , loads the user's roms ; its aram , 0 : not there , a line said why
u8* dsp_fpga_open();
void dsp_fpga_close();
//what the guest waited for it for
enum
{
	DSPW_EVENT,//at the bound (strict : all of them)
	DSPW_FIRST,//loose : its work's first 50 us
	DSPW_POLL,
	DSPW_BOOT,
	DSPW_BUF,
	DSPW_CTL,
	DSPW_MAIL,
	DSPW_COUNT
};
struct dsp_fpga_stat
{
	struct
	{
		u64 n, ns;
	} w[DSPW_COUNT];
	//the guest ahead of it , ns : where an answer (mail , mail taken , interrupt) got to it , the most seen anywhere
	u64 lag_n, lag_sum, lag_max;
	u32 buf_ans;//loose : the most answers in an ai dma buffer
};
//since the open
extern dsp_fpga_stat dsp_fst;
//a user's rom image of n words , big endian ; false : a line said why
bool dsp_rom_load(const char* name, u16* d, u32 n);
//a simulated one w/o a renderer (fpga/sim/ff) , set before gc_init . returns a clipper_io
extern void* (*dsp_fpga_sim_open)();
