#pragma once
#include "types.h"
#include "clipper_regs.h"
#include "gold_read.h"
#include <stddef.h>

//the ARM's side of a golden vector run (COMMANDS.md 12 , RTL.md 7.5) : the registers , the ring , INIT through DBG , every
//check bit for bit from ddr3 and the registers . one sequence for core_sim (the verilated core , the ddr3 model) and
//clipper-dumpload (the board through /dev/mem) : only the io differs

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
	virtual void wait(u32 n) = 0;
	virtual u64 clk() = 0;
	//the core's irq (f2h_irq[1]) up , within n clocks
	virtual bool irq_wait(u32 n) = 0;
	bool board = false;//crl_board's registers (0x100-0x1FC) are there
	u64 n_irq = 0;//interrupts taken
};

//core_sim's side (the model , --sr) ; all optional
struct clipper_hooks
{
	virtual ~clipper_hooks()
	{
	}
	//the header read : false ends the run (exit 2)
	virtual bool begin(const u32*)
	{
		return true;
	}
	//before a record : true ends the pass
	virtual bool rec()
	{
		return false;
	}
	//INIT : the record , tmem , the copy ring
	virtual void init(const gold_rec*, const u8*, const u8*)
	{
	}
	//RUN written
	virtual void run()
	{
	}
	virtual void mem(u32, const u8*, u32)
	{
	}
	virtual void ddr(u32, const u8*, u32)
	{
	}
	virtual void cmd(const u32*, u32)
	{
	}
	//a resynced tile (z 0 : ZDEAD)
	virtual void tile_set(u32, const u32*, const u32*)
	{
	}
	//a tile mismatch's note : t , expected c , z , zc , the first word , its plane z
	virtual void tile_why(u32, const u32*, const u32*, bool, u32, bool, char* s, size_t)
	{
		*s = 0;
	}
	virtual void poke(u32, u32, bool, u32)
	{
	}
	//after the records : -1 the vector again , 1 fails the pass
	virtual int end()
	{
		return 0;
	}
};

struct clipper_frame
{
	u32 busy;//PERF 0 , core clocks busy
	u64 ns;//wall
};

struct clipper_run
{
	clipper_io* io;
	clipper_hooks* hk;
	const char* who;//the lines' prefix
	bool fwd, quiet, verbose;
	const char* dump;//xfb ppms
	u32 frames_max;
	u64 max_clk;
	bool frame_wait;//idle at each end of frame MARK : PERF 0 and the wall clock a frame
	bool frame_q;//w/o frame_wait : frames counts the end of frame MARKs queued (core_sim counts them retired)
	bool err_reset;//an error or a hang : the state printed , SOFT_RESET
	bool vi;//scan out each xfb copy (crl_board's VI)
	u32 gtop, gsize;
	//state
	u32 nmis, nchk, wp, rp, n_xfb, perf0, n_rec;
	u64 frames, run_ns, frame_ns, run_clk;
	bool pend, stop;
	clipper_frame fr[4096];
	u32 n_fr;
};

void clipper_init(clipper_run* r, clipper_io* io, const char* who);
//a mismatch (the first 20 printed)
void clipper_mis(clipper_run* r, const char* f, ...) __attribute__((format(printf, 2, 3)));
//STATUS.IDLE or ERROR , polled ; returns STATUS
u32 clipper_wait_idle(clipper_run* r);
//one pass of the vector : 0 pass , 1 mismatches , 2 can't read it , -1 run it again (hooks end)
int clipper_pass(clipper_run* r, const char* path);
//SOFT_RESET , then IDLE ; false if it never finishes
bool clipper_soft_reset(clipper_run* r);
//the PERF line ; the frames' line
void clipper_perf(clipper_run* r);
void clipper_frames(clipper_run* r);
u64 clipper_ns();

//the board : the lightweight bridge and the ddr3 window through /dev/mem (uncached : O_SYNC) ; irq 0 , /dev/uioN
//(uio_pdrv_genirq on GIC 73) or /dev/polly2 (polly2-rtl's driver : SIGUSR1) ; mhz the core's clock . 0 if it can't
clipper_io* clipper_hw_open(const char* irq, double mhz);

//clipper-dumpload : argv as its command line ; io 0 : the board (/dev/mem) , else that io (core_sim --dumpload)
int dumpload_main(int argc, char** argv, clipper_io* io);
