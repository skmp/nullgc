//summaries (docs/dynarec/AOT.md , steps 6) : what a call of a function reads and changes , what its callers read afterwards ,
//the saves nobody needs then . liveness over the machine code : up (aot_live_up , callees first , from aot_facts) w/ nothing
//live at a return , down (aot_sums) w/ what the callers want there . a saved register is a use at the save only if what is
//restored from that place is read by somebody (ASV_NEED , found by going round)
#include "aot.h"
#include "aot_hle.h"
#include "gc/mem/gmem.h"
#include "gc/gekko/gisa.h"
#include "gc/gekko/mtag.h"
#include "gc/jit/pass.h"

using namespace gisa;

u32 aot_reads_plant;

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
//a psq_st of ps0 alone , its w says so
static bool one_ps(u32 g, u32 w)
{
	return g < GOP_INVALID && (desc(g).mem & MF_PSQ) && (desc(g).flags & F_STORE) && (w & (desc(g).mem & MF_X ? 0x400u : 0x8000u));
}
static bool rule(const aot_prog& p, u64 pass);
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
	if (one_ps(g, w) && rule(p, ANP_HALVES))
		d.use.fps1 = 0;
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

//the bits of the cr fields in s
static u32 cr_of(const sset& s)
{
	u32 r = 0;
	for (u32 k = 0; k < 8; k++)
		r |= ss_has(s, S_CR + k) ? 0xF0000000u >> (4 * k) : 0;
	return r;
}

//what isn't a read (ANP_KEPT ANP_VARARGS ANP_HALVES)
static bool rule(const aot_prog& p, u64 pass)
{
	return !(aot_nopass(p.cfg->nopass) & pass);
}
//---- calls ----
bool aot_site_eff(const aot_prog& p, const aot_site& s, aot_seff* e)
{
	e->in = e->carry = e->own = ss_none();
	e->def = e->pres = ss_all();
	e->assumed = s.assumed;
	e->crb = 0;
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
		e->crb = cr_of(e->in);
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
			e->crb |= cr_of(k->in);
			x = ss_all();
			ss_andn(x, k->out);
			e->assumed |= AA_CONFIG;
		}
		else if (c.fa.ok)
		{
			sset in = c.fa.in, own = c.fa.own;
			if (s.nofp)
			{
				ss_andn(in, c.fa.va);
				ss_andn(own, c.fa.va);
			}
			ss_or(e->in, in);
			ss_or(e->own, own);
			e->crb |= c.fa.crb;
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
	e->crb = cr_of(e->in) & (obs ? p.obs_crb : ~0u);
	e->own = e->in;
	return abi || args || obs;
}
//is what it calls only keeps read at a call in k , of f ? who was called comes back behind it , or the registers he kept do , by whoever
//goes on with them : there or behind a return of this function is who wants them . else they are somebody else's : who was interrupted
//(he goes on where he was , by whoever gives them back : one f never calls , maybe after the next interrupt) , unless only the
//program's start gets to f (AFN_MAIN) and nobody it calls goes away (AB_AWAY) : then there is nobody
static bool carried(const aot_prog& p, const aot_fn& f, const aot_blk& k, bool all)
{
	const bool on = rule(p, ANP_KEPT);
	const bool away = !on || (k.fl & AB_AWAY) || (!(f.fl & AFN_MAIN) && !(aot_reads_plant & ARP_MAIN));
	return all ? away || (k.fl & AB_BACK) : away && !(k.fl & AB_BACK) && !(aot_reads_plant & ARP_KEPT);
}
sset aot_site_carry(const aot_prog& p, const aot_site& s)
{
	const aot_fn& f = p.fn[s.fn];
	aot_seff e;
	for (u32 b = 0; b < f.nb; b++)
		if (const aot_blk& k = p.blk[f.b0 + b]; k.site != AOT_NONE && &p.site[k.site] == &s && carried(p, f, k, false))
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
static bool again_;//(aot_sums) the live_outs are there : what a function leaves that none of its callers reads isn't made of anything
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
#define FP_OWN 0xFFFFC000u//f14-f31
//r3 r4 f1 by half (result_last)
static const u8 res_slot[4] = { S_GPR + 3, S_GPR + 4, S_PS0 + 1, S_PS1 + 1 };
static u32 res_bits(const sset& s)
{
	u32 r = 0;
	for (u32 k = 0; k < 4; k++)
		r |= (u32)ss_has(s, res_slot[k]) << k;
	return r;
}
static sset res_set(u32 r)
{
	sset s = ss_none();
	for (u32 k = 0; k < 4; k++)
		if (r >> k & 1)
			ss_add(s, res_slot[k]);
	return s;
}
static sset ss_and(sset a, const sset& b)
{
	a.m[0] &= b.m[0];
	a.m[1] &= b.m[1];
	return a;
}
//by which of the two x isn't read
static u32 priv_by(sset x)
{
	const u32 r = ss_any(ss_and(x, res_set(15))) ? (u32)AA_RESULT_LAST : 0u;
	ss_andn(x, res_set(15));
	return r | (ss_any(x) ? (u32)AA_SIBLING_PRIVATE : 0u);
}
sset aot_site_priv(const aot_prog& p, const aot_site& s, const aot_seff& e)
{
	const u32 as = p.cfg->assume;
	if (!(as & (AA_SIBLING_PRIVATE | AA_RESULT_LAST)) || (s.kind != LE_CALL && s.kind != LE_IND))
		return ss_none();
	//(it may be a setjmp)
	for (u32 i = 0; i < s.nt; i++)
		if (p.fn[p.tgt[s.t0 + i]].fl & AFN_CTXSW)
			return ss_none();
	//(a variant that doesn't change it , where the generic one does : they have the same readers)
	sset r = as & AA_SIBLING_PRIVATE ? scratch() : ss_none(), k = e.pres;
	if (as & AA_RESULT_LAST)
		ss_or(r, res_set(15));
	for (u32 i = 0; i < s.nt && p.nbase && !up_; i++)
		for (u32 q = 0; q < 2; q++)
			k.m[q] &= p.fn[p.fn[p.tgt[s.t0 + i]].base].fa.pres.m[q];
	ss_andn(r, k);
	return r;
}

//of r3 r4 f1 what is still there behind s if that gives its caller registers back (r14-r31 f14-f31 , _restgpr and the like) : a part of
//the function's end , no other call (result_last)
static u32 res_kept(const aot_prog& p, const aot_site& s)
{
	u32 r = 0;
	for (u32 i = 0; i < s.nt && !aot_hle_all(p, s); i++)
	{
		const aot_fn& c = p.fn[p.tgt[s.t0 + i]];
		sset g = c.fa.def;
		ss_andn(g, c.fa.pres);
		if ((c.fl & AFN_HELPER) || g.m[0] >> (S_GPR + 14) & 0x3FFFF || (g.m[S_PS0 >> 6] >> (S_PS0 & 63) & FP_OWN))
			r |= res_bits(c.fa.pres);
	}
	return aot_reads_plant & ARP_THRU ? 0 : r;
}

#define AA_OWN (AA_SIBLING_PRIVATE | AA_ABI_FPRS | AA_RESULT_LAST)//what they need to know : whose insns read it

//---- one function ----
//live : slots , of the cr fields among them the bits
//.. r : r3 r4 f1 by half , asked for there by the next call or , w/o one , by who it is returned to (own , wo ; result_last)
struct lset
{
	sset s;
	u32 c, r;
};
static void l_or(lset& a, const lset& b)
{
	ss_or(a.s, b.s);
	a.c |= b.c;
	a.r |= b.r;
}
static void l_or(lset& a, const sset& b)
{
	ss_or(a.s, b);
	a.c |= cr_of(b);
}
static void l_andn(lset& a, const sset& b)
{
	ss_andn(a.s, b);
	a.c &= ~cr_of(b);
	a.r &= ~res_bits(b);
}
static bool l_eq(const lset& a, const lset& b)
{
	return ss_eq(a.s, b.s) && a.c == b.c && a.r == b.r;
}
static const lset l_none = { ss_none(), 0, 0 };
static void l_crs(lset& a)//the fields by the bits
{
	for (u32 k = 0; k < 8; k++)
		a.c >> (28 - 4 * k) & 15 ? ss_add(a.s, S_CR + k) : ss_del(a.s, S_CR + k);
}
struct lblk
{
	sset def, ouse;//of its insns . ouse : used by them (aot_no_reader's not)
	lset in, own;//live at its head . own : of in what the function's own insns read , or who it goes back to (sibling_private)
	lset w, wo;//up (halves) : w/ what the callers may read after it live at a return , who is wanted at all . of it as own
	sset m;//written from there to any return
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
static bool callers_known(const aot_prog& p, const aot_fn& f);
static u32 by_rule(const aot_prog& p, const aot_fn& f);
//kp : of u , only to be kept
static void insn(const aot_prog& p, const aot_fn& f, u32 pc, sset* u, sset* d, sset* kp = 0)
{
	const u32 w = g_fetch32(pc), g = decode(w);
	aot_use_def(p, g, w, u, d);
	const sset q = f.fa.keeps && keepw == AKW_NONE ? kept(f.fa.keeps, g, w) : ss_none();
	if (kp)
		*kp = q;
	else
		ss_andn(*u, q);
	if (g < GOP_INVALID && (desc(g).flags & F_STORE))
		ss_andn(*u, sv_free(p, f, pc, 4));
}
//an insn whose results nobody reads reads nothing , if that is all it does (halves) . one that does two lanes : each half what it is
//made of . a bit of a cr field is one , crclr and crset are made of nothing
enum : u8
{
	LI_ALL,//it reads what it reads
	LI_ANY,//.. if somebody reads something of r or rc
	LI_TWO//.. u for fD's first half , v for the second
};
struct lins
{
	sset u, v, d, r;//d : written whole
	sset kp;//read only to be kept
	u32 cu, cd, rc;
	u8 k, fd;
};
static avec<lins> I;
static avec<u32> I0;
//the sources of fD's halves , s[lane]
static bool lanes(u32 g, u32 w, sset* s)
{
	const u32 a = w >> 16 & 31, b = w >> 11 & 31, c = w >> 6 & 31;
	s[0] = s[1] = ss_none();
	const auto put = [&](u32 to, u32 r, u32 l) { ss_add(s[to], (l ? S_PS1 : S_PS0) + r); };
	const auto each = [&](u32 r) { put(0, r, 0), put(1, r, 1); };
	const auto both = [&](u32 r, u32 l) { put(0, r, l), put(1, r, l); };
	switch (g)
	{
	case GOP_ps_div:
	case GOP_ps_sub:
	case GOP_ps_add:
		each(a), each(b);
		return true;
	case GOP_ps_sel:
	case GOP_ps_madd:
	case GOP_ps_msub:
	case GOP_ps_nmadd:
	case GOP_ps_nmsub:
		each(a), each(b), each(c);
		return true;
	case GOP_ps_mul:
		each(a), each(c);
		return true;
	case GOP_ps_res:
	case GOP_ps_rsqrte:
	case GOP_ps_neg:
	case GOP_ps_abs:
	case GOP_ps_nabs:
	case GOP_ps_mr:
		each(b);
		return true;
	case GOP_ps_muls0:
	case GOP_ps_muls1:
		each(a), both(c, g == GOP_ps_muls1);
		return true;
	case GOP_ps_madds0:
	case GOP_ps_madds1:
		each(a), each(b), both(c, g == GOP_ps_madds1);
		return true;
	case GOP_ps_sum0:
		put(0, a, 0), put(0, b, 1), put(1, c, 1);
		return true;
	case GOP_ps_sum1:
		put(0, c, 0), put(1, a, 0), put(1, b, 1);
		return true;
	case GOP_ps_merge00:
	case GOP_ps_merge01:
	case GOP_ps_merge10:
	case GOP_ps_merge11:
		put(0, a, g == GOP_ps_merge10 || g == GOP_ps_merge11), put(1, b, g == GOP_ps_merge01 || g == GOP_ps_merge11);
		return true;
	}
	return false;
}
//(.. for the maps and the stores in front of them , P_gdead)
void aot_half_at(void*, u32 g, u32 w, const u32* live, u32* use)
{
	if (one_ps(g, w))
		use[1] = 0;
	sset q[2];
	if (!jit_fp_fast || (w & 1) || !lanes(g, w, q))
		return;
	u32 m[2] = { 0, 0 };
	for (u32 k = 0; k < 2; k++)
		if (live[k] >> (w >> 21 & 31) & 1)
			m[0] |= (u32)(q[k].m[0] >> S_PS0), m[1] |= (u32)q[k].m[1];
	use[0] &= m[0];
	use[1] &= m[1];
}
static bool cr_const(u32 g, u32 w)
{
	return (g == GOP_crxor || g == GOP_creqv || g == GOP_crandc || g == GOP_crorc) && (w >> 16 & 31) == (w >> 11 & 31);
}
static void read_insns(const aot_prog& p, const aot_fn& f)
{
	const bool on = rule(p, ANP_HALVES);
	I.n = I0.n = 0;
	for (u32 b = 0; b < f.nb; b++)
	{
		const aot_blk& k = p.blk[f.b0 + b];
		av_add(I0) = I.n;
		for (u32 j = 0; j < k.ng; j++)
		{
			const u32 w = g_fetch32(k.pc + 4 * j), g = decode(w);
			lins& x = av_add(I);
			insn(p, f, k.pc + 4 * j, &x.u, &x.d, &x.kp);
			x.v = x.r = ss_none();
			x.cu = cr_of(x.u);
			x.cd = cr_of(x.d);
			x.rc = 0;
			x.k = LI_ALL;
			x.fd = w >> 21 & 31;
			if (!on || aot_no_reader(g) || w == 0x60000000)
				continue;
			const defuse d = ud(g, w);
			if (x.cu)
				x.cu &= cr_const(g, w) ? 0 : d.use.crbits;
			x.cd = d.def.crbits;
			if ((desc(g).flags & (F_LOAD | F_STORE | F_CACHE | F_PRIV | F_ENDBLK | F_BRANCH | F_SYNC | F_SPR | F_TIME)) || (d.fpx0 && !(p.mtag & MT_FPX0)))
				continue;
			rs_slots(d.def, &x.r, false);
			//(--fp exact : the flags are a result)
			if (jit_fp_fast && (d.def.fps0 | d.def.fps1))
				ss_del(x.r, S_FPSCR);
			x.rc = d.def.crbits;
			x.k = LI_ANY;
			sset q[2];
			if (!jit_fp_fast || x.rc || !lanes(g, w, q))
				continue;
			x.k = LI_TWO;
			x.v = x.u;
			//(what isn't a float : for both)
			for (u32 n = S_PS0; n < S_PS1 + 32; n++)
			{
				if (!ss_has(q[0], n))
					ss_del(x.u, n);
				if (!ss_has(q[aot_reads_plant & ARP_LANE ? 0 : 1], n))
					ss_del(x.v, n);
			}
		}
	}
	av_add(I0) = I.n;
}
//l behind x -> before it , n : another one , not by who is wanted in it but in l , and w/o what is only kept
static void before(lset& l, const lins& x, lset* n = 0)
{
	const auto meet = [&](const sset& s) {
		sset q = s;
		for (u32 k = 0; k < 8; k++)
			ss_del(q, S_CR + k);
		return ((q.m[0] & l.s.m[0]) | (q.m[1] & l.s.m[1])) != 0;
	};
	const bool a = x.k == LI_ALL || (x.k == LI_TWO ? ss_has(l.s, S_PS0 + x.fd) : (l.c & x.rc) || meet(x.r)), b = x.k == LI_TWO && ss_has(l.s, S_PS1 + x.fd);
	const auto go = [&](lset& z, const sset& kp) {
		ss_andn(z.s, x.d);
		z.c &= ~x.cd;
		sset u = a ? x.u : ss_none();
		if (b)
			ss_or(u, x.v);
		ss_andn(u, kp);
		ss_or(z.s, u);
		z.c |= a || b ? x.cu & ~cr_of(kp) : 0;
		l_crs(z);
	};
	go(l, n || !up_ ? ss_none() : x.kp);
	if (n)
		go(*n, x.kp);
}
static void local(const aot_prog& p, const aot_fn& f, u32 b)
{
	const aot_blk& k = p.blk[f.b0 + b];
	lblk& x = B[b];
	x.ouse = x.def = ss_none();
	for (u32 j = k.ng; j-- > 0;)
	{
		sset u, d;
		insn(p, f, k.pc + 4 * j, &u, &d);
		ss_andn(x.ouse, d);
		if (!aot_no_reader(decode(g_fetch32(k.pc + 4 * j))))
			ss_or(x.ouse, u);
		ss_or(x.def, d);
	}
}
//what is read if the caller says that there are no floats (cr1.eq is 0 , its bit 6) : the branches on that
static bool nofp_;
static avec<u8> Z;//1 : taken , 2 : not
static bool eq_branches(const aot_prog& p, const aot_fn& f)
{
	Z.n = 0;
	static avec<u8> same;//the caller's bit is still there at the head
	same.n = 0;
	for (u32 b = 0; b < f.nb; b++)
		av_add(Z) = 0, av_add(same) = 1;
	bool any = false;
	const auto wr = [&](const aot_blk& k) {
		bool r = k.site != AOT_NONE;
		for (u32 j = 0; j < k.ng; j++)
		{
			const u32 w = g_fetch32(k.pc + 4 * j), g = decode(w);
			r |= aot_no_reader(g) || (ud(g, w).def.crbits & 0x80000000u >> 6);
		}
		return r;
	};
	const auto br = [&](const aot_blk& k) {
		const u32 w = g_fetch32(k.pc + 4 * k.ng - 4);
		return decode(w) == GOP_bcx && !(w & 1) && (w >> 21 & 0x14) == 4 && (w >> 16 & 31) == 6 && k.taken != AOT_NONE && k.fall != AOT_NONE && !(k.fl & (AB_DEAD | AB_YES | AB_NO));
	};
	for (u32 b = 0; b < f.nb; b++)
		any |= br(p.blk[f.b0 + b]);
	if (!any)
		return false;
	for (bool ch = true; ch;)
	{
		ch = false;
		for (u32 b = 0; b < f.nb; b++)
		{
			const aot_blk& k = p.blk[f.b0 + b];
			if (same[b] && !wr(k))
				continue;
			const auto no = [&](u32 t) {
				if (t != AOT_NONE && same[t])
					same[t] = 0, ch = true;
			};
			no(k.taken);
			no(k.fall);
			for (u32 j = 0; k.jt != AOT_NONE && j < p.jt[k.jt].nt; j++)
				no(p.tgt[p.jt[k.jt].t0 + j]);
		}
	}
	any = false;
	for (u32 b = 0; b < f.nb; b++)
		if (const aot_blk& k = p.blk[f.b0 + b]; same[b] && br(k) && !wr(k))
		{
			Z[b] = (g_fetch32(k.pc + 4 * k.ng - 4) >> 21 & 8) ? 2 : 1;
			any = true;
		}
	return any;
}
//does the caller say so at the call ending k ?
static bool says_nofp(const aot_blk& k)
{
	for (u32 j = k.ng - 1; j-- > 0;)
	{
		const u32 w = g_fetch32(k.pc + 4 * j), g = decode(w);
		if (aot_no_reader(g))
			return false;
		if (ud(g, w).def.crbits & 0x80000000u >> 6)
			return ((g == GOP_crxor || g == GOP_crandc) && cr_const(g, w)) || (aot_reads_plant & ARP_CR1);
	}
	return false;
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
static u32 sib;//sibling_private , result_last made a difference : AA_*
enum
{
	LQ_IN,
	LQ_OWN,
	LQ_W,//lblk.w wo
	LQ_WO
};
static lset live_out_of(const aot_prog& p, const aot_fn& f, u32 b, const sset& ret, lset* after, u32 q)
{
	const bool own = q == LQ_OWN || q == LQ_WO, w = q == LQ_W;
	const auto head = [&](u32 t) -> const lset& { return q == LQ_IN ? B[t].in : q == LQ_OWN ? B[t].own
		                                                                        : w         ? B[t].w
		                                                                                    : B[t].wo; };
	aot_blk k = p.blk[f.b0 + b];
	if (nofp_ && Z[b])
		k.fl |= Z[b] == 1 ? AB_YES : AB_NO;
	sset all = ss_all();
	quiet(all);
	if ((f.fa.keeps & AKE_CFG) && keepw == AKW_NONE && q < LQ_W)
		ss_andn(all, keep_set(f.fa.keeps));
	lset l = l_none, out = { all, cr_of(all), 0 }, back = { ret, cr_of(ret), 0 };
	if (own && (p.cfg->assume & AA_RESULT_LAST))
	{
		//(what it doesn't make itself and is asked for : it may be from further down after all)
		back.r = res_bits(ret) & (up_ && !again_ ? 0u : res_bits(f.sum.made));
		ss_andn(back.s, res_set(back.r));
	}
	*after = l;
	if (k.fl & AB_DEAD)
		return l;
	if (k.fl & AB_NO)
		return k.fall != AOT_NONE ? head(k.fall) : out;
	if (k.fl & AB_LEAVE)
		l = back_by_blr(f, k) ? back : own && aot_no_reader(decode(g_fetch32(k.pc + 4 * k.ng - 4))) ? l_none
		                                                                                            : out;
	if (k.jt != AOT_NONE)
	{
		const aot_jt& t = p.jt[k.jt];
		l = t.all ? l_none : out;
		for (u32 j = 0; j < t.nt; j++)
			l_or(l, head(p.tgt[t.t0 + j]));
		//(a conditional bctr)
		if (cond_bctr(k) && !(k.fl & AB_YES))
			l_or(l, k.fall != AOT_NONE ? head(k.fall) : out);
		return l;
	}
	const lset fall = k.fall != AOT_NONE ? head(k.fall) : own && aot_no_fall(k) ? l_none
	                                                                            : out;
	if (k.site == AOT_NONE)
	{
		const u32 w = g_fetch32(k.pc + 4 * (k.ng - 1)), g = decode(w);
		const bool br = g == GOP_bx || g == GOP_bcx || g == GOP_bclrx || g == GOP_bcctrx, always = br && (g == GOP_bx || (w >> 21 & 0x14) == 0x14);
		if (k.fl & AB_RET)
			l_or(l, back);
		else if (br && !(k.fl & AB_LEAVE) && !(w & 1))
			l_or(l, k.taken != AOT_NONE ? head(k.taken) : out);
		if ((!always || k.fall != AOT_NONE) && !(k.fl & AB_YES))
			l_or(l, fall);
		return l;
	}
	const aot_site& s = p.site[k.site];
	aot_seff e;
	const bool ok = aot_site_eff(p, s, &e);
	const bool tail = s.kind == LE_TAIL || s.kind == LE_ITAIL;
	if (tail)
		*after = back;
	else if ((f.fl & AFN_AGAIN) && !(k.fl & AB_BACK) && !(aot_reads_plant & ARP_HELD))
		*after = out;//(who it was called by goes on , from a context that is still to be saved maybe)
	else if (!(k.fl & AB_NORET))
		*after = fall;
	if (!own && !tail && !(k.fl & AB_NORET) && (!(f.fl & AFN_AGAIN) || (k.fl & AB_BACK)))
	{
		sset x = aot_site_priv(p, s, e);
		if (const lset* o = k.fall == AOT_NONE ? 0 : w ? &B[k.fall].wo
		                                               : &B[k.fall].own)
		{
			ss_andn(x, o->s);
			ss_andn(x, res_set(o->r));
		}
		sib |= w ? 0 : priv_by(ss_and(after->s, x));
		l_andn(*after, x);
	}
	l = *after;
	if (ok)
	{
		l_andn(l, e.def);
		if (helper(p, s))
		{
			const aot_fn& h = p.fn[p.tgt[s.t0]];
			ss_andn(e.in, sv_free(p, f, h.pc, h.end - h.pc));
		}
	}
	if (w || (keepw != AKW_NONE && carried(p, f, k, keepw == AKW_ALL)))
	{
		ss_or(e.in, e.carry);
		e.crb |= cr_of(e.carry);
	}
	quiet(e.in);
	lset in = { e.in, e.crb & cr_of(e.in), 0 };
	l_crs(in);
	//(g(f()) : the next call reads it , no insn does ; one that gives registers back is none)
	l.r = own && (p.cfg->assume & AA_RESULT_LAST) ? res_bits(in.s) | (after->r & res_kept(p, s)) : 0;
	//(a jump to another function : it may be a part of this one)
	if (!own)
		l_or(l, in);
	else if (tail)
		l_or(l, e.own);
	if (s.cond && !(k.fl & AB_YES))
		l_or(l, fall);
	return l;
}
static sset out_of(const aot_prog& p, const aot_fn& f, u32 b, const sset& ret, sset* after, bool own = false)
{
	lset a;
	const lset l = live_out_of(p, f, b, ret, &a, own ? LQ_OWN : LQ_IN);
	*after = a.s;
	ss_or(*after, res_set(a.r));
	return l.s;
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
//live at the heads of fn[i]'s blocks , ret at its returns ; its saves' ASV_NEED . up : what is made for the callers is wanted , but who
//just goes through to them isn't read by it . w , wo : what they may read
static void solve(aot_prog& p, u32 i, const sset& ret, const sset& rown, const sset* w = 0, const sset* wo = 0)
{
	const aot_fn& f = p.fn[i];
	while (B.n < f.nb)
		av_add(B);
	for (u32 k = f.fa.v0; k < f.fa.v0 + f.fa.nv; k++)
		p.sv[k].fl &= ~(u32)ASV_NEED;
	for (u32 b = 0; b < f.nb; b++)
		B[b].in = B[b].own = B[b].w = B[b].wo = l_none;
	for (bool again = true; again;)
	{
		again = false;
		for (u32 b = 0; b < f.nb; b++)
			local(p, f, b);
		read_insns(p, f);
		for (bool ch = true; ch;)
		{
			ch = false;
			for (u32 b = f.nb; b-- > 0;)
			{
				lset a, l = l_none;
				for (u32 q = LQ_OWN; q <= LQ_WO && (p.cfg->assume & AA_OWN); q += w ? LQ_WO - LQ_OWN : LQ_WO)
				{
					l = live_out_of(p, f, b, q == LQ_OWN ? rown : *wo, &a, q);
					l_andn(l, B[b].def);
					l_or(l, B[b].ouse);
					l_crs(l);
					lset& o = q == LQ_OWN ? B[b].own : B[b].wo;
					ch |= !l_eq(l, o);
					o = l;
				}
				l = live_out_of(p, f, b, ret, &a, LQ_IN);
				lset v = w ? live_out_of(p, f, b, *w, &a, LQ_W) : l_none;
				for (u32 j = I0[b + 1]; j-- > I0[b];)
					w ? before(v, I[j], &l) : before(l, I[j]);
				ch |= !l_eq(v, B[b].w);
				B[b].w = v;
				ch |= !l_eq(l, B[b].in);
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
			lset a, v = w ? live_out_of(p, f, b, *w, &a, LQ_W) : l_none, l = live_out_of(p, f, b, ret, &a, LQ_IN);
			if (k.site != AOT_NONE && helper(p, p.site[k.site]))
			{
				const aot_fn& h = p.fn[p.tgt[p.site[k.site].t0]];
				need(h.pc, h.end - h.pc, a.s);
			}
			for (u32 j = k.ng; j-- > 0;)
			{
				const u32 pc = k.pc + 4 * j;
				if (has_sv(p, f, pc, 4))
					need(pc, 4, l.s);
				w ? before(v, I[I0[b] + j], &l) : before(l, I[I0[b] + j]);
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
//AB_BACK AB_AWAY of fn[i]'s blocks , what its calls say of floats , AFN_HALT
static void back_of(aot_prog& p, aot_fn& f)
{
	const auto of = [&](u32 b) { return b != AOT_NONE ? (u32)p.blk[f.b0 + b].fl & (AB_BACK | AB_AWAY) : 0u; };
	for (u32 b = 0; b < f.nb; b++)
	{
		aot_blk& k = p.blk[f.b0 + b];
		const u32 kd = k.site != AOT_NONE ? p.site[k.site].kind : (u32)LE_CALL;
		const bool blr = back_by_blr(f, k), r = !(k.fl & AB_NO) && ((k.fl & AB_RET) || blr || (!(k.fl & AB_NORET) && (kd == LE_TAIL || kd == LE_ITAIL)));
		bool a = false;
		if (k.fl & AB_NO)
			a = k.fall == AOT_NONE;
		else if (k.site != AOT_NONE)
		{
			aot_site& s = p.site[k.site];
			s.nofp = rule(p, ANP_VARARGS) && says_nofp(k);
			if (k.fl & AB_NORET)
			{
				a = !s.nt || !s.all;
				for (u32 j = 0; j < s.nt; j++)
					a |= !(p.fn[p.tgt[s.t0 + j]].fl & AFN_HALT);
			}
			else
				a = k.fall == AOT_NONE && kd != LE_TAIL && kd != LE_ITAIL;
			a |= s.cond && !(k.fl & AB_YES) && k.fall == AOT_NONE;
		}
		else if (k.jt != AOT_NONE)
			a = !p.jt[k.jt].all || (cond_bctr(k) && !(k.fl & AB_YES) && k.fall == AOT_NONE);
		else
		{
			const u32 w = g_fetch32(k.pc + 4 * k.ng - 4), g = decode(w);
			const bool ends = (k.fl & AB_YES) || g == GOP_bx || ((g == GOP_bcx || g == GOP_bclrx) && (w >> 21 & 0x14) == 0x14);
			a = ((k.fl & AB_LEAVE) && !blr) || ((g == GOP_bx || g == GOP_bcx) && k.taken == AOT_NONE) || (!ends && k.fall == AOT_NONE);
		}
		a |= (f.fl & AFN_AGAIN) != 0;
		k.fl = (u16)((k.fl & ~(AB_BACK | AB_AWAY)) | (r ? AB_BACK : 0) | (a ? AB_AWAY : 0));
	}
	for (bool ch = true; ch;)
	{
		ch = false;
		for (u32 b = f.nb; b-- > 0;)
		{
			aot_blk& k = p.blk[f.b0 + b];
			u32 r = of(k.taken) | of(k.fall);
			for (u32 j = 0; k.jt != AOT_NONE && j < p.jt[k.jt].nt; j++)
				r |= of(p.tgt[p.jt[k.jt].t0 + j]);
			if (r & ~(u32)k.fl)
			{
				k.fl |= (u16)r;
				ch = true;
			}
		}
	}
	const aot_cfn* c = aot_config_fn(*p.cfg, f.pc);
	const bool h = (f.fl & AFN_NORET) && !(f.fl & (AFN_CTXSW | AFN_ILL)) && !(c && (c->fl & (ACF_NORET | ACF_CTXSW | ACF_GIVEN | ACF_CARRY))) && f.nb && !of(0);
	f.fl = h ? f.fl | AFN_HALT : f.fl & ~(u32)AFN_HALT;
}
void aot_live_up(aot_prog& p, u32 i)
{
	aot_fact& a = p.fn[i].fa;
	aot_fn& f = p.fn[i];
	a.carry = ss_none();
	if (f.nb)
		back_of(p, f);
	if (!f.nb || !a.ok || ((f.fl & AFN_CTXSW) && !a.keeps))
	{
		a.in = a.own = a.chg = ss_all();
		a.def = a.va = ss_none();
		a.crb = ~0u;
		return;
	}
	bool keeps = a.keeps != 0;
	for (u32 k = 0; k < f.ns && !keeps; k++)
	{
		aot_seff e;
		keeps = aot_site_eff(p, p.site[f.s0 + k], &e) && ss_any(e.carry);
	}
	chg_of(p, f, &a.chg);
	//(a return to who knows where , if nobody says it isn't)
	const bool stray = !(f.fl & (AFN_LR | AFN_HELPER)) && !(p.cfg->assume & AA_LR_PAIRED);
	const sset ret = (a.keeps & AKE_ELSE) || stray ? ss_all() : ss_none(), wa = again_ ? f.sum.live_out : ss_all(), wo = again_ ? f.sum.own_out : wa;
	const sset *const pw = rule(p, ANP_HALVES) ? &wa : 0, *const po = pw ? &wo : 0;
	sib = 0;
	up_ = true;
	u32 kc = 0;//the cr's bits , w/ those only kept
	if (keeps)
	{
		keepw = AKW_ALL;
		solve(p, i, ret, ret, pw, po);
		a.carry = B[0].in.s;
		kc = B[0].in.c;
	}
	keepw = AKW_NONE;
	sset va = ss_all();
	if (rule(p, ANP_VARARGS) && eq_branches(p, f))
	{
		nofp_ = true;
		solve(p, i, ret, ret, pw, po);
		nofp_ = false;
		va = B[0].in.s;
	}
	solve(p, i, ret, ret, pw, po);
	keepw = AKW_AWAY;
	up_ = false;
	a.in = B[0].in.s;
	//(carry has fields : one that is read in part is read , all that is kept of it)
	a.crb = B[0].in.c | (kc & cr_of(a.in));
	a.own = B[0].own.s;
	//(in , but not w/o floats)
	a.va = a.in;
	ss_andn(a.va, va);
	a.assumed |= sib;
	//(by what is known of the callers , of those of who is called too)
	if (again_)
		a.assumed |= f.sum.assumed | (callers_known(p, f) ? AA_CODE_COMPLETE | AA_CODE_CONSTANT | AA_CONTEXT_PRIVATE | AA_OS_TRANSPARENT | (f.fl & AFN_LR ? 0u : (u32)AA_LR_PAIRED) : by_rule(p, f));
	for (u32 k = 0; k < f.ns && again_; k++)
	{
		aot_seff e;
		aot_site_eff(p, p.site[f.s0 + k], &e);
		a.assumed |= e.assumed;
	}
	//(nobody's registers are in it : its callers are all there are)
	for (u32 b = 0; b < f.nb && keeps && (f.fl & AFN_MAIN) && rule(p, ANP_KEPT); b++)
		a.assumed |= p.blk[f.b0 + b].site != AOT_NONE && !(p.blk[f.b0 + b].fl & (AB_BACK | AB_AWAY)) ? (u32)AA_CODE_COMPLETE : 0u;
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
//f14-f31 (abi_fprs) by register : what fn[i] writes itself and doesn't bring back , what it saves
struct fpr_s
{
	u32 wr, sv, cut;//cut : of wr what somebody is said to read and nobody is told of
};
static avec<fpr_s> FP;
static sset fprs(u32 m)
{
	sset s = ss_none();
	s.m[S_PS0 >> 6] |= (u64)m << (S_PS0 & 63);
	s.m[S_PS1 >> 6] |= (u64)m << (S_PS1 & 63);
	return s;
}
static bool loads_f64(u32 g)
{
	return g == GOP_lfd || g == GOP_lfdu || g == GOP_lfdx || g == GOP_lfdux;
}
static fpr_s fprs_of(const aot_prog& p, const aot_fn& f)
{
	fpr_s x = { 0, 0, 0 };
	for (u32 k = f.fa.v0; k < f.fa.v0 + f.fa.nv; k++)
		if (p.sv[k].k != ASK_REG && !(p.sv[k].fl & ASV_LD))
			x.sv |= 1u << p.sv[k].r;
	x.sv &= FP_OWN;
	const aot_cfn* c = aot_config_fn(*p.cfg, f.pc);
	if (!f.fa.ok || f.fa.keeps || (f.fl & (AFN_CTXSW | AFN_HELPER)) || (c && (c->fl & (ACF_GIVEN | ACF_CARRY | ACF_CTXSW))))
		return x;
	//(one it reads first may be a save somewhere else , one from the stack is brought back)
	u32 no = x.sv | (u32)(f.fa.in.m[S_PS0 >> 6] >> (S_PS0 & 63)) | (u32)f.fa.in.m[S_PS1 >> 6] | (u32)(f.fa.carry.m[S_PS0 >> 6] >> (S_PS0 & 63)) | (u32)f.fa.carry.m[S_PS1 >> 6];
	//(whole ones by loads from anywhere that nothing here reads : who saved them , elsewhere , has them brought back by this)
	u32 whole = 0, rd = 0;
	for (u32 b = 0; b < f.nb; b++)
		for (u32 k = 0; k < p.blk[f.b0 + b].ng; k++)
		{
			const u32 w = g_fetch32(p.blk[f.b0 + b].pc + 4 * k), g = decode(w), a = w >> 16 & 31;
			if (g >= GOP_INVALID)
				return { 0, x.sv, 0 };
			const defuse d = ud(g, w);
			x.wr |= d.def.fps0 | d.def.fps1;
			rd |= d.use.fps0 | d.use.fps1;
			whole |= loads_f64(g) ? d.def.fps0 : 0;
			no |= (desc(g).flags & F_LOAD) && (a == 1 || a == 11) ? d.def.fps0 | d.def.fps1 : 0;
		}
	no |= whole & ~rd;
	x.wr &= FP_OWN & ~(aot_reads_plant & ARP_SAVED ? 0 : no);
	return x;
}
//of r3 r4 f1 what fn[i] makes : res_slot's bits
static u32 made_by(const aot_prog& p, const aot_fn& f)
{
	static avec<u8> L;
	L.n = 0;
	for (u32 b = 0; b < f.nb; b++)
		av_add(L) = 0;
	u32 made = 0;
	for (bool ch = true; ch;)
	{
		ch = false;
		for (u32 b = f.nb; b-- > 0;)
		{
			const aot_blk& k = p.blk[f.b0 + b];
			if (k.fl & AB_DEAD)
				continue;
			const auto at = [&](u32 t) { return t != AOT_NONE ? L[t] : (u8)0; };
			u32 r = k.fl & (AB_RET | AB_LEAVE) ? 15 : at(k.taken);
			for (u32 j = 0; k.jt != AOT_NONE && j < p.jt[k.jt].nt; j++)
				r |= L[p.tgt[p.jt[k.jt].t0 + j]];
			if (k.site == AOT_NONE)
				r |= at(k.fall);
			else
			{
				const aot_site& s = p.site[k.site];
				const bool tail = s.kind == LE_TAIL || s.kind == LE_ITAIL;
				u32 m = s.all && s.nt ? 0 : 15;
				for (u32 j = 0; j < s.nt; j++)
				{
					const aot_fn& t = p.fn[p.tgt[s.t0 + j]];
					m |= t.fa.ok && !(t.fl & AFN_CTXSW) ? res_bits(t.sum.made) : 15;
				}
				const u32 then = tail ? 15 : at(k.fall);
				made |= m & then;
				//(.. or that gives registers back behind it ; one that isn't done every time)
				r = (then & res_kept(p, s)) | (s.cond ? at(k.fall) : 0);
			}
			for (u32 j = k.ng; j-- > 0;)
			{
				const u32 w = g_fetch32(k.pc + 4 * j), g = decode(w);
				if (g >= GOP_INVALID)
					return 15;
				const defuse d = ud(g, w);
				sset x = ss_none();
				rs_slots(d.def, &x, false);
				made |= res_bits(x) & r;
				r &= d.fpx0 ? ~0u : ~res_bits(x);
			}
			if (L[b] != r)
				L[b] = (u8)r, ch = true;
		}
	}
	return made;
}
//who leaves what by abi_fprs and result_last , before the way down
static void own_facts(aot_prog& p)
{
	const u32 as = p.cfg->assume;
	FP.n = 0;
	for (u32 i = 0; i < p.fn.n; i++)
	{
		av_add(FP) = as & AA_ABI_FPRS ? fprs_of(p, p.fn[i]) : fpr_s{ 0, 0, 0 };
		p.fn[i].sum.made = ss_none();
	}
	for (bool ch = (as & AA_RESULT_LAST) != 0; ch;)
	{
		ch = false;
		for (u32 o = 0; o < p.order.n; o++)
		{
			const u32 i = p.order[o];
			aot_fn& f = p.fn[i];
			const aot_cfn* c = aot_config_fn(*p.cfg, f.pc);
			const u32 m = f.nb && f.fa.ok && !f.fa.keeps && !(f.fl & AFN_CTXSW) && !(c && (c->fl & (ACF_GIVEN | ACF_CARRY | ACF_CTXSW))) ? made_by(p, f) : 15u;
			const sset s = res_set((aot_reads_plant & ARP_MADE) && (i & 1) ? 0 : m);
			ch |= !ss_eq(s, f.sum.made);
			f.sum.made = s;
		}
	}
}
//.. and behind it : what a function leaves for nobody , though somebody further on is said to read it . not before , the ones it calls
//keep it for who called it
static void own_cut(aot_prog& p)
{
	const u32 as = p.cfg->assume;
	for (u32 i = 0; i < p.fn.n; i++)
	{
		aot_fn& f = p.fn[i];
		//(only its own : one that just calls such a function may as well have called one that keeps them)
		sset x = fprs(FP[i].wr);
		if ((as & AA_RESULT_LAST) && f.nb)
		{
			sset r = res_set(15);
			ss_andn(r, f.sum.made);
			ss_andn(r, f.fa.pres);
			ss_or(x, r);
		}
		if (!(aot_reads_plant & ARP_TAKEN))
			ss_andn(x, f.sum.own_out);
		x = ss_and(x, f.sum.live_out);
		if (!ss_any(x))
			continue;
		ss_andn(f.sum.live_out, x);
		FP[i].cut = (u32)(x.m[S_PS0 >> 6] >> (S_PS0 & 63)) | (u32)x.m[S_PS1 >> 6];
		FP[i].cut &= FP_OWN;
		f.sum.assumed |= ss_any(ss_and(x, fprs(FP_OWN))) ? (u32)AA_ABI_FPRS : 0u;
		f.sum.assumed |= ss_any(ss_and(x, res_set(15))) ? (u32)AA_RESULT_LAST : 0u;
	}
}
//who reads f14-f31 where what such a function left may still be in them : behind a call of one further down , or as the next one that is
//called . by abi_fprs it isn't meant , the code can't say so : who reads is told where (not behind pointers that may lead anywhere)
u32 aot_fprs_read(const aot_prog& p, void (*say)(void* u, u32 fn, u32 pc, u32 regs, u32 from), void* u)
{
	if (!(p.cfg->assume & AA_ABI_FPRS) || FP.n < p.fn.n)
		return 0;
	struct left
	{
		u32 m, from[32];
	};
	avec<left> L;
	avec<u32> in;
	memset((void*)&L, 0, sizeof(L));
	memset((void*)&in, 0, sizeof(in));
	for (u32 i = 0; i < p.fn.n; i++)
	{
		left& x = av_add(L);
		x.m = FP[i].cut;
		for (u32 r = 0; r < 32; r++)
			x.from[r] = i;
	}
	u32 n = 0;
	//what is left at each place of fn[i] and where it goes back ; end : say who reads it
	const auto flow = [&](u32 i, bool end) {
		const aot_fn& f = p.fn[i];
		left& me = L[i];
		const u32 was = me.m;
		in.n = 0;
		for (u32 b = 0; b < f.nb; b++)
			av_add(in) = 0;
		for (bool ch = true, last = false; ch || !last;)
		{
			last = !ch;
			ch = false;
			for (u32 b = 0; b < f.nb; b++)
			{
				const aot_blk& k = p.blk[f.b0 + b];
				if (k.fl & AB_DEAD)
					continue;
				u32 m = in[b];
				const auto seen = [&](u32 pc, u32 x) {
					if (!end || !last || !x)
						return;
					n++;
					if (say)
						say(u, f.pc, pc, x, p.fn[me.from[__builtin_ctz(x)]].pc);
				};
				for (u32 j = 0; j < k.ng; j++)
				{
					const u32 w = g_fetch32(k.pc + 4 * j), g = decode(w);
					if (g >= GOP_INVALID)
						continue;
					const defuse d = ud(g, w);
					seen(k.pc + 4 * j, m & (d.use.fps0 | d.use.fps1));
					m &= ~(d.def.fps0 | d.def.fps1);
				}
				bool ret = (k.fl & AB_RET) != 0;
				if (k.site != AOT_NONE)
				{
					const aot_site& s = p.site[k.site];
					const bool is = !aot_hle_all(p, s);
					aot_seff e;
					const bool ok = aot_site_eff(p, s, &e);
					u32 x = 0, y = 0;
					for (u32 t = 0; t < s.nt && is; t++)
					{
						const left& q = L[p.tgt[s.t0 + t]];
						if (const aot_fact& c = p.fn[p.tgt[s.t0 + t]].fa; c.ok && !c.keeps)
							x |= (u32)(c.in.m[S_PS0 >> 6] >> (S_PS0 & 63)) | (u32)c.in.m[S_PS1 >> 6];
						for (u32 r = 14; r < 32; r++)
							if ((q.m & ~y) >> r & 1)
								me.from[r] = q.from[r];
						y |= q.m;
					}
					seen(k.pc + 4 * k.ng - 4, m & x);
					const u32 d = ok && !s.cond ? (u32)(e.def.m[S_PS0 >> 6] >> (S_PS0 & 63)) : 0;
					m = (m & ~d) | y;
					ret |= s.kind == LE_TAIL || s.kind == LE_ITAIL;
				}
				me.m |= ret ? m & ~FP[i].sv : 0;
				const auto to = [&](u32 t) {
					if (t != AOT_NONE && (m & ~in[t]))
						in[t] |= m, ch = true;
				};
				to(k.taken);
				to(k.fall);
				for (u32 j = 0; k.jt != AOT_NONE && j < p.jt[k.jt].nt; j++)
					to(p.tgt[p.jt[k.jt].t0 + j]);
			}
		}
		return me.m != was;
	};
	for (bool ch = true; ch;)
	{
		ch = false;
		for (u32 o = 0; o < p.order.n; o++)
			ch |= flow(p.order[o], false);
	}
	for (u32 i = 0; i < p.nbase; i++)
		flow(i, true);
	av_free(L);
	av_free(in);
	return n;
}
static u32 obs_sib;//obs_out goes by them
void aot_live_down(aot_prog& p)
{
	const u32 n = p.fn.n;
	u8* todo = (u8*)malloc(n + 1);
	verify(todo != 0);
	memset(todo, 1, n + 1);
	own_facts(p);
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
		//(nobody knows who calls , but that what they keep there is theirs , and that a result is made by who returns it)
		const bool rl = !callers_known(p, p.fn[i]) && (by_rule(p, p.fn[i]) || p.fn[i].pc == p.entry);
		if (rl || (p.fn[i].fl & AFN_CTXSW))
		{
			if (p.cfg->assume & AA_ABI_FPRS)
				ss_andn(s.own_out, fprs(FP_OWN));
			if (rl && (p.cfg->assume & AA_RESULT_LAST))
			{
				sset r = res_set(15);
				ss_andn(r, s.made);
				ss_andn(s.own_out, r);
			}
		}
	}
	//(a copy whose callers nobody knows : who leaves it goes on in the generic one , back to them)
	for (u32 i = 0; i < n && p.nbase; i++)
		if (const u32 b = p.fn[i].base; b != i)
			ss_or(p.fn[b].sum.live_out, p.fn[i].sum.live_out), ss_or(p.fn[b].sum.own_out, p.fn[i].sum.own_out);
	p.obs_out = ss_none();
	obs_sib = 0;
	p.obs_own = ss_none();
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
			sib = 0;
			solve(p, i, f.sum.live_out, f.sum.own_out);
			p.fn[i].sum.assumed |= sib;
			for (u32 b = 0; b < f.nb; b++)
			{
				const u32 si = p.blk[f.b0 + b].site;
				if (si == AOT_NONE || (p.blk[f.b0 + b].fl & (AB_DEAD | AB_NO)))
					continue;
				sset a, ao = ss_none();
				out_of(p, f, b, f.sum.live_out, &a);
				if (p.cfg->assume & AA_OWN)
					out_of(p, f, b, f.sum.own_out, &ao, true);
				const aot_site& s = p.site[si];
				//(.. less is asked of who is called : by it , here or further up)
				u32 by = 0;
				if (const u32 m = f.sum.assumed & (AA_SIBLING_PRIVATE | AA_RESULT_LAST))
				{
					aot_seff e;
					aot_site_eff(p, s, &e);
					sset x = aot_site_priv(p, s, e);
					ss_andn(x, a);
					by = s.kind == LE_TAIL || s.kind == LE_ITAIL ? m : priv_by(x) & m;
					obs_sib |= s.all ? 0 : by;
				}
				const aot_cfn* c = s.all ? 0 : aot_config_fn(*p.cfg, f.pc);
				if (!s.all && (s.kind == LE_IND || s.kind == LE_ITAIL) && !(c && (c->fl & (ACF_GIVEN | ACF_CARRY))))
				{
					const sset was = p.obs_out, wo = p.obs_own;
					ss_or(p.obs_out, a);
					ss_or(p.obs_own, ao);
					for (u32 k = 0; k < n && (!ss_eq(was, p.obs_out) || !ss_eq(wo, p.obs_own)); k++)
						if (by_rule(p, p.fn[k]) == AA_OBSERVED)
						{
							ss_or(p.fn[k].sum.live_out, p.obs_out);
							ss_or(p.fn[k].sum.own_out, p.obs_own);
							todo[k] = 1;
							if (p.nbase)
								ss_or(p.fn[p.fn[k].base].sum.live_out, p.obs_out), ss_or(p.fn[p.fn[k].base].sum.own_out, p.obs_own), todo[p.fn[k].base] = 1;
							ch = true;
						}
				}
				for (u32 k = 0; k < s.nt; k++)
				{
					aot_fn& c = p.fn[p.tgt[s.t0 + k]];
					const sset was = c.sum.live_out, wo = c.sum.own_out;
					const u32 as = c.sum.assumed;
					ss_or(c.sum.live_out, a);
					//(who saves them has his own there , if it isn't the callee itself that writes them)
					sset q = ao;
					ss_andn(q, fprs(FP[i].sv & ~FP[p.tgt[s.t0 + k]].wr));
					ss_or(c.sum.own_out, q);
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
	own_cut(p);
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
	//(once more now that it is known what each leaves that somebody reads . the way down last : the saves' ASV_NEED is by it)
	if (rule(p, ANP_HALVES) && (as & base) == base && p.fn.n && p.fn[0].fa.ins)
	{
		again_ = true;
		aot_live_ups(p);
		again_ = false;
		aot_live_down(p);
	}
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
			s.assumed |= base | u | AA_CONTEXT_PRIVATE | (u == AA_OBSERVED ? obs_sib : 0u);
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
