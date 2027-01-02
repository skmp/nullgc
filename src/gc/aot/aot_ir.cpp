//one function's ir : the G region from its blocks , the lift environment , the pipelines
#include "aot_conv.h"
#include "aot.h"
#include "aot_opt.h"
#include "aot_hle.h"
#include "aot_hsave.h"
#include "gc/mem/gmem.h"
#include "gc/gekko/gisa.h"
#include "gc/jit/passes.h"
#include "gc/jit/a32.h"
#include "gc/jit/jit_hint.h"

//blocks nothing leads to (behind a branch that is decided) : a branch to itself , w/o it they count , keep values alive and
//their edges stay in phis
static void drop_run(nfn& f, const jit_profile&)
{
	static u16 opred[NIR_MAXPRED];
	static u32 oofs[NIR_MAXB], onp[NIR_MAXB];
	cfg_build(f);
	if (f.oflow || f.nrpo == f.nb)
		return;
	memcpy(opred, f.pred, f.npred * sizeof(u16));
	for (u32 b = 0; b < f.nb; b++)
	{
		oofs[b] = f.b[b].pred_ofs;
		onp[b] = f.b[b].npred;
	}
	nb_begin(f);
	for (u32 b = 0; b < f.nb; b++)
	{
		nb_at(f, (u16)b);
		if (f.rpoi[b] != NIR_NOBLK)
		{
			for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
				nb_keep(f, f.seq[i]);
			continue;
		}
		f.b[b].succ[0] = (u16)b;
		f.b[b].succ[1] = NIR_NOBLK;
		nb_add(f, OP_br, T_NONE, mk_blk(b), 0, 0, 0, NIR_NOGI);
	}
	nb_end(f);
	//the phis' operands , w/o theirs
	cfg_build(f);
	for (u32 b = 0; b < f.nb && !f.oflow; b++)
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b) && f.n[f.seq[i]].op == OP_phi && f.b[b].npred != onp[b]; i++)
		{
			static opnd nv[NIR_MAXPRED];
			irn& n = f.n[f.seq[i]];
			const u32 l = pool_idx(n.a[0]), np = f.b[b].npred;
			for (u32 j = 0, q = 0; j < np; j++, q++)
			{
				//(the same order)
				while (opred[oofs[b] + q] != f.pred[f.b[b].pred_ofs + j])
					q++;
				nv[j] = list_at(f, l, q);
			}
			n.a[0] = mk_pool(nir_list(f, nv, np));
		}
}
static const jit_pass P_adrop = { "adrop", drop_run, P_MIR | P_SSA, 0, P_USES | P_CFG };

//kJitA32RgnProf's passes up to P_dce , the rest : aot_a32.cpp
static const jit_pass* const pipe_m[] = { &P_gdead, &P_lift, &P_adrop, &P_ctrack, &P_adrop, &P_join, &P_gchk, &P_cse, &P_dse, &P_dce };
#define PM_N (sizeof(pipe_m) / sizeof(pipe_m[0]))
const jit_profile kAotMProf = { "aot_m", AOT_MAXI, NIR_MAXB, true, true, false, false, 2, pipe_m, PM_N, true, true };

static avec<aot_in> parts;//aot_cur.in
static bool room(const nfn& f, const aot_fn& fn)
{
	return fn.nb && !(fn.fl & (AFN_BIG | AFN_BAD)) && f.ng + fn.ni <= f.maxg && f.nb + fn.nb <= f.maxb;
}
//the blocks of parts[q] . to : where its returns go , the call's block (in f) comes here
static void form_part(nfn& f, const aot_prog& p, u32 q, u32 from, u32 to, avec<u32>& ends, bool inl)
{
	const aot_fn& fn = p.fn[parts[q].fn];
	//(config : all it accesses is ram , as if it had run before w/o hitting mmio)
	const aot_cfn* cf = aot_config_fn(*p.cfg, fn.pc);
	const u8 gfl = cf && (cf->fl & ACF_FASTMEM) ? GF_RAN | GF_SAID : 0;
	const u32 b0 = f.nb;
	parts[q].b0 = b0;
	parts[q].g0 = f.ng;
	if (q)
	{
		f.b[from].succ[0] = (u16)b0;
		f.b[from].tpc = fn.pc;
	}
	for (u32 b = 0; b < fn.nb; b++)
	{
		const aot_blk& k = p.blk[fn.b0 + b];
		u16 id = nir_blk(f, k.pc);
		nb_at(f, id);
		irb& x = f.b[id];
		x.fl = BF_GHEAD | BF_FN | (q ? BF_PART : 0);
		x.g0 = f.ng;
		x.ng = k.ng;
		for (u32 j = 0; j < k.ng; j++)
		{
			const u32 a = k.pc + 4 * j, w = g_fetch32(a), g = gisa::decode(w);
			const u16 gi = f.ng++;
			ginsn& y = f.g[gi];
			y.gpc = a;
			y.word = w;
			y.gop = (u16)g;
			y.ofs = (u8)j;
			y.gfl = gfl;
			nb_add(f, (u16)g, T_NONE, 0, 0, 0, w, gi);
		}
		const u32 e = k.pc + 4 * k.ng;
		x.succ[0] = k.taken == AOT_NONE ? (u16)NIR_NOBLK : (u16)(b0 + k.taken);
		x.succ[1] = k.fall == AOT_NONE ? (u16)NIR_NOBLK : (u16)(b0 + k.fall);
		//(tpc / fpc w/o a block : it goes on somewhere)
		x.tpc = k.taken != AOT_NONE ? p.blk[fn.b0 + k.taken].pc : k.site != AOT_NONE && p.site[k.site].nt ? p.fn[p.tgt[p.site[k.site].t0]].pc
		                                                                                                  : 0;
		x.fpc = k.fall != AOT_NONE ? e : 0;
		if (k.fl & (AB_RET | AB_LEAVE))
			x.fl |= BF_OUT;
		//(behind the call , a jump there : where this one's own go)
		if ((k.fl & AB_RET) && to != NIR_NOBLK)
		{
			x.fl &= ~BF_OUT;
			x.succ[0] = (u16)to;
			x.tpc = f.b[to].gpc;
		}
		if (!inl || k.site == AOT_NONE || !p.site[k.site].inl)
			continue;
		const aot_site& s = p.site[k.site];
		av_add(parts) = { p.tgt[s.t0], s.pc, q, 0, 0 };
		av_add(ends) = id;
		av_add(ends) = s.kind == LE_CALL ? b0 + k.fall : to;
		x.fl |= BF_INL;
		x.succ[1] = NIR_NOBLK;
		x.fpc = 0;
	}
}
bool aot_form(nfn& f, const aot_prog& p, u32 i, bool inl)
{
	const aot_fn& fn = p.fn[i];
	static avec<u32> ends;//by part : the call's block , where it goes on
	nfn_init(f, f.ar);
	f.pc0 = fn.pc;
	f.mtag = p.mtag;
	f.props = P_GIR | P_FN;
	parts.n = ends.n = 0;
	aot_cur.nin = 0;
	av_add(parts) = { i, AOT_NONE, AOT_NONE, 0, 0 };
	av_add(ends) = 0;
	av_add(ends) = NIR_NOBLK;
	if (!room(f, fn))
		return false;
	nb_begin(f);
	for (u32 q = 0; q < parts.n; q++)
	{
		if (!room(f, p.fn[parts[q].fn]))
		{
			nb_end(f);
			return false;
		}
		form_part(f, p, q, ends[2 * q], ends[2 * q + 1], ends, inl);
	}
	aot_cur.in = parts.p;
	aot_cur.nin = parts.n;
	for (u32 b = 0; b < fn.nb; b++)
	{
		const u32 jt = p.blk[fn.b0 + b].jt;
		if (jt == AOT_NONE)
			continue;
		const aot_jt& t = p.jt[jt];
		if (f.nb + t.nt > f.maxb)
		{
			nb_end(f);
			return false;
		}
		f.b[b].fl &= ~BF_OUT;
		for (u32 c = 0; c < t.nt; c++)
		{
			u16 id = nir_blk(f, t.pc);
			irb& x = f.b[id];
			x.fl = BF_SW;
			x.g0 = f.b[b].g0 + f.b[b].ng - 1;
			x.succ[0] = (u16)p.tgt[t.t0 + c];
			x.tpc = p.blk[fn.b0 + p.tgt[t.t0 + c]].pc;
			x.succ[1] = c + 1 < t.nt ? (u16)(id + 1) : (u16)NIR_NOBLK;
			x.fpc = t.pc;
			if (!c)
			{
				f.b[b].succ[0] = id;
				f.b[b].tpc = t.pc;
			}
		}
	}
	nb_end(f);
	return !f.oflow;
}

void aot_count(const nfn& f, aot_mcnt* c)
{
	c->fns++;
	c->nodes += f.nseq;
	for (u32 i = 0; i < f.nseq; i++)
	{
		const irn& n = f.n[f.seq[i]];
		const u32 two = 1 + (n.ty == T_V2F64);
		switch (n.op)
		{
		case OP_ld_slot:
			c->ctx_ld += two;
			continue;
		case OP_st_slot:
			c->ctx_st += two;
			continue;
		case OP_cmp4s:
		case OP_cmp4u:
		case OP_fl_cmp:
		case OP_ffcmp:
		case OP_fscmp:
			c->cmp++;
			continue;
		case OP_addc:
		case OP_adde:
		case OP_subfc:
		case OP_subfe:
		case OP_ovadd:
		case OP_sar_ca:
			c->ca++;
			continue;
		case OP_call:
		case OP_call_ind:
			c->call++;
			continue;
		case OP_interp:
			c->interp++;
			continue;
		}
		c->mem_ld += (kOps[n.op].fl & OF_MEMR) != 0;
		c->mem_st += (kOps[n.op].fl & OF_MEMW) != 0;
	}
}

//---- the lifter's questions ----
bool aot_eff(void* u, u32 kind, u32 site, u32 target, ir_eff* e)
{
	const aot_env& v = *(const aot_env*)u;
	const aot_prog& p = *v.p;
	if (v.what == AIR_BEFORE)
		return false;
	if (kind == LE_RET)
	{
		if (!aot_on(*p.cfg, ANP_SUMS))
			return true;
		//(a blr that is none : everything is read , the lr looked at)
		for (u32 b = 0; b < p.fn[v.fn].nb && (p.fn[v.fn].fl & AFN_LRX); b++)
		{
			const aot_blk& k = p.blk[p.fn[v.fn].b0 + b];
			if (k.pc + 4 * k.ng - 4 == site && (k.fl & AB_LEAVE))
				return false;
		}
		e->in = p.fn[v.fn].sum.live_out;
		ss_andn(e->in, aot_conv_keep(p, v.fn));
		e->fl &= ~EF_UNK;
		return true;
	}
	//every target known : what any of them does
	const aot_site* s = 0;
	const aot_fn& f = p.fn[v.fn];
	for (u32 i = 0; i < f.ns && !s; i++)
		if (p.site[f.s0 + i].pc == site)
			s = &p.site[f.s0 + i];
	if (!s)
		return false;
	e->var = s->nt == 1 ? (u16)p.fn[p.tgt[s->t0]].var : (u16)0;
	bool nr = s->nt != 0 && s->all, ok = nr && aot_on(*p.cfg, ANP_SUMS);
	ir_eff x;
	memset(&x, 0, sizeof(x));
	x.def = ss_all();
	x.var = e->var;
	const aot_hle* h = aot_hle_all(p, *s);
	if (h)
	{
		nr = false;
		aot_hle_set(h->in, &x.in);
		if (kind == LE_TAIL)
			ss_add(x.in, S_LR);
		aot_hle_set(h->out, &x.out);
		x.chg = x.def = x.out;
	}
	//(kept for whoever ran before , and nobody comes back here)
	const sset away = aot_site_carry(p, *s);
	for (u32 i = 0; i < s->nt && !h; i++)
	{
		const aot_fn& t = p.fn[p.tgt[s->t0 + i]];
		nr &= (t.fl & AFN_NORET) != 0;
		ok &= t.sum.ok;
		sset in = t.sum.in;
		if (s->nofp)
		{
			//(what it gets in a register is what's in the slot now all the same : left in there it goes to the context)
			sset va = t.fa.va;
			ss_andn(va, aot_conv_in(p, p.tgt[s->t0 + i]));
			ss_andn(in, va);
		}
		ss_or(x.in, in);
		ss_or(x.in, away);
		ss_or(x.out, t.sum.out);
		ss_or(x.chg, t.sum.chg);
		x.def.m[0] &= t.sum.def.m[0];
		x.def.m[1] &= t.sum.def.m[1];
		//(its own frame is gone then)
		x.mrd |= t.sum.mrd & ~(1u << AMC_STACK);
		x.mwr |= t.sum.mwr & ~(1u << AMC_STACK);
	}
	aot_seff a;
	if (!ok && aot_on(*p.cfg, ANP_SUMS) && !(s->all && s->nt) && aot_site_eff(p, *s, &a) && (p.cfg->assume & AA_CONTEXT_PRIVATE))
	{
		//(the abi's)
		ok = true;
		x.in = a.in;
		ss_or(x.in, away);
		x.out = ss_all();
		ss_andn(x.out, a.pres);
		x.chg = ss_all();
		x.def = ss_none();
		x.mrd = x.mwr = AMC_ALL;
	}
	if (ok)
		*e = x;
	e->fl |= nr ? (u8)EF_NORET : (u8)0;
	return ok || (s->all && s->nt) || s->kind == LE_ITAIL;
}

bool aot_known_at(void* u, u32 s, bool entry, u64* x)
{
	const aot_env& v = *(const aot_env*)u;
	const aot_prog& p = *v.p;
	const aot_config& c = *p.cfg;
	if (entry && v.what != AIR_BEFORE)
	{
		const aot_sum& m = p.fn[v.fn].sum;
		for (u32 k = 0; k < m.nk; k++)
		{
			const aot_known& n = p.known[m.k0 + k];
			if (n.slot != s || n.bit)
				continue;
			*x = n.val;
			return true;
		}
	}
	const u32 q = s - S_GQR;
	if (q >= 8)
		return false;
	//(all through the program . before has it too : the jit goes by the ones there are)
	if ((p.gqr_ok >> q) & 1)
	{
		*x = p.gqr[q];
		return true;
	}
	if (!((c.gqr_set >> q) & 1) || (!entry && ((v.gqw >> q) & 1)))
		return false;
	*x = c.gqr[q];
	return true;
}
//registers of the lmw / stmw at pc whose save is gone
u32 aot_skip_at(void* u, u32 pc)
{
	const aot_env& v = *(const aot_env*)u;
	const aot_prog& p = *v.p;
	const aot_fact& a = p.fn[v.fn].fa;
	u32 m = 0;
	for (u32 i = a.v0; i < a.v0 + a.nv && v.what != AIR_BEFORE; i++)
		if (p.sv[i].pc == pc && (p.sv[i].fl & ASV_GONE) && p.sv[i].k == ASK_REG)
			m |= 1u << p.sv[i].r;
	return m | aot_hs_skip(p, v.fn, pc);
}
//the other saves that are gone : the insn does nothing (it takes its cycle)
static void drop_saves(nfn& f, const aot_prog& p, u32 i)
{
	const aot_fact& a = p.fn[i].fa;
	for (u32 k = a.v0; k < a.v0 + a.nv; k++)
	{
		if (!(p.sv[k].fl & ASV_GONE))
			continue;
		for (u32 s = 0; s < f.nseq; s++)
		{
			const u16 id = f.seq[s], gi = f.gidx[id];
			if (gi == NIR_NOGI || f.g[gi].gpc != p.sv[k].pc || f.n[id].op == gisa::GOP_lmw || f.n[id].op == gisa::GOP_stmw)
				continue;
			f.n[id].op = f.g[gi].gop = gisa::GOP_ori;
			f.aux[id] = f.g[gi].word = 0x60000000;
		}
	}
}
u32 aot_ir_assumed(const aot_prog& p, u32 i)
{
	const aot_fn& f = p.fn[i];
	u32 a = 0;
	for (u32 b = 0; b < f.nb; b++)
	{
		const aot_blk& k = p.blk[f.b0 + b];
		a |= k.site != AOT_NONE && aot_hle_at(p, p.site[k.site]) ? (u32)AA_CONFIG : 0u;
		if ((k.fl & AB_RET) || (k.site != AOT_NONE && (p.site[k.site].kind == LE_TAIL || p.site[k.site].kind == LE_ITAIL)))
			a |= p.cfg->assume & AA_LR_PAIRED;
		for (u32 j = 0; j < k.ng && (p.cfg->gqr_set || p.gqr_ok || p.gq_ok); j++)
		{
			const u32 q = gisa::ud(gisa::decode(g_fetch32(k.pc + 4 * j)), g_fetch32(k.pc + 4 * j)).use.xs / gisa::XS_GQR0 & 0xFF;
			//(one it was called w/ , or calls left alone)
			a |= q && p.gq_ok ? (u32)(AA_CODE_COMPLETE | AA_OS_TRANSPARENT) : 0u;
			a |= q & p.gqr_ok ? p.gqr_as : 0u;
			a |= q & ~p.gqr_ok & p.cfg->gqr_set ? (u32)AA_CONFIG : 0u;
		}
	}
	return a;
}

aot_curt aot_cur;
static u32 aot_reg_at(void* u, u32 pc)
{
	const aot_cacc* const l = aot_line(*((const aot_env*)u)->p, pc);
	return l ? l->reg : 0;
}
bool aot_ir(nfn& f, const aot_prog& p, u32 i, u32 v, u32 what, char* err, u32 errcap)
{
	//(before : nothing of a variant is known , the same as the generic one's)
	if (v && v < p.fn[i].nv)
		i = p.var[p.fn[i].v0 + v].at;
	//(before is the jit's cleanup , all of it)
	const u64 np = what != AIR_BEFORE ? aot_nopass(p.cfg->nopass) : 0;
	const bool hs = what != AIR_BEFORE && p.fn[i].nh;
	aot_cur = { &p, i, np, 0, hs, what != AIR_BEFORE, 0, 0, 0 };
	if (!aot_form(f, p, i, what != AIR_BEFORE))
	{
		snprintf(err, errcap, "form: over the ir's capacities");
		return false;
	}
	aot_env env = { &p, i, v, what, 0 };
	for (u32 k = 1; k < aot_cur.nin; k++)
		aot_cur.assumed |= p.fn[aot_cur.in[k].fn].sum.assumed;
	const lift_env le = { &env, aot_eff, what != AIR_BEFORE && (p.cfg->assume & AA_LR_PAIRED), aot_known_at, aot_gqr_at, aot_skip_at, what != AIR_BEFORE ? aot_head_at : 0, what != AIR_BEFORE ? aot_crb_at : 0, what != AIR_BEFORE ? aot_ea_at : 0, what != AIR_BEFORE ? aot_hle_lift : 0, hs ? aot_hs_lift : 0, what != AIR_BEFORE ? aot_reg_at : 0, what != AIR_BEFORE && aot_on(*p.cfg, ANP_HALVES) && aot_on(*p.cfg, ANP_SUMS) ? aot_half_at : 0 };
	if (what != AIR_BEFORE)
		drop_saves(f, p, i);
	what != AIR_BEFORE ? aot_consts(f, env) : aot_gqrs(f, env);
	//(the jit has seen where the accesses go)
	hint_clear();
	if (what == AIR_BEFORE)
		aot_hints(f);
	else
	{
		aot_gst_hints(p, f);
		//(known not to be in the window , ram that isn't cached too : no fault each time)
		for (u32 g = 0, k; g < f.ng; g++)
			if (aot_ea_at(0, g, &k) && (k >> 29 != 4 || mem_ram_pa(k, 1) == 0xFFFFFFFF))
				hint_bump(f.g[g].gpc, HINT_SLOWMEM);
	}
	const jit_pass* ps[PM_N];
	jit_profile m = kAotMProf;
	m.pipe = ps;
	m.npipe = 0;
	for (u32 k = 0; k < PM_N; k++)
	{
		const jit_pass* q = pipe_m[k];
		const u64 bit = (q == &P_join) * ANP_JOIN + (q == &P_cse) * ANP_CSE + (q == &P_dse) * ANP_DSE;
		if (!(np & bit))
			ps[m.npipe++] = q;
	}
	lift_fenv = &le;
	bool ok = pm_run(f, m, err, errcap);
	lift_fenv = 0;
	//(there is no way back into one that is part of another)
	for (u32 k = 0; k < f.nseq && ok && aot_cur.nin > 1; k++)
		if (const u32 id = f.seq[k]; (kOps[f.n[id].op].fl & (OF_EXIT | OF_SYNC | OF_TRAP)) && f.n[id].op != OP_ret && aot_inlined(f.gidx[id]))
		{
			snprintf(err, errcap, "inline: %s at %08X may leave a function that is part of this one", op_name(f.n[id].op), f.g[f.gidx[id]].gpc);
			ok = false;
		}
	ok = ok && (what == AIR_BEFORE || aot_opt_m(f, err, errcap));
	return ok && (what != AIR_FINAL || aot_ir_final(f, err, errcap, np));
}
