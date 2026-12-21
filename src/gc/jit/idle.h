#pragma once
//idle skip (--idle-skip , on by default) : the cores w/ an ir (irint , jit) . the region former makes an idle loop
//(rgn_idle_len : loads , compares , a branch back , nothing else) a region of its own whose back edge exits to C
//(EK_IDLE) ; idle_exit then skips to the next event in whole iterations when the iteration that just ran read
//nothing that depends on the time (mem_io_timed unchanged since the last exit there) : w/ nothing but the loop
//running , ram and the registers can't change before the event , so every iteration is the same . the same guest
//time and state as running them (frame crcs)
#include "types.h"
#include "gc/gc_context.h"

//--idle-skip off|normal|aggressive : aggressive also jumps IDLE_AGGR_CYC (whole iterations , not past the next event)
//over every iteration of an idle loop that read the time (a vi beam position poll ..) : faster , not the same
//guest timing as the interpreter any more
enum : u32
{
	IDLE_OFF,
	IDLE_NORMAL,
	IDLE_AGGR
};
#define IDLE_AGGR_CYC 1000
extern u32 jit_idle_skip;
struct idle_stats
{
	u64 exits;//EK_IDLE exits
	u64 skips;//of them skipped to the event
	u64 aggr;//of them skipped IDLE_AGGR_CYC (aggressive)
	u64 cyc;//guest cycles skipped
};
extern idle_stats idle_st;
//the RF_IDLE region flag when the skip is on (not w/ exact events , lockstep)
u32 idle_rfl(u32 rfl);
//an EK_IDLE exit : ctx.pc is the loop's head
void idle_exit(gc_context* c);
//"idle : .." at term , when there were exits
void idle_log();
