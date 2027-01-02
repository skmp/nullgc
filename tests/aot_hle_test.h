#pragma once
//guest code of the functions the aot does itself (gc/aot/aot_hle.h) , made here , for the tests that have programs
#include "types.h"
#if NGC_AOT
struct hle_fns
{
	u32 sqrt, memcpy, memset;//where they are
	u32 cyc;//sqrt's insns , the same for every double
	u32 end;
};
//from pc on . sqrt : a bit at a time in integers , the nearest double .
//memcpy and memset : as many insns as newlib's
void hle_put(u32 pc, hle_fns& h);
//the config's lines for them
void hle_lines(const hle_fns& h, char* b, u32 cap);
#endif
