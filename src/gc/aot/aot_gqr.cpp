//what the quantization registers hold at each psq of a function : forward over its blocks , w/ the integer constants an
//mtspr takes (li lis ori oris addi mr) . at entry what the summary , the variant and the config know ; after a call what
//its effects leave , or the config says . the lifter asks (lift_env.gqr) : a psq of an unknown one goes through interp
#include "aot_flow.h"
#include "gc/gekko/gisa.h"
#include "gc/gekko/spr.h"
#undef spr
#undef lr
#undef ctr

struct gq_st
{
	u32 r[32], q[8];
	u32 kr;//bit n : r[n] is known
	u8 kq, seen;
};
static gq_st in[NIR_MAXB];
static u8 kn[NIR_MAXG];//psq at insn gi : its gqr is known
static u32 val[NIR_MAXG];

//what holds everywhere : the whole program's one value , the config's
struct gq_all
{
	u8 gqr_set;
	u32 gqr[8];
};
static void cfg_gqr(const gq_all& c, gq_st& s, u32 m)
{
	for (u32 i = 0; i < 8; i++)
		if ((m >> i) & 1)
		{
			s.kq = (u8)((s.kq & ~(1u << i)) | (c.gqr_set & (1u << i)));
			s.q[i] = c.gqr[i];
		}
}
static bool is_psq(u32 g, u32 w, u32* n)
{
	switch (g)
	{
	case gisa::GOP_psq_l:
	case gisa::GOP_psq_lu:
	case gisa::GOP_psq_st:
	case gisa::GOP_psq_stu:
		*n = (w >> 12) & 7;
		return true;
	case gisa::GOP_psq_lx:
	case gisa::GOP_psq_lux:
	case gisa::GOP_psq_stx:
	case gisa::GOP_psq_stux:
		*n = (w >> 7) & 7;
		return true;
	}
	return false;
}
static void set_r(gq_st& s, u32 r, bool k, u32 v)
{
	s.kr = (s.kr & ~(1u << r)) | (u32)k << r;
	s.r[r] = v;
}
static void step(const gq_all& c, gq_st& s, u32 g, u32 w)
{
	const u32 d = (w >> 21) & 31, a = (w >> 16) & 31, b = (w >> 11) & 31, i = w & 0xFFFF;
	const bool ka = (s.kr >> a) & 1, kd = (s.kr >> d) & 1;
	switch (g)
	{
	case gisa::GOP_addi:
	case gisa::GOP_addis:
		set_r(s, d, !a || ka, (a ? s.r[a] : 0) + (g == gisa::GOP_addi ? (u32)(s32)(s16)i : i << 16));
		return;
	case gisa::GOP_ori:
	case gisa::GOP_oris:
		set_r(s, a, kd, s.r[d] | (g == gisa::GOP_ori ? i : i << 16));
		return;
	case gisa::GOP_orx:
		set_r(s, a, kd && ((s.kr >> b) & 1), s.r[d] | s.r[b]);
		return;
	case gisa::GOP_mtspr: {
		const u32 n = gisa::spr_num(w) - SPR_GQR0;
		if (n < 8)
		{
			//(unknown : the config's , if it has one)
			cfg_gqr(c, s, 1u << n);
			if (kd)
			{
				s.kq |= (u8)(1u << n);
				s.q[n] = s.r[d];
			}
		}
		return;
	}
	}
	if (g >= gisa::GOP_INVALID || (gisa::desc(g).trap & (gisa::TR_SC | gisa::TR_PROG)))
	{
		s.kr = 0;
		cfg_gqr(c, s, 0xFF);
		return;
	}
	s.kr &= ~gisa::ud(g, w).def.gprs;
}
static bool meet(gq_st& t, const gq_st& s)
{
	if (!t.seen)
	{
		t = s;
		t.seen = 1;
		return true;
	}
	const u32 kr = t.kr, kq = t.kq;
	for (u32 i = 0; i < 32; i++)
		if (!((s.kr >> i) & 1) || s.r[i] != t.r[i])
			t.kr &= ~(1u << i);
	for (u32 i = 0; i < 8; i++)
		if (!((s.kq >> i) & 1) || s.q[i] != t.q[i])
			t.kq &= (u8) ~(1u << i);
	return t.kr != kr || t.kq != kq;
}

void aot_gqrs(const nfn& f, aot_env& v)
{
	const aot_prog& p = *v.p;
	const aot_fn& fn = p.fn[v.fn];
	gq_all c;
	c.gqr_set = p.cfg->gqr_set;
	memcpy(c.gqr, p.cfg->gqr, sizeof(c.gqr));
	for (u32 i = 0; i < 8; i++)
		if ((p.gqr_ok >> i) & 1)
		{
			c.gqr_set |= (u8)(1u << i);
			c.gqr[i] = p.gqr[i];
		}
	memset(kn, 0, f.ng);
	for (u32 b = 0; b < f.nb; b++)
		in[b].seen = in[b].kq = 0, in[b].kr = 0;
	//(the config's word on a gqr holds everywhere but after the function's own writes of one)
	v.gqw = 0;
	bool any = false;
	for (u32 i = 0; i < f.ng; i++)
	{
		const u32 g = f.g[i].gop, n = g == gisa::GOP_mtspr ? gisa::spr_num(f.g[i].word) - SPR_GQR0 : 8;
		u32 k;
		if (n < 8)
			v.gqw |= (u8)(1u << n);
		any |= is_psq(g, f.g[i].word, &k);
	}
	if (!any)
		return;
	gq_st s;
	memset(&s, 0, sizeof(s));
	for (u32 i = 0; i < 40; i++)
	{
		u64 x;
		if (!aot_known_at(&v, i < 32 ? s_gpr(i) : S_GQR + i - 32, true, &x))
			continue;
		if (i < 32)
			set_r(s, i, true, (u32)x);
		else
		{
			s.kq |= (u8)(1u << (i - 32));
			s.q[i - 32] = (u32)x;
		}
	}
	meet(in[0], s);
	for (bool chg = true; chg;)
	{
		chg = false;
		for (u32 b = 0; b < f.nb; b++)
		{
			if (!in[b].seen)
				continue;
			const irb& x = f.b[b];
			s = in[b];
			if (!(x.fl & BF_SW))
				for (u32 i = x.g0; i < (u32)x.g0 + x.ng; i++)
				{
					u32 n;
					if (is_psq(f.g[i].gop, f.g[i].word, &n))
					{
						//(the last time round is the one that counts)
						kn[i] = (s.kq >> n) & 1;
						val[i] = s.q[n];
					}
					step(c, s, f.g[i].gop, f.g[i].word);
				}
			const u32 si = b < fn.nb ? p.blk[fn.b0 + b].site : AOT_NONE;
			if (si != AOT_NONE && (p.site[si].kind == LE_CALL || p.site[si].kind == LE_IND))
			{
				const aot_site& t = p.site[si];
				ir_eff e;
				memset(&e, 0, sizeof(e));
				e.fl = EF_UNK;
				aot_eff(&v, t.kind, t.pc, 0, &e);
				if (e.fl & EF_UNK)
					e.out = ss_all();
				s.kr &= ~(u32)e.out.m[0];
				cfg_gqr(c, s, (u32)(e.out.m[1] >> (S_GQR - 64)) & 0xFF);
			}
			for (u32 k = 0; k < 2; k++)
				if (x.succ[k] != NIR_NOBLK)
					chg |= meet(in[x.succ[k]], s);
		}
	}
}
//---- w/ all that is known ----
static struct
{
	u32 kr, r[32];
} hd[NIR_MAXB];
static u8 crk[NIR_MAXG], eak[NIR_MAXG];
static u32 ea_[NIR_MAXG];
static u32 hg[NIR_MAXB];//hd's blocks : their first insns
static u32 nhd, ncrk, hfn;
static u32 cb0;//the blocks of the function looked at , in f
static void const_v(void* u, aflow& a, u32 bi, u32 pc, const aot_site* site, const ast& s)
{
	const nfn& f = *(const nfn*)u;
	bi += cb0;
	if (site || !pc || bi >= f.nb)
		return;
	const irb& x = f.b[bi];
	const u32 gi = x.g0 + (pc - x.gpc) / 4;
	if (gi == x.g0)
	{
		aconst c;
		aflow_consts(s, &c);
		hd[bi].kr = c.kr & ~2u;
		hg[bi] = gi;
		memcpy(hd[bi].r, c.r, sizeof(c.r));
	}
	const u32 g = f.g[gi].gop, w = f.g[gi].word, b = (w >> 16) & 31;
	u32 n;
	if (is_psq(g, w, &n))
	{
		kn[gi] = (s.kq >> n) & 1;
		val[gi] = s.q[n];
	}
	if (g < gisa::GOP_INVALID && gisa::desc(g).mem && !(gisa::desc(g).mem & gisa::MF_CL))
	{
		aval e;
		aflow_mem(s, w, g, &e);
		eak[gi] = e.k == AV_CONST;
		ea_[gi] = e.v;
	}
	if ((g == gisa::GOP_bcx || g == gisa::GOP_bclrx || g == gisa::GOP_bcctrx) && !((w >> 21) & 0x10) && ((s.ck >> (31 - b)) & 1) && aot_on(*a.p->cfg, ANP_BRANCHES))
		crk[gi] = (u8)(1 + ((s.cv >> (31 - b)) & 1));
}
void aot_consts(const nfn& f, const aot_env& v)
{
	static aflow a;
	memset(kn, 0, f.ng);
	memset(crk, 0, f.ng);
	memset(eak, 0, f.ng);
	nhd = 0;
	for (u32 k = 0; k < aot_cur.nin; k++)
		nhd += v.p->fn[aot_cur.in[k].fn].nb;
	hfn = v.fn;
	ncrk = f.ng;
	for (u32 b = 0; b < nhd; b++)
		hd[b].kr = 0;
	a.ent = 0;
	//(it writes nothing of the program unless it makes facts)
	for (u32 k = 0; k < aot_cur.nin; k++)
	{
		cb0 = aot_cur.in[k].b0;
		aflow_run(a, *(aot_prog*)v.p, aot_cur.in[k].fn, AFC_FACTS);
		aflow_visit(a, const_v, (void*)&f);
	}
}
bool aot_head_at(void* u, u32 b, u32 r, u32* v)
{
	if (b >= nhd || !((hd[b].kr >> r) & 1))
		return false;
	*v = hd[b].r[r];
	return true;
}
u32 aot_head_of(u32 fn, u32 gi)
{
	u32 b = 0;
	while (b < nhd && !(hd[b].kr && hg[b] == gi))
		b++;
	return fn == hfn && b < nhd ? b : ~0u;
}
bool aot_ea_at(void* u, u32 gi, u32* v)
{
	if (gi >= ncrk || !eak[gi])
		return false;
	*v = ea_[gi];
	return true;
}
u32 aot_crb_at(void* u, u32 gi)
{
	return gi < ncrk ? crk[gi] : 0;
}
bool aot_gqr_at(void* u, u32 gi, u32 n, u32* v)
{
	if (gi >= NIR_MAXG || !kn[gi])
		return false;
	*v = val[gi];
	return true;
}
