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
};

//the cores , --dsp hle|lle picks one (gc_cfg.dsp_lle)
extern const dsp_core dsp_core_hle;//answers for the ucodes , none runs (dsp_hle.cpp)
extern const dsp_core dsp_core_lle;//an interpreter that runs them (dsp_lle.cpp)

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
