#pragma once
#include "types.h"

//what the cpu and gx threads do , for the speed line (--speed-log) and the stats band : each says it w/ a plain store when it changes , a
//thread of its own looks every GX_ACT_US . no clock is read at the waits : there are too many , a syscall each on the a9
#define GX_ACT_US 2000

//gx_act.cpu
#define ACTC_ROOM 1//the fifo is full or at the hi watermark
#define ACTC_SYNC 2//until the gx thread caught up (or left the backend)

//a cache line each , the threads don't share them
struct gx_act_t
{
	alignas(64) u32 cpu;
	alignas(64) u32 idle;//gx thread : nothing to run
	alignas(64) u32 core;//whoever drives the backend is at the hw : its registers , room in its ring , idle
};
extern gx_act_t gx_act;
static INLINE void gx_act_set(u32* p, u32 v)
{
	__atomic_store_n(p, v, __ATOMIC_RELAXED);
}

//samples so far , and how many of them saw each
struct gx_act_cnt
{
	u32 n, room, sync, idle, core;
};

//w/ gx_start / gx_stop , only when something shows them
void gx_act_start();
void gx_act_stop();
extern bool gx_act_rt;//the sampler has its priority (root) , else the waits read high
//what came since *last , *last is moved on
gx_act_cnt gx_act_since(gx_act_cnt* last);

//copies to the xfb (a finished picture each) since the start , any backend . the gx thread counts , who shows them looks
extern u32 gx_n_xfb;
