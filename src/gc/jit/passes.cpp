//cheap passes (see passes.h)
#include "passes.h"
#include "ssa.h"
#include "irint.h"
#if NGC_AOT
#include "lift.h"
#endif
#include "gc/gekko/mtag.h"
#if NGC_AOT
#include "gc/gekko/spr.h"
#undef spr
#undef lr
#undef ctr
#endif

bool gdead_strict;
bool ctrack_seed = true;
pass_stats pass_st;

static void pass_env()
{
	static bool done;
	if (done)
		return;
	done = true;
	const char* v = getenv("NGC_JIT_STRICTFLAGS");
	if (v && *v && *v != '0')
		gdead_strict = true;
	v = getenv("NGC_JIT_NOSEED");
	if (v && *v && *v != '0')
		ctrack_seed = false;
}

//---- P_gdead ----
//the flags d15 is about : cr , xer ca/ov/so , fpscr
#define GD_FLAGS (0xFFFFFFFFull | ((u64)(gisa::XS_CA | gisa::XS_OV | gisa::XS_SO | gisa::XS_FPSCR) << 32))
#define GD_ALL (~0ull)
#define GD_RC0 0xF0000000u//cr0 , crbits order (bit 31-n is cr bit n)
#define GD_RC1 0x0F000000u

static u64 rs64(const gisa::regset& r)
{
	return (u64)r.crbits | ((u64)r.xs << 32);
}

#if NGC_AOT
//---- whole functions ---- how a block of one ends , when a call , a return or an op the function goes on after does it .
//what is live there comes from the effect records (lift.h lift_env , the lifter asks the same)
enum : u8
{
	GE_NONE,//none of these : the cfg says
	GE_ALL,//whoever runs then may read all of it
	GE_SET,//what is in l
	GE_FALL//and what is live into the fall through
};
struct gd_end
{
	sset l, d;//d : GE_FALL , what is written on the way there
	u8 k;
};
static gd_end gde[NIR_MAXB];
static bool gd_ask(u32 kind, u32 site, u32 to, ir_eff& e)
{
	memset(&e, 0, sizeof(e));
	e.fl = EF_UNK;
	const bool ok = lift_fenv && lift_fenv->eff(lift_fenv->u, kind, site, to, &e);
	return (ok || kind != LE_ITAIL) && !(e.fl & EF_UNK);
}
static gd_end gd_end_of(const nfn& f, const irb& x)
{
	gd_end r = { ss_none(), ss_none(), GE_NONE };
	if (!(x.fl & BF_FN) || !x.seq_len)
		return r;
	const u32 id = f.seq[x.seq_beg + x.seq_len - 1], g = f.n[id].op, w = f.aux[id];
	if (!gisa::ends_block(g, w))
		return r;
	r.k = GE_ALL;
	const bool imm = g == gisa::GOP_bx || g == gisa::GOP_bcx, lk = w & 1;
	if (!imm && g != gisa::GOP_bclrx && g != gisa::GOP_bcctrx)
		return r;
	const bool cond = g != gisa::GOP_bx && (w >> 21 & 0x14) != 0x14;
	//(an inlined call , the way back from one)
	if ((x.fl & BF_INL) || (g == gisa::GOP_bclrx && x.succ[0] != NIR_NOBLK))
	{
		r.k = GE_NONE;
		return r;
	}
	if (!lk && g != gisa::GOP_bclrx && x.succ[0] != NIR_NOBLK)
	{
		//a branch inside , a jump table . (not taken it may run out of the function : an exit)
		if (g != gisa::GOP_bcx || !cond || x.succ[1] != NIR_NOBLK)
			r.k = GE_NONE;
		return r;
	}
	const u32 pc = f.g[f.gidx[id]].gpc, to = imm ? rgn_br_target(g, w, pc) : 0;
	if (!lk && g == gisa::GOP_bcx && !x.tpc)
		return r;
	bool back = lk, noret = false;
	sset def = ss_none();
	if (lk || g != gisa::GOP_bclrx)
	{
		ir_eff e;
		if (!gd_ask(lk ? imm ? LE_CALL : LE_IND : imm ? LE_TAIL
		                                              : LE_ITAIL,
		            pc, to, e))
			return r;
		noret = (e.fl & EF_NORET) != 0;
		r.l = e.in;
		def = e.def;
		back &= !noret;
	}
	if (!lk && !noret)
	{
		ir_eff e;
		if (!gd_ask(LE_RET, pc, 0, e))
			return r;
		ss_andn(e.in, def);
		ss_or(r.l, e.in);
	}
	r.k = back || cond ? GE_FALL : GE_SET;
	r.d = back && !cond ? def : ss_none();
	if (r.k == GE_FALL && x.succ[1] == NIR_NOBLK)
		r.k = GE_ALL;
	return r;
}
static void gd_ends(const nfn& f)
{
	for (u32 b = 0; b < f.nb; b++)
		gde[b] = gd_end_of(f, f.b[b]);
}
static u32 gd_ek(u32 b)
{
	return gde[b].k;
}
//the set as gisa's flag bits , everything that isn't a flag stays live
static u64 gd_bits(const sset& l)
{
	u64 r = GD_ALL;
	for (u32 c = 0; c < 8; c++)
		if (!ss_has(l, S_CR + c))
			r &= ~(0xFull << (28 - 4 * c));
	static const u32 xs[4][2] = { { S_CA, gisa::XS_CA }, { S_OV, gisa::XS_OV }, { S_SO, gisa::XS_SO }, { S_FPSCR, gisa::XS_FPSCR } };
	for (u32 i = 0; i < 4; i++)
		if (!ss_has(l, xs[i][0]))
			r &= ~((u64)xs[i][1] << 32);
	return r;
}
#endif
//live after the G block b : everything if it may leave the region , else its in region succs' live ins
static u64 gd_out(const nfn& f, u32 b, const u64* lin)
{
#if NGC_AOT
	if (gd_ek(b) == GE_ALL)
		return GD_ALL;
	if (gd_ek(b))
		return gd_bits(gde[b].l) | (gdead_strict ? GD_FLAGS : 0) | (gd_ek(b) == GE_FALL ? lin[f.b[b].succ[1]] & ~(gd_bits(gde[b].d) & GD_FLAGS) : 0);
#endif
	//(b . : as gd_regs)
	if (f.b[b].succ[0] == b && f.b[b].succ[1] == NIR_NOBLK)
		return ~0ull;
	const irb& x = f.b[b];
	bool ex = (x.fl & BF_OUT) || (!x.tpc && !x.fpc) || (x.tpc && x.succ[0] == NIR_NOBLK) || (x.fpc && x.succ[1] == NIR_NOBLK);
	if (ex)
		return GD_ALL;
	u64 o = 0;
	for (u32 s = 0; s < 2; s++)
		if (x.succ[s] != NIR_NOBLK)
			o |= lin[x.succ[s]] | (gdead_strict ? GD_FLAGS : 0);
	return o;
}

//the exceptions an insn may raise . a whole function runs in the mode it is made for (else it leaves , chk_npc) : what depends
//on that is known , and so are the sprs (each mflr / mtlr would have everything live)
#if NGC_AOT
static u8 gd_traps_fn(u32 mtag, u32 gop, u32 w)
{
	u8 tr = gisa::desc(gop).trap;
	const u32 fl = gisa::desc(gop).flags;
	if (jit_fp_fast && (tr & gisa::TR_FPU))
		tr &= ~(gisa::TR_FPE | gisa::TR_ALIGN);
	if (mtag & MT_FP)
		tr &= ~gisa::TR_FPU;
	if ((mtag & MT_FPX0) && (fl & gisa::F_FPSCR))
		tr &= ~gisa::TR_FPE;
	if (!(mtag & MT_PR))
		tr &= ~gisa::TR_PRIV;
	if ((fl & gisa::F_PS) && (mtag & MT_PSE) && ((mtag & MT_LSQE) || !gisa::desc(gop).mem))
		tr &= ~gisa::TR_PROG;
	if (fl & gisa::F_SPR)
	{
		const u32 n = gisa::spr_num(w);
		if (n == SPR_XER || n == SPR_LR || n == SPR_CTR)
			tr = 0;
		else if ((n >= SPR_GQR0 && n <= SPR_DMAL) || n == SPR_SRR0 || n == SPR_SRR1 || (n >= SPR_SPRG0 && n <= SPR_SPRG3))
			tr &= ~gisa::TR_PROG;
	}
	return tr;
}
#endif
static INLINE u8 gd_traps(const nfn& f, u32 gop, u32 w)
{
#if NGC_AOT
	if ((f.props & P_FN) && !gdead_strict)
		return gd_traps_fn(f.mtag, gop, w);
#endif
	return gisa::desc(gop).trap;
}
//.. a handler may look at any register then
static bool gd_handler(u32 gop, u8 tr)
{
	//(no alignment exceptions in translated code w/ --fp fast)
	if (jit_fp_fast && tr != 0xFF && (tr & gisa::TR_FPU))
		tr &= ~(gisa::TR_FPU | gisa::TR_FPE | gisa::TR_ALIGN);
	return tr && !(jit_fp_fast && (gop == gisa::GOP_lmw || gop == gisa::GOP_stmw));
}
#if NGC_AOT
bool gd_reads_all(u32 mtag, u32 gop, u32 w)
{
	return gd_handler(gop, gop < gisa::GOP_INVALID ? gd_traps_fn(mtag, gop, w) : (u8)0xFF);
}
#endif

//one insn backward : live before it . a trap the handler continues from sees what it reads , strict : every flag
static u64 gd_step(const nfn& f, u32 gop, u32 w, u64 live, u64* dead)
{
	if (gop >= gisa::GOP_INVALID)
	{
		*dead = 0;
		return GD_ALL;
	}
	gisa::defuse du = gisa::ud(gop, w);
	u64 use = rs64(du.use), def = rs64(du.def);
	*dead = def & ~live;
	live = use | (live & ~def);
	u8 tr = gd_traps(f, gop, w);
	//--fp fast : no fp exceptions , no alignment ones but the interpreter's , their handlers may see dead flags (fp unavailable : the block's mode says it is)
	if (jit_fp_fast && !gdead_strict && (tr & gisa::TR_FPU))
		tr &= ~(gisa::TR_FPU | gisa::TR_FPE | gisa::TR_ALIGN);
	//program / sc : the handler is where it goes , all of it is live . the others : the handler sees the saved flags
	//(exceptions are exact , the interpreter is the oracle , only event heads get d15)
	if (tr & (gisa::TR_PROG | gisa::TR_SC))
		live = GD_ALL;
	else if (tr)
		live |= GD_FLAGS;
	return live;
}

//slots live into the block whose first insn is g : what runs on from an event there may read them (it needn't be this region)
static u64 gd_head[NIR_MAXG][2];
const u64* gd_live(u32 gi)
{
	return gd_head[gi];
}
#if NGC_AOT
static u64 gd_tail[NIR_MAXG][2];
const u64* gd_after(u32 gi)
{
	return gd_tail[gi];
}
//(after gd_head is done)
static void gd_tails(const nfn& f)
{
	for (u32 b = 0; b < f.nb; b++)
	{
		const irb& x = f.b[b];
		if (!x.seq_len)
			continue;
		const u32 gi = f.gidx[f.seq[blk_lim(f, b) - 1]], t = x.succ[1];
		const u32 h = gd_ek(b) == GE_FALL && f.b[t].seq_len ? f.gidx[f.seq[blk_beg(f, t)]] : (u32)NIR_NOGI;
		for (u32 k = 0; k < 2 && gi < NIR_MAXG; k++)
			gd_tail[gi][k] = h < NIR_MAXG ? gd_head[h][k] : gd_ek(b) == GE_ALL ? ~0ull
			                                                                   : 0;
	}
}
#endif
//the flag slots , from S_CR on
static u32 gd_slots(u64 live)
{
	u32 m = 0;
	for (u32 c = 0; c < 8; c++)
		m |= (u32)(((live >> (28 - 4 * c)) & 15) != 0) << c;
	u32 xs = (u32)(live >> 32);
	return m | (u32)((xs & gisa::XS_CA) != 0) << (S_CA - S_CR) | (u32)((xs & gisa::XS_OV) != 0) << (S_OV - S_CR) | (u32)((xs & gisa::XS_SO) != 0) << (S_SO - S_CR);
}

//the registers , the same way : gprs | ps0 << 32 , ps1 | lr ctr where their slots are
#define GD_LRCTR ((1ull << (S_LR - 64)) | (1ull << (S_CTR - 64)))
static u64 gd_xs(u32 xs)
{
	return (u64)((xs & gisa::XS_LR) != 0) << (S_LR - 64) | (u64)((xs & gisa::XS_CTR) != 0) << (S_CTR - 64);
}
static void gd_rstep(const nfn& f, u32 gop, u32 w, u64* l)
{
	if (gd_handler(gop, gop < gisa::GOP_INVALID ? gd_traps(f, gop, w) : (u8)0xFF))
	{
		l[0] = l[1] = ~0ull;
		return;
	}
#if NGC_AOT
	//(a nop , a save that is gone : r0 is as it is . the jit goes by the table)
	if ((f.props & P_FN) && w == 0x60000000)
		return;
#endif
	gisa::defuse d = gisa::ud(gop, w);
	//(w/ enabled exceptions they may keep frD)
	if (d.fpx0 && !(f.mtag & MT_FPX0))
		d.def.fps0 = d.def.fps1 = 0;
#if NGC_AOT
	if ((f.props & P_FN) && lift_fenv && lift_fenv->half)
	{
		const u32 v[2] = { (u32)(l[0] >> 32), (u32)l[1] };
		u32 q[2] = { d.use.fps0, d.use.fps1 };
		lift_fenv->half(lift_fenv->u, gop, w, v, q);
		d.use.fps0 = q[0];
		d.use.fps1 = q[1];
	}
#endif
	l[0] = d.use.gprs | (u64)d.use.fps0 << 32 | (l[0] & ~(d.def.gprs | (u64)d.def.fps0 << 32));
	l[1] = d.use.fps1 | gd_xs(d.use.xs) | (l[1] & ~(d.def.fps1 | gd_xs(d.def.xs)));
}
static void gd_regs(const nfn& f)
{
	static u64 in[NIR_MAXB][2];
	memset(in, 0, f.nb * sizeof(in[0]));
	for (bool chg = true; chg;)
	{
		chg = false;
		for (u32 b = f.nb; b-- > 0;)
		{
			u64 l[2] = { ~0ull, ~0ull };
			const irb& x = f.b[b];
			//(b . : the end of a program , or a hang , whoever looks at it wants all of them)
			const bool self = x.succ[0] == b && x.succ[1] == NIR_NOBLK;
#if NGC_AOT
			if (gd_ek(b))
			{
				if (gd_ek(b) != GE_ALL)
					for (u32 k = 0; k < 2; k++)
						l[k] = gde[b].l.m[k] | (gd_ek(b) == GE_FALL ? in[x.succ[1]][k] & ~gde[b].d.m[k] : 0);
			}
			else
#endif
			if (!(self || (x.fl & BF_OUT) || (!x.tpc && !x.fpc) || (x.tpc && x.succ[0] == NIR_NOBLK) || (x.fpc && x.succ[1] == NIR_NOBLK)))
			{
				l[0] = l[1] = 0;
				for (u32 s = 0; s < 2; s++)
					for (u32 k = 0; k < 2 && x.succ[s] != NIR_NOBLK; k++)
						l[k] |= in[x.succ[s]][k];
			}
			for (u32 i = blk_lim(f, b); i-- > blk_beg(f, b);)
				gd_rstep(f, f.n[f.seq[i]].op, f.aux[f.seq[i]], l);
			if (l[0] != in[b][0] || l[1] != in[b][1])
			{
				in[b][0] = l[0];
				in[b][1] = l[1];
				chg = true;
			}
			u32 g = x.seq_len ? f.gidx[f.seq[blk_beg(f, b)]] : NIR_NOGI;
			if (g < NIR_MAXG)
			{
				gd_head[g][0] = l[0];
				gd_head[g][1] = (l[1] & (0xFFFFFFFFull | GD_LRCTR)) | ~(0xFFFFFFFFull | GD_LRCTR | 0x7FFull << (S_CR - 64));
			}
		}
	}
}

static void gdead_run(nfn& f, const jit_profile& p)
{
	pass_env();
	static u64 lin[NIR_MAXB];
#if NGC_AOT
	gd_ends(f);
#endif
	if (p.pins)
		gd_regs(f);
	for (u32 b = 0; b < f.nb; b++)
		lin[b] = 0;
	//small fixpoint , blocks backward
	for (bool chg = true; chg;)
	{
		chg = false;
		for (u32 b = f.nb; b-- > 0;)
		{
			u64 live = gd_out(f, b, lin), d;
			for (u32 i = blk_lim(f, b); i-- > blk_beg(f, b);)
			{
				u32 id = f.seq[i];
				live = gd_step(f, f.n[id].op, f.aux[id], live, &d);
			}
			if (live != lin[b])
			{
				lin[b] = live;
				chg = true;
			}
		}
	}
	for (u32 b = 0; b < f.nb; b++)
	{
		u64 live = gd_out(f, b, lin);
		for (u32 i = blk_lim(f, b); i-- > blk_beg(f, b);)
		{
			u32 id = f.seq[i];
			irn& n = f.n[id];
			u32 w = f.aux[id];
			u64 d;
			live = gd_step(f, n.op, w, live, &d);
			f.dead[id] = d;
			n.fl &= ~(NF_NORC | NF_NOCA | NF_NOOV);
			if (n.op >= gisa::GOP_INVALID)
				continue;
			gisa::defuse du = gisa::ud(n.op, w);
			u64 def = rs64(du.def);
			const gisa::op_desc& ds = gisa::desc(n.op);
			if (((ds.flags & gisa::F_RC) && (w & 1)) || (ds.flags & gisa::F_WCR0))
			{
				u64 m = (ds.flags & gisa::F_FPU) ? GD_RC1 : GD_RC0;
				if ((def & m) == m && (d & m) == m)
				{
					n.fl |= NF_NORC;
					pass_st.gdead_rc++;
				}
			}
			u64 ca = (u64)gisa::XS_CA << 32, ov = (u64)gisa::XS_OV << 32, so = (u64)gisa::XS_SO << 32;
			if ((def & ca) && (d & ca))
			{
				n.fl |= NF_NOCA;
				pass_st.gdead_ca++;
			}
			if ((def & ov) && (d & ov) && (!(def & so) || (d & so)))
			{
				n.fl |= NF_NOOV;
				pass_st.gdead_ov++;
			}
		}
		if (p.pins && f.b[b].seq_len && f.gidx[f.seq[blk_beg(f, b)]] < NIR_MAXG)
			gd_head[f.gidx[f.seq[blk_beg(f, b)]]][1] |= (u64)gd_slots(live) << (S_CR - 64);
	}
#if NGC_AOT
	if (p.pins)
		gd_tails(f);
#endif
}

//---- P_ctrack ----
#define CT_SEEDS 3
struct ct_seed
{
	u16 ld, k, slot, hits;
	u64 v;
};
struct ct_st
{
	u64 kv[NIR_MAXN][2];
	opnd rp[NIR_MAXN];//copy propagation : the node is this operand
	u8 kn[NIR_MAXN];//bit r : result r is known (kv)
	u8 ccbr[NIR_MAXN];//cbr w/ a known condition : 1 + taken
	u16 opred[NIR_MAXPRED];//the cfg before the pass (phi operand order)
	u16 oofs[NIR_MAXB], onp[NIR_MAXB];
	ct_seed sd[CT_SEEDS];
	u32 nsd;
};
static_assert(sizeof(ct_st) <= NIR_SCRATCH, "ctrack state fits the scratch");

//pcs whose entry guards keep failing : compiled w/o seeds
#define GF_N 256
#define NS_N 1024
static u32 gf_pc[GF_N];
static u8 gf_cnt[GF_N];
static u32 ns_pc[NS_N];
static u32 ns_n;

static bool noseed(u32 pc)
{
	for (u32 i = 0; i < ns_n; i++)
		if (ns_pc[i] == pc)
			return true;
	return false;
}

bool ctrack_guard_failed(u32 pc)
{
	u32 h = (pc >> 2) & (GF_N - 1);
	if (gf_pc[h] != pc)
	{
		gf_pc[h] = pc;
		gf_cnt[h] = 0;
	}
	if (++gf_cnt[h] < GUARD_MAXFAIL)
		return false;
	gf_cnt[h] = 0;
	if (ns_n < NS_N)
		ns_pc[ns_n++] = pc;
	else
		ctrack_seed = false;
	return true;
}

static opnd crep(const ct_st& c, opnd o)
{
	for (u32 n = 0; okind(o) == K_VAL && !val_res(o) && c.rp[val_id(o)] && n < NIR_MAXN; n++)
		o = c.rp[val_id(o)];
	return o;
}

static bool kget(const ct_st& c, const nfn& f, opnd o, u32 ty, u64* v)
{
	switch (okind(o))
	{
	case K_IMM:
		*v = ty_mask(ty, (u64)(s64)imm_val(o));
		return true;
	case K_POOL:
		*v = ty_mask(ty, f.pool[pool_idx(o)]);
		return true;
	case K_VAL:
		if (!((c.kn[val_id(o)] >> val_res(o)) & 1))
			return false;
		*v = ty_mask(ty, c.kv[val_id(o)][val_res(o)]);
		return true;
	}
	return false;
}

static bool int_ty(u32 ty)
{
	return (ty >= T_I1 && ty <= T_I64) || ty == T_CR4;
}

//v of type ty as an imm operand
static bool as_imm(u32 ty, u64 v, opnd* o)
{
	if (!int_ty(ty))
		return false;
	s64 sv = ty == T_I64 ? (s64)v : (s64)(s32)(u32)v;
	if (!imm_fits(sv) || ty_mask(ty, (u64)sv) != v)
		return false;
	*o = mk_imm((s32)sv);
	return true;
}

//the preheader the ssa module made : no gblk , live in loads , br
static bool is_pre(const nfn& f)
{
	if (!(f.props & P_SSA) || f.nb < 2 || (f.b[0].fl & BF_GHEAD))
		return false;
	for (u32 i = blk_beg(f, 0); i < blk_lim(f, 0); i++)
	{
		u32 op = f.n[f.seq[i]].op;
		if (op != OP_ld_slot && op != OP_br)
			return false;
	}
	return true;
}

static void ct_eval(ct_st& c, nfn& f, u32 id)
{
	irn& n = f.n[id];
	const op_info& o = kOps[n.op];
	u64 v;
	switch (n.op)
	{
	case OP_copy: {
		opnd a = crep(c, n.a[0]);
		u32 k = okind(a);
		if (k == K_VAL || k == K_IMM || k == K_POOL)
		{
			c.rp[id] = a;
			pass_st.copies++;
		}
		return;
	}
	case OP_select: {
		opnd a1 = crep(c, n.a[1]), a2 = crep(c, n.a[2]);
		if (kget(c, f, crep(c, n.a[0]), T_I1, &v))
			c.rp[id] = v ? a1 : a2;
		else if (a1 == a2)
			c.rp[id] = a1;
		if (c.rp[id])
		{
			pass_st.copies++;
			return;
		}
		break;
	}
	case OP_phi: {
		if (okind(n.a[0]) != K_POOL)
			return;
		u32 l = pool_idx(n.a[0]);
		opnd self = mk_val(id, 0), same = 0;
		for (u32 j = 0; j < list_len(f, l); j++)
		{
			opnd a = crep(c, list_at(f, l, j));
			if (a == self || a == same)
				continue;
			if (same)
				return;
			same = a;
		}
		if (same && okind(same) != K_SLOT)
		{
			c.rp[id] = same;
			pass_st.copies++;
		}
		return;
	}
	case OP_cbr:
		if (kget(c, f, crep(c, n.a[0]), T_I1, &v))
		{
			c.ccbr[id] = (u8)(1 + (v & 1));
			pass_st.cbr++;
		}
		return;
	}
	if (!(o.fl & OF_PURE) || !o.eval || !o.nr)
		return;
	u64 a[3] = { 0, 0, 0 };
	for (u32 j = 0; j < o.na; j++)
	{
		u32 ty = o.at[j] == T_ANY ? n.ty : o.at[j];
		if (n.a[j] == 0)
			continue;
		if (!kget(c, f, crep(c, n.a[j]), ty, &a[j]))
			return;
	}
	u64 r[2] = { 0, 0 };
	o.eval(r, a, f.aux[id]);
	c.kv[id][0] = ty_mask(res_ty(n, 0), r[0]);
	c.kv[id][1] = ty_mask(res_ty(n, 1), r[1]);
	c.kn[id] = o.nr > 1 ? 3 : 1;
	if (n.op != OP_const)
		pass_st.folded++;
}

//operand o (an AK_VAL use of type ty) after propagation
static opnd ct_use(ct_st& c, const nfn& f, opnd o, u32 ty)
{
	if (okind(o) != K_VAL)
		return o;
	o = crep(c, o);
	u64 v;
	opnd m;
	if (okind(o) == K_VAL && kget(c, f, o, ty, &v) && as_imm(ty, v, &m))
		return m;
	return o;
}

static void ct_rewrite(ct_st& c, nfn& f, u32 id)
{
	irn& n = f.n[id];
	const op_info& o = kOps[n.op];
	for (u32 j = 0; j < o.na; j++)
	{
		u32 ak = o.ak[j] & ~AK_OPT;
		u32 ty = (o.at[j] == T_ANY || ak == AK_LIST) ? n.ty : o.at[j];
		if (ak == AK_LIST && okind(n.a[j]) == K_POOL)
		{
			u32 l = pool_idx(n.a[j]);
			for (u32 k = 0; k < list_len(f, l); k++)
				f.pool[l + 1 + k] = ct_use(c, f, list_at(f, l, k), ty);
		}
		else if (ak == AK_VAL)
			n.a[j] = ct_use(c, f, n.a[j], ty);
	}
	//known single result pure node -> const (its users took an imm if they could)
	if ((o.fl & OF_PURE) && o.nr == 1 && (c.kn[id] & 1) && n.op != OP_const && (int_ty(n.ty) || n.ty == T_F64 || n.ty == T_F32))
	{
		u64 v = c.kv[id][0];
		n.op = OP_const;
		n.a[1] = n.a[2] = 0;
		if (v >> 32)
		{
			n.a[0] = mk_pool(nir_pool(f, v));
			f.aux[id] = 0;
		}
		else
		{
			n.a[0] = 0;
			f.aux[id] = (u32)v;
		}
	}
	if (n.op == OP_cbr && c.ccbr[id])
	{
		opnd t = c.ccbr[id] == 2 ? n.a[1] : n.a[2];
		n.op = OP_br;
		n.a[0] = t;
		n.a[1] = n.a[2] = 0;
	}
}

//entry guards for the seeds the region used , at the end of the preheader (b0) : a cbr to an EK_PRECOND exit
static void ct_guards(ct_st& c, nfn& f, u16 term)
{
	opnd ok = 0;
	for (u32 s = 0; s < c.nsd; s++)
	{
		ct_seed& x = c.sd[s];
		if (!x.hits)
			continue;
		pass_st.seeds++;
		nb_keep(f, x.k);
		opnd g;
		if (x.slot == S_SO)
			g = mk_val(nb_add(f, OP_select, T_I1, mk_val(x.ld, 0), mk_imm(0), mk_imm(1), 0, NIR_NOGI), 0);
		else
		{
			opnd k;
			if (!as_imm(T_I32, x.v, &k))
				k = mk_val(x.k, 0);
			g = mk_val(nb_add(f, OP_cmpeq, T_I1, mk_val(x.ld, 0), k, 0, 0, NIR_NOGI), 0);
		}
		ok = ok ? mk_val(nb_add(f, OP_select, T_I1, ok, g, mk_imm(0), 0, NIR_NOGI), 0) : g;
	}
	const irn& t = f.n[term];
	if (!ok || t.op != OP_br)
	{
		nb_keep(f, term);
		return;
	}
	pass_st.guards++;
	u16 cur = nb_cur(f);
	u16 x = nir_blk(f, 0);
	if (f.oflow)
		return;
	f.b[x].fl = BF_EXIT;
	nb_add(f, OP_cbr, T_NONE, ok, t.a[0], mk_blk(x), 0, NIR_NOGI);
	nb_at(f, x);
	nb_add(f, OP_exit, T_NONE, mk_imm(EK_PRECOND), 0, 0, f.pc0, NIR_NOGI);
	nb_at(f, cur);
}

//phis of loops in loops that only see one value and each other (nothing writes the slot in there) are that value .
//lat : 0 nothing seen , the one value , the phi itself (several)
static void ct_phis(ct_st& c, nfn& f)
{
	static opnd lat[NIR_MAXN];
	memset(lat, 0, f.nn * sizeof(lat[0]));
	for (bool chg = true; chg;)
	{
		chg = false;
		for (u32 r = 0; r < f.nrpo; r++)
		{
			u32 b = f.rpo[r];
			for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
			{
				u32 id = f.seq[i];
				const irn& n = f.n[id];
				if (n.op != OP_phi)
					break;
				opnd self = mk_val(id, 0), m = lat[id];
				if (okind(n.a[0]) != K_POOL || m == self)
					continue;
				u32 l = pool_idx(n.a[0]);
				for (u32 j = 0; j < list_len(f, l) && m != self; j++)
				{
					opnd a = list_at(f, l, j);
					if (okind(a) == K_VAL && f.n[val_id(a)].op == OP_phi)
						a = lat[val_id(a)];
					if (okind(a) == K_SLOT)
						a = self;
					if (a && a != m)
						m = m ? self : a;
				}
				if (m != lat[id])
				{
					lat[id] = m;
					chg = true;
				}
			}
		}
	}
	for (u32 i = 0; i < f.nseq; i++)
	{
		u32 id = f.seq[i];
		if (f.n[id].op == OP_phi && lat[id] && lat[id] != mk_val(id, 0))
		{
			c.rp[id] = lat[id];
			pass_st.copies++;
		}
	}
}

static void ctrack_run(nfn& f, const jit_profile& p)
{
	pass_env();
	ct_st& c = *(ct_st*)nir_scratch(f);
	memset(c.rp, 0, f.maxn * sizeof(c.rp[0]));
	memset(c.kn, 0, f.maxn * sizeof(c.kn[0]));
	memset(c.ccbr, 0, f.maxn * sizeof(c.ccbr[0]));
	c.nsd = 0;
	cfg_build(f);
	if (f.oflow)
		return;
	memcpy(c.opred, f.pred, f.npred * sizeof(u16));
	for (u32 b = 0; b < f.nb; b++)
	{
		c.oofs[b] = f.b[b].pred_ofs;
		c.onp[b] = f.b[b].npred;
	}
	ct_phis(c, f);
	//seeds , the live in loads of r2 , r13 , so (so only when 0)
	//(not a whole function : nothing runs , the values are nobody's)
	if (ctrack_seed && !(f.props & P_FN) && is_pre(f) && !noseed(f.pc0))
		for (u32 i = blk_beg(f, 0); i < blk_lim(f, 0) && c.nsd < CT_SEEDS; i++)
		{
			u16 id = f.seq[i];
			const irn& n = f.n[id];
			if (n.op != OP_ld_slot)
				continue;
			u32 s = slot_of(n.a[0]);
			if (s != s_gpr(2) && s != s_gpr(13) && s != S_SO)
				continue;
			u64 v = slot_ld(s);
			if (s == S_SO && v)
				continue;
			u16 k = nir_node(f, OP_const, n.ty, 0, 0, 0, (u32)v, NIR_NOGI);
			if (f.oflow)
				return;
			c.kn[k] = 1;
			c.kv[k][0] = v;
			c.rp[id] = mk_val(k, 0);
			ct_seed& x = c.sd[c.nsd++];
			x.ld = id;
			x.k = k;
			x.slot = (u16)s;
			x.hits = 0;
			x.v = v;
		}
	//forward over rpo (pessimistic at back edges)
	for (u32 r = 0; r < f.nrpo; r++)
	{
		u32 b = f.rpo[r];
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
			ct_eval(c, f, f.seq[i]);
	}
	//the seeds used (any use , the rewrite moves them to the constants)
	for (u32 i = 0; i < f.nseq && c.nsd; i++)
	{
		const irn& n = f.n[f.seq[i]];
		const op_info& o = kOps[n.op];
		for (u32 j = 0; j < o.na; j++)
		{
			u32 l = pool_idx(n.a[j]), cnt = 1;
			bool lst = (o.ak[j] & ~AK_OPT) == AK_LIST && okind(n.a[j]) == K_POOL;
			if (lst)
				cnt = list_len(f, l);
			for (u32 k = 0; k < cnt; k++)
			{
				opnd a = lst ? list_at(f, l, k) : n.a[j];
				//(through phis and copies that turned out to be the load)
				for (; okind(a) == K_VAL && !val_res(a); a = c.rp[val_id(a)])
					for (u32 s = 0; s < c.nsd; s++)
						if (c.sd[s].ld == val_id(a))
							c.sd[s].hits++;
			}
		}
	}
	//rewrite , guards
	u32 nb = f.nb;
	nb_begin(f);
	for (u32 b = 0; b < nb && !f.oflow; b++)
	{
		nb_at(f, (u16)b);
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
		{
			u16 id = f.seq[i];
			ct_rewrite(c, f, id);
			if (b == 0 && c.nsd && i == blk_lim(f, b) - 1)
				ct_guards(c, f, id);
			else
				nb_keep(f, id);
		}
	}
	nb_end(f);
	//phis lost the preds of folded cbrs : operands in the new pred order
	cfg_build(f);
	for (u32 b = 0; b < f.nb && b < nb; b++)
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
		{
			irn& n = f.n[f.seq[i]];
			if (n.op != OP_phi || okind(n.a[0]) != K_POOL)
				continue;
			u32 l = pool_idx(n.a[0]);
			if (list_len(f, l) != c.onp[b])
				continue;
			static opnd nv[NIR_MAXPRED];
			u32 np = f.b[b].npred;
			bool same = np == c.onp[b];
			for (u32 j = 0; j < np; j++)
			{
				u16 p = f.pred[f.b[b].pred_ofs + j];
				nv[j] = 0;
				for (u32 q = 0; q < c.onp[b]; q++)
					if (c.opred[c.oofs[b] + q] == p)
						nv[j] = list_at(f, l, q);
				same &= nv[j] == list_at(f, l, j);
			}
			if (!same)
				n.a[0] = mk_pool(nir_list(f, nv, np));
		}
}

//---- P_dce ----
static bool removable(u32 op)
{
	return !(kOps[op].fl & (OF_TERM | OF_EXIT | OF_SYNC | OF_CALL | OF_TIME | OF_MEMR | OF_MEMW | OF_TRAP | OF_SLOTW | OF_SIDE)) && !is_gop(op);
}

static void dce_run(nfn& f, const jit_profile& p)
{
	static u8 live[NIR_MAXN];
	static u16 wl[NIR_MAXN];
	u32 nw = 0;
	memset(live, 0, f.nn);
	for (u32 i = 0; i < f.nseq; i++)
	{
		u16 id = f.seq[i];
		if (!removable(f.n[id].op))
		{
			live[id] = 1;
			wl[nw++] = id;
		}
	}
	while (nw)
	{
		const u32 wid = wl[--nw];
		const irn& n = f.n[wid];
		const op_info& o = kOps[n.op];
		for (u32 j = 0; j < o.na; j++)
		{
			if ((o.ak[j] & ~AK_OPT) == AK_LIST && okind(n.a[j]) == K_POOL)
			{
				u32 l = pool_idx(n.a[j]);
				for (u32 k = 0; k < list_len(f, l); k++)
				{
					opnd a = list_at(f, l, k);
					if (okind(a) == K_VAL && !live[val_id(a)])
					{
						live[val_id(a)] = 1;
						wl[nw++] = (u16)val_id(a);
					}
				}
			}
			else if (okind(n.a[j]) == K_VAL && !live[val_id(n.a[j])])
			{
				live[val_id(n.a[j])] = 1;
				wl[nw++] = (u16)val_id(n.a[j]);
			}
		}
#if NGC_AOT
		const u32 l = f.vmap[wid];
		for (u32 k = 0; l != NIR_NOSMAP && k < list_len(f, l); k++)
		{
			const opnd a = list_at(f, l, k);
			if (okind(a) == K_VAL && !live[val_id(a)])
			{
				live[val_id(a)] = 1;
				wl[nw++] = (u16)val_id(a);
			}
		}
#endif
	}
	u32 nb = f.nb;
	nb_begin(f);
	for (u32 b = 0; b < nb; b++)
	{
		nb_at(f, (u16)b);
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
		{
			u16 id = f.seq[i];
			if (live[id])
				nb_keep(f, id);
			else
				pass_st.dce++;
		}
	}
	nb_end(f);
	nir_count_uses(f);
}

//---- P_join ----
#if NGC_AOT
#define JN_MAXPRED NIR_MAXPRED
#else
#define JN_MAXPRED (NIR_MAXB * NIR_MAXPRED)
#endif
static void join_run(nfn& f, const jit_profile& p)
{
	static u16 to[NIR_MAXB], opred[JN_MAXPRED];
	static u32 oofs[NIR_MAXB];
	static u16 onp[NIR_MAXB], into[NIR_MAXB], osuc[NIR_MAXB][2];
	cfg_build(f);
	if (f.oflow || (u32)f.npred > JN_MAXPRED)
		return;
	u32 nb = f.nb, n = 0;
	for (u32 b = 0; b < nb; b++)
	{
		to[b] = NIR_NOBLK;
		into[b] = (u16)b;
	}
	for (u32 r = 0; r < f.nrpo; r++)
	{
		u32 b = f.rpo[r], t = f.b[b].succ[0];
		if (t == NIR_NOBLK || f.b[b].succ[1] != NIR_NOBLK || t == b || f.b[t].npred != 1 || (!b && !(f.b[0].fl & BF_GHEAD)))
			continue;
		if (f.n[f.seq[blk_lim(f, b) - 1]].op != OP_br || f.n[f.seq[blk_beg(f, t)]].op == OP_phi)
			continue;
		to[b] = (u16)t;
		into[t] = into[b];//(rpo : b has its own already)
		n++;
	}
	if (!n)
		return;
	pass_st.joins += n;
	for (u32 i = 0; i < f.npred; i++)
		opred[i] = into[f.pred[i]];
	for (u32 b = 0; b < nb; b++)
	{
		oofs[b] = f.b[b].pred_ofs;
		onp[b] = (u16)f.b[b].npred;
		osuc[b][0] = f.b[b].succ[0];
		osuc[b][1] = f.b[b].succ[1];
	}
	nb_begin(f);
	for (u32 b = 0; b < nb && !f.oflow; b++)
	{
		nb_at(f, (u16)b);
		if (into[b] != b)
		{
			//nothing leads here any more
			nb_add(f, OP_br, T_NONE, mk_blk(b), 0, 0, 0, NIR_NOGI);
			continue;
		}
		for (u32 t = b; t != NIR_NOBLK; t = to[t])
			for (u32 i = blk_beg(f, t), e = blk_lim(f, t) - (to[t] != NIR_NOBLK); i < e; i++)
				nb_keep(f, f.seq[i]);
	}
	nb_end(f);
	for (u32 b = 0; b < nb; b++)
		if (into[b] == b)
		{
			u32 t = b;
			while (to[t] != NIR_NOBLK)
				t = to[t];
			f.b[b].succ[0] = osuc[t][0];
			f.b[b].succ[1] = osuc[t][1];
		}
	for (u32 b = 0; b < nb; b++)
		if (into[b] != b)
		{
			f.b[b].succ[0] = (u16)b;
			f.b[b].succ[1] = NIR_NOBLK;
		}
	//the phis' operands in the new pred order
	cfg_build(f);
	for (u32 b = 0; b < nb && !f.oflow; b++)
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b) && f.n[f.seq[i]].op == OP_phi; i++)
		{
			irn& x = f.n[f.seq[i]];
			u32 l = pool_idx(x.a[0]), np = f.b[b].npred;
			static opnd nv[NIR_MAXPRED];
			if (okind(x.a[0]) != K_POOL || list_len(f, l) != onp[b] || np != onp[b])
				continue;
			for (u32 j = 0; j < np; j++)
				for (u32 q = 0; q < np; q++)
					if (opred[oofs[b] + q] == f.pred[f.b[b].pred_ofs + j])
						nv[j] = list_at(f, l, q);
			x.a[0] = mk_pool(nir_list(f, nv, np));
		}
}

//---- P_ossa ----
struct os_ld
{
	u16 blk, v, res, ld;
	u16 src;//the slot it is loaded from , OS_SRC_NAME its synthetic name , OS_SRC_CONST made again (an M const)
	u16 nx;//the block's next , OS_NOHL
};
#define OS_NOHL 0xFFFF
#if NGC_AOT
#define OS_MAXHL 60000
#else
#define OS_MAXHL 6000
#endif
#define OS_SRC_NAME 0xFFFF
#define OS_SRC_CONST 0xFFFE
struct os_st
{
	u16 blk[NIR_MAXN];//node -> block
	u16 nm[NIR_MAXN][2];//synthetic name per value (0 : none)
	u16 phinm[NIR_MAXN];//phi -> its name (synthetic phis)
	u16 phil[NIR_MAXN];//phi -> its list (pool) , 0xFFFF not a phi
	os_ld hl[OS_MAXHL];//head loads (block , value)
	u32 nhl;
	u16 hlh[NIR_MAXB], hlt[NIR_MAXB];//a block's head loads , in order
	u32 nnames;
	u16 gpn;//the gather pipe position's , 0 not used : one is live at a time (gc/aot/aot_pipe.cpp)
	opnd in[OS_VB][S_GUEST_END];//per block head : the value each guest slot holds , 0 not reached yet , OS_NONE
};
static_assert(sizeof(os_st) <= NIR_SCRATCH, "ossa state fits the scratch");

static u16 os_name(nfn& f, os_st& o)
{
	if (S_SYN0 + o.nnames >= S_SYN_END || (!nir_big(f) && o.nnames >= NIR_FRAMESYN))
	{
		f.oflow = 1;
		return S_SYN0;
	}
	pass_st.names++;
	return (u16)(S_SYN0 + o.nnames++);
}

#if NGC_AOT
static u16 os_name(nfn& f, os_st& o, u32 id)
{
	const u32 op = f.n[id].op;
	if (op != OP_gp_open && op != OP_gp_chk && op != OP_gp_adv && !(op == OP_phi && f.aux[id] == (SSA_PHI_HOME | S_GP)))
		return os_name(f, o);
	if (!o.gpn)
		o.gpn = os_name(f, o);
	return o.gpn;
}
#else
static u16 os_name(nfn& f, os_st& o, u32)
{
	return os_name(f, o);
}
#endif

//a gather pipe write sees no guest slot
static u32 os_fl(u32 op)
{
	return op == OP_gp_w8 || op == OP_gp_w16 || op == OP_gp_w32 ? kOps[op].fl & ~OF_CALL : kOps[op].fl;
}
//---- what the slots hold (forward over the cfg) ---- the ssa module keeps the context canonical at block boundaries ,
//so a value that is some guest slot's at a block's head needs no name of its own there : it is that slot
void nir_slot_step(const nfn& f, u32 id, opnd* c)
{
	const irn& n = f.n[id];
	if (n.op == OP_ld_slot)
	{
		u32 s = slot_of(n.a[0]);
		if (s < S_GUEST_END && (c[s] == OS_NONE || !c[s]))
			c[s] = mk_val(id, 0);
	}
	else if (n.op == OP_st_slot)
	{
		u32 s = slot_of(n.a[0]);
		if (s < S_GUEST_END)
			c[s] = okind(n.a[1]) == K_VAL ? mk_val(val_id(n.a[1]), val_res(n.a[1])) : (opnd)OS_NONE;
	}
#if NGC_AOT
	//a call of known effects : what it may change , the rest is as before
	else if (const ir_eff* e = nir_known_eff(f, id))
	{
		for (u32 s = 0; s < S_GUEST_END; s++)
			if (ss_has(e->out, s))
				c[s] = OS_NONE;
	}
#endif
	else if ((os_fl(n.op) & (OF_CALL | OF_SLOTW)) && n.op != OP_al4)
		for (u32 s = 0; s < S_GUEST_END; s++)
			c[s] = OS_NONE;
}
void nir_slots(nfn& f, opnd (*in)[S_GUEST_END])
{
	if (f.nb > os_vb(f))
		return;
	memset(in, 0, sizeof(in[0]) * f.nb);
	for (u32 s = 0; s < S_GUEST_END; s++)
		in[0][s] = OS_NONE;
	static opnd c[S_GUEST_END];
	for (bool chg = true; chg;)
	{
		chg = false;
		for (u32 r = 0; r < f.nrpo; r++)
		{
			u32 b = f.rpo[r];
			//the phis are their home slots here
			for (u32 i = blk_beg(f, b); i < blk_lim(f, b) && f.n[f.seq[i]].op == OP_phi; i++)
			{
				u32 h = f.aux[f.seq[i]];
				if ((h & SSA_PHI_HOME) && (h & ~SSA_PHI_HOME) < S_GUEST_END)
					in[b][h & ~SSA_PHI_HOME] = mk_val(f.seq[i], 0);
			}
			memcpy(c, in[b], sizeof(c));
			for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
				nir_slot_step(f, f.seq[i], c);
			for (u32 k = 0; k < 2; k++)
			{
				u32 t = f.b[b].succ[k];
				if (t == NIR_NOBLK)
					continue;
				u64 ph[2] = { 0, 0 };
				for (u32 i = blk_beg(f, t); i < blk_lim(f, t) && f.n[f.seq[i]].op == OP_phi; i++)
				{
					u32 h = f.aux[f.seq[i]] & ~SSA_PHI_HOME;
					if (h < S_GUEST_END)
						ph[h >> 6] |= 1ull << (h & 63);
				}
				for (u32 s = 0; s < S_GUEST_END; s++)
				{
					opnd& x = in[t][s];
					if (((ph[s >> 6] >> (s & 63)) & 1) || x == OS_NONE || x == c[s])
						continue;
					x = x ? (opnd)OS_NONE : c[s];
					chg = true;
				}
			}
		}
	}
}

//value v used in block b : named if it crosses
static void os_use(nfn& f, os_st& o, opnd v, u32 b)
{
	if (okind(v) != K_VAL)
		return;
	u32 d = val_id(v), r = val_res(v);
	if (o.blk[d] == b || o.blk[d] == NIR_NOBLK)
		return;
	for (u32 i = o.hlh[b]; i != OS_NOHL; i = o.hl[i].nx)
		if (o.hl[i].v == d && o.hl[i].res == r)
			return;
	if (o.nhl >= OS_MAXHL)
	{
		f.oflow = 1;
		return;
	}
	u32 src = OS_SRC_NAME;
	if (f.n[d].op == OP_const)
		src = OS_SRC_CONST;
	else if (f.nb <= os_vb(f))
		for (u32 s = 0; s < S_GUEST_END && src == OS_SRC_NAME; s++)
			if (o.in[b][s] == mk_val(d, r) && slot_inf(s).ty == res_ty(f.n[d], r))
				src = s;
	if (src == OS_SRC_NAME && !o.nm[d][r])
		o.nm[d][r] = os_name(f, o, d);
	if (o.hlh[b] == OS_NOHL)
		o.hlh[b] = (u16)o.nhl;
	else
		o.hl[o.hlt[b]].nx = (u16)o.nhl;
	o.hlt[b] = (u16)o.nhl;
	os_ld& x = o.hl[o.nhl++];
	x.nx = OS_NOHL;
	x.blk = (u16)b;
	x.v = (u16)d;
	x.res = (u16)r;
	x.ld = 0xFFFF;
	x.src = (u16)src;
}

static opnd os_get(const os_st& o, opnd v, u32 b)
{
	if (okind(v) != K_VAL || o.blk[val_id(v)] == b)
		return v;
	for (u32 i = o.hlh[b]; i != OS_NOHL; i = o.hl[i].nx)
		if (o.hl[i].v == val_id(v) && o.hl[i].res == val_res(v))
			return mk_val(o.hl[i].ld, 0);
	return v;
}

#if NGC_AOT
//a value map's operands (a list may be another site's too)
static void os_map(nfn& f, const os_st& o, u32 id, u32 b)
{
	const u32 l = f.vmap[id], n = l == NIR_NOSMAP ? 0 : list_len(f, l);
	bool same = true;
	for (u32 j = 0; j < n; j++)
		same &= os_get(o, list_at(f, l, j), b) == list_at(f, l, j);
	if (same)
		return;
	f.vmap[id] = nir_pool(f, n);
	for (u32 j = 0; j < n; j++)
	{
		const u64 e = f.pool[l + 1 + j];
		nir_pool(f, (e & ~0xFFFFFFFFull) | os_get(o, (opnd)e, b));
	}
}
#endif

static void ossa_run(nfn& f, const jit_profile& p)
{
	os_st& o = *(os_st*)nir_scratch(f);
	cfg_build(f);
	nir_node_blocks(f, o.blk);
	memset(o.nm, 0, f.nn * sizeof(o.nm[0]));
	memset(o.phinm, 0, f.nn * sizeof(u16));
	memset(o.phil, 0xFF, f.nn * sizeof(u16));
	o.nhl = 0;
	memset(o.hlh, 0xFF, f.nb * sizeof(o.hlh[0]));
	o.nnames = 0;
	o.gpn = 0;
	nir_slots(f, o.in);
	//phis : names , the pred stores are uses at the pred's end
	for (u32 b = 0; b < f.nb; b++)
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
		{
			u16 id = f.seq[i];
			const irn& n = f.n[id];
			if (n.op != OP_phi)
				continue;
			o.phil[id] = (u16)pool_idx(n.a[0]);
			if ((f.aux[id] & SSA_PHI_HOME) && (f.aux[id] & ~SSA_PHI_HOME) < S_GUEST_END)
				continue;
			o.phinm[id] = os_name(f, o, id);
			u32 l = pool_idx(n.a[0]);
			for (u32 j = 0; j < list_len(f, l); j++)
				os_use(f, o, list_at(f, l, j), f.pred[f.b[b].pred_ofs + j]);
		}
	for (u32 b = 0; b < f.nb; b++)
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
		{
			const irn& n = f.n[f.seq[i]];
			const op_info& x = kOps[n.op];
			if (n.op == OP_phi)
				continue;
			for (u32 j = 0; j < x.na; j++)
				if ((x.ak[j] & ~AK_OPT) == AK_VAL)
					os_use(f, o, n.a[j], b);
#if NGC_AOT
			const u32 l = f.vmap[f.seq[i]];
			for (u32 j = 0; l != NIR_NOSMAP && j < list_len(f, l); j++)
				os_use(f, o, list_at(f, l, j), b);
#endif
		}
	if (f.oflow)
		return;
	u32 nb = f.nb;
	nb_begin(f);
	for (u32 b = 0; b < nb; b++)
	{
		nb_at(f, (u16)b);
		//phis -> loads of their home / name
		u32 i = blk_beg(f, b), e = blk_lim(f, b);
		for (; i < e && f.n[f.seq[i]].op == OP_phi; i++)
		{
			u16 id = f.seq[i];
			irn& n = f.n[id];
			u32 s = o.phinm[id] ? o.phinm[id] : f.aux[id] & ~SSA_PHI_HOME;
			n.op = OP_ld_slot;
			n.a[0] = mk_slot(s);
			f.aux[id] = 0;
			nb_keep(f, id);
			for (u32 r = 0; r < 2; r++)
				if (o.nm[id][r] && o.nm[id][r] != s)
					nb_add(f, OP_st_slot, (u8)res_ty(n, r), mk_slot(o.nm[id][r]), mk_val(id, r), 0, 0, f.gidx[id]);
		}
		for (u32 k = o.hlh[b]; k != OS_NOHL; k = o.hl[k].nx)
		{
			os_ld& x = o.hl[k];
			const irn& d = f.n[x.v];
			if (x.src == OS_SRC_CONST)
				x.ld = nb_add(f, OP_const, d.ty, d.a[0], 0, 0, f.aux[x.v], NIR_NOGI);
			else if (x.src != OS_SRC_NAME)
				x.ld = nb_add(f, OP_ld_slot, (u8)res_ty(d, x.res), mk_slot(x.src), 0, 0, 0, NIR_NOGI);
			else
				x.ld = nb_add(f, OP_ld_slot, (u8)res_ty(d, x.res), mk_slot(o.nm[x.v][x.res]), 0, 0, 0, NIR_NOGI);
		}
		for (; i < e; i++)
		{
			u16 id = f.seq[i];
			irn& n = f.n[id];
			const op_info& x = kOps[n.op];
			for (u32 j = 0; j < x.na; j++)
				if ((x.ak[j] & ~AK_OPT) == AK_VAL)
					n.a[j] = os_get(o, n.a[j], b);
#if NGC_AOT
			os_map(f, o, id, b);
#endif
			if (x.fl & OF_TERM)
			{
				//synthetic phis of the succs : their values for this edge
				for (u32 s = 0; s < 2; s++)
				{
					u32 t = f.b[b].succ[s];
					if (t == NIR_NOBLK || (s == 1 && f.b[b].succ[0] == t))
						continue;
					u32 pj = 0;
					while (pj < f.b[t].npred && f.pred[f.b[t].pred_ofs + pj] != b)
						pj++;
					for (u32 q = blk_beg(f, t); q < blk_lim(f, t) && o.phil[f.seq[q]] != 0xFFFF; q++)
					{
						u16 ph = f.seq[q];
						if (!o.phinm[ph])
							continue;
						opnd v = list_at(f, o.phil[ph], pj);
						//(it is there already , the position)
						if (okind(v) == K_VAL && o.nm[val_id(v)][val_res(v)] == o.phinm[ph])
							continue;
						v = os_get(o, v, b);
						nb_add(f, OP_st_slot, f.n[ph].ty, mk_slot(o.phinm[ph]), v, 0, 0, f.gidx[id]);
					}
				}
			}
			nb_keep(f, id);
			if (!(x.fl & OF_TERM))
				for (u32 r = 0; r < 2; r++)
					if (o.nm[id][r])
						nb_add(f, OP_st_slot, (u8)res_ty(n, r), mk_slot(o.nm[id][r]), mk_val(id, r), 0, 0, f.gidx[id]);
		}
	}
	nb_end(f);
	//loads and constants that only crossed . blocks nothing leads to any more (a branch ctrack decided) : a branch to
	//itself
	cfg_build(f);
	nir_count_uses(f);
	nb_begin(f);
	for (u32 b = 0; b < f.nb; b++)
	{
		nb_at(f, (u16)b);
		if (f.rpoi[b] == NIR_NOBLK)
		{
			f.b[b].succ[0] = (u16)b;
			f.b[b].succ[1] = NIR_NOBLK;
			nb_add(f, OP_br, T_NONE, mk_blk(b), 0, 0, 0, NIR_NOGI);
			continue;
		}
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
		{
			u16 id = f.seq[i];
			if (f.nuses[id] || (f.n[id].op != OP_ld_slot && f.n[id].op != OP_const))
				nb_keep(f, id);
		}
	}
	nb_end(f);
}

const jit_pass P_gdead = { "gdead", gdead_run, P_GIR, P_DEADF, 0 };
const jit_pass P_ctrack = { "ctrack", ctrack_run, P_MIR, 0, P_USES | P_CFG };
const jit_pass P_dce = { "dce", dce_run, P_MIR, P_USES, P_CFG };
//---- P_gchk ----
bool jit_cycle_full = false;
static void gchk_run(nfn& f, const jit_profile& p)
{
	cfg_build(f);
	if (!p.pins || jit_cycle_full || f.oflow)
		return;
	//every way around goes over an edge back in the rpo : the head it leads to looks , and the region's own
	static u8 look[NIR_MAXB];
	static u16 first[NIR_MAXB];
	bool ent = false;
	for (u32 b = 0; b < f.nb; b++)
	{
		look[b] = 0;
		first[b] = NIR_NOBLK;
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b) && first[b] == NIR_NOBLK; i++)
			if (f.n[f.seq[i]].op == OP_gblk)
				first[b] = f.seq[i];
	}
	for (u32 r = 0; r < f.nrpo; r++)
		for (u32 b = f.rpo[r], s = 0; s < 2; s++)
		{
			u32 t = f.b[b].succ[s];
			if (t == NIR_NOBLK || f.rpoi[t] > r)
				continue;
			if (first[t] == NIR_NOBLK)
				return;
			look[t] = 1;
		}
	for (u32 r = 0; r < f.nrpo; r++)
		for (u32 b = f.rpo[r], i = blk_beg(f, b); i < blk_lim(f, b); i++)
			ent |= f.n[f.seq[i]].op == OP_gblk && f.aux[f.seq[i]] == f.pc0;
	if (!ent)
		return;
	for (u32 r = 0; r < f.nrpo; r++)
		for (u32 b = f.rpo[r], i = blk_beg(f, b); i < blk_lim(f, b); i++)
		{
			u32 id = f.seq[i];
			if (f.n[id].op != OP_gblk)
				continue;
			pass_st.heads++;
			if (f.aux[id] == f.pc0 || (look[b] && first[b] == id))
				continue;
			f.n[id].op = OP_gchg;
			pass_st.unchecked++;
		}
}
const jit_pass P_gchk = { "gchk", gchk_run, P_MIR | P_SSA, 0, 0 };
const jit_pass P_join = { "join", join_run, P_MIR | P_SSA, 0, P_USES | P_CFG };
const jit_pass P_ossa = { "ossa", ossa_run, P_MIR | P_SSA, 0, P_SSA | P_USES | P_CFG };
