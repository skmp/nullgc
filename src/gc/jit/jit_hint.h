#pragma once
//per guest pc hints (the compile side's memory of what a site did at run time) , core . they survive rt_flush and the
//irint cache drop , cpu reset / init clears them (hint_clear) . cpu thread only . an open addressed table of
//(pc , kind) -> count , full : cleared , the bump then goes in (a hint is a speed choice , never a correctness
//one ; what goes by a site not having one , cse , asks hint_lost : cleared for room since)
//HINT_SLOWMEM : a fastmem site that took the slow path (fastmem) . HINT_FPX : an fp commit that fell back to the
//interpreter (lift_fp.cpp , FPX_MAXFAIL of them and the insn is lifted as interp)
#include "types.h"

//HINT_GP : a store site that hit the gather pipe (inline append , a32_gst*) . HINT_NOGP : such a site w/ another ea ,
//GP_MAXMISS of them and it is a plain slow store again . HINT_UNAL : an fp access through
//a host pointer w/ an ea that isn't a multiple of 4 . HINT_ALIAS : a region's entry , what it took to be apart
//(--jit-alias-guard) wasn't
enum : u32
{
	HINT_NOGP = 0,
	HINT_SLOWMEM = 1,
	HINT_FPX = 2,
	HINT_GP = 3,
	HINT_UNAL = 4,
	HINT_ALIAS = 5,
	HINT_MIXED = 6,//(ahead of time only) ram or not , a test in the code
	HINT_MMIO = 7//.. never ram
};
#define GP_MAXMISS 16
//an fp commit's fallbacks at one pc before that insn is lifted as interp
#define FPX_MAXFAIL 16
//the new count (saturates at 0xFFFF)
u32 hint_bump(u32 pc, u32 kind);
//count >= min
bool hint_has(u32 pc, u32 kind, u32 min = 1);
void hint_clear();
bool hint_lost();
//distinct (pc , kind) entries
u32 hint_count(u32 kind);
