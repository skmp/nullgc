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
#include "aot_run.h"
#include "aot_file.h"

//---- aot_a32.cpp
bool aot_ir_final(nfn& f, char* err, u32 errcap, u32 nopass)
{
	return false;
}

//---- aot_access.cpp
bool a32_sel_access(sctx& S, u32 op, opnd ea, opnd v, opnd* r)
{
	return false;
}
void aot_lines(aot_prog& p)
{
}
void ev_iord16(u64* r, const u64* a, u32 aux)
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

//---- aot_ccall.cpp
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
void ev_accis(u64* r, const u64* a, u32 aux)
{
}
void ev_iord16s(u64* r, const u64* a, u32 aux)
{
}

//---- aot_conv.cpp
void aot_conv_make(aot_prog& p)
{
}

//---- aot_enter.cpp
void an_points(const nfn& f, avec<an_pt>& pt)
{
}

//---- aot_frame.cpp
bool aot_frame_valid(const nfn& f, char* err, u32 errcap)
{
	return true;
}

//---- aot_hle.cpp
const aot_hle* aot_hle_at(const aot_prog& p, const aot_site& s)
{
	return 0;
}
void aot_hle_mark(aot_prog& p)
{
}
const aot_hle* aot_hle_no(u32 i)
{
	return 0;
}
void aot_hle_set(const char* w, sset* s)
{
}
void ev_fsqrt(u64* r, const u64* a, u32 aux)
{
}
void ev_gcyc(u64* r, const u64* a, u32 aux)
{
}
void ev_hcpy(u64* r, const u64* a, u32 aux)
{
}
void ev_hset(u64* r, const u64* a, u32 aux)
{
}

//---- aot_hp.cpp
void ev_hpadd(u64* r, const u64* a, u32 aux)
{
}
void ev_hpea(u64* r, const u64* a, u32 aux)
{
}
void ev_hpkey(u64* r, const u64* a, u32 aux)
{
}
void ev_hptr(u64* r, const u64* a, u32 aux)
{
}
void ev_hpval(u64* r, const u64* a, u32 aux)
{
}

//---- aot_hsave.cpp
void aot_hsaves(aot_prog& p)
{
}

//---- aot_ir.cpp
aot_curt aot_cur;
bool aot_ir(nfn& f, const aot_prog& p, u32 i, u32 v, u32 what, char* err, u32 errcap)
{
	return false;
}

//---- aot_late.cpp
void aot_late_regs(aot_prog& p)
{
}
bool aot_late_valid(const nfn& f, char* err, u32 errcap)
{
	return true;
}

//---- aot_main.cpp
void (*aot_step)(const char* what);

//---- aot_nat.cpp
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
void an_node(ectx& E, u32 id, bool after)
{
}
s32 an_rem(const ectx& E, u32 id)
{
	return 0;
}

//---- aot_opt.cpp
bool a32_emit_aot(ectx& E, u32 id)
{
	return false;
}
void a32_emit_aot_tail(ectx& E, u32 i)
{
}
void a32_sel_aot_reg(sel_reg_fn* reg)
{
}

//---- aot_order.cpp
void aot_order(nfn& f, u16* ord, u16* pos)
{
}

//---- aot_pipe.cpp
opnd a32_sel_gp(sctx& S, u32 id, u32* o)
{
	return 0;
}
void a32_sel_gp_to(sctx& S, u32 n0, opnd p, u32 o)
{
}
u32 aot_acc_n(u32 op)
{
	return 0;
}
bool aot_pipe_valid(const nfn& f, char* err, u32 errcap)
{
	return true;
}
void ev_gp_adv(u64* r, const u64* a, u32 aux)
{
}
void ev_gp_chk(u64* r, const u64* a, u32 aux)
{
}
void ev_gp_close(u64* r, const u64* a, u32 aux)
{
}
void ev_gp_done(u64* r, const u64* a, u32 aux)
{
}
void ev_gp_open(u64* r, const u64* a, u32 aux)
{
}
void ev_gp_put16(u64* r, const u64* a, u32 aux)
{
}
void ev_gp_put32(u64* r, const u64* a, u32 aux)
{
}
void ev_gp_put8(u64* r, const u64* a, u32 aux)
{
}

//---- aot_rep.cpp
void aot_say(const char* fmt, ...)
{
}

//---- aot_share.cpp
void ev_rmk(u64* r, const u64* a, u32 aux)
{
}
