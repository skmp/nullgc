#pragma once
#include "types.h"
#include "gc/gx/gx_cp.h"

//what the gx thread does , kept in a file and done again w/o the guest (tools/gxreplay) . only in NGC_GX_REC builds (cmake) , else
//the hooks aren't there
//
//a recording starts and ends right after an xfb copy (a "frame" : the gx thread doesn't know of vi fields) :
//  - while nullGC runs : a file /tmp/gxrec.go (--gx-rec-go name) appears , in it 'N [file]' : the next N frames go to file
//    (/tmp/gxrec.gxr) . it's looked for once a frame and deleted when it was read
//  - --gx-rec file , --gx-rec-frames s:n : n frames after the first s
//what is in it : the state (cp , xf , bp , what the xf keeps of earlier vertices , the clipper encoder's counters) , then records in the
//thread's order : the ring's bytes , how far the write pointer was each time the thread ran out of them , in a command (so draws are cut
//into the same pieces) or between two , and the guest memory it reads
//memory : each place where the thread reads ram (display lists , indexed xf loads , indexed vertices , a texture in its first draw of an
//epoch , tmem loads) compares w/ what the file has of it already , the lines (32 bytes) that are new or changed are put in front of
//the command that reads them . so memory that changes meanwhile is as the thread saw it , to within one command (a whole display list
//is one : bytes the cpu changes while it runs aren't seen) . guest ram in the core's window : the arm doesn't read textures there , they
//are kept as they were the first time
//what the guest sees : nothing but the time it takes (the copies , on the gx thread ; w/o the window each copy to the xfb is compared too ,
//that's most of it then) . the cpu gets further ahead , a draw may be cut into fewer pieces than w/o the recorder
//a file that couldn't be written to its end is deleted . it never takes the last FREE_MB of its file system , nor of the ram (a ram disk)

#ifndef NGC_GX_REC
#define NGC_GX_REC 0
#endif

#if NGC_GX_REC
#define GXR_MAGIC 0x52584758//"XGXR"
#define GXR_VERSION 2

//a record : its kind , bytes after this header , two numbers
struct gxr_rec
{
	u32 kind, n, a, b;
};
enum
{
	GXR_STATE = 1,//gxr_state
	GXR_RING,//a base , b size , + 1 word : where the thread is
	GXR_DATA,//ring bytes [a , a + b) , as the host has them (gmem.h)
	GXR_RUN,//n / 4 words : the write pointer goes there , the thread runs till it has nothing left , each
	GXR_MEM,//ram [a , a + b) , the same
	GXR_EFB,//the cpu looked at the efb : a x | y << 10 | z << 20
	GXR_ABORT,//the fifo's reset
	GXR_SYNC,//the cpu waited for the gx and triangles were left in the batch : they went to the backend then
	GXR_FRAME,//an xfb copy is through : gxr_frame_info
	GXR_END
};
struct gxr_head
{
	u32 magic, version;
	u32 state;//sizeof(gxr_state)
	u32 frames;
};
struct gxr_own
{
	u32 lo, hi, rows, rb, stride, tex;
};
#define GXR_OWN 65
//the clipper backend's
struct gxr_clip
{
	u32 id, set, fence, xfb;//segments , the arena set , fences , xfb copies so far
	u32 compact, window;//the run's : the prims it writes , guest ram in the window
	u32 nown;//copies not read back (the mirror)
	gxr_own own[GXR_OWN];
};
struct gxr_state
{
	gx_cp_regs cpr;
	gx_xf_regs xf;
	gx_snap bp;
	u32 bp_mask;
	u32 vl_on, vl_vat, vl_old;//gx_cp.cpp's vl
	u8 sv[160];//xf.cpp's sv
	u32 xf_fast;//the run's
	gxr_clip c;
};
struct gxr_frame_info
{
	u32 us;//since the start , wall clock
	u32 fields;//of the vi , since the start (one that shows a frame for two fields copies once in two)
	gx_stats_t s;//the frame's own
};

//---- the recorder
extern const char *gxr_file, *gxr_go;//--gx-rec , --gx-rec-go
extern u32 gxr_skip, gxr_count;//--gx-rec-frames
extern u32 gxr_max_mb;//--gx-rec-max : it ends when another frame might get beyond it (the first one is always whole)
extern bool gxr_on;//it records
extern bool gxr_xfb;//the last command had an xfb copy

//gx_fifo.cpp , around a command : the ring , the thread's place in it , before a run of them
void gxr_ring(u32 base, u32 size, u32 rd);
//it starts at rd , draw : in one
void gxr_pre(u32 rd, bool draw);
//n bytes done (0 : w is as far as there was something) , draw : in one now . before the cpu hears of it
void gxr_exec(u32 n, u32 w, bool draw);
//nothing more between two commands
void gxr_idle();
//after a command w/ an xfb copy : starts , ends . rd : the next one's place
void gxr_frame(u32 rd, u32 base, u32 size);
//ram [lo , hi) is read by the command that runs now . once : by the core alone (a texture in the window) , only what the file doesn't
//have yet , no look for changes
void gxr_mem(u32 lo, u32 hi, bool once = false);
struct vtx_plan;
struct gx_stream;
//the arrays' parts n vertices read
void gxr_arrays(const vtx_plan* p, const gx_stream* s, u32 n);
void gxr_efb(u32 a);
void gxr_abort();
void gxr_sync();//after the flush (what it read of ram comes first)
//gx_term : a recording that goes on ends
void gxr_close();
#define GXR(x)                                     \
	do                                         \
	{                                          \
		if (__builtin_expect(gxr_on, 0)) \
			x;                         \
	} while (0)

//---- who keeps what
void gx_cp_save(gxr_state* s);
void gx_cp_load(const gxr_state* s);
void xf_save(u8 sv[160]);
void xf_load(const u8 sv[160]);
//the clipper's : the mirror forgets what the window has (more uploads , nothing else) , so a replay on a tape starts as the run went
//on ; where the tape is , bytes (0 : not a tape)
void gx_clipper_save(gxr_clip* c);
void gx_clipper_load(const gxr_clip* c);
u64 gx_clipper_tape();

//---- the replay (gx_fifo.cpp) : the thread's own loop on the caller's
void gx_rp_open();//after gc_reset w/ the consumer inline
void gx_rp_ring(u32 base, u32 size, u32 at);
void gx_rp_run(u32 w);
void gx_rp_fences();//takes the ones that have retired out of the queue , as the cpu thread does
#else
#define GXR(x) \
	do     \
	{      \
	} while (0)
#endif
