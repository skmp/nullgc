//summaries (docs/dynarec/AOT.md , steps 6) : what a call of a function reads and changes , what its callers read afterwards ,
//the saves nobody needs then . liveness over the machine code : up (aot_live_up , callees first , from aot_facts) w/ nothing
//live at a return , down (aot_sums) w/ what the callers want there . a saved register is a use at the save only if what is
//restored from that place is read by somebody (ASV_NEED , found by going round)
#include "aot.h"
#include "aot_hle.h"
#include "gc/mem/gmem.h"
#include "gc/gekko/gisa.h"
#include "gc/gekko/mtag.h"

using namespace gisa;

//---- slots of an insn ----
static void rs_slots(const regset& r, sset* s, bool whole)
{
	static const u32 xs[][2] = { { XS_CA, S_CA }, { XS_OV, S_OV }, { XS_SO, S_SO }, { XS_LR, S_LR }, { XS_CTR, S_CTR }, { XS_FPSCR, S_FPSCR }, { XS_MSR, S_MSR }, { XS_HID2, S_HID2 }, { XS_BC, S_XERBC } };
	s->m[0] = r.gprs | (u64)r.fps0 << 32;
	s->m[1] = r.fps1 | (u64)(r.xs / XS_GQR0 & 0xFF) << (S_GQR - 64);
	for (u32 c = 0; c < 8; c++)
	{
		const u32 m = r.crbits >> (28 - 4 * c) & 15;
		if (whole ? m == 15 : m != 0)
			ss_add(*s, S_CR + c);
	}
	for (u32 i = 0; i < sizeof(xs) / sizeof(xs[0]); i++)
		if (r.xs & xs[i][0])
			ss_add(*s, xs[i][1]);
}
void aot_use_def(const aot_prog& p, u32 g, u32 w, sset* use, sset* def)
{
	*def = ss_none();
	*use = ss_all();
	//(a handler goes on from there , or nobody knows)
	if (g >= GOP_INVALID || (desc(g).flags & (F_TRAP | F_ILL)) || g == GOP_rfi)
		return;
	//(a nop : it doesn't read r0)
	if (w == 0x60000000)
	{
		*use = ss_none();
		return;
	}
	defuse d = ud(g, w);
	if (d.fpx0 && !(p.mtag & MT_FPX0))
		d.def.fps0 = d.def.fps1 = 0;
	rs_slots(d.use, use, false);
	rs_slots(d.def, def, true);
}

//what a function that stores registers for somebody (aot_fact.keeps) may read only for that . never : the stack , the small data bases ,
//where it goes back to , modes
static sset keep_set(u32 keeps)
{
	static const u8 xs[] = { S_CA, S_OV, S_SO, S_XERBC, S_CTR };
	const bool cfg = keeps & AKE_CFG;
	sset m = ss_none();
	for (u32 k = 0; k < 32 && keeps; k++)
	{
		if (k > 13 || (cfg && k != 1 && k != 2 && k != 13))
			ss_add(m, s_gpr(k));
		if (k > 13 || (keeps & (AKE_CFG | AKE_FPR)))
		{
			ss_add(m, S_PS0 + k);
			ss_add(m, S_PS1 + k);
		}
	}
	for (u32 k = S_CR; k < S_CR + 8 && cfg; k++)
		ss_add(m, k);
	for (const u8 k : xs)
		if (cfg)
			ss_add(m, k);
	return m;
}
//what the insn does so
static sset kept(u32 keeps, u32 g, u32 w)
{
	sset s = ss_none();
	if (!keeps || g >= GOP_INVALID)
		return s;
	const op_desc& d = desc(g);
	if (d.flags & F_STORE)
	{
		rs_slots(ud(g, w).use, &s, false);
		if (w >> 16 & 31)
			ss_del(s, s_gpr(w >> 16 & 31));
		if (d.mem & MF_X)
			ss_del(s, s_gpr(w >> 11 & 31));
	}
	else if ((keeps & AKE_CFG) && ((d.flags & F_TRAP) || g == GOP_rfi))
		s = ss_all();
	else if ((keeps & AKE_CFG) && (g == GOP_mfcr || g == GOP_mfspr))
		rs_slots(ud(g, w).use, &s, false);
	const sset m = keep_set(keeps);
	for (u32 q = 0; q < 2; q++)
		s.m[q] &= m.m[q];
	return s;
}

//---- calls ----
bool aot_site_eff(const aot_prog& p, const aot_site& s, aot_seff* e)
{
	e->in = e->carry = e->own = ss_none();
	e->def = e->pres = ss_all();
	e->assumed = s.assumed;
	if (const aot_hle* h = aot_hle_all(p, s))
	{
		aot_hle_set(h->in, &e->in);
		//(the way back is its caller's then)
		if (s.kind == LE_TAIL)
			ss_add(e->in, S_LR);
		e->own = e->in;
		aot_hle_set(h->out, &e->def);
		ss_andn(e->pres, e->def);
		e->assumed |= AA_CONFIG;
		return true;
	}
	e->assumed |= s.hle == AHS_ON ? (u32)AA_CONFIG : 0u;
	bool ok = s.all && s.nt;
	for (u32 i = 0; i < s.nt && ok; i++)
	{
		const aot_fn& c = p.fn[p.tgt[s.t0 + i]];
		const aot_cfn* k = aot_config_fn(*p.cfg, c.pc);
		sset d = ss_none(), x = c.fa.pres;
		if (k && (k->fl & ACF_CTXSW) && !c.fa.keeps)
			ok = false;
		else if (k && (k->fl & ACF_GIVEN))
		{
			ss_or(e->in, k->in);
			ss_or(e->own, k->in);
			x = ss_all();
			ss_andn(x, k->out);
			e->assumed |= AA_CONFIG;
		}
		else if (c.fa.ok)
		{
			ss_or(e->in, c.fa.in);
			ss_or(e->own, c.fa.own);
			ss_or(e->carry, c.fa.carry);
			d = c.fa.def;
			ss_andn(d, x);
			e->assumed |= c.fa.assumed;
		}
		else
			ok = false;
		for (u32 q = 0; q < 2; q++)
		{
			e->def.m[q] &= d.m[q];
			e->pres.m[q] &= x.m[q];
		}
	}
	if (ok)
		return true;
	//nobody knows which one : what the abi , the config or the others there are say of it
	const u32 as = p.cfg->assume;
	const bool ptr = s.kind != LE_CALL && s.kind != LE_TAIL && !s.all, abi = ptr && (s.abi || (as & AA_INDIRECT_ABI)), args = !s.all && (s.abi || (as & AA_UNKNOWN_ABI)), obs = ptr && (as & AA_OBSERVED);
	e->in = args ? aot_abi_in() : ss_all();
	e->carry = e->def = ss_none();
	e->pres = abi ? aot_abi_set() : ss_none();
	e->assumed = (args && !s.abi ? (u32)AA_UNKNOWN_ABI : 0u) | (s.abi && ptr ? (u32)AA_CONFIG : abi ? (u32)AA_INDIRECT_ABI
	                                                                                                : 0u);
	//(it reads those it preserves to save them , if at all . the stack and the small data bases it uses)
	sset x = e->pres;
	ss_del(x, s_gpr(1));
	ss_del(x, s_gpr(2));
	ss_del(x, s_gpr(13));
	ss_andn(e->in, x);
	if (obs)
	{
		sset o = p.obs_in;
		ss_add(o, s_gpr(1));
		ss_add(o, s_gpr(2));
		ss_add(o, s_gpr(13));
		ss_add(o, S_LR);
		for (u32 q = 0; q < 2; q++)
			e->in.m[q] &= o.m[q];
		e->carry = p.obs_carry;
		e->assumed |= AA_OBSERVED;
	}
	e->own = e->in;
	return abi || args || obs;
}
sset aot_site_carry(const aot_prog& p, const aot_site& s)
{
	const aot_fn& f = p.fn[s.fn];
	aot_seff e;
	for (u32 b = 0; b < f.nb; b++)
		if (const aot_blk& k = p.blk[f.b0 + b]; k.site != AOT_NONE && &p.site[k.site] == &s && !(k.fl & AB_BACK))
		{
			aot_site_eff(p, s, &e);
			return e.carry;
		}
	return ss_none();
}

bool aot_no_reader(u32 g)
{
	return g >= GOP_INVALID || (desc(g).flags & (F_TRAP | F_ILL)) || g == GOP_rfi;
}
bool aot_no_fall(const aot_blk& k)
{
	return k.site != AOT_NONE || aot_no_reader(decode(g_fetch32(k.pc + 4 * k.ng))) || aot_no_reader(decode(g_fetch32(k.pc + 4 * k.ng - 4)));
}
static bool up_;//in aot_live_up : the generic one's facts may not be there yet
//r0 r5-r12 f0 f2-f13 cr0 cr1 cr5-cr7 ctr ca ov : not what the abi returns or keeps , nor lr
static const sset& scratch()
{
	static sset x;
	if (ss_any(x))
		return x;
	x = ss_all();
	ss_andn(x, aot_abi_out());
	ss_del(x, S_PS1 + 1);
	ss_del(x, S_LR);
	ss_del(x, S_XERBC);
	return x;
}
sset aot_site_priv(const aot_prog& p, const aot_site& s, const aot_seff& e)
{
	if (!(p.cfg->assume & AA_SIBLING_PRIVATE) || (s.kind != LE_CALL && s.kind != LE_IND))
		return ss_none();
	//(it may be a setjmp)
	for (u32 i = 0; i < s.nt; i++)
		if (p.fn[p.tgt[s.t0 + i]].fl & AFN_CTXSW)
			return ss_none();
	//(a variant that doesn't change it , where the generic one does : they have the same readers)
	sset r = scratch(), k = e.pres;
	for (u32 i = 0; i < s.nt && p.nbase && !up_; i++)
		for (u32 q = 0; q < 2; q++)
			k.m[q] &= p.fn[p.fn[p.tgt[s.t0 + i]].base].fa.pres.m[q];
	ss_andn(r, k);
	return r;
}

//---- one function ----
struct lblk
{
	sset use, def;//of its insns
	sset own, ouse;//of in : what the function's own insns read , or who it goes back to (sibling_private) ; of use
	sset in, m;//live at its head ; written from there to any return
};
static avec<lblk> B;

static sset sv_slots(const aot_save& x)
{
	sset s = ss_none();
	if (x.k == ASK_REG && x.r < 32)
		ss_add(s, s_gpr(x.r));
	if (x.k != ASK_REG)
		ss_add(s, S_PS0 + x.r);
	if (x.k == ASK_PS)
		ss_add(s, S_PS1 + x.r);
	return s;
}
//what the insn at pc (n bytes of insns : a helper called) saves only for whoever needs it : nobody
static sset sv_free(const aot_prog& p, const aot_fn& f, u32 pc, u32 n)
{
	sset s = ss_none();
	for (u32 i = f.fa.v0; i < f.fa.v0 + f.fa.nv; i++)
	{
		const aot_save& x = p.sv[i];
		if (x.pc - pc < n && (x.fl & (ASV_LD | ASV_PURE | ASV_NEED)) == ASV_PURE)
			ss_or(s, sv_slots(x));
	}
	return s;
}
static bool has_sv(const aot_prog& p, const aot_fn& f, u32 pc, u32 n)
{
	for (u32 i = f.fa.v0; i < f.fa.v0 + f.fa.nv; i++)
		if (p.sv[i].pc - pc < n)
			return true;
	return false;
}
//what is only kept (aot_fact.carry) belongs to whoever ran before : it comes back to them by a return , then what they want shows
//there , or they go on from what was saved , nobody comes back here then
enum : u8
{
	AKW_NONE,//what the function itself reads
	AKW_AWAY,//where no return follows it is read
	AKW_ALL
};
static u8 keepw = AKW_AWAY;
static void insn(const aot_prog& p, const aot_fn& f, u32 pc, sset* u, sset* d)
{
	const u32 w = g_fetch32(pc), g = decode(w);
	aot_use_def(p, g, w, u, d);
	if (f.fa.keeps && keepw == AKW_NONE)
		ss_andn(*u, kept(f.fa.keeps, g, w));
	if (g < GOP_INVALID && (desc(g).flags & F_STORE))
		ss_andn(*u, sv_free(p, f, pc, 4));
}
static void local(const aot_prog& p, const aot_fn& f, u32 b)
{
	const aot_blk& k = p.blk[f.b0 + b];
	lblk& x = B[b];
	x.use = x.ouse = x.def = ss_none();
	for (u32 j = k.ng; j-- > 0;)
	{
		sset u, d;
		insn(p, f, k.pc + 4 * j, &u, &d);
		ss_andn(x.use, d);
		ss_or(x.use, u);
		ss_andn(x.ouse, d);
		if (!aot_no_reader(decode(g_fetch32(k.pc + 4 * j))))
			ss_or(x.ouse, u);
		ss_or(x.def, d);
	}
}
static bool helper(const aot_prog& p, const aot_site& s)
{
	return s.nt == 1 && s.all && (p.fn[p.tgt[s.t0]].fl & AFN_HELPER);
}
static bool cond_bctr(const aot_blk& k)//(it has a table)
{
	return (g_fetch32(k.pc + 4 * (k.ng - 1)) >> 21 & 0x14) != 0x14;
}
//(hle_abi) what is read outside of the function , as if it was w/o the registers a call may change
static bool own_only;
static void quiet(sset& s)
{
	for (u32 q = 0; q < 2 && own_only; q++)
		s.m[q] &= aot_abi_set().m[q];
}
//(the config : it goes back to its caller , wherever it had the lr put away)
static bool back_by_blr(const aot_fn& f, const aot_blk& k)
{
	return (f.fa.keeps & AKE_CFG) && (k.fl & AB_LEAVE) && decode(g_fetch32(k.pc + 4 * k.ng - 4)) == GOP_bclrx;
}
//live after what block b calls (after : a normal return) and after its last insn
//own : of that only what no call reads (lblk.own)
static bool sib;//sibling_private made a difference
static sset out_of(const aot_prog& p, const aot_fn& f, u32 b, const sset& ret, sset* after, bool own = false)
{
	const auto head = [&](u32 t) -> const sset& { return own ? B[t].own : B[t].in; };
	const aot_blk& k = p.blk[f.b0 + b];
	sset l = ss_none(), out = ss_all();
	quiet(out);
	if ((f.fa.keeps & AKE_CFG) && keepw == AKW_NONE)
		ss_andn(out, keep_set(f.fa.keeps));
	*after = l;
	if (k.fl & AB_DEAD)
		return l;
	if (k.fl & AB_NO)
		return k.fall != AOT_NONE ? head(k.fall) : out;
	if (k.fl & AB_LEAVE)
		l = back_by_blr(f, k) ? ret : own && aot_no_reader(decode(g_fetch32(k.pc + 4 * k.ng - 4))) ? ss_none()
		                                                                                           : out;
	if (k.jt != AOT_NONE)
	{
		const aot_jt& t = p.jt[k.jt];
		l = t.all ? ss_none() : out;
		for (u32 j = 0; j < t.nt; j++)
			ss_or(l, head(p.tgt[t.t0 + j]));
		//(a conditional bctr)
		if (cond_bctr(k) && !(k.fl & AB_YES))
			ss_or(l, k.fall != AOT_NONE ? head(k.fall) : out);
		return l;
	}
	const sset fall = k.fall != AOT_NONE ? head(k.fall) : own && aot_no_fall(k) ? ss_none()
	                                                                            : out;
	if (k.site == AOT_NONE)
	{
		const u32 w = g_fetch32(k.pc + 4 * (k.ng - 1)), g = decode(w);
		const bool br = g == GOP_bx || g == GOP_bcx || g == GOP_bclrx || g == GOP_bcctrx, always = br && (g == GOP_bx || (w >> 21 & 0x14) == 0x14);
		if (k.fl & AB_RET)
			ss_or(l, ret);
		else if (br && !(k.fl & AB_LEAVE) && !(w & 1))
			ss_or(l, k.taken != AOT_NONE ? head(k.taken) : out);
		if ((!always || k.fall != AOT_NONE) && !(k.fl & AB_YES))
			ss_or(l, fall);
		return l;
	}
	const aot_site& s = p.site[k.site];
	aot_seff e;
	const bool ok = aot_site_eff(p, s, &e);
	const bool tail = s.kind == LE_TAIL || s.kind == LE_ITAIL;
	if (tail)
		*after = ret;
	else if (!(k.fl & AB_NORET))
		*after = fall;
	if (!own && !tail && !(k.fl & AB_NORET))
	{
		sset x = aot_site_priv(p, s, e);
		if (k.fall != AOT_NONE)
			ss_andn(x, B[k.fall].own);
		for (u32 q = 0; q < 2; q++)
			sib |= (after->m[q] & x.m[q]) != 0;
		ss_andn(*after, x);
	}
	l = *after;
	if (ok)
	{
		ss_andn(l, e.def);
		if (helper(p, s))
		{
			const aot_fn& h = p.fn[p.tgt[s.t0]];
			ss_andn(e.in, sv_free(p, f, h.pc, h.end - h.pc));
		}
	}
	if (keepw == AKW_ALL || (keepw == AKW_AWAY && !(k.fl & AB_BACK)))
		ss_or(e.in, e.carry);
	quiet(e.in);
	//(a jump to another function : it may be a part of this one)
	if (!own)
		ss_or(l, e.in);
	else if (tail)
		ss_or(l, e.own);
	if (s.cond && !(k.fl & AB_YES))
		ss_or(l, fall);
	return l;
}
static sset must_of(const aot_prog& p, const aot_fn& f, u32 b)
{
	const aot_blk& k = p.blk[f.b0 + b];
	sset l = ss_all();
	auto also = [&](u32 t) {
		l.m[0] &= t != AOT_NONE ? B[t].m.m[0] : 0;
		l.m[1] &= t != AOT_NONE ? B[t].m.m[1] : 0;
	};
	if (k.fl & AB_DEAD)
		return l;
	if (k.fl & AB_NO)
	{
		also(k.fall);
		return l;
	}
	if (k.jt != AOT_NONE)
	{
		const aot_jt& t = p.jt[k.jt];
		for (u32 j = 0; j < t.nt; j++)
			also(p.tgt[t.t0 + j]);
		if (cond_bctr(k) && !(k.fl & AB_YES))
			also(k.fall);
		return t.all ? l : ss_none();
	}
	if (k.fl & (AB_RET | AB_LEAVE))
		return ss_none();
	if (k.site == AOT_NONE)
	{
		if (k.taken != AOT_NONE)
			also(k.taken);
		if ((k.fall != AOT_NONE || k.taken == AOT_NONE) && !(k.fl & AB_YES))
			also(k.fall);
		return l;
	}
	const aot_site& s = p.site[k.site];
	aot_seff e;
	if (!aot_site_eff(p, s, &e))
		e.def = ss_none();
	if (k.fl & AB_NORET)
		e.def = ss_all();
	else if (s.kind == LE_CALL || s.kind == LE_IND)
	{
		also(k.fall);
		ss_or(e.def, l);
	}
	if (s.cond && !(k.fl & AB_YES))
	{
		l = ss_all();
		also(k.fall);
		l.m[0] &= e.def.m[0];
		l.m[1] &= e.def.m[1];
		return l;
	}
	return e.def;
}
//live at the heads of fn[i]'s blocks , ret at its returns ; its saves' ASV_NEED
static void solve(aot_prog& p, u32 i, const sset& ret, const sset& rown)
{
	const aot_fn& f = p.fn[i];
	while (B.n < f.nb)
		av_add(B);
	for (u32 k = f.fa.v0; k < f.fa.v0 + f.fa.nv; k++)
		p.sv[k].fl &= ~(u32)ASV_NEED;
	for (u32 b = 0; b < f.nb; b++)
		B[b].in = B[b].own = ss_none();
	for (bool again = true; again;)
	{
		again = false;
		for (u32 b = 0; b < f.nb; b++)
			local(p, f, b);
		for (bool ch = true; ch;)
		{
			ch = false;
			for (u32 b = f.nb; b-- > 0;)
			{
				sset a, l = ss_none();
				if (p.cfg->assume & AA_SIBLING_PRIVATE)
				{
					l = out_of(p, f, b, rown, &a, true);
					ss_andn(l, B[b].def);
					ss_or(l, B[b].ouse);
					ch |= !ss_eq(l, B[b].own);
					B[b].own = l;
				}
				l = out_of(p, f, b, ret, &a);
				ss_andn(l, B[b].def);
				ss_or(l, B[b].use);
				ch |= !ss_eq(l, B[b].in);
				B[b].in = l;
			}
		}
		//what is restored and read after that needs its save
		auto need = [&](u32 pc, u32 n, const sset& l) {
			for (u32 k = f.fa.v0; k < f.fa.v0 + f.fa.nv; k++)
			{
				aot_save& x = p.sv[k];
				const sset s = sv_slots(x);
				if (x.pc - pc >= n || !(x.fl & ASV_LD) || (x.fl & ASV_NEED) || !((s.m[0] & l.m[0]) | (s.m[1] & l.m[1])))
					continue;
				x.fl |= ASV_NEED;
				for (u32 q = f.fa.v0; q < f.fa.v0 + f.fa.nv && (x.fl & ASV_PURE); q++)
					if (p.sv[q].at == x.at && !(p.sv[q].fl & ASV_NEED))
					{
						p.sv[q].fl |= ASV_NEED;
						again = true;
					}
			}
		};
		for (u32 b = 0; b < f.nb && f.fa.nv; b++)
		{
			const aot_blk& k = p.blk[f.b0 + b];
			sset a, l = out_of(p, f, b, ret, &a);
			if (k.site != AOT_NONE && helper(p, p.site[k.site]))
			{
				const aot_fn& h = p.fn[p.tgt[p.site[k.site].t0]];
				need(h.pc, h.end - h.pc, a);
			}
			for (u32 j = k.ng; j-- > 0;)
			{
				const u32 pc = k.pc + 4 * j;
				if (has_sv(p, f, pc, 4))
					need(pc, 4, l);
				sset u, d;
				insn(p, f, pc, &u, &d);
				ss_andn(l, d);
				ss_or(l, u);
			}
		}
	}
}

//---- up ----
//written in f and under it , a bit of a cr field counts for all of it
static void chg_of(const aot_prog& p, const aot_fn& f, sset* c)
{
	for (u32 b = 0; b < f.nb; b++)
	{
		const aot_blk& k = p.blk[f.b0 + b];
		if (k.fl & AB_DEAD)
			continue;
		for (u32 j = 0; j < k.ng; j++)
		{
			const u32 w = g_fetch32(k.pc + 4 * j), g = decode(w);
			sset d = ss_all();
			if (g < GOP_INVALID && !(desc(g).flags & (F_TRAP | F_ILL)) && g != GOP_rfi)
				rs_slots(ud(g, w).def, &d, false);
			ss_or(*c, d);
		}
		if (k.site == AOT_NONE || (k.fl & AB_NO))
			continue;
		const aot_site& s = p.site[k.site];
		if (const aot_hle* h = aot_hle_all(p, s))
		{
			sset o;
			aot_hle_set(h->out, &o);
			ss_or(*c, o);
			continue;
		}
		if (!s.all || !s.nt)
			*c = ss_all();
		for (u32 i = 0; i < s.nt; i++)
		{
			const aot_fn& t = p.fn[p.tgt[s.t0 + i]];
			const aot_cfn* q = aot_config_fn(*p.cfg, t.pc);
			ss_or(*c, t.fa.ok && !(q && (q->fl & (ACF_CTXSW | ACF_GIVEN))) ? t.fa.chg : ss_all());
		}
	}
}
//AB_BACK of fn[i]'s blocks
static void back_of(aot_prog& p, const aot_fn& f)
{
	const auto has = [&](u32 b) { return b != AOT_NONE && (p.blk[f.b0 + b].fl & AB_BACK); };
	for (u32 b = 0; b < f.nb; b++)
	{
		aot_blk& k = p.blk[f.b0 + b];
		const u32 kd = k.site != AOT_NONE ? p.site[k.site].kind : (u32)LE_CALL;
		const bool r = !(k.fl & AB_NO) && ((k.fl & AB_RET) || back_by_blr(f, k) || (!(k.fl & AB_NORET) && (kd == LE_TAIL || kd == LE_ITAIL)));
		k.fl = (u8)(r ? k.fl | AB_BACK : k.fl & ~AB_BACK);
	}
	for (bool ch = true; ch;)
	{
		ch = false;
		for (u32 b = f.nb; b-- > 0;)
		{
			aot_blk& k = p.blk[f.b0 + b];
			bool r = has(k.taken) || has(k.fall);
			for (u32 j = 0; k.jt != AOT_NONE && j < p.jt[k.jt].nt && !r; j++)
				r = has(p.tgt[p.jt[k.jt].t0 + j]);
			if (r && !(k.fl & AB_BACK))
			{
				k.fl |= AB_BACK;
				ch = true;
			}
		}
	}
}
void aot_live_up(aot_prog& p, u32 i)
{
	aot_fact& a = p.fn[i].fa;
	const aot_fn& f = p.fn[i];
	a.carry = ss_none();
	if (f.nb)
		back_of(p, f);
	if (!f.nb || !a.ok || ((f.fl & AFN_CTXSW) && !a.keeps))
	{
		a.in = a.own = a.chg = ss_all();
		a.def = ss_none();
		return;
	}
	bool keeps = a.keeps != 0;
	for (u32 k = 0; k < f.ns && !keeps; k++)
	{
		aot_seff e;
		keeps = aot_site_eff(p, p.site[f.s0 + k], &e) && ss_any(e.carry);
	}
	chg_of(p, f, &a.chg);
	const sset ret = a.keeps & AKE_ELSE ? ss_all() : ss_none();
	sib = false;
	up_ = true;
	if (keeps)
	{
		keepw = AKW_ALL;
		solve(p, i, ret, ret);
		a.carry = B[0].in;
	}
	keepw = AKW_NONE;
	solve(p, i, ret, ret);
	keepw = AKW_AWAY;
	up_ = false;
	a.in = B[0].in;
	a.own = B[0].own;
	a.assumed |= sib ? (u32)AA_SIBLING_PRIVATE : 0u;
	ss_andn(a.carry, a.in);
	if (f.fl & AFN_CTXSW)
	{
		a.chg = ss_all();
		a.def = ss_none();
		return;
	}
	for (u32 b = 0; b < f.nb; b++)
		B[b].m = ss_all();
	for (bool ch = true; ch;)
	{
		ch = false;
		for (u32 b = f.nb; b-- > 0;)
		{
			sset m = must_of(p, f, b);
			ss_or(m, B[b].def);
			ch |= !ss_eq(m, B[b].m);
			B[b].m = m;
		}
	}
	a.def = B[0].m;
}

//---- down ----
//what the callers of fn[i] are said to read when it is back : all of it unless every one is known
static bool callers_known(const aot_prog& p, const aot_fn& f)
{
	const u32 a = p.cfg->assume, need = AA_CODE_COMPLETE | AA_CODE_CONSTANT | AA_CONTEXT_PRIVATE | AA_OS_TRANSPARENT;
	return (f.fl & AFN_CALLERS) && (!(f.fl & AFN_CTXSW) || (f.fa.keeps & AKE_CFG)) && (a & need) == need && ((f.fl & AFN_LR) || (a & AA_LR_PAIRED));
}
//what is known of those nobody knows , AA_* : the abi's (for all , this one's line) , what is read after the calls there are . 0 : nothing
static u32 by_rule(const aot_prog& p, const aot_fn& f)
{
	const u32 a = p.cfg->assume, need = AA_CONTEXT_PRIVATE | AA_OS_TRANSPARENT;
	if (callers_known(p, f) || f.pc == p.entry || (f.fl & AFN_CTXSW) || (a & need) != need)
		return 0;
	const aot_cfn* c = aot_config_fn(*p.cfg, f.pc);
	if (c && (c->fl & ACF_ABI))
		return AA_CONFIG;
	return a & AA_UNKNOWN_ABI ? (u32)AA_UNKNOWN_ABI : (a & (AA_OBSERVED | AA_CODE_COMPLETE)) == (AA_OBSERVED | AA_CODE_COMPLETE) ? (u32)AA_OBSERVED
	                                                                                                                             : 0u;
}
void aot_junk(const aot_prog& p, u32 i, sset* in, sset* out)
{
	const aot_fn& f = p.fn[i];
	const aot_cfn* c = aot_config_fn(*p.cfg, f.pc);
	*in = *out = ss_none();
	const u32 r = p.cfg->junk && f.sum.ok ? by_rule(p, f) : 0;
	if (!r || (c && (c->fl & (ACF_GIVEN | ACF_CARRY | ACF_CTXSW))))
		return;
	sset j = ss_none();
	for (u32 k = 0; k < 13; k++)
		if (k != 1 && k != 2)
			ss_add(j, S_GPR + k);
	for (u32 k = 0; k < 14; k++)
	{
		ss_add(j, S_PS0 + k);
		ss_add(j, S_PS1 + k);
	}
	ss_add(j, S_CTR);
	*out = j;
	ss_andn(*out, f.sum.live_out);
	//(a call by its name that was left at the function's start comes in there too)
	if (f.nc)
		return;
	//(nor what goes through it to who called)
	*in = f.sum.def;
	for (u32 q = 0; q < 2; q++)
		in->m[q] = j.m[q] & (in->m[q] | out->m[q]);
	ss_andn(*in, r == AA_OBSERVED ? p.obs_in : aot_abi_in());
}
static bool obs_sib;//obs_out goes by sibling_private
static sset obs_own;//of obs_out : aot_sum.own_out
void aot_live_down(aot_prog& p)
{
	const u32 n = p.fn.n;
	u8* todo = (u8*)malloc(n + 1);
	verify(todo != 0);
	memset(todo, 1, n + 1);
	for (u32 i = 0; i < n; i++)
	{
		aot_fn& f = p.fn[i];
		if (callers_known(p, f))
		{
			//(r1 : who leaves with frames above it finds their saves by that)
			f.sum.live_out = ss_none();
			if (!(aot_nopass(p.cfg->nopass) & ANP_HSAVES))
				ss_add(f.sum.live_out, S_GPR + 1);
		}
		//(called through a pointer too : not only by whoever started it)
		else if (f.pc == p.entry && !(f.fl & AFN_TAKEN))
			f.sum.live_out = p.want;
		else
			f.sum.live_out = by_rule(p, f) ? aot_abi_out() : ss_all();
	}
	for (u32 i = 0; i < n; i++)
	{
		aot_sum& s = p.fn[i].sum;
		s.own_out = s.live_out;
		//(the program's start and context switches : nobody they go back to knows of a call in them)
		if (p.fn[i].pc == p.entry || (p.fn[i].fl & AFN_CTXSW))
			ss_andn(s.own_out, scratch());
	}
	//(a copy whose callers nobody knows : who leaves it goes on in the generic one , back to them)
	for (u32 i = 0; i < n && p.nbase; i++)
		if (const u32 b = p.fn[i].base; b != i)
			ss_or(p.fn[b].sum.live_out, p.fn[i].sum.live_out), ss_or(p.fn[b].sum.own_out, p.fn[i].sum.own_out);
	p.obs_out = ss_none();
	obs_sib = false;
	obs_own = ss_none();
	for (bool ch = true; ch;)
	{
		ch = false;
		for (u32 o = p.order.n; o-- > 0;)
		{
			const u32 i = p.order[o];
			const aot_fn& f = p.fn[i];
			if (!todo[i] || !f.nb)
				continue;
			todo[i] = 0;
			sib = false;
			solve(p, i, f.sum.live_out, f.sum.own_out);
			p.fn[i].sum.assumed |= sib ? (u32)AA_SIBLING_PRIVATE : 0u;
			for (u32 b = 0; b < f.nb; b++)
			{
				const u32 si = p.blk[f.b0 + b].site;
				if (si == AOT_NONE || (p.blk[f.b0 + b].fl & (AB_DEAD | AB_NO)))
					continue;
				sset a, ao = ss_none();
				out_of(p, f, b, f.sum.live_out, &a);
				if (p.cfg->assume & AA_SIBLING_PRIVATE)
					out_of(p, f, b, f.sum.own_out, &ao, true);
				const aot_site& s = p.site[si];
				//(.. less is asked of who is called : by it , here or further up)
				u32 by = 0;
				if (f.sum.assumed & AA_SIBLING_PRIVATE)
				{
					aot_seff e;
					aot_site_eff(p, s, &e);
					sset x = aot_site_priv(p, s, e);
					ss_andn(x, a);
					by = ss_any(x) || s.kind == LE_TAIL || s.kind == LE_ITAIL ? (u32)AA_SIBLING_PRIVATE : 0u;
					obs_sib |= by && !s.all;
				}
				const aot_cfn* c = s.all ? 0 : aot_config_fn(*p.cfg, f.pc);
				if (!s.all && (s.kind == LE_IND || s.kind == LE_ITAIL) && !(c && (c->fl & (ACF_GIVEN | ACF_CARRY))))
				{
					const sset was = p.obs_out, wo = obs_own;
					ss_or(p.obs_out, a);
					ss_or(obs_own, ao);
					for (u32 k = 0; k < n && (!ss_eq(was, p.obs_out) || !ss_eq(wo, obs_own)); k++)
						if (by_rule(p, p.fn[k]) == AA_OBSERVED)
						{
							ss_or(p.fn[k].sum.live_out, p.obs_out);
							ss_or(p.fn[k].sum.own_out, obs_own);
							todo[k] = 1;
							if (p.nbase)
								ss_or(p.fn[p.fn[k].base].sum.live_out, p.obs_out), ss_or(p.fn[p.fn[k].base].sum.own_out, obs_own), todo[p.fn[k].base] = 1;
							ch = true;
						}
				}
				for (u32 k = 0; k < s.nt; k++)
				{
					aot_fn& c = p.fn[p.tgt[s.t0 + k]];
					const sset was = c.sum.live_out, wo = c.sum.own_out;
					const u32 as = c.sum.assumed;
					ss_or(c.sum.live_out, a);
					ss_or(c.sum.own_out, ao);
					c.sum.assumed |= by;
					if (ss_eq(was, c.sum.live_out) && ss_eq(wo, c.sum.own_out) && as == c.sum.assumed)
						continue;
					todo[p.tgt[s.t0 + k]] = 1;
					ch = true;
					//(a special return in a variant goes on in the generic one : its callers are that one's too)
					if (c.base == p.tgt[s.t0 + k] || !p.nbase)
						continue;
					ss_or(p.fn[c.base].sum.live_out, c.sum.live_out);
					ss_or(p.fn[c.base].sum.own_out, c.sum.own_out);
					todo[c.base] = 1;
				}
			}
		}
	}
	free(todo);
}
void aot_after(aot_prog& p, u32 i, void (*f)(void* u, u32 b, const sset& s), void* u)
{
	const aot_fn& c = p.fn[i];
	const sset ret = c.sum.live_out;
	solve(p, i, ret, c.sum.own_out);
	for (u32 b = 0; b < c.nb; b++)
	{
		const aot_blk& k = p.blk[c.b0 + b];
		if (k.site == AOT_NONE || (k.fl & (AB_DEAD | AB_NO)))
			continue;
		sset a;
		out_of(p, c, b, ret, &a);
		f(u, b, a);
	}
}
//---- functions we do ourselves ----
//what the function leaves at each site we do (hs.at) and is read after it
struct hsite
{
	u32 fn, at;
	sset s;
};
static void hle_left(aot_prog& p, avec<hsite>& hs)
{
	hs.n = 0;
	for (u32 i = 0; i < p.fn.n; i++)
	{
		const aot_fn& f = p.fn[i];
		bool any = false;
		for (u32 k = 0; k < f.ns; k++)
			any |= p.site[f.s0 + k].hle == AHS_ON;
		if (!any)
			continue;
		sset ret = f.sum.live_out, rown = f.sum.own_out;
		quiet(ret);
		quiet(rown);
		solve(p, i, ret, rown);
		for (u32 b = 0; b < f.nb; b++)
		{
			const aot_blk& k = p.blk[f.b0 + b];
			const aot_hle* h = k.site != AOT_NONE && !(k.fl & (AB_DEAD | AB_NO)) ? aot_hle_at(p, p.site[k.site]) : 0;
			if (!h)
				continue;
			//what the function changes , but for what the entry writes too (--fp fast : nobody writes fpscr's bits)
			const aot_fn& t = p.fn[p.tgt[p.site[k.site].t0]];
			sset a, o;
			out_of(p, f, b, ret, &a);
			aot_hle_set(h->out, &o);
			ss_andn(a, o);
			if (t.fa.ok)
				ss_andn(a, t.fa.pres);
			if (h->fl & AH_FP)
				ss_del(a, S_FPSCR);
			hsite& x = av_add(hs);
			x.fn = i;
			x.at = k.site;
			x.s = a;
		}
	}
}
bool aot_hle_refuse(aot_prog& p)
{
	static avec<hsite> hs, hq;
	hle_left(p, hs);
	const bool abi = p.cfg->assume & AA_HLE_ABI;
	if (hs.n && abi)
	{
		own_only = true;
		hle_left(p, hq);
		own_only = false;
	}
	bool r = false;
	for (u32 i = 0; i < hs.n; i++)
	{
		aot_fn& f = p.fn[hs[i].fn];
		//(in all copies of the function)
		aot_site& s = p.site[p.fn[f.base].s0 + hs[i].at - f.s0];
		const aot_cfn* c = aot_config_fn(*p.cfg, p.fn[p.tgt[s.t0]].pc);
		const sset& a = abi && !(c && c->strict) ? hq[i].s : hs[i].s;
		if (ss_any(hs[i].s) && !ss_any(a))
			f.sum.assumed |= AA_HLE_ABI;
		if (!ss_any(a) || s.hle != AHS_ON)
			continue;
		s.hle = AHS_NO;
		aot_hno& x = av_add(p.hno);
		x.pc = s.pc;
		x.s = a;
		r = true;
	}
	av_free(B);
	return r;
}

//the saves that go : nobody reads what is restored , or restores only (the place is somebody else's too)
static void gone(aot_prog& p, aot_fn& f)
{
	const aot_fact& a = f.fa;
	if ((f.fl & (AFN_CTXSW | AFN_HELPER)) || !a.ok || !(p.cfg->assume & AA_CONTEXT_PRIVATE) || !aot_on(*p.cfg, ANP_SAVES))
		return;
	for (u32 i = a.v0; i < a.v0 + a.nv; i++)
	{
		aot_save& x = p.sv[i];
		bool ok = !(x.fl & ASV_NEED) && x.r < 32;
		for (u32 k = a.v0; k < a.v0 + a.nv && ok && (x.fl & ASV_PURE); k++)
			ok = p.sv[k].at != x.at || !(p.sv[k].fl & ASV_HELP);
		if (!ok || (x.fl & ASV_HELP) || (x.fl & (ASV_PURE | ASV_LD)) == 0)
			continue;
		x.fl |= ASV_GONE;
		f.sum.assumed |= AA_CONTEXT_PRIVATE | (x.fl & ASV_PURE ? x.assumed : 0u);
	}
	sset k = ss_none();
	for (u32 i = a.v0; i < a.v0 + a.nv; i++)
	{
		sset s = sv_slots(p.sv[i]);
		if (p.sv[i].k == ASK_PS)
			ss_del(s, S_PS0 + p.sv[i].r);
		if (!(p.sv[i].fl & (ASV_LD | ASV_GONE)))
			ss_or(k, s);
	}
	for (u32 s = 0; s < S_PS1 + 32; s++)
		if (!ss_has(k, s))
			ss_del(f.sum.kept, s);
}

void aot_sums(aot_prog& p)
{
	const u32 as = p.cfg->assume, base = AA_OS_TRANSPARENT | AA_CODE_CONSTANT;
	for (u32 i = 0; i < p.sv.n; i++)
		p.sv[i].fl &= ~(u32)ASV_GONE;
	aot_live_down(p);
	for (u32 i = 0; i < p.fn.n; i++)
	{
		aot_fn& f = p.fn[i];
		aot_sum& s = f.sum;
		const aot_cfn* c = aot_config_fn(*p.cfg, f.pc);
		const bool given = c && (c->fl & ACF_GIVEN);
		f.fl |= c && (c->fl & ACF_CTXSW) ? (u32)AFN_CTXSW : 0u;
		s.mrd = f.fa.mrd;
		s.mwr = f.fa.mwr;
		s.in = s.out = s.chg = ss_all();
		s.def = ss_none();
		s.ok = (as & base) == base && !(f.fl & AFN_CTXSW) && (given || (f.fa.ok && ((f.fl & AFN_LR) || (as & AA_LR_PAIRED))));
		if (!ss_eq(s.live_out, ss_all()) && callers_known(p, f))
		{
			//(from the callers' side : what theirs is based on)
			s.assumed |= base | AA_CODE_COMPLETE | AA_CONTEXT_PRIVATE;
			for (u32 k = 0; k < f.nc; k++)
				s.assumed |= p.fn[p.site[p.csite[f.c0 + k]].fn].fa.assumed;
		}
		if (const u32 u = by_rule(p, f))
			s.assumed |= base | u | AA_CONTEXT_PRIVATE | (u == AA_OBSERVED && obs_sib ? (u32)AA_SIBLING_PRIVATE : 0u);
		gone(p, f);
		if (!s.ok)
			continue;
		sset pres = f.fa.pres;
		s.assumed |= base | (f.fl & AFN_LR ? 0u : (u32)AA_LR_PAIRED);
		if (as & AA_CONTEXT_PRIVATE)
		{
			s.in = given ? c->in : f.fa.in;
			s.assumed |= AA_CONTEXT_PRIVATE;
		}
		if (given)
		{
			s.assumed |= AA_CONFIG;
			pres = ss_all();
			ss_andn(pres, c->out);
		}
		else
		{
			s.def = f.fa.def;
			ss_andn(s.def, pres);
		}
		//(what no caller needs may be anything : its save is gone , or that of something under it)
		pres.m[0] &= s.live_out.m[0];
		pres.m[1] &= s.live_out.m[1];
		ss_andn(s.out, pres);
		if (!given)
			s.chg = f.fa.chg;
		ss_or(s.chg, s.out);
		s.ok = !ss_eq(s.in, ss_all()) || !ss_eq(s.out, ss_all());
	}
	for (u32 i = p.nbase; p.nbase && i < p.fn.n; i++)
		p.fn[p.fn[i].base].sum.assumed |= p.fn[i].sum.assumed;
	av_free(B);
}
