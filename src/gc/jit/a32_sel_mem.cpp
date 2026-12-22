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
	if (gmem_two_views() && gmem_ea_mask() != 0x80000000u)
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
static bool sel_gst(sctx& S, u32 id, const irn& n)
{
	nfn& f = *S.f;
	u16 h = n.op == OP_st8 ? OP_a32_gst8 : n.op == OP_st16   ? OP_a32_gst16
	                                       : n.op == OP_st32 ? OP_a32_gst32
	                                                         : 0;
	if (!h || !rt_fm_on || mmio_trace || S.gi >= f.ng)
		return false;
	u32 pc = f.g[S.gi].gpc;
	if (!hint_has(pc, HINT_GP) || hint_has(pc, HINT_NOGP, GP_MAXMISS))
		return false;
	opnd ea = s_reg(S, n.a[0], T_I32);
	s_add(S, h, T_NONE, ea, s_reg(S, n.a[1], T_I32), 0, f.aux[id]);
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

static bool sel_fm(sctx& S, u32 id, const irn& n)
{
	nfn& f = *S.f;
	if (sel_gst(S, id, n))
		return true;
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

void a32_sel_mem_reg(sel_reg_fn* reg)
{
	static const u16 ops[] = { OP_ld8, OP_ld16, OP_ld16s, OP_ld32, OP_st8, OP_st16, OP_st32 };
	for (u32 i = 0; i < sizeof(ops) / sizeof(ops[0]); i++)
		reg(ops[i], sel_fm);
	reg(OP_gp_w8, sel_gpw);
	reg(OP_gp_w16, sel_gpw);
	reg(OP_gp_w32, sel_gpw);
}
