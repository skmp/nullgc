//what the jit and the parts of the aot that are here ask of the ones that come later (NGC_AOT builds) : nothing is done , the
//checkers have nothing against it . each part takes its own out of here , with the last one the file goes
#include "aot.h"
#include "aot_opt.h"
#include "aot_nat.h"
#include "aot_late.h"
#include "aot_flow.h"
#include "aot_alloc.h"
#include "aot_conv.h"
#include "aot_hle.h"
#include "aot_hsave.h"
#include "aot_share.h"
#include "aot_regs.h"
#include "aot_a32_dec.h"
#include "aot_a32_valid.h"
#include "aot_a32_chk.h"
#include "aot_run.h"
#include "aot_file.h"
#include "aot_sha.h"

//---- aot_run.cpp
u32 an_c(an_regs* R)
{
	return 0;
}
an_stat an_st;
const u8* an_stk(u32 a)
{
	return 0;
}
bool aot_arm(bool look)
{
	return false;
}
uintptr_t aot_c_fault(u8* frame)
{
	return {};
}
s32 aot_clk_out(s32 rem)
{
	return 0;
}
u32 aot_run(u32* why)
{
	return 0;
}
bool aot_start(const aot_mod* m, char* err, u32 cap)
{
	return false;
}
void aot_stop()
{
}
u32 aot_text_crc(u32 lo, u32 bytes)
{
	return 0;
}
