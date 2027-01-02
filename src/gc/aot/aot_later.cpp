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
#include "aot_a32_valid.h"
#include "aot_run.h"
#include "aot_file.h"
#include "aot_sha.h"

//---- aot_a32_image.cpp
bool av_image(const an_mod& m, const u8* p, u64 at, char* err, u32 errcap)
{
	return true;
}

//---- aot_a32_same.cpp
bool av_rows(const nfn& was, const nfn& f, char* err, u32 errcap)
{
	return true;
}

//---- aot_a32_valid.cpp
bool av_check(const nfn& f, const av_code& c, char* err, u32 errcap)
{
	return true;
}
av_stat av_st;

//---- aot_build.cpp
int aot_build(aot_prog& p, const aot_args& a, const aot_id& id, const struct aot_text& cfg)
{
	return 0;
}

//---- aot_enter_valid.cpp
s32 an_enter_rem(u32 id, bool after)
{
	return 0;
}
bool an_enter_valid(const nfn& f, const an_lay& l, an_pt* pt, u32 npt, char* err, u32 errcap)
{
	return true;
}

//---- aot_file.cpp
bool aot_config_find(const aot_id& id, const char* prog, const char* cache, char* path, u32 cap)
{
	return false;
}
bool aot_identify(const char* dol, const char* disc, aot_id& id, char* err, u32 cap)
{
	return false;
}
void aot_text_free(struct aot_text& t)
{
}
bool aot_text_load(struct aot_text& t, const char* path)
{
	return false;
}
void aot_text_make(struct aot_text& t, const char* s, u32 n)
{
}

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
uintptr_t aot_c_fault(u8* frame)
{
	return {};
}
s32 aot_clk_out(s32 rem)
{
	return 0;
}

//---- aot_watch.cpp
void aot_types(u32 n)
{
}

//---- aot_way.cpp
const an_ent* an_entry(const an_mod& m, u32 pc)
{
	return 0;
}
void an_gone(const an_mod& m)
{
}
void an_nofp(an_mod& m)
{
}
