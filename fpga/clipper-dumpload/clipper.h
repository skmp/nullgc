#pragma once
#include "clipper_drv.h"
#include "gold_read.h"
#include <stddef.h>

//the ARM's side of a golden vector run (COMMANDS.md 12 , RTL.md 7.5) : the registers , the ring , INIT through DBG , every
//check bit for bit from ddr3 and the registers . one sequence for core_sim (the verilated core , the ddr3 model) and
//clipper-dumpload (the board through /dev/mem) : only the io differs . the driver (clipper_drv.h : the io , the ring , the
//waits) under it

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
	virtual void cmd(const u32*, u32, bool)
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

//the driver's part : io , who , fwd , err_reset (and SOFT_RESET at the end) , max_clk , gtop , gsize , nmis , the ring
struct clipper_run : clipper_drv
{
	clipper_hooks* hk;
	bool quiet, verbose;
	const char* dump;//xfb ppms
	u32 frames_max;
	bool frame_wait;//idle at each end of frame MARK : PERF 0 and the wall clock a frame
	bool frame_q;//w/o frame_wait : frames counts the end of frame MARKs queued (core_sim counts them retired)
	bool vi;//scan out each xfb copy (crl_board's VI)
	u32 hdmi;//the HDMI out (CLIPPER_1080P ..)
	u32 kind;//the prims the core takes (clipper_kind) , 0 : by its VERSION alone
	//state
	u32 nchk, n_xfb, perf0, n_rec;
	u64 frames, run_ns, frame_ns, run_clk;
	clipper_frame fr[4096];
	u32 n_fr;
};

void clipper_init(clipper_run* r, clipper_io* io, const char* who);
//a mismatch (the first 20 printed)
void clipper_mis(clipper_run* r, const char* f, ...) __attribute__((format(printf, 2, 3)));
//one pass of the vector : 0 pass , 1 mismatches , 2 can't read it , -1 run it again (hooks end)
int clipper_pass(clipper_run* r, const char* path);
//the PERF line ; the frames' line
void clipper_perf(clipper_run* r);
void clipper_frames(clipper_run* r);

//clipper-dumpload : argv as its command line ; io 0 : the board (/dev/mem) , else that io (core_sim --dumpload)
int dumpload_main(int argc, char** argv, clipper_io* io);
