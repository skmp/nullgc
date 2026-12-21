#pragma once
//per guest pc hints for the compile (core , cpu thread) : what a translated insn ran into at run time , the next
//compile of the region picks another form for it . kinds : HINT_SLOWMEM (a fastmem access that faulted , A32 :
//the check form) , HINT_FPX (an fp fast path that fell back) . hints survive rt_flush , hint_clear drops them (cpu
//init / reset)
#include "types.h"

enum : u32
{
	HINT_SLOWMEM,
	HINT_FPX,
	HINT_KINDS
};
//the count of (pc , kind) + 1 , saturating , the new count
u32 hint_bump(u32 pc, u32 kind);
bool hint_has(u32 pc, u32 kind, u32 min = 1);
u32 hint_count(u32 pc, u32 kind);
void hint_clear();
//pcs w/ any hint (stats , tests)
u32 hint_used();
