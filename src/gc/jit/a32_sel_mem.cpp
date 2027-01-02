//A32 select , memory rows (a32_sel.h) . owner : sel module
//fastmem : ld8 / ld16 / ld16s / ld32 / st8 / st16 / st32 -> the fm rows when a32_fm_ok , else the evcall (its inline
//ram check , rt_call.cpp's evm_t for the rest) . byte reversed , lwarx / stwcx , dcbz , al4 stay evcalls
#include "a32_sel.h"
#include "jit_hint.h"
#include "rt.h"
#include "gc/mem/gmem.h"
#include "gc/mmio.h"

//the one predicate (rt.h rt_fm_on : window + handler , !NGC_JIT_FORCECHECK ; the insn hasn't faulted before)
bool a32_fm_ok(const nfn& f, u32 gi)
{
	if (!rt_fm_on)
		return false;
	//two views of guest ram : 0xC has to fault (the 2 gb window) . 0x8 goes past the queued maintenance : a dcbst / dcbf
	//that runs late writes the newer bytes , a dcbi is never queued (cpu_ops_ls.cpp)
	if (!jit_board && gmem_two_views() && gmem_ea_mask() != 0x80000000u)
		return false;
	return gi >= f.ng || !hint_has(f.g[gi].gpc, HINT_SLOWMEM);
}

static u16 fm_row(u32 op)
{
	switch (op)
	{
	case OP_ld8:
		return OP_a32_fld8;
	case OP_ld16:
		return OP_a32_fld16;
	case OP_ld16s:
		return OP_a32_fld16s;
	case OP_ld32:
		return OP_a32_fld32;
	case OP_st8:
		return OP_a32_fst8;
	case OP_st16:
		return OP_a32_fst16;
	case OP_st32:
		return OP_a32_fst32;
	}
	return 0;
}

//a store site that hit the gather pipe : the append inline (not w/ the mmio trace , it wants every access)
static bool gst_ok(sctx& S)
{
	nfn& f = *S.f;
	if (!rt_fm_on || mmio_trace || S.gi >= f.ng)
		return false;
	u32 pc = f.g[S.gi].gpc;
	return hint_has(pc, HINT_GP) && !hint_has(pc, HINT_NOGP, GP_MAXMISS);
}
//h : gst8 gst16 gst32
static void add_gst(sctx& S, u16 h, opnd ea, opnd v, u32 aux)
{
#if NGC_AOT
	//(a whole function has the lis of it too : nothing to test)
	const nfn& f = *S.f;
	const irn* e = nir_big(f) && okind(ea) == K_VAL ? &f.n[val_id(ea)] : 0;
	if (e && e->op == OP_h_const && !e->a[0] && f.aux[val_id(ea)] == 0xCC008000)
	{
		s_add(S, h - OP_a32_gst8 + OP_a32_gpw8, T_NONE, v, 0, 0, aux);
		return;
	}
#endif
	s_add(S, h, T_NONE, ea, v, 0, aux);
}
static bool sel_gst(sctx& S, u32 id, const irn& n)
{
	nfn& f = *S.f;
	u16 h = n.op == OP_st8 ? OP_a32_gst8 : n.op == OP_st16   ? OP_a32_gst16
	                                       : n.op == OP_st32 ? OP_a32_gst32
	                                                         : 0;
	if (!h || !gst_ok(S))
		return false;
	opnd ea = s_reg(S, n.a[0], T_I32);
	add_gst(S, h, ea, s_reg(S, n.a[1], T_I32), f.aux[id]);
	return true;
}
static bool sel_gpw(sctx& S, u32 id, const irn& n)
{
	if (!rt_fm_on || mmio_trace)
		return false;
	u16 h = n.op == OP_gp_w8 ? OP_a32_gpw8 : n.op == OP_gp_w16 ? OP_a32_gpw16
	                                                           : OP_a32_gpw32;
	s_add(S, h, T_NONE, s_reg(S, n.a[0], T_I32), 0, 0, S.f->aux[id]);
	return true;
}

#if NGC_AOT
static bool a32_access(const sctx& S)
{
	const u32 pc = S.gi < S.f->ng ? S.f->g[S.gi].gpc : 0;
	return hint_has(pc, HINT_MIXED) || hint_has(pc, HINT_MMIO);
}
#endif
static bool sel_fm(sctx& S, u32 id, const irn& n)
{
	nfn& f = *S.f;
	if (sel_gst(S, id, n))
		return true;
#if NGC_AOT
	const bool acc = a32_access(S);
	const opnd v = acc && n.a[1] ? s_reg(S, n.a[1], T_I32) : 0;
	if (opnd r; acc && a32_sel_access(S, n.op, s_reg(S, n.a[0], T_I32), v, &r))
	{
		if (kOps[n.op].nr)
			s_def(S, id, 0, r);
		return true;
	}
#endif
	if (!a32_fm_ok(f, S.gi))
		return false;
	u16 h = fm_row(n.op);
	opnd ea = s_reg(S, n.a[0], T_I32);
	if (kOps[n.op].nr)
		s_def(S, id, 0, vo(s_add(S, h, n.ty, ea, 0, 0, f.aux[id])));
	else
		s_add(S, h, T_NONE, ea, s_reg(S, n.a[1], T_I32), 0, f.aux[id]);
	return true;
}

//an M op's eval w/ H operands (sel_evcall's row)
static u16 sel_ev(sctx& S, u32 mop, u8 ty, opnd a0, opnd a1)
{
	u16 pi = nir_pool(*S.f, (u64)mop << 32);
	return s_add(S, ty == T_NONE ? OP_a32_evcallv : OP_a32_evcall, ty, a0, a1, 0, pi);
}
opnd a32_sel_ld32(sctx& S, opnd ea)
{
#if NGC_AOT
	if (opnd r; a32_sel_access(S, OP_ld32, ea, 0, &r))
		return r;
#endif
	if (a32_fm_ok(*S.f, S.gi))
		return vo(s_add(S, OP_a32_fld32, T_I32, ea, 0, 0, 0));
	return vo(sel_ev(S, OP_ld32, T_I32, ea, 0));
}
void a32_sel_st32(sctx& S, opnd ea, opnd v)
{
	if (gst_ok(S))
		add_gst(S, OP_a32_gst32, ea, v, 0);
#if NGC_AOT
	else if (opnd r; a32_sel_access(S, OP_st32, ea, v, &r))
		return;
#endif
	else if (a32_fm_ok(*S.f, S.gi))
		s_add(S, OP_a32_fst32, T_NONE, ea, v, 0, 0);
	else
		sel_ev(S, OP_st32, T_NONE, ea, v);
}

void a32_sel_mem_reg(sel_reg_fn* reg)
{
	static const u16 ops[] = { OP_ld8, OP_ld16, OP_ld16s, OP_ld32, OP_st8, OP_st16, OP_st32 };
	for (u32 i = 0; i < sizeof(ops) / sizeof(ops[0]); i++)
		reg(ops[i], sel_fm);
	reg(OP_gp_w8, sel_gpw);
	reg(OP_gp_w16, sel_gpw);
	reg(OP_gp_w32, sel_gpw);
}
