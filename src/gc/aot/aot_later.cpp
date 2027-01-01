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

static void nothing(nfn& f, const jit_profile& p)
{
}

//---- aot_a32_same.cpp
bool av_rows(const nfn& was, const nfn& f, char* err, u32 errcap)
{
	return true;
}

//---- aot_a32_valid.cpp
av_stat av_st;

//---- aot_build.cpp
int aot_build(aot_prog& p, const aot_args& a, const aot_id& id, const struct aot_text& cfg)
{
	return 0;
}

//---- aot_ccall.cpp
void an_c_acc(ectx& E, u32 id, u32 op, u32 ea, u32 v, u32 aux, u32 r)
{
}
void an_c_al4(ectx& E, u32 id, u32 ea, u32 aux, u32 go)
{
}
void an_c_fp(ectx& E, u32 id, u32 op, u32 aux, const u8* ha, const u8* hr)
{
}
void an_c_gp(ectx& E, u32 id, bool miss)
{
}
void an_c_gst(ectx& E, u32 id, u32 op, u32 ea, u32 v)
{
}
void an_c_site(ectx& E, u32 id, u32 kind, u32 r, u32 pc_k, u32 d0, u32 d1)
{
}
u32 aot_hcpy(u32 d, u32 s, u32 n)
{
	return 0;
}
u32 aot_hset(u32 d, u32 v, u32 n)
{
	return 0;
}
void ev_accis(u64* r, const u64* a, u32 aux)
{
}
void ev_iord16(u64* r, const u64* a, u32 aux)
{
}
void ev_iord16s(u64* r, const u64* a, u32 aux)
{
}
void ev_iord32(u64* r, const u64* a, u32 aux)
{
}
void ev_iord8(u64* r, const u64* a, u32 aux)
{
}
void ev_iowr16(u64* r, const u64* a, u32 aux)
{
}
void ev_iowr32(u64* r, const u64* a, u32 aux)
{
}
void ev_iowr8(u64* r, const u64* a, u32 aux)
{
}

//---- aot_charge.cpp
extern const jit_pass P_charge;
const jit_pass P_charge = { "charge", nothing, 0, 0, 0 };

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

//---- aot_frame.cpp
extern const jit_pass P_frame;
const jit_pass P_frame = { "frame", nothing, 0, 0, 0 };
bool a32_emit_frame(ectx& E, u32 id)
{
	return false;
}
void a32_emit_frame_tail(ectx& E, u32 i)
{
}
bool aot_frame_valid(const nfn& f, char* err, u32 errcap)
{
	return true;
}

//---- aot_inline.cpp
bool a32_emit_inline(ectx& E, u32 id)
{
	return false;
}
void a32_sel_inline_reg(sel_reg_fn* reg)
{
}
bool a32_time_ctx;

//---- aot_link.cpp
u32 an_data(const an_mod& m)
{
	return 0;
}

//---- aot_nat.cpp
bool an_add(an_mod& m, nfn& f, u32 var)
{
	return false;
}
void an_begin(ectx& E)
{
}
void an_cold(ectx& E)
{
}
an_mod* an_cur;
bool an_end(ectx& E)
{
	return false;
}
void an_free(an_mod& m)
{
}
void an_init(an_mod& m, u8* p, u32 cap, u64 at)
{
}
void an_node(ectx& E, u32 id, bool after)
{
}
s32 an_rem(const ectx& E, u32 id)
{
	return 0;
}
bool an_sees(u32 op, u32 w)
{
	return false;
}
void an_stub(ectx& E, u32 k, u32 cost)
{
}

//---- aot_rcp.cpp
bool an_noram;

//---- aot_side.cpp
bool an_sides(an_mod& m, const aot_prog& p, u32 what, u32 only, char* err, u32 errcap)
{
	return false;
}

//---- aot_watch.cpp
void aot_types(u32 n)
{
}
int aot_watch(const aot_args& a)
{
	return 0;
}
