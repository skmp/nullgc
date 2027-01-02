#pragma once
//one pass (xc.h) : a window's vertices by one kernel made for their type (xk.h) , right to their places in the arena (one after the
//other from the run's start) , all of them , before the triangles' tests ; then the prims behind them w/ places known from the
//indices . a vertex no triangle needs is a hole . today's kernels have the rest : a type w/o a kernel (yet) , lines and points , the
//window after one that drew less than half of its triangles : that one's positions by a kernel of their own , then xc_emit , and the
//vertices it wants by the full one (x1_attrs)
//  x1_key   the state -> the type
//  x1_fill  .. -> the kernel's constants , the pieces whose source was written
//  x1_run   a window's vertices ; x1_prun : their positions alone
//  x1_put   its prims , or records of 8 triangles (xc_rec.h) ; x1_rest : w/ a triangle for the clipper the vertices are put , then xc_emit goes on w/ them

//what a constant is from (x1.cd)
enum
{
	X1_MTX = 1,//position and texture matrices , which ones
	X1_NRM = 2,
	X1_POST = 4,
	X1_LIGHT = 8,
	X1_COL = 16,//material , ambient
	X1_PRJ = 32,//projection , viewport
	X1_SIZE = 64,//of the textures
	X1_ARR = 128,
	X1_FILL = 256,//what the vertices don't have
	X1_ALL = 511
};
//why a draw can't have a kernel , whatever is made
enum
{
	X1N_NONE,
	X1N_PRIM,
	X1N_EMB,
	X1N_BT,
	X1N_ARR,
	X1N_FULL,
	X1N_N
};
static const char* const x1_why[X1N_N] = { "", "lines and points", "emboss texgens", "texgens from the binormal or the tangent", "arrays that can reach past the end of ram", "no room for more types" };
static struct
{
	alignas(64) u8 k[XK_KB];//the constants of e's
	alignas(64) u8 pk[XK_KB];//.. of pe's
	xk_ent* e;//the state's type
	xk_fn* fn;//0 : none (yet)
	u32 cd;//X1_* : written since they went to k
	xk_ent* pe;//the position kernel's type , asked for when it's wanted for the first time
	xk_fn* pfn;
	u32 pcd;//.. since they went to pk
	bool pw;//this window's positions are pfn's
	bool look;//at the next window : another type , or its kernel can be there by now
	bool kd;//.. another type
	bool lit;
	bool ln;//lights were written since x1_look
	bool few;//the last window drew less than half
	u8 no;//X1N_*
	u8 l[2][8];//the lights the key counts , by their numbers
	u32 seen;//vertices drawn today's way since the state was written
	u64 non[X1N_N], nfew, nnew;//vertices
	xk_key nk[X1N_N];//the first type of each , as far as it's known
} x1;

static INLINE void x1_dirty(u32 c)
{
	x1.cd |= c;
	x1.pcd |= c;
}
//xf memory or regs were written
static void x1_mem(u32 a, u32 n)
{
	const u32 e = a + n;
	u32 c = X1_ALL;
	if (e <= XF_NRM_MTX)
		c = X1_MTX;
	else if (a >= XF_NRM_MTX && e <= XF_POST_MTX)
		c = X1_NRM;
	else if (a >= XF_POST_MTX && e <= XF_LIGHTS)
		c = X1_POST;
	else if (a >= XF_LIGHTS && e <= XF_MEM_SIZE)
		c = X1_LIGHT | (a < XF_LIGHTS + 8 ? X1_POST : 0);//(the last post matrices' rows go on there)
	else if (a >= XF_AMBIENT0 && e <= XF_COLOR_CTRL0)
		c = X1_COL;
	else if (a >= XF_MATIDX_A && e <= XF_VIEWPORT)
		c = X1_MTX | X1_NRM;
	else if (a >= XF_VIEWPORT && e <= XF_PROJ_TYPE + 1)
		c = X1_PRJ;
	x1_dirty(c);
	x1.seen = 0;
	x1.ln = x1.ln || c & X1_LIGHT;
}
//xf_init , xf_term
static void x1_reset()
{
	memset(xs_rn, 0, sizeof(xs_rn));
	memset(&x1, 0, sizeof(x1));
	x1.cd = x1.pcd = X1_ALL;
	x1.look = x1.kd = true;
	x1_whole = false;
}

//all of the lights that are on for channel c , grey : a channel's sum is one number (xk_ch)
static bool x1_grey(const xk_ch* c, const u8* l)
{
	bool g = c->l[0] != 0;
	for (u32 i = 0; i < 8 && c->l[i]; i++)
	{
		const f32* v = d.lt[l[i]].c;
		g = g && v[0] == v[1] && v[0] == v[2] && (!(c->l[i] & XK_LA) || v[3] == v[0]);
	}
	return g;
}
//attribute t as the key has it , false : its array can reach past ram
static bool x1_at(const xc_at_t& t, xk_at* o)
{
	const vtx_op* p = t.op;
	if (!p)
		return true;
	const bool clr = p->kind == VOP_CLR;
	if (!at_ok(t))
		return false;
	u32 s;
	memcpy(&s, &p->scale, 4);
	const u32 f = clr ? 5 : 4;
	*o = { p->mode, (u8)(p->fmt > f ? f : p->fmt), (u8)(clr ? 1 : p->cnt == 9 ? 3
	                                                                          : p->cnt),
	       (u8)(clr ? 0 : 127 - (s >> 23)), (u8)t.ofs };
	return true;
}
//the state's type , or why there is no kernel for it (X1N_*)
static u32 x1_key(xk_key* k)
{
	memset(k, 0, sizeof(*k));
	u32 no = 0;
	k->vb = (u8)xe.vb;
	k->nc = (u8)xo.nc;
	k->nt = (u8)xo.nt;
	k->qo = xo.flags & SUC_QO ? 1 : 0;
	k->ortho = d.ortho;
	k->pm = VCD_PNMTXIDX(d.vcd_lo) ? 1 : 0;
	//what is read : bit 0 the normal , 1 2 the colors , 8 + i texcoord i , 16 17 the channels
	u32 rd = 0;
	for (u32 i = 0; i < xo.nc && i < xf_st.ncol; i++)
		rd |= 0x10000u << i;
	for (u32 i = 0; i < xo.nt; i++)
	{
		const xc_tk* t = &xt_k[i];
		xk_tg* o = &k->tg[i];
		o->q1 = 1;
		if (t->kind == TK_EMB)
			no = no ? no : X1N_EMB;
		if (t->kind == TK_CLR)
		{
			o->kind = XG_CLR;
			o->row = (u8)t->t.row;
			o->id = 1;
			rd |= 0x10000u << t->clr;
		}
		if (t->kind != TK_REG)
			continue;
		const u32 r = t->t.row;
		o->kind = XG_REG;
		o->row = (u8)(r > 12 ? 13 : r);
		o->in = (u8)(t->t.IN == 2 && t->t.zm ? 3 : t->t.IN);
		o->r3 = t->t.r3;
		o->id = t->t.id;
		o->post = (u8)t->post;
		o->q1 = t->q1;
		o->mofs = (u8)(o->in >= 2 ? t->t.mofs : 0);
		if (r == 3 || r == 4)
			no = no ? no : X1N_BT;
		rd |= r == 1 ? 1u : r == 2              ? 2u
		                    : r >= 5 && r <= 12 ? 0x100u << (r - 5)
		                                        : 0;
	}
	k->ncol = (u8)(rd >> 17 & 1 ? 2 : rd >> 16 & 1);
	x1.lit = false;
	for (u32 c = 0; c < 2; c++)
	{
		if (!(rd >> (16 + c) & 1))
			continue;
		xk_ch* o = &k->ch[c];
		u32 lm[2] = {}, m = 0;
		for (u32 i = 0; i < 2; i++)
		{
			const u32 ctl = d.cctl[c][i], df = CC_DIFF(ctl);
			o->msrc |= (u8)((ctl & CC_MATSRC ? 1 : 0) << i);
			if (!(ctl & CC_LIGHT))
				continue;
			o->lit |= (u8)(1 << i);
			o->asrc |= (u8)((ctl & CC_AMBSRC ? 1 : 0) << i);
			lm[i] = CC_LMASK(ctl);
			if (!lm[i])
				continue;
			o->df[i] = (u8)(df == 3 ? 1 : df);
			//(w/o both of them the factor is 1)
			o->at[i] = (u8)(df || ctl & CC_ATTN ? ctl >> 9 & 3 : 0);
			rd |= df || (ctl & CC_ATTN && !(ctl & CC_SPOT)) ? 1 : 0;
		}
		for (u32 i = 0; i < 8; i++)
			if ((lm[0] | lm[1]) >> i & 1)
			{
				o->l[m] = (u8)((lm[0] >> i & 1 ? XK_LC : 0) | (lm[1] >> i & 1 ? XK_LA : 0));
				x1.l[c][m++] = (u8)i;
			}
		o->grey = x1_grey(o, x1.l[c]);
		x1.lit = x1.lit || m;
		rd |= o->msrc | o->asrc ? 2u << c : 0;
	}
	bool ok = x1_at(xa.pos, &k->pos);
	if (rd & 1)
		ok = x1_at(xa.nrm, &k->nrm) && ok;
	for (u32 i = 0; i < 2; i++)
		if (rd >> (1 + i) & 1)
			ok = x1_at(xa.clr[i], &k->clr[i]) && ok;
	for (u32 i = 0; i < 8; i++)
		if (rd >> (8 + i) & 1)
			ok = x1_at(xa.tex[i], &k->tex[i]) && ok;
	return no ? no : ok ? X1N_NONE
	                    : X1N_ARR;
}

//e's constants whose source was written (cd) to k
static __attribute__((noinline)) void x1_fill(const xk_ent* e, u8* k, u32 cd)
{
	static const u16 from[XKC_N] = { X1_MTX, X1_PRJ, X1_PRJ, X1_PRJ, X1_PRJ, X1_PRJ, 0, X1_NRM, X1_COL, X1_COL, X1_LIGHT, X1_LIGHT, X1_LIGHT, X1_LIGHT, X1_LIGHT, X1_LIGHT, X1_MTX, X1_MTX, X1_POST, X1_POST, X1_SIZE, X1_ARR, X1_FILL, 0 };
	for (const xk_pc *p = e->pc, *pe = p + e->np; p < pe; p++)
	{
		//(all of them : another type , its fixed ones too)
		if (!(from[p->k] & cd) && cd != X1_ALL)
			continue;
		f32* o = (f32*)(k + p->ofs);
		u32* w = (u32*)o;
		const u32 i = p->i, c = i >> 3 & 1, l = x1.l[c][i & 7];
		const xf_light* lt = &d.lt[l];
		switch (p->k)
		{
		case XKC_POSM:
			memcpy(o, xf_p(XF_POS_MTX + (d.midx_a & 63) * 4), 48);
			break;
		case XKC_PROJ:
			memcpy(o, d.proj, 16);
			break;
		case XKC_PROJZ:
			memcpy(o, d.proj + 4, 8);
			break;
		case XKC_VPXY:
			o[0] = xf_st.vp[0];
			o[1] = xf_st.vp[1];
			break;
		case XKC_VPZ:
			o[0] = xf_st.vp[2];
			o[1] = xf_st.vp[5];
			break;
		case XKC_VPO:
			o[0] = xf_st.vp[3];
			o[1] = xf_st.vp[4];
			break;
		case XKC_K12:
			o[0] = 12;
			o[1] = XC_RCP1;
			break;
		case XKC_NRMM:
			memcpy(o, xf_p(XF_NRM_MTX + (d.midx_a & 31) * 3), 36);
			o[9] = 0x1.fffffep127f;
			break;
		case XKC_MAT:
			mat_of(i, &w[0], &w[1]);
			break;
		case XKC_AMB:
			amb_of(i, &w[0], &w[1]);
			break;
		case XKC_LGREY:
			memcpy(o, lt->pos, 12);
			o[3] = lt->c[e->key.ch[c].l[i & 7] & XK_LC ? 0 : 3];
			break;
		case XKC_LPOS:
			memcpy(o, lt->pos, 12);
			o[3] = 0;
			break;
		case XKC_LCOL:
			for (u32 j = 0; j < 4; j++)
				o[j] = e->key.ch[c].l[i & 7] & (j < 3 ? XK_LC : XK_LA) ? lt->c[j] : 0;
			break;
		case XKC_LDIR:
			memcpy(o, lt->dir, 12);
			o[3] = 0;
			break;
		case XKC_LATT:
			memcpy(o, lt->a, 12);
			o[3] = 0;
			break;
		case XKC_LK:
			memcpy(o, lt->k, 12);
			o[3] = 0;
			break;
		case XKC_TEXM2:
			memcpy(o, xt_k[i].t.tm, 32);
			break;
		case XKC_TEXM3:
			memcpy(o, xt_k[i].t.tm, 48);
			break;
		case XKC_POST2:
			memcpy(o, xt_k[i].pm, 32);
			break;
		case XKC_POST3:
			memcpy(o, xt_k[i].pm, 48);
			break;
		case XKC_TSIZE:
			memcpy(o, &xp.n[i / 2][(i & 1) * 2], 8);
			break;
		case XKC_ARR: {
			const vtx_op* a = (i == XKA_POS ? xa.pos : i == XKA_NRM  ? xa.nrm
			                                           : i < XKA_TEX ? xa.clr[i - XKA_CLR]
			                                                         : xa.tex[i - XKA_TEX])
			                  .op;
			w[0] = (u32)(uintptr_t)gptr(gx_cpr.array_base[a->arr] & GX_PA_MASK, 0);
			w[1] = 0u - gx_cpr.array_stride[a->arr];
			break;
		}
		case XKC_FILL:
			o[0] = o[1] = o[2] = 0;
			o[3] = 1;
			if (i == XKA_NRM)
				memcpy(o, xc_sv[8], 12);
			else if (i == XKA_CLR)
				w[0] = xc_sclr;
			else if (i >= XKA_TEX)
				memcpy(o, xc_sv[i - XKA_TEX], 12);
			break;
		case XKC_MEM:
			w[0] = (u32)(uintptr_t)&gx_xf.mem[XF_POS_MTX];
			w[1] = (u32)(uintptr_t)&gx_xf.mem[XF_NRM_MTX];
			break;
		}
	}
}

//the state's type , its kernel if it's there
static __attribute__((noinline)) void x1_look()
{
	x1.look = false;
	const bool ln = x1.ln;
	x1.ln = false;
	if (!x1.kd && x1.lit && ln)
		for (u32 c = 0; c < 2 && x1.e; c++)
			x1.kd = x1.kd || (x1.e->key.ch[c].l[0] && x1_grey(&x1.e->key.ch[c], x1.l[c]) != (bool)x1.e->key.ch[c].grey);
	if (x1.kd)
	{
		xk_key k;
		x1.kd = false;
		u32 no = x1_key(&k);
		if (no || !x1.e || memcmp(&x1.e->key, &k, sizeof(k)))
		{
			x1.fn = 0;
			x1.e = no ? 0 : xk_get(&k);
			x1.no = (u8)(x1.e ? X1N_NONE : no ? no
			                                  : X1N_FULL);
			if (!x1.e && !x1.nk[x1.no].vb)
				x1.nk[x1.no] = k;
			//(few keys : it's the last one's mostly)
			if (x1.pe && x1.e && (x1.pe->key.ortho != k.ortho || x1.pe->key.pm != k.pm || memcmp(&x1.pe->key.pos, &k.pos, sizeof(k.pos))))
			{
				x1.pe = 0;
				x1.pfn = 0;
			}
		}
		x1.cd = X1_ALL;
	}
	if (x1.fn || !x1.e)
		return;
	const u32 s = xk_state(x1.e);
	//(asked again at the next draw)
	x1.look = s == XKS_WAIT;
	if (s != XKS_OK)
		return;
	x1.fn = xk_ready(x1.e);
#ifdef __arm__
	//(the other core wrote it)
	asm volatile("isb" ::: "memory");
#endif
}
//there is a position kernel for the state's type , it's asked for if it isn't there
static __attribute__((noinline)) bool x1_plook()
{
	if (!x1.pe)
	{
		xk_key k;
		xk_pos_key(&x1.e->key, &k);
		x1.pe = xk_get(&k);
		x1.pcd = X1_ALL;
		if (!x1.pe)
			return false;
	}
	if (xk_state(x1.pe) != XKS_OK)
		return false;
	x1.pfn = xk_ready(x1.pe);
#ifdef __arm__
	asm volatile("isb" ::: "memory");
#endif
	return true;
}
//a new state costs about as much as today's kernels need more for X1_NEW vertices (its key) , X1_OLD (constants alone) : below that they
//draw , and windows of less than X1_MIN (two ways' code in the l1i for a few vertices) . not in the tests' mode
#ifndef X1_NEW
#define X1_NEW 24
#define X1_OLD 8
#define X1_MIN 8
#endif
static INLINE bool x1_small(u32 n, u32 lim)
{
	if ((n >= X1_MIN && x1.seen + n >= lim) || xk_mode == XKM_SYNC)
		return false;
	x1.seen += n;
	x1.nnew += n;
	return true;
}
//they're a32
#define X1_ON (sizeof(void*) == 4 && __builtin_expect(xk_mode != XKM_OFF, 1) && !xf_no_reuse)
//there is a kernel for the next window's vertices (n) . false : x1.pw , there is one for their positions
static INLINE bool x1_on(u32 n)
{
	x1.pw = false;
	if (!X1_ON)
		return false;
	if (x1_small(n, x1.kd ? X1_NEW : 0))
		return false;
	if (x1.look || (x1.lit && x1.ln))
		x1_look();
	if (!x1.fn || (x1.cd && x1_small(n, X1_OLD)))
		return false;
	if (!x1.few)
		return true;
	x1.pw = x1.pfn || x1_plook();
	if (!x1.pw)
	{
		x1.nfew += n;
		//(the maker takes the most wanted one first)
		if (x1.pe)
			x1.pe->vtx[1] += n;
	}
	return false;
}
//n vertices went today's way
static INLINE void x1_today(u32 n)
{
	//(kd : nobody asked , nothing is drawn)
	if (!X1_ON || x1.kd || x1.pw)
		return;
	if (x1.e)
		x1.e->vtx[1] += n;
	else
		x1.non[x1.no] += n;
}
static void x1_log()
{
	for (u32 i = 1; i < X1N_N; i++)
	{
		if (!x1.non[i])
			continue;
		char b[XK_NAME];
		printf("gx: vertex kernels : none for %s : %llu vertices%s%s\n", x1_why[i], (unsigned long long)x1.non[i], x1.nk[i].vb ? " , the first : " : "", x1.nk[i].vb ? xk_name(&x1.nk[i], b) : "");
	}
	if (x1.nfew)
		printf("gx: vertex kernels : %llu vertices not through theirs , the window before was mostly rejected and there was no position kernel\n", (unsigned long long)x1.nfew);
	if (x1.nnew)
		printf("gx: vertex kernels : %llu vertices not through one , too few at once or since the state was written\n", (unsigned long long)x1.nnew);
	if (xs_rs && xs_rn[XR_REC] + xs_rn[XR_TODAY])
		printf("gx: records : %llu triangles in them , alone : %llu not by a kernel (lines and points too) , %llu w/ one for the clipper , %llu by their state , %llu single , %llu of long fans , %llu of strips w/ their last vertices apart , %llu after a mostly rejected window\n", (unsigned long long)xs_rn[XR_REC], (unsigned long long)xs_rn[XR_TODAY], (unsigned long long)xs_rn[XR_CLIP], (unsigned long long)xs_rn[XR_STATE], (unsigned long long)xs_rn[XR_ONE], (unsigned long long)xs_rn[XR_FAN], (unsigned long long)xs_rn[XR_KEPT], (unsigned long long)xs_rn[XR_FEW]);
}

//the n vertices (<= XC_WIN) at s to o , their codes , x y , clip coordinates to the window from i0 on
alignas(8) static u16 x1_ins[XC_BLK][4];//all ones : inside
static u32 x1_out;//a vertex of the window's has a code
static INLINE void x1_const()
{
	const u32 cd = x1.cd;
	x1.cd = 0;
	if (cd)
		x1_fill(x1.e, x1.k, cd);
}
static INLINE void x1_codes(u32 n, u32 i0)
{
	const vu4 z = vdupq_n_u32(0);
	for (u32 i = 0; i < n; i += 4)
	{
		u32 t[2];
		memcpy(t, x1_ins[i / 4], 8);
		if (__builtin_expect((t[0] & t[1]) == ~0u, 1))
		{
			vst1q_u32(&xw.code[i0 + i], z);
			continue;
		}
		xc_coded = true;
		x1_out = 1;
		const f32* a = xw.p[(i0 + i) / 4][0];
		vst1q_u32(&xw.code[i0 + i], xc_code4(vld1q_f32(a), vld1q_f32(a + 4), vld1q_f32(a + 8), vld1q_f32(a + 12)));
	}
}

static void x1_run(const u8* const* s, u32 n, u8* o, u32 i0)
{
	x1_const();
	const xk_out c = { o, xw.p[i0 / 4][0], &xw.xy[i0], x1_ins[0] };
	x1.fn(s, (s32)n, x1.k, &c);
	x1.e->vtx[0] += n;
	x1_codes(n, i0);
	x1_whole = true;
}
//.. no packed vertices , x1_attrs makes the ones that are wanted
static void x1_prun(const u8* const* s, u32 n, u32 i0)
{
	const u32 cd = x1.pcd;
	x1.pcd = 0;
	if (cd)
		x1_fill(x1.pe, x1.pk, cd);
	const xk_out c = { 0, xw.p[i0 / 4][0], &xw.xy[i0], x1_ins[0] };
	x1.pfn(s, (s32)n, x1.pk, &c);
	x1.pe->vtx[0] += n;
	x1_codes(n, i0);
	x1_whole = true;
}
//n vertices that have places , the first one's at o (xc_attrs) : positions once more , their other results are nobody's
static __attribute__((noinline)) void x1_attrs(const u8* const* s, u32 n, u8* o)
{
	alignas(16) static f32 p[XC_WIN][4];
	alignas(16) static u32 xy[XC_WIN];
	x1_const();
	x1.e->vtx[0] += n;
	for (u32 i = 0; i < n; i += XC_WIN, o += XC_WIN * xe.vb)
	{
		const xk_out c = { o, p[0], xy, x1_ins[0] };
		x1.fn(s + i, (s32)(n - i < XC_WIN ? n - i : XC_WIN), x1.k, &c);
	}
}

//the prims xc_test left to p , all of a group of 4 are made , the next one goes over one that isn't drawn . base : the place of
//vertex v of the window . the triangles' vertices : XT_TRIS and XT_QUADS by ix , XT_JOIN by xw.tr , XT_STRIP and XT_FAN by xw.at from v on
template<u32 T>
XC_FN x1_prims(u32* p, u32 base, u32 v, u32 odd, const u8* ix)
{
	static const u32 alt[5] = { 0, ~0u, 0, ~0u, 0 };
	const vu4 fl = vld1q_u32(alt + odd);
	const u32* sp = xw.at + v;
	const u8* k = (const u8*)xk.k;
	const u32 vs = xe.vw / 2;
	const u32* w = xk.w[0];
	const vu4 st = vdupq_n_u32(xs->st), vs1 = vdupq_n_u32(vs), b0 = vdupq_n_u32(base);
	static const u32 idx[4] = { 0, 1, 2, 3 };
	const u32* tr = xw.tr + XC_FIRST;
	vu4 at = vmlaq_n_u32(b0, vld1q_u32(idx), vs), ct = b0;
	if (T == XT_FAN)
		ct = vld1q_dup_u32(xw.at);
	for (s32 n = (s32)xk.n; n > 0; n -= 4, k += 4, w += 8)
	{
		vu4 a, b, c;
		if (T == XT_STRIP)
		{
			//(two of them can be the last window's)
			a = vld1q_u32(sp);
			b = vld1q_u32(sp + 1);
			c = vld1q_u32(sp + 2);
			vu4 t = vbslq_u32(fl, b, a);
			b = vbslq_u32(fl, a, b);
			a = t;
			sp += 4;
		}
		else if (T == XT_FAN)
		{
			a = ct;
			b = vld1q_u32(sp);
			c = vld1q_u32(sp + 1);
			sp += 4;
		}
		else if (T == XT_JOIN)
		{
			//an odd one : its first two the other way
			vu4 od = vandq_u32(vreinterpretq_u32_s32(vshrq_n_s32(vreinterpretq_s32_u32(vld1q_u32(tr)), 31)), vs1);
			a = vaddq_u32(at, od);
			b = vsubq_u32(vaddq_u32(at, vs1), od);
			c = vaddq_u32(at, vaddq_u32(vs1, vs1));
			at = vaddq_u32(at, vdupq_n_u32(vs * 4));
			tr += 4;
		}
		else
		{
			uint8x8_t x, y, z;
			if (T == XT_TRIS)
			{
				uint8x8x3_t t = vld3_u8(ix);
				ix += 12;
				x = t.val[0], y = t.val[1], z = t.val[2];
			}
			else
			{
				//2 quads : 0 1 2 , 0 2 3
				static const u8 ta[8] = { 0, 0, 4, 4, 0, 0, 4, 4 }, tb[8] = { 1, 2, 5, 6, 1, 2, 5, 6 }, tc[8] = { 2, 3, 6, 7, 2, 3, 6, 7 };
				uint8x8_t t = vld1_u8(ix);
				ix += 8;
				x = vtbl1_u8(t, vld1_u8(ta)), y = vtbl1_u8(t, vld1_u8(tb)), z = vtbl1_u8(t, vld1_u8(tc));
			}
			a = vaddq_u32(b0, vmull_n_u16(vget_low_u16(vmovl_u8(x)), (u16)vs));
			b = vaddq_u32(b0, vmull_n_u16(vget_low_u16(vmovl_u8(y)), (u16)vs));
			c = vaddq_u32(b0, vmull_n_u16(vget_low_u16(vmovl_u8(z)), (u16)vs));
		}
		uint32x4x2_t w01 = vld2q_u32(w);
		w01.val[1] = vorrq_u32(w01.val[1], st);
		uint32x4x2_t t0 = vzipq_u32(w01.val[0], w01.val[1]), t1 = vzipq_u32(vsliq_n_u32(a, b, 21), vsliq_n_u32(vshrq_n_u32(b, 11), c, 10));
		vst1q_u32(p, vcombine_u32(vget_low_u32(t0.val[0]), vget_low_u32(t1.val[0])));
		p += k[0] * 4;
		vst1q_u32(p, vcombine_u32(vget_high_u32(t0.val[0]), vget_high_u32(t1.val[0])));
		p += k[1] * 4;
		vst1q_u32(p, vcombine_u32(vget_low_u32(t0.val[1]), vget_low_u32(t1.val[1])));
		p += k[2] * 4;
		vst1q_u32(p, vcombine_u32(vget_high_u32(t0.val[1]), vget_high_u32(t1.val[1])));
		p += k[3] * 4;
	}
}
typedef void xc1p_fn(u32* p, u32 base, u32 v, u32 odd, const u8* ix);
static xc1p_fn* const xt_onep[XT_N] = { x1_prims<XT_TRIS>, x1_prims<XT_QUADS>, x1_prims<XT_STRIP>, x1_prims<XT_FAN>, x1_prims<XT_JOIN> };
//their references , the first prim at word o
static __attribute__((noinline)) u32 x1_bin(u32 o)
{
	static u8 l[XC_TRI + 4];
	const u8* k = (const u8*)xk.k;
	const u32 nt = xk.n, np = xk.nd;
	for (u32 i = 0, n = 0; i < nt; i++)
	{
		l[n] = (u8)i;
		n += k[i];
	}
	u32 nr = 0, r = xc_rf(o);
	const u32 rn = 4u << xs_rs;
	for (u32 j = 0; j < np; j++, r += rn)
		nr += xc_bin(xs, xk.t[l[j]], xk.d[l[j]], r);
	return nr;
}
#include "xc_rec.h"

//room for nv vertices (as a kernel does them , 4 at a time) and nt triangles , false : the draw isn't drawn
static bool x1_open(u32 nv, u32 nt)
{
	if (!xc_begun())
		return false;
	gx_cs_room(xs, ((nv + 3) & ~3u) * xe.vw + 2 + nt * 4 + 16, 0);
	if (xs->seg != xs_seg)
	{
		xs_seg = xs->seg;
		xc_forget();
	}
	return true;
}
//the nv vertices at xs->w are the window's from i0 on : their places
static INLINE void x1_places(u32 nv, u32 i0)
{
	static const u32 idx[4] = { 0, 1, 2, 3 };
	const u32 vs = xe.vw / 2;
	const vu4 st = vdupq_n_u32(vs * 4);
	vu4 at = vmlaq_n_u32(vdupq_n_u32(xs->at / 2), vld1q_u32(idx), vs);
	for (u32 i = 0; i < nv; i += 4, at = vaddq_u32(at, st))
		vst1q_u32(&xw.at[i0 + i], at);
}
//the tests' counts , nt triangles
static INLINE void x1_count(u32 nt)
{
	gx_stats.tris_rej += xk.rej;
	gx_stats.tris_cull += xk.cull;
	gx_stats.tris += nt - xk.rej - xk.cull - xk.nc;
	x1.few = xk.nd * 2 < nt;
}
//the tests are done : the prims , all of it to the arena , v : the triangles' first vertex . why : XR_REC : as records (the tests were
//x1_tb's) , else why not . false : x1_rest , after the tests again if it was XR_REC
template<u32 T>
static INLINE bool x1_put(u32 nv, u32 nt, u32 i0, u32 v, u32 odd, const u8* ix, u32 why)
{
	const u32 nd = xk.nd;
	if (xk.nc || (nd * GX_TILES > xs->cl && (why == XR_REC ? x1_grefs() : xc_refs(0, (xk.n + 3) / 4)) > xs->cl))
		return false;
	x1_count(nt);
	if (!nd)
		return true;
	u32 n = nv * xe.vw;
	const u32 at = xs->at;
	if ((at + n) & 3)
	{
		xs->w[n] = xs->w[n + 1] = 0;
		n += 2;
	}
	const u32 base = at / 2 + (v - i0) * (xe.vw / 2);
	u32 nr, np = nd * 4;
	if (why == XR_REC)
		np = x1_recs<T>(xs->w + n, at + n, base, v, odd, ix, &nr);
	else
	{
		XC_MARK(x1_prims<T>);
		x1_prims<T>(xs->w + n, base, v, odd, ix);
		nr = x1_bin(at + n);
	}
	xs_rn[why] += nd;
	xs_put = true;
	xs->put(xs, n + np, nd, nr);
	return true;
}
//a triangle for the clipper , or more references than the lists have left : the vertices go to the arena alone , whole as they are ,
//xc_emit does the triangles in their order (and has the vertices again if the segment ends)
static __attribute__((noinline)) void x1_rest(u32 nv, u32 i0)
{
	x1_places(nv, i0);
	xs->put(xs, nv * xe.vw, 0, 0);
}
