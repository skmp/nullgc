//the config's access lines (docs/dynarec/AOT.md) : what an access whose address nobody knows meets
//  ram    straight at the ram , as one that is known to be there . the fault record says so , a fault there is the end
//  mixed  a test in the code (mld* , mst*) : ram inline , the rest by C , no fault
//  mmio   by C (iord* , iowr*) , which looks once that it isn't ram . never shared , moved or left out , as anything w/ HINT_SLOWMEM
//  mmio REG  accis in front of it , a constant address from there on (lift.h l_ea , aot_flow.cpp) : the facts , the pipe's passes and the
//         lifter do the rest
//a wrong one is loud , here or while it runs (aot_ccall.cpp acc_wrong)
#include "aot_opt.h"
#include "aot_nat.h"
#include "gc/gekko/gisa.h"
#include "gc/gc_context.h"
#include "gc/jit/a32_emit.h"
#include "gc/jit/a32_sel.h"
#include "gc/jit/jit_hint.h"
#include "gc/jit/rt.h"
#include "gc/mem/gmem.h"
#include <algorithm>
using namespace gisa;

//---- the program's ----
const aot_cacc* aot_line(const aot_prog& p, u32 pc)
{
	const aot_cacc *const e = p.acl.p + p.acl.n, *x = std::lower_bound((const aot_cacc*)p.acl.p, e, pc, [](const aot_cacc& a, u32 b) { return a.lo < b; });
	return x < e && x->lo == pc ? x : 0;
}
void aot_lines(aot_prog& p)
{
	p.acl.n = 0;
	const u32 n1 = p.cfg->acc.n;
	if (!n1 && !p.cfg->accr.n)
		return;
	avec<u8> hit;
	memset(&hit, 0, sizeof(hit));
	for (u32 i = 0; i < n1 + p.cfg->accr.n; i++)
		av_add(hit) = 0;
	const auto no = [&](const aot_cacc& l, u32 pc, const char* why) {
		printf("aot: config : access %08X %s : %s\n", pc, aot_ack_name[l.k], why);
		p.cfg_bad = true;
	};
	for (u32 i = 0; i < p.acc.n; i++)
	{
		const aot_acc& a = p.acc[i];
		const aot_cacc* const l = aot_config_acc(*p.cfg, a.pc);
		if (!l)
			continue;
		const bool one = l->lo == l->hi;
		const op_desc& o = desc(decode(g_fetch32(a.pc)));
		//(always by C , which looks itself)
		const bool c = (o.mem & (MF_CL | MF_BR | MF_RESV | MF_EC)) || !(o.flags & (F_LOAD | F_STORE)), first = one && !hit[l - p.cfg->acc.p];
		if (one && first && c)
			no(*l, a.pc, "a cache line , bytes turned round , a reservation : it goes by C , which looks where it goes");
		else if (one && first && l->k == ACK_REG && (o.mem & (MF_MULTI | MF_STR)))
			no(*l, a.pc, "it has more than one address");
		else if (one && a.fl & AAC_NOT)
			no(*l, a.pc, "it is known to go somewhere else");
		else if (!c && a.fl & AAC_LINE)
		{
			hit[one ? l - p.cfg->acc.p : n1 + (l - p.cfg->accr.p)] = 1;
			aot_cacc& x = av_add(p.acl);
			x = *l;
			x.lo = x.hi = a.pc;
		}
		if (one)
			hit[l - p.cfg->acc.p] = 1;
	}
	for (u32 i = 0; i < hit.n; i++)
		if (!hit[i])
		{
			const aot_cacc& l = i < n1 ? p.cfg->acc[i] : p.cfg->accr[i - n1];
			no(l, l.lo, i < n1 ? "no load or store there" : "no load or store up to its end that needs it");
		}
	av_free(hit);
	std::sort(p.acl.p, p.acl.p + p.acl.n, [](const aot_cacc& a, const aot_cacc& b) { return a.lo < b.lo; });
	p.acl.n = (u32)(std::unique(p.acl.p, p.acl.p + p.acl.n, [](const aot_cacc& a, const aot_cacc& b) { return a.lo == b.lo; }) - p.acl.p);
}
void aot_line_hints(const aot_prog& p, nfn& f)
{
	for (u32 i = 0; i < f.ng && p.acl.n; i++)
	{
		const aot_cacc* const l = aot_line(p, f.g[i].gpc);
		if (!l)
			continue;
		if (l->k == ACK_RAM)
			f.g[i].gfl |= GF_RAN | GF_SAID;
		else
		{
			//(in a function that is fastmem)
			f.g[i].gfl &= (u8) ~(GF_RAN | GF_SAID);
			hint_bump(l->lo, HINT_SLOWMEM);
		}
		if (l->k == ACK_MIXED || l->k == ACK_MMIO)
			hint_bump(l->lo, l->k == ACK_MIXED ? HINT_MIXED : HINT_MMIO);
	}
}

//.. the finished rows do what they say
bool aot_lines_valid(const nfn& f, const aot_prog& p, char* err, u32 errcap)
{
	static u8 io[NIR_MAXG], is[NIR_MAXG];
	memset(io, 0, f.ng);
	memset(is, 0, f.ng);
	for (u32 i = 0; i < f.nseq && p.acl.n; i++)
	{
		const u32 id = f.seq[i], gi = f.gidx[id], op = f.n[id].op;
		const aot_cacc* const l = gi < f.ng ? aot_line(p, f.g[gi].gpc) : 0;
		if (!l)
			continue;
		const u32 mop = op == OP_a32_evcall || op == OP_a32_evcallv ? (u32)(f.pool[f.aux[id]] >> 32) : 0u;
		const bool ram = (op >= OP_a32_fld8 && op <= OP_a32_fst32) || (op >= OP_a32_hld8 && op <= OP_a32_hst64) || (op >= OP_a32_fmld && op <= OP_a32_fmst2) || op == OP_a32_gpcp || op == OP_a32_gpcpw || op == OP_a32_gpcps;
		const bool test = (op >= OP_a32_mld8 && op <= OP_a32_mst32) || (mop >= OP_ld8 && mop <= OP_st32), hw = (mop >= OP_iord8 && mop <= OP_iowr32) || (mop >= OP_mmio_r8 && mop <= OP_mmio_w32) || (op >= OP_a32_gpw8 && op <= OP_a32_gpw32);
		const char* why = 0;
		//(a side block's : it doesn't know the gqrs)
		if (op == OP_h_interp && aot_cur.p && (l->k == ACK_RAM || l->k == ACK_MMIO))
			why = "the interpreter does it (stfiwx , a psq whose gqr isn't known , a float w/ --fp exact) , wherever it goes";
		if (op == OP_a32_accis)
			is[gi] |= f.aux[id] == l->reg;
		else if (l->k == ACK_REG && (ram || test || hw))
			io[gi] = 1;
		if (why)
			;
		else if (l->k == ACK_RAM)
			why = !(f.g[gi].gfl & GF_SAID) ? "a fault there wouldn't be the end" : test || hw ? "it doesn't go straight at the ram"
			                                                                                  : 0;
		//(the passes knew the address in the end : ram , by itself)
		else if (ram && !(l->k == ACK_MIXED && (f.g[gi].gfl & GF_KNOWN)))
			why = "it goes straight at the ram";
		else if (l->k == ACK_MMIO && test)
			why = "it takes ram too";
		if (why)
		{
			snprintf(err, errcap, "access lines: %08X %s %s : row %u (%s) : %s", l->lo, desc(f.g[gi].gop).name, aot_ack_name[l->k], id, op_name(op), why);
			return false;
		}
	}
	for (u32 g = 0; g < f.ng && p.acl.n; g++)
		if (io[g] && !is[g])
		{
			snprintf(err, errcap, "access lines: %08X mmio : nobody looks that it is the register", f.g[g].gpc);
			return false;
		}
	return true;
}

//---- select ----
static const struct
{
	u16 mop, io, row;
	u8 n;
	bool sx;
} kAcc[] = {
	{ OP_ld8, OP_iord8, OP_a32_mld8, 1, false },
	{ OP_ld16, OP_iord16, OP_a32_mld16, 2, false },
	{ OP_ld16s, OP_iord16s, OP_a32_mld16s, 2, true },
	{ OP_ld32, OP_iord32, OP_a32_mld32, 4, false },
	{ OP_st8, OP_iowr8, OP_a32_mst8, 1, false },
	{ OP_st16, OP_iowr16, OP_a32_mst16, 2, false },
	{ OP_st32, OP_iowr32, OP_a32_mst32, 4, false },
};
bool a32_sel_access(sctx& S, u32 op, opnd ea, opnd v, opnd* r)
{
	nfn& f = *S.f;
	const u32 pc = S.gi < f.ng ? f.g[S.gi].gpc : 0;
	const bool mixed = hint_has(pc, HINT_MIXED);
	if (!mixed && !hint_has(pc, HINT_MMIO))
		return false;
	for (const auto& k : kAcc)
	{
		if (k.mop != op)
			continue;
		const u8 ty = kOps[op].nr ? T_I32 : T_NONE;
		*r = vo(mixed ? s_add(S, k.row, ty, ea, v, 0, 0) : s_add(S, ty == T_NONE ? OP_a32_evcallv : OP_a32_evcall, ty, ea, v, 0, nir_pool(f, (u64)k.io << 32)));
		return true;
	}
	return false;
}
static bool sel_accis(sctx& S, u32 id, const irn& n)
{
	s_add(S, OP_a32_accis, T_NONE, s_reg(S, n.a[0], T_I32), 0, 0, S.f->aux[id]);
	return true;
}
void a32_sel_access_reg(sel_reg_fn* reg)
{
	reg(OP_accis, sel_accis);
}

//---- emit ----
bool a32_emit_access(ectx& E, u32 id)
{
	const nfn& f = *E.f;
	const irn& n = f.n[id];
	cbuf& c = *E.c;
	if (n.op < OP_a32_accis || n.op > OP_a32_mst32)
		return false;
	const u32 ci = e_cold(E, ECK_ACC, id);
	if (ci >= ECOLD_MAX)
		return true;
	const u32 ea = hreg_of(f, n.a[0]);
	if (n.op == OP_a32_accis)
	{
		a_movk(c, A32_IP, f.aux[id]);
		a_cmp(c, ea, a_reg(A32_IP));
		e_cold_br(E, ci, AC_NE);
		E.cold[ci].back = c.len;
		return true;
	}
	const auto& k = kAcc[n.op - OP_a32_mld8];
	const bool ld = kOps[n.op].nr != 0;
	const u32 v = ld ? dreg(f, id) : hreg_of(f, n.a[1]);
	a_add(c, A32_IP, ea, a_imm(0x80000000));
	a_cmp(c, A32_IP, a_imm(RAM_SIZE));
	e_cold_br(E, ci, AC_CS);
	if (k.n != 4)
		a_sub(c, A32_IP, A32_BASE, a_reg(A32_IP));
	//(one that starts at ram's end and goes on behind it)
	if (!E.tmode)
		rt_a32_fmsite(*E.b, k.mop, 0, ld ? (u32)T_I32 : (u32)T_NONE, f.gidx[id], jit_rem_at(f, id), ea, v, k.n, ld, 0, 0, 0);
	if (E.nat)
		e_fault(E, id, 0, 0);
	const s32 o = 4 - k.n;
	if (k.n == 4)
		ld ? a_ldr(c, v, A32_BASE, a_ixn(A32_IP)) : a_str(c, v, A32_BASE, a_ixn(A32_IP));
	else if (k.n == 1)
		ld ? a_ldrb(c, v, A32_IP, o) : a_strb(c, v, A32_IP, o);
	else if (!ld)
		a_strh(c, v, A32_IP, o);
	else
		k.sx ? a_ldrsh(c, v, A32_IP, o) : a_ldrh(c, v, A32_IP, o);
	E.cold[ci].back = c.len;
	return true;
}
void a32_emit_access_tail(ectx& E, u32 i)
{
	const nfn& f = *E.f;
	const u32 id = E.cold[i].id;
	const irn& n = f.n[id];
	const bool is = n.op == OP_a32_accis;
	const u32 mop = is ? (u32)OP_accis : kAcc[n.op - OP_a32_mld8].mop, ea = hreg_of(f, n.a[0]), v = n.a[1] ? hreg_of(f, n.a[1]) : (u32)HR_NONE, r = kOps[n.op].nr ? dreg(f, id) : (u32)HR_NONE;
	if (E.nat)
		an_c_acc(E, id, mop, ea, v, f.aux[id], r);
	else if (E.tmode)
		a_udf(*E.c, 0xA5F);
	else
	{
		const u8 ha[3] = { (u8)ea, (u8)v, HR_NONE }, hr[2] = { (u8)r, HR_NONE };
		rt_a32_evall(*E.b, mop, f.aux[id], f.gidx[id], ha, hr, false, true, jit_rem_at(f, id));
	}
	e_chk(E, a_b(*E.c, E.c->at + E.cold[i].back), "a cold tail out of reach", id);
}
