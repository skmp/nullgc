#pragma once
#include "types.h"
#include "clipper_regs.h"
#include "gc/gx/sw/sw_gold_fmt.h"
#include "../../mister/mem_wc/mem_wc_abi.h"

//the ARM's driver for clipper-rtl-lite (COMMANDS.md 4 , 11 , 12) w/o the golden vectors : the io , the start registers ,
//the ring , the waits , SOFT_RESET . clipper.cpp's vector run (core_sim , clipper-dumpload) and nullGC's clipper backend
//(src/gc/gx/clipper/) sit on it

//the core's bus : registers (byte offsets , clipper_regs.h) and ddr3 phys . clk counts core clocks (the board : the
//wall clock at --mhz) , wait lets n of them pass
struct clipper_io
{
	virtual ~clipper_io()
	{
	}
	virtual u32 rd(u32 r) = 0;
	virtual void wr(u32 r, u32 v) = 0;
	virtual void mwr(u32 pa, const void* s, u32 n) = 0;
	virtual void mrd(u32 pa, void* d, u32 n) = 0;
	//ddr3 [pa , pa + n) to write directly (aligned words or more at a time , in order : it's write combining at best) , 0 :
	//only mwr . posted : a register write (wr) after them is the barrier
	virtual void* map(u32, u32)
	{
		return 0;
	}
	virtual void wait(u32 n) = 0;
	virtual u64 clk() = 0;
	//time as the fpga has it (the sim's : its clocks)
	virtual u64 ns();
	//the core's irq (f2h_irq[1]) up , within n clocks
	virtual bool irq_wait(u32 n) = 0;
	//guest ram in the window (nullGC's window mode , docs/de10/DE10.md 3.1) : the n host bytes at lo (page aligned ,
	//their contents kept) become ddr3 [pa , pa + n) , cached ; returns a write combining view of the same bytes , 0 :
	//not (why , lo as it was)
	virtual u8* gram(u8* lo, u32 pa, u32 n, char* why, u32 nwhy)
	{
		snprintf(why, nwhy, "this io has no window mode");
		return 0;
	}
	//cache maintenance of the cached view (mem_wc_abi.h : va , len , op) , in order ; false : failed (a line said why)
	virtual bool cm(const mem_wc_range*, u32)
	{
		return true;
	}
	//the core's clock moved (clipper_set_clock) : clk / wait / irq_wait count at it
	virtual void set_mhz(double)
	{
	}
	bool board = false;//crl_board's registers (0x100-0x1FC) are there
	u64 n_irq = 0;//interrupts taken
};

//the driver's state (a vector run's first part , clipper_run)
struct clipper_drv
{
	clipper_io* io;
	const char* who;//the lines' prefix
	bool fwd;//GUEST_FWD
	bool err_reset;//an error or a hang : the state printed
	bool quiet;//no hang or state lines (a caller that printed one already)
	u64 max_clk;
	u32 gtop, gsize;
	u32 nmis;//mismatches , hangs (one each)
	u32 wp, rp;//the ring's pointers as the ARM knows them
	bool pend;//commands queued since the last idle
	bool stop;//an error or a hang : the ARM stopped
};

//the state's defaults (the memory map of clipper_regs.h , GUEST_FWD 0)
void clipper_drv_init(clipper_drv* d, clipper_io* io, const char* who);
//CTRL's bits but RUN and SOFT_RESET (FWD , IRQ_EN)
u32 clipper_ctrl(const clipper_drv* d);
//start (COMMANDS.md 12.1) : the registers (ring , fence , guest ram , tmem , efb) , CTRL w/o RUN , IRQ_MASK , then idle
void clipper_start(clipper_drv* d);
//STATUS.IDLE or ERROR , polled ; returns STATUS . 200 M clocks w/o : a hang (stop)
u32 clipper_wait_idle(clipper_drv* d);
//SOFT_RESET , then IDLE ; false if it never finishes
bool clipper_soft_reset(clipper_drv* d);
//one command into the ring (a JUMP / NOP at its end , room from RPTR) , the doorbell
void clipper_ring_cmd(clipper_drv* d, const u32* w, u32 n);
//the state line : STATUS , RPTR , WPTR , ERR_INFO , ERR_DATA , FENCE_DONE , PERF 0 , then the other PERF counters
void clipper_diag(clipper_drv* d);
//the core clock (crl_board's CLK , BOARD_REV 2 , BOARD.md 9.4) : sel 0 the base , 1 the overclock . khz : the clock's
//kHz , 0 w/o a switch (an older bitstream , the sim)
u32 clipper_clock_khz(clipper_drv* d, u32 sel);
//the clock running : 0 / 1 , -1 w/o a switch
int clipper_get_clock(clipper_drv* d);
//CLK written , the switch awaited (crl_board_lw's switching bit : crl_core was reset , so the start registers again ,
//the ring empty , RUN off) , the io's clock moved . false : no switch , or it never finished (50 ms)
bool clipper_set_clock(clipper_drv* d, u32 sel);
u64 clipper_ns();

//the board : the lightweight bridge and the ddr3 window through /dev/mem (uncached : O_SYNC) or /dev/mem_wc (mister-utils'
//mem_wc.ko , write combining) when it's there ; irq 0 , /dev/uioN (uio_pdrv_genirq on GIC 73) or /dev/polly2 (polly2-rtl's
//driver : SIGUSR1) ; mhz the core's clock . 0 if it can't (a line on stderr , clipper_hw_who's prefix)
clipper_io* clipper_hw_open(const char* irq, double mhz);
extern const char* clipper_hw_who;
//the board w/ a clipper bitstream loaded and running , w/o touching the lw bridge : a cyclone v soc , the fpga in user
//mode , gpi 0 (a MiSTer core drives its id there) , lwhps2fpga out of reset , the core released (gpo 31:30 = 10) .
//false : why
bool clipper_hw_ready(char* why, u32 n);
