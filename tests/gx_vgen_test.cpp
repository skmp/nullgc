//the vertex kernels' generator (gx/xf/xk_gen.cpp) : what it makes of random types of vertices , done by xk_eval , against today's
//kernels (xc*.h) from the same state , bit for bit : all of a packed vertex , x y , the clip coordinates , inside or not . values as
//they come and hard ones (nan , inf , denormals , 0 , w = 0 , behind the eye , no length , sums at the clamps) . on an arm today's are
//the real thing , on a pc neon_pc/arm_neon.h's . then faults planted in good kernels : each has to be found
//(NGC_VGEN_N : times as many , NGC_VGEN_SWEEP : every node of some kernels changed , what isn't seen is listed)
//xk_all : the same types down to their code : the interpreter (before and after the back end) , the code (arm) and today's kernels ,
//all three the same bits
//gx_vtri : a window's triangles , tested and put in the tiles (xc_rec.h)
#include "unit.h"
#include "gc/gx/xf/xk.h"
#include "gc/jit/nir_vec.h"
#include <fenv.h>
#include <math.h>
#include <stdlib.h>
#include <vector>
#ifdef __linux__
#include <sys/mman.h>
#endif

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d : %s\n",__FILE__,__LINE__,#c); } } while(0)

static void t_name()
{
	xk_key k = {};
	char b[XK_NAME];
	k.vb = 24;
	k.nt = k.nc = k.ncol = 1;
	k.pos = { 1, 4, 3, 0, 0 };
	k.clr[0] = { 1, 5, 1, 0, 16 };
	k.tex[0] = { 1, 4, 2, 0, 20 };
	k.ch[0].msrc = 3;
	k.tg[0] = { XG_REG, 5, 0, 0, 1, 0, 1, 0 };
	CHECK(!strcmp(xk_name(&k, b), "vb24,nt1,nc1/1,p:1.4.3.0+0,c0:1.5.1.0+16,t0:1.4.2.0+20,U0.m3,g0:2.5.0.p0.id.q1"));
	//the longest there is , it isn't a key
	memset(&k, 0xFF, sizeof(k));
	k.kd = 0;
	CHECK(strlen(xk_name(&k, b)) < XK_NAME && !strcmp(b + strlen(b) - 2, ",?"));
}

#if defined(__ARM_NEON) || defined(__x86_64__)
//---- today's kernels , all of them as xf_fast.cpp has them , a second time in here
#ifndef __ARM_NEON
#define __ARM_NEON 1
#define VG_PC 1
#endif
#include <arm_neon.h>
#include "gc/gx/gx.h"
#include "gc/gx/gx_cp.h"
#include "gc/gx/backend.h"
#include "gc/gx/gx_stream.h"
#include "gc/gx/gx_fifo.h"
#include "gc/gx/gx_note.h"
#include "gc/gx/prof/prf.h"
#include "gc/gx/meas/gx_rec.h"
#include "gc/gx/meas/gx_count.h"
#include "gc/gx/setup/compact.h"
#include "gc/gx/setup/rcp.h"
#include "gc/gx/vtx/vtx.h"
#include "gc/gx/xf/xf.h"
#include "gc/mem/gmem.h"
#include "gc/gc_config.h"
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-variable"
#define XF_FAST_TU 1
namespace vg
{
bool xf_no_raw, xf_no_join, xf_no_reuse;
#include "gc/gx/xf/xf_fp.h"
#include "gc/gx/xf/xf_lu.h"
#include "gc/gx/xf/xf.cpp"
#include "gc/gx/xf/xf_prim.cpp"
#include "gc/gx/xf/xf_dir.h"
#include "gc/gx/xf/xc.h"
#ifndef __arm__
static u16 xc_ins[XC_BLK][4];
#endif
#include "gc/gx/xf/xc_rd.h"
#include "gc/gx/xf/xc_pos.h"
#include "gc/gx/xf/xc_lit.h"
#include "gc/gx/xf/xc_tg.h"
#include "gc/gx/xf/xc_tri.h"
#include "gc/gx/xf/xc_clip.h"
#include "gc/gx/xf/xc_list.h"
#include "gc/gx/xf/xc_sel.h"

//---- the state as a key and constants (what x1_key and x1_fill have to do)
static xk_at at_of(const xc_at_t& t)
{
	const vtx_op* o = t.op;
	if (!o)
		return {};
	const bool c = o->kind == VOP_CLR;
	const u8 f = o->fmt, m = c ? 5 : 4;
	return { o->mode, f > m ? m : f, (u8)(c ? 1 : o->cnt), (u8)(c || f >= GX_F_F32 ? 0 : -ilogbf(o->scale)), (u8)t.ofs };
}
static void key_of(xk_key* k)
{
	*k = {};
	k->vb = (u8)xe.vb;
	k->nc = (u8)xo.nc;
	k->nt = (u8)xo.nt;
	k->qo = (xo.flags & SUC_QO) != 0;
	k->ncol = (u8)xf_st.ncol;
	k->ortho = d.ortho;
	k->pm = VCD_PNMTXIDX(d.vcd_lo);
	k->pos = at_of(xa.pos);
	bool ch[2] = { xo.nc > 0 && xf_st.ncol > 0, xo.nc > 1 && xf_st.ncol > 1 }, nrm = false, clr[2] = {};
	for (u32 i = 0; i < xo.nt; i++)
	{
		const xc_tk& t = xt_k[i];
		xk_tg& o = k->tg[i];
		o.kind = t.kind == TK_ZERO ? XG_ZERO : t.kind == TK_CLR   ? XG_CLR
		                                       : t.kind == TK_REG ? XG_REG
		                                                          : 3;
		if (o.kind == XG_ZERO)
			continue;
		o.row = (u8)(t.t.row > 12 && t.t.row < 32 ? 13 : t.t.row);
		if (o.kind != XG_REG)
		{
			ch[t.clr] = true;
			continue;
		}
		o.id = t.t.id;
		o.in = (u8)(t.t.id ? 0 : t.t.IN == 2 && t.t.zm ? 3
		                                               : t.t.IN);
		o.r3 = t.t.r3;
		o.post = (u8)t.post;
		o.q1 = t.q1;
		o.mofs = (u8)(o.in >= 2 ? t.t.mofs : 0);
		nrm = nrm || o.row == 1;
		clr[0] = clr[0] || o.row == 2;
		if (o.row >= 5 && o.row <= 12)
			k->tex[o.row - 5] = at_of(xa.tex[o.row - 5]);
	}
	for (u32 c = 0; c < 2; c++)
	{
		if (!ch[c])
			continue;
		xk_ch& h = k->ch[c];
		bool grey = true;
		for (u32 i = 0; i < 2; i++)
		{
			const u32 t = d.cctl[c][i];
			h.msrc |= (u8)((t & CC_MATSRC ? 1 : 0) << i);
			if (!(t & CC_LIGHT))
				continue;
			h.lit |= (u8)(1 << i);
			h.asrc |= (u8)((t & CC_AMBSRC ? 1 : 0) << i);
			if (!CC_LMASK(t))
				continue;
			h.df[i] = (u8)(CC_DIFF(t) == 3 ? 1 : CC_DIFF(t));
			h.at[i] = (u8)(t >> 9 & 3);
			nrm = nrm || h.df[i] || h.at[i] == 1;
		}
		for (u32 l = 0, n = 0; l < 8; l++)
		{
			const u32 on = (h.lit & 1 && CC_LMASK(d.cctl[c][0]) >> l & 1 ? XK_LC : 0) | (h.lit & 2 && CC_LMASK(d.cctl[c][1]) >> l & 1 ? XK_LA : 0);
			const f32* v = d.lt[l].c;
			if (!on)
				continue;
			h.l[n++] = (u8)on;
			grey = grey && (!(on & XK_LC) || (v[0] == v[1] && v[0] == v[2] && (!(on & XK_LA) || v[3] == v[0])));
		}
		h.grey = grey && h.l[0];
		clr[c] = clr[c] || h.msrc || h.asrc;
	}
	if (nrm)
		k->nrm = at_of(xa.nrm);
	for (u32 c = 0; c < 2; c++)
		if (clr[c])
			k->clr[c] = at_of(xa.clr[c]);
}
//channel c's light n , as it counts them
static u32 light_no(const xk_key* k, u32 c, u32 n)
{
	const u32 m = (k->ch[c].lit & 1 ? CC_LMASK(d.cctl[c][0]) : 0) | (k->ch[c].lit & 2 ? CC_LMASK(d.cctl[c][1]) : 0);
	for (u32 l = 0; l < 8; l++)
		if (m >> l & 1 && !n--)
			return l;
	return 0;
}
//the addresses of the matrices : a copy in ram
#define V_MEM 0x00700000
static u64 v_base;
static u32 word_of(const void* p)
{
	return (u32)((u64)(uintptr_t)p - v_base);
}
static void fill_of(const xk_key* k, const xk_pc* pc, u32 np, u8* o)
{
	for (u32 j = 0; j < np; j++)
	{
		const u32 i = pc[j].i, c = i >> 3;
		f32* f = (f32*)(o + pc[j].ofs);
		u32* w = (u32*)f;
		u32 n = 0;
		auto cp = [&](const f32* p, u32 m) {
			memcpy(f + n, p, m * 4);
			n += m;
		};
		const xf_light* l = &d.lt[pc[j].k >= XKC_LGREY && pc[j].k <= XKC_LK ? light_no(k, c, i & 7) : 0];
		const u32 on = pc[j].k >= XKC_LGREY && pc[j].k <= XKC_LK ? k->ch[c].l[i & 7] : 0;
		const f32 z = 0;
		switch (pc[j].k)
		{
		case XKC_POSM:
			cp(xf_p(XF_POS_MTX + (d.midx_a & 63) * 4), 12);
			break;
		case XKC_PROJ:
			cp(d.proj, 4);
			break;
		case XKC_PROJZ:
			cp(d.proj + 4, 2);
			break;
		case XKC_VPXY:
			cp(xf_st.vp, 2);
			break;
		case XKC_VPZ:
			cp(xf_st.vp + 2, 1);
			cp(xf_st.vp + 5, 1);
			break;
		case XKC_VPO:
			cp(xf_st.vp + 3, 2);
			break;
		case XKC_K12:
			f[0] = 12;
			f[1] = XC_RCP1;
			break;
		case XKC_NRMM:
			cp(xf_p(XF_NRM_MTX + (d.midx_a & 31) * 3), 9);
			f[9] = 0x1.fffffep127f;
			break;
		case XKC_MAT:
			mat_of(i, &w[0], &w[1]);
			break;
		case XKC_AMB:
			amb_of(i, &w[0], &w[1]);
			break;
		case XKC_LGREY:
			cp(l->pos, 3);
			f[3] = l->c[on & XK_LC ? 0 : 3];
			break;
		case XKC_LPOS:
			cp(l->pos, 3);
			cp(&z, 1);
			break;
		case XKC_LCOL:
			for (u32 e = 0; e < 4; e++)
				f[e] = on >> (e == 3) & 1 ? l->c[e] : 0;
			break;
		case XKC_LDIR:
			cp(l->dir, 3);
			cp(&z, 1);
			break;
		case XKC_LATT:
			cp(l->a, 3);
			cp(&z, 1);
			break;
		case XKC_LK:
			cp(l->k, 3);
			cp(&z, 1);
			break;
		case XKC_TEXM2:
		case XKC_TEXM3:
			cp(xt_k[i].t.tm, pc[j].k == XKC_TEXM2 ? 8 : 12);
			break;
		case XKC_POST2:
		case XKC_POST3:
			cp(xt_k[i].pm, pc[j].k == XKC_POST2 ? 8 : 12);
			break;
		case XKC_TSIZE:
			cp(&xp.n[i / 2][i % 2 * 2], 2);
			break;
		case XKC_ARR: {
			const u32 a = i == XKA_POS ? GX_ARR_POS : i == XKA_NRM  ? GX_ARR_NRM
			                                          : i < XKA_TEX ? GX_ARR_CLR0 + i - XKA_CLR
			                                                        : GX_ARR_TEX0 + i - XKA_TEX;
			w[0] = word_of(gptr(gx_cpr.array_base[a] & GX_PA_MASK, 0));
			w[1] = 0 - gx_cpr.array_stride[a];
			break;
		}
		case XKC_FILL:
			if (i == XKA_CLR)
				w[0] = xc_sclr;
			else if (i == XKA_CLR + 1)
				w[0] = 0;
			else if (i == XKA_POS)
				f[0] = f[1] = f[2] = 0;
			else
				cp(i == XKA_NRM ? xc_sv[8] : xc_sv[i - XKA_TEX], 3);
			break;
		case XKC_MEM:
			w[0] = word_of(gptr(V_MEM, 0) + XF_POS_MTX * 4);
			w[1] = word_of(gptr(V_MEM, 0) + XF_NRM_MTX * 4);
			break;
		}
	}
}
//the n vertices at s by today's kernels
static void today(const vtx_plan* p, const u8* const* s, u32 n, const xk_out* o)
{
#ifdef VG_PC
	const u32 cs = np_begin();
#endif
	memcpy(&xw.s[XC_FIRST], s, n * sizeof(*s));
	s = &xw.s[XC_FIRST];
	if (xo.rd)
		xc_run(xl_pos_rd, s, n, 0);
	xc_pofs = xo.pofs;
	XC_MARK(xo.pos);
	xo.pos(s, n, xb_pos, XC_FIRST);
	for (u32 i = 0; i < n; i++)
	{
		memcpy(o->o + i * xe.vb, xw.v[XC_FIRST + i], 16);
		o->ins[i] = xw.code[XC_FIRST + i] ? 0 : 0xFFFF;
	}
	memcpy(o->xy, &xw.xy[XC_FIRST], n * 4);
	memcpy(o->p, xw.p[XC_FIRST / 4], n * 16);
	xc_run(xc_dsteps(), s, n, o->o);
#ifdef VG_PC
	np_end(cs);
#endif
}
}// namespace vg
#pragma GCC diagnostic pop

//---- random numbers
static u32 rs_ = 1;
static u32 fn(u32 n)
{
	rs_ = rs_ * 1664525 + 1013904223;
	return (u32)((u64)(rs_ ^ rs_ >> 15) * n >> 32);
}
//---- a window's triangles : the tests and the groups' boxes in one loop (xc_rec.h : x1_tb) against xc_test and boxes made from what it left , then the
//references in the tiles' lists against each triangle's own tiles
namespace vg
{
static std::vector<u32> vt_l[GX_TILES];
static gx_tlist vt_t[GX_TILES];
static u32 vt_w[GX_TILES][5];
static void vt_chunk(gx_csink*, gx_tlist* t)
{
	const u32 i = (u32)(t - vt_t);
	vt_l[i].insert(vt_l[i].end(), t->w, t->p);
	t->p = t->w = vt_w[i];
	t->e = t->w + 5;
}
static u32 vt_n[8];//windows , drawn , culled , rejected , w/ one for the clipper , references , far groups , wrong
template<u32 T, u32 C>
static void vt_one(u32 cod)
{
	const u32 G = T == XT_JOIN ? 4 : 8, nt = 1 + fn(T == XT_TRIS || T == XT_QUADS ? 62 : XC_WIN - 6), at = T == XT_JOIN || T == XT_STRIP ? XC_FIRST - (T == XT_STRIP ? fn(3) : 0) : 0;
	const bool lst = T == XT_TRIS || T == XT_QUADS;
	static u8 ix[XC_TRI * 3 + 8];
	u32 x = fn(0x4000), y = fn(0x4000), nr = nt, odd = T == XT_STRIP ? fn(2) : 0;
	const u32 sz = fn(4) ? 20u << fn(7) : 0x3FFF, in = fn(4);
	for (u32 i = 0; i < XC_WIN + 8; i++)
	{
		if (!fn(6))
			x = in ? (342 + fn(640)) * 12 : fn(0x4000), y = in ? (342 + fn(528)) * 12 : fn(0x4000);
		else if (fn(12))
			x += fn(sz) - sz / 2, y += fn(sz) - sz / 2;
		x = (s32)x < 0 ? 0 : x > 0x3FFF ? 0x3FFF
		                                : x;
		y = (s32)y < 0 ? 0 : y > 0x3FFF ? 0x3FFF
		                                : y;
		//(the scissor's edge , a pixel's)
		if (!fn(8))
			x = (u32)((xg.lo_b[0] - 22 + (fn(2) ? xg.lo[0] : xg.hi[0])) * 12 + (s32)fn(25) - 12) & 0x3FFF;
		xw.xy[i] = x | y << 16;
		xw.code[i] = cod && !fn(cod == 1 ? 40 : 3) ? 1u << fn(12) : 0;
		if (cod == 2 && xg.oc == 0)
			xw.code[i] = (i / 8 & 1) << XC_RJ_SH;
	}
	if (T == XT_JOIN)
	{
		nr = 0;
		memset(xw.tr, 0, sizeof(xw.tr));
		memset(xw.te, 0, sizeof(xw.te));
		for (u32 i = 0, o = 0; i < nt; i++)
		{
			o = fn(5) ? o ^ 1 : 0;
			//(the last place is one always)
			const bool on = fn(3) || i == nt - 1;
			xw.tr[XC_FIRST + i] = on ? o ? XC_ODD : 1 : 0;
			xw.te[XC_FIRST + i] = on ? 255 : 0;
			nr += on;
		}
	}
	if (lst)
		for (u32 i = 0; i < nt * 3 + 4; i++)
			ix[i] = (u8)fn(XC_WIN);
	//as it was
	static u32 c3[XC_TRI * 3 + 8], x3[XC_TRI * 3 + 8];
	const u32 *cp = xw.code + at, *xp = xw.xy + at;
	if (lst)
	{
		for (u32 i = 0; i < nt * 3 + 4; i++)
			c3[i] = xw.code[ix[i]], x3[i] = xw.xy[ix[i]];
		cp = c3;
		xp = x3;
	}
	xc_test<T, C>(cp, xp, nt, odd);
	const u32 n0[4] = { xk.rej, xk.cull, xk.nd, xk.nc };
	static u8 k0[XC_TRI + 8], t0[XC_TRI / 8 + 2][4][8];
	static x1_gb g0[XC_TRI / 4 + 4];
	memcpy(k0, xk.k, sizeof(k0));
	x1_boxes<G>();
	memcpy(g0, x1_g, sizeof(g0));
	memcpy(t0, x1_tl, sizeof(t0));
	//in one
	const u32 *a = xw.xy + at, *c = xw.code + at;
	u32 st = 1;
	if (lst)
	{
		x1_gather<T>(xw.xy, x1_gx[0], ix, nt);
		x1_gather<T>(xw.code, x1_gc[0], ix, nt);
		a = x1_gx[0];
		c = x1_gc[0];
		st = X1_GST;
	}
	memset(x1_g, 0x5A, sizeof(x1_g));
	memset(x1_tl, 0x5A, sizeof(x1_tl));
	xt_tb[T == XT_JOIN][C][cod != 0](a, c, st, nt, nr, lst ? X1_LIST : odd);
	vt_n[0]++;
	u32 bad = xk.n != nt || (xk.nc != 0) != (n0[3] != 0);
	if (n0[3])
	{
		vt_n[4]++;
		vt_n[7] += bad;
		return;
	}
	bad |= xk.rej != n0[0] || xk.cull != n0[1] || xk.nd != n0[2];
	for (u32 i = 0; i < nt; i++)
		for (u32 k = 0; k < (k0[i] & 1 ? 4u : 1u); k++)
			bad |= x1_tl[i / 8][k][i & 7] != t0[i / 8][k][i & 7];
	u32 far = 0;
	for (u32 i = 0; i < (nt + G - 1) / G; i++)
	{
		u32 m = 0;
		memcpy(&m, g0[i].c, 4);
		bad |= memcmp(x1_g[i].c, g0[i].c, 8) != 0;
		if (m)
			bad |= memcmp(&x1_g[i], &g0[i], 4) != 0, far += g0[i].w > 3 || g0[i].h > 3;
	}
	vt_n[1] += n0[2];
	vt_n[2] += n0[1];
	vt_n[3] += n0[0];
	vt_n[6] += far;
	if (!bad)
	{
		static gx_csink cs;
		std::vector<u32> want[GX_TILES];
		cs.tl = vt_t;
		cs.chunk = vt_chunk;
		xs = &cs;
		for (u32 i = 0; i < GX_TILES; i++)
			vt_l[i].clear(), vt_t[i].p = vt_t[i].w = vt_t[i].e = vt_w[i];//(an empty one is at its end)
		const u32 o = fn(1000) * 4, n = T == XT_JOIN ? x1_refs<4, false>(o) : T == XT_STRIP ? x1_refs<8, false>(o)
		                                                                                    : x1_refs<8, true>(o);
		u32 all = 0;
		for (u32 i = 0; i < nt; i++)
		{
			if (!(k0[i] & 1))
				continue;
			const u8* q = &t0[i / 8][0][i & 7];
			const u32 r = (o / 4 + i / 8 * (lst ? 2 : 1)) << GV_REF_AT_SH | (lst ? GV_REF_LIST : 0), b = 1u << (i & 7);
			for (u32 ty = q[8]; ty <= q[24]; ty++)
				for (u32 tx = q[0]; tx <= q[16]; tx++)
				{
					std::vector<u32>& w = want[tx + ty * GX_TILES_X];
					//(a strips' record : its two halves are references of their own)
					if (!w.empty() && !((w.back() ^ r) >> GV_REF_AT_SH) && (G == 8 || i % 8 < 4 || (w.back() & 0xF0)))
						w.back() |= b;
					else
						w.push_back(r | b), all++;
				}
		}
		//(far ones may have gone to the half before)
		u32 got = 0;
		for (u32 i = 0; i < GX_TILES; i++)
		{
			vt_chunk(&cs, &vt_t[i]);
			got += (u32)vt_l[i].size();
			for (std::vector<u32>* v : { &vt_l[i], &want[i] })
			{
				u32 e = 0;
				for (u32 w : *v)
					if (e && !(((*v)[e - 1] ^ w) >> GV_REF_AT_SH))
						bad |= ((*v)[e - 1] & w & 255) != 0, (*v)[e - 1] |= w;
					else
						(*v)[e++] = w;
				v->resize(e);
			}
			bad |= vt_l[i] != want[i];
		}
		bad |= n != got || (!far && n != all);
		vt_n[5] += n;
		xs = 0;
	}
	vt_n[7] += bad;
}
template<u32 T>
static void vt_cull(u32 cod)
{
	const u32 c = fn(3);
	c == 0 ? vt_one<T, 0>(cod) : c == 1 ? vt_one<T, 1>(cod)
	                                    : vt_one<T, 2>(cod);
}
static void vt_all(u32 n)
{
	const auto bp = gx_bp;
	memset(vt_n, 0, sizeof(vt_n));
	for (u32 i = 0; i < n; i++)
	{
		if (!(i & 15))
		{
			//(no multisampling : no records there)
			const u32 l = fn(4) ? 342 : fn(900), t = fn(4) ? 342 : fn(900);
			gx_bp.bp[BP_PE_CTRL] = 0;
			gx_bp.bp[BP_GENMODE] = 0;
			gx_bp.bp[BP_SCISSOR_TL] = t | l << 12;
			gx_bp.bp[BP_SCISSOR_BR] = (t + fn(528)) | (l + fn(640)) << 12;
			gx_bp.bp[BP_SCISSOR_OFS] = fn(4) ? 171 | 171 << 10 : (l + fn(20)) / 2 | (t + fn(20)) / 2 << 10;
			xc_tests();
			x1_tbk();
			xg.oc = fn(4) ? XC_OC : 0;
			xg.rj = fn(4) ? ~0u : 0;
		}
		const u32 cod = fn(3);
		switch (fn(4))
		{
		case 0:
			vt_cull<XT_TRIS>(cod);
			break;
		case 1:
			vt_cull<XT_QUADS>(cod);
			break;
		case 2:
			vt_cull<XT_STRIP>(cod);
			break;
		default:
			vt_cull<XT_JOIN>(cod);
			break;
		}
	}
	gx_bp = bp;
}
}// namespace vg
static f32 fr(f32 lo, f32 hi)
{
	return lo + (hi - lo) * ((f32)fn(1 << 20) / (1 << 20));
}
static f32 fbits(u32 x)
{
	f32 f;
	memcpy(&f, &x, 4);
	return f;
}
static bool v_fin;//no inf , no nan
static f32 hard()
{
	static const u32 v[] = { 0, 0x80000000, 0x7FC00000, 0xFFC12345, 0x7F800001, 0x7F800000, 0xFF800000, 1, 0x80000001, 0x007FFFFF, 0x00800000, 0x80800000,
	                         0x7F7FFFFF, 0xFF7FFFFF, 0x3F800000, 0xBF800000, 0x3F7FFFFF, 0x34FFFFFF, 0x35000000, 0xB5000000, 0x35000001, 0x4B000000, 0x4F000000, 0xCF000000, 0x7E800000,
	                         0x7E7FFFFF, 0x60000000, 0xE0000000, 0x20000000, 0x1F800000, 0x5F000000 };
	const u32 i = fn(sizeof(v) / 4 + 3), x = i < sizeof(v) / 4 ? v[i] : fn(~0u) ^ fn(~0u) << 16;
	return fbits(v_fin && (x & 0x7F800000) == 0x7F800000 ? x ^ 0x40000000 : x);
}
//how hard : one of n
static u32 v_hard;
static bool v_int;//whole numbers : vertices on the planes
static f32 fv(f32 lo, f32 hi)
{
	const f32 x = v_hard && !fn(v_hard) ? hard() : fr(lo, hi);
	return v_int && fabsf(x) < 8 ? rintf(x) : x;
}

//---- a random type of vertex and its state
enum
{
	F_HB,//what the homebrew draws (docs : order of the types , 1)
	F_READ,//every format , from everywhere
	F_CLR,//.. of a color , and where the channels take theirs from
	F_GREY,//lights of one color
	F_LIGHT,//any light
	F_CH2,//two channels
	F_TG,//texgens , their matrices
	F_Q,//q , post matrices
	F_PM,//matrices by the vertex
	F_ALL,
	F_N
};
static const char* const f_name[F_N] = { "homebrew", "readers", "colors", "grey lights", "lights", "two channels", "texgens", "q , post", "matrix indices", "all" };
#define V_ARR 0x00600000
#define V_ARR_SZ 0x8000
#define V_N 60
static vtx_plan vp;
static u8 strm[(V_N + 4) * 160 + 16];
static const u8* vs[V_N + 4];
static u32 vofs[21];

static vtx_op* op(u32 kind, u32 mode, u32 slot, u32 fmt, u32 cnt, u32 fb)
{
	static const u8 cb[8] = { 1, 1, 2, 2, 4, 4, 4, 4 }, kb[8] = { 2, 3, 4, 2, 3, 4, 4, 4 };
	vtx_op* o = &vp.op[vp.nops];
	vofs[vp.nops++] = vp.size;
	*o = {};
	o->kind = (u8)kind;
	o->mode = (u8)mode;
	o->slot = (u8)slot;
	o->fmt = (u8)fmt;
	o->cnt = (u8)cnt;
	o->csz = kind <= VOP_TEXMTX ? 1 : kind == VOP_CLR ? kb[fmt]
	                                                  : cb[fmt];
	o->arr = (u8)(kind == VOP_POS ? GX_ARR_POS : kind == VOP_NRM   ? GX_ARR_NRM
	                                             : kind == VOP_CLR ? GX_ARR_CLR0 + slot
	                                                               : GX_ARR_TEX0 + slot);
	o->nidx = 1;
	o->scale = kind == VOP_CLR || fmt >= GX_F_F32 ? 1 : ldexpf(1, -(int)fb);
	vp.size += vtx_op_size(o);
	return o;
}
static u32 any_mode(u32 f)
{
	return f == F_HB ? (fn(4) ? 1 : 3) : f == F_READ || f == F_ALL ? 1 + fn(3)
	                                                               : (fn(3) ? 1 : 1 + fn(3));
}
static u32 any_fb(u32 f)
{
	return fn(4) ? fn(16) : fn(32);
}
static void vertex_type(u32 f, u32 nt)
{
	static u32 builds = 1u << 30;
	vp = {};
	vp.valid = true;
	vp.build = ++builds;
	u32 lo = 0, hi = 0;
	const bool hb = f == F_HB;
	if (f == F_PM || (f == F_ALL && !fn(4)))
	{
		if (fn(4))
		{
			lo |= 1;
			op(VOP_PNMTX, 1, 0, 0, 1, 0);
		}
		for (u32 i = 0; i < 8; i++)
			if (fn(2))
			{
				lo |= 2u << i;
				op(VOP_TEXMTX, 1, i, 0, 1, 0);
			}
	}
	const bool ints = f == F_READ || f == F_ALL || !fn(6);
	u32 m = any_mode(f);
	if (hb || fn(30))
	{
		lo |= m << 9;
		op(VOP_POS, m, 0, ints ? fn(6) : GX_F_F32, fn(4) ? 3 : 2, any_fb(f));
	}
	if (fn(8) && !(hb && !fn(3)))
	{
		m = any_mode(f);
		lo |= m << 11;
		const u32 t = ints ? fn(6) : GX_F_F32;
		vtx_op* o = op(VOP_NRM, m, 0, t, fn(hb ? 40 : 6) ? 3 : 9, t == GX_F_S8 ? 6 : t == GX_F_S16 ? 14
		                                                                                           : 0);
		if (o->cnt == 9 && m > 1 && fn(2))
		{
			o->nidx = 3;
			vp.size = vofs[vp.nops - 1] + vtx_op_size(o);
		}
	}
	for (u32 c = 0; c < 2; c++)
		if (fn(c ? 3 : 8) && !(hb && c))
		{
			m = any_mode(f);
			lo |= m << (13 + c * 2);
			op(VOP_CLR, m, c, f == F_CLR || f == F_READ ? fn(8) : fn(5) && !hb ? 5
			                                                      : hb         ? 5
			                                                                   : fn(6),
			   1, 0);
		}
	for (u32 i = 0; i < 8; i++)
		if (i < nt ? fn(12) != 0 : !fn(20))
		{
			m = any_mode(f);
			hi |= m << (i * 2);
			op(VOP_TEX, m, i, ints ? fn(6) : GX_F_F32, fn(6) ? 2 : 1, any_fb(f));
		}
	gx_cpr.vcd[0] = lo;
	gx_cpr.vcd[1] = hi;
	for (u32 i = 0; i < 16; i++)
	{
		gx_cpr.array_base[i] = V_ARR + i * V_ARR_SZ + fn(32);
		gx_cpr.array_stride[i] = fn(8) ? fn(40) : fn(256);
	}
	//(floats aren't one over the other)
	for (u32 i = 0; i < vp.nops; i++)
		if (vp.op[i].mode > 1 && vp.op[i].kind != VOP_CLR && vp.op[i].fmt >= GX_F_F32)
			gx_cpr.array_stride[vp.op[i].arr] = fn(10) ? 12 + fn(40) : 0;
	gx_cpr.arr_gen++;
}
static void mem_f(u32 a, f32 x)
{
	memcpy(&gx_xf.mem[a], &x, 4);
}
static void reg_f(u32 a, f32 x)
{
	memcpy(&gx_xf.reg[a - XF_REG_BASE], &x, 4);
}
static void reg_u(u32 a, u32 x)
{
	gx_xf.reg[a - XF_REG_BASE] = x;
}
static u32 any_color()
{
	return fn(3) ? fn(~0u) : fn(2) * 0xFFFFFFFF;
}
//lights and what they are on for , grey : one color
static u32 lights(u32 f, u32 i)
{
	const u32 nl = fn(6) ? 1 + fn(f == F_HB ? 3 : 4) : fn(9);
	u32 m = 0;
	for (u32 k = 0; k < nl; k++)
		m |= 1u << fn(8);
	u32 c = CC_LIGHT | (m & 15) << 2 | (m >> 4) << 11;
	c |= (f == F_HB ? (fn(4) ? 2 : fn(4)) : fn(4)) << 7;
	return c | (f == F_HB ? (fn(3) ? 2 : fn(4)) : fn(4)) << 9;
}
static void state(u32 f)
{
	const bool two = f == F_CH2 || (f == F_ALL && fn(2)) || !fn(12);
	const u32 nc = two ? 2 : fn(16) ? 1
	                                : 0,
	          ncol = two ? (fn(8) ? 2 : fn(3)) : fn(12) ? 1
			                                            : fn(3);
	const u32 nt = f == F_TG || f == F_Q || f == F_PM ? 1 + (fn(3) ? fn(3) : fn(8)) : f == F_ALL ? fn(9)
	                                                                                             : fn(3);
	vertex_type(f, nt);
	gx_bp.bp[BP_GENMODE] = nt | nc << 4;
	gx_bp.seq++;
	for (u32 i = 0; i < 16; i++)
		gx_bp.bp[BP_TC_SCALE + i] = fn(3) ? (8u << fn(8)) - 1 : fn(1024);
	const bool ortho = fn(3) == 0;
	reg_u(XF_NUM_COLORS, ncol);
	reg_u(XF_NUM_TEXGENS, fn(12) ? nt : fn(9));
	reg_u(XF_PROJ_TYPE, ortho);
	reg_u(XF_CLIP_DISABLE, 0);
	const u32 lit = f == F_HB ? !fn(2) : f == F_GREY || f == F_LIGHT || f == F_CH2 ? fn(10) != 0
	                                     : f == F_ALL                              ? fn(3) != 0
	                                                                               : !fn(6);
	for (u32 c = 0; c < 2; c++)
	{
		u32 r = fn(2) | (fn(2) ? 0x40 : 0), a = fn(2) | (fn(2) ? 0x40 : 0);
		if (lit)
		{
			r |= fn(8) ? lights(f, 0) : 0;
			a |= fn(3) ? (fn(2) ? r & ~0x41u : lights(f, 1)) : 0;
		}
		reg_u(XF_COLOR_CTRL0 + c, r);
		reg_u(XF_ALPHA_CTRL0 + c, a);
	}
	//texgens
	const bool dual = f == F_Q ? fn(4) != 0 : (f == F_ALL || f == F_PM) && fn(2);
	reg_u(XF_DUALTEX, dual);
	for (u32 i = 0; i < 8; i++)
	{
		u32 t = (f == F_HB || fn(3) ? 5 + i : fn(14)) << 7;
		if (f >= F_TG)
			t = (fn(3) ? 5 + fn(8) : fn(16)) << 7;
		if ((t >> 7) == 3 || (t >> 7) == 4)
			t = 1 << 7;
		if (f >= F_TG || !fn(8))
			t |= (fn(5) ? 0 : 2 + fn(2)) << 4;
		if (f == F_Q || (f >= F_TG && !fn(3)))
			t |= fn(3) ? 2 : 0;
		t |= f >= F_TG && fn(2) ? 4 : 0;
		reg_u(XF_TEXGEN + i, t);
		reg_u(XF_POST + i, fn(8) * 3 | (fn(2) ? 0 : 0x100));
	}
	reg_u(XF_MATIDX_A, fn(10) * 3 | (30 + fn(4) * 3) << 6 | (30 + fn(4) * 3) << 12 | (30 + fn(4) * 3) << 18 | (30 + fn(4) * 3) << 24);
	reg_u(XF_MATIDX_B, (30 + fn(4) * 3) | (30 + fn(4) * 3) << 6 | (30 + fn(4) * 3) << 12 | (30 + fn(4) * 3) << 18);
}
//the numbers in it . what the kernels are chosen by (rows of 1 0 0 0 , a light's grey) by sel , as long as that's the same
static void values(u32 f, u32 sel)
{
	const u32 rs = rs_;
	v_int = fn(6) == 0;
	const bool ortho = gx_xf.reg[XF_PROJ_TYPE - XF_REG_BASE] & 1;
	const f32 sz = fn(2) ? 1.0f : fr(0.01f, 100);
	for (u32 r = 0; r < 64; r++)
		for (u32 e = 0; e < 4; e++)
			mem_f(r * 4 + e, r < 30 ? (e < 3 ? fv(-1, 1) : r % 3 == 2 && !ortho ? fv(-4, 0)
			                                                                    : fv(-0.5f, 0.5f))
			                        : fv(-2, 2));
	for (u32 r = 0; r < 96; r++)
		mem_f(XF_NRM_MTX + r, fv(-1, 1));
	for (u32 r = 0; r < 64; r++)
		for (u32 e = 0; e < 4; e++)
			mem_f(XF_POST_MTX + r * 4 + e, fv(-2, 2));
	for (u32 i = 0; i < 8; i++)
	{
		const u32 b = XF_LIGHTS + i * 16;
		gx_xf.mem[b + 3] = any_color();
		for (u32 e = 0; e < 3; e++)
		{
			mem_f(b + 4 + e, fn(3) ? fv(-1, 2) : (f32)(e == 0));
			mem_f(b + 7 + e, fn(3) ? fv(-0.2f, 2) : (f32)(e == 0));
			mem_f(b + 10 + e, fv(-4, 4) * sz);
			mem_f(b + 13 + e, fv(-1, 1));
		}
	}
	for (u32 i = 0; i < 6; i++)
		reg_f(XF_PROJ + i, v_int   ? (i == 1 || i == 3 ? 0 : i >= 4 ? -1.0f
		                                                            : 1.0f)
		                   : fn(4) ? (i == 4 ? -0.5f : i == 5  ? (ortho ? -0.5f : -1.5f)
		                                               : i & 1 ? 0
		                                                       : 1.0f)
		                           : fv(-2, 2));
	static const f32 vp0[6] = { 320, -240, 16777215.0f, 342 + 320, 342 + 240, 16777215.0f };
	for (u32 i = 0; i < 6; i++)
		reg_f(XF_VIEWPORT + i, fn(12) ? vp0[i] : fv(-1000, 1000));
	for (u32 i = 0; i < 2; i++)
	{
		reg_u(XF_AMBIENT0 + i, any_color());
		reg_u(XF_MATERIAL0 + i, any_color());
	}
	//by sel
	rs_ = sel;
	bool id = false;
	for (u32 r = 30; r < 64; r++)
		if ((id = r % 3 ? id : fn(8) < (f == F_HB ? 6u : 2u)) || !fn(4))
			for (u32 e = 0; e < 4; e++)
				mem_f(r * 4 + e, r % 3 == 2 ? (f32)(e == 3) : (f32)(e == r % 3));
	for (u32 r = 0; r < 64; r++)
		if (fn(r % 3 == 2 ? 2 : 3) == 0)
			for (u32 e = 0; e < 4; e++)
				mem_f(XF_POST_MTX + r * 4 + e, r % 3 == 2 ? (f32)(e == 2 + (fn(2))) : (f32)(e == r % 3));
	const bool grey = f == F_GREY || (f == F_HB && fn(4)) || !fn(3);
	for (u32 i = 0; i < 8 && grey; i++)
	{
		u32& c = gx_xf.mem[XF_LIGHTS + i * 16 + 3];
		c = (c >> 24) * 0x01010101;
	}
	rs_ = rs + 1;
	fn(2);
	memcpy(gptr(V_MEM, 0), gx_xf.mem, sizeof(gx_xf.mem));
	//what the vertices don't have
	for (u32 i = 0; i < 16; i++)
		memcpy(vg::sv.ring[i], &(const u32&)gx_xf.mem[XF_LIGHTS + 3], 4);
	for (u32 i = 0; i < 3; i++)
		vg::sv.nrm[i] = fv(-1, 1);
	for (u32 i = 0; i < 8; i++)
		for (u32 e = 0; e < 2; e++)
			vg::sv.tex[i][e] = fv(-2, 2);
}
//an element's floats at the end e (they go down from there)
static void put_f(u8* e, u32 n, f32 lo, f32 hi)
{
	for (u32 i = 0; i < n; i++)
	{
		const f32 x = fv(lo, hi);
		memcpy(e - i * 4 - 4, &x, 4);
	}
}
static u32 min_(u32 a, u32 b)
{
	return a < b ? a : b;
}
static void vertices(u32 n)
{
	for (u32 i = 0; i < sizeof(strm); i++)
		strm[i] = (u8)fn(256);
	for (u32 a = 0; a < 16; a++)
	{
		//(floats from the array's base on , by its stride)
		const u32 b = gx_cpr.array_base[a], sd = gx_cpr.array_stride[a];
		const vtx_op* o = 0;
		for (u32 i = 0; i < vp.nops; i++)
			if (vp.op[i].mode > 1 && vp.op[i].arr == a)
				o = &vp.op[i];
		if (!o)
			continue;
		for (u32 i = 0; i < V_ARR_SZ - 64; i += 4)
		{
			const u32 x = fn(~0u);
			memcpy(gptr(V_ARR + a * V_ARR_SZ + i, 4), &x, 4);
		}
		if (o->kind != VOP_CLR && o->fmt >= GX_F_F32)
			for (u32 i = 0; i < 600; i++)
				put_f(gptr(b + i * sd, 0), o->cnt, o->kind == VOP_TEX ? -2.0f : -1.0f, o->kind == VOP_TEX ? 2.0f : 1.0f);
	}
	const u32 n4 = (n + 3) & ~3u;
	for (u32 i = 0; i < n4; i++)
	{
		if (i >= n)
		{
			vs[i] = vs[n - 1];
			continue;
		}
		u8* e = strm + sizeof(strm) - 8 - i * vp.size;
		vs[i] = e;
		for (u32 k = 0; k < vp.nops; k++)
		{
			const vtx_op* o = &vp.op[k];
			u8* p = e - vofs[k];
			if (o->mode > 1)
				for (u32 j = 0; j < o->nidx; j++)
				{
					const u32 x = fn(o->mode == GX_VA_INDEX8 ? 255 : gx_cpr.array_stride[o->arr] ? min_((V_ARR_SZ - 128) / gx_cpr.array_stride[o->arr], 600)
					                                                                             : 0xFFFF);
					if (o->mode == GX_VA_INDEX8)
						p[-(s32)j - 1] = (u8)x;
					else
						p[-(s32)j * 2 - 2] = (u8)x, p[-(s32)j * 2 - 1] = (u8)(x >> 8);
				}
			else if (o->kind != VOP_CLR && o->kind > VOP_TEXMTX && o->fmt >= GX_F_F32)
				put_f(p, o->cnt, o->kind == VOP_TEX ? -2.0f : -1.0f, o->kind == VOP_TEX ? 2.0f : 1.0f);
			else if (o->kind == VOP_CLR && !fn(4))
				memset(p - o->csz, fn(2) * 255, o->csz);
		}
	}
}

//---- both of them
struct v_out
{
	alignas(16) u8 o[(V_N + 5) * 120];
	alignas(16) f32 p[(V_N + 5) * 4];
	alignas(16) u32 xy[V_N + 8];
	alignas(16) u16 ins[V_N + 8];
};
static v_out oa, ob;
static nir_arena *ar, *arp;//(the position kernel's own)
alignas(16) static u8 kb[XK_KB];
static char err[256];
static xk_key key;
static u32 vn;//vertices

static void decode_now()
{
	vg::xf_new = vg::lt_new = vg::xs_new = true;
	vg::xc_state(&vp);
	//the one difference : of two texcoords , one as it is and one through a matrix , today's fused kernel takes both through theirs .
	//a * 1 + b * 0 + 0 is a , unless b is inf or a nan (then today's is a nan , 0 in the vertex) . no such numbers for these
	v_fin = false;
	bool two = false;
	for (const vg::xc_st* q = vg::xc_dsteps(); q->fn; q += q->skip)
		two = two || q->skip == 2;
	if (!two || vg::xt_k[0].t.id == vg::xt_k[1].t.id)
		return;
	v_fin = true;
	for (u32 i = 0; i < 36; i++)
		if (!isfinite(vg::xc_sv[i / 4][i & 3]))
			vg::xc_sv[i / 4][i & 3] = 0.5f;
}
static void ref_run()
{
	memset(&oa, 0xA5, sizeof(oa));
	const xk_out a = { oa.o, oa.p, oa.xy, oa.ins };
	vg::today(&vp, vs, (vn + 3) & ~3u, &a);
}
static bool gen_run(const nfn& f)
{
	xk_pc pc[XK_PCS];
	u32 bytes;
	const u32 np = xk_consts(&key, pc, &bytes);
	memset(kb, 0xEE, sizeof(kb));
	vg::fill_of(&key, pc, np, kb);
	memset(&ob, 0xA5, sizeof(ob));
	const xk_out b = { ob.o, ob.p, ob.xy, ob.ins };
	return xk_eval(f, vs, (s32)vn, kb, &b, vg::v_base, err, sizeof(err));
}
static const char* where()
{
	return memcmp(oa.p, ob.p, sizeof(oa.p)) ? "clip" : memcmp(oa.xy, ob.xy, sizeof(oa.xy))      ? "xy"
	                                                   : memcmp(oa.ins, ob.ins, sizeof(oa.ins)) ? "inside"
	                                                     : memcmp(oa.o, ob.o, sizeof(oa.o))     ? "vertex"
	                                                                                            : 0;
}
static void show(u32 f, const char* w)
{
	char nm[XK_NAME];
	printf("gx_vgen : %s , %s differ : %s\n", f_name[f], w, xk_name(&key, nm));
	const u32 vb = key.vb, n4 = (vn + 3) & ~3u;
	u32 k = 0;
	for (u32 i = 0; i < n4 * 4 && k < 4; i++)
		if (memcmp(&oa.p[i], &ob.p[i], 4))
			k++, printf("  p[%u][%u] %08X , today %08X\n", i / 16, i % 16, vg::xf_bits(ob.p[i]), vg::xf_bits(oa.p[i]));
	for (u32 i = 0; i < n4 * vb && k < 8; i += 4)
		if (memcmp(oa.o + i, ob.o + i, 4))
			k++, printf("  vertex %u word %u : %08X , today %08X\n", i / vb, i % vb / 4, *(u32*)(ob.o + i), *(u32*)(oa.o + i));
}
static bool make(nfn& f)
{
	xk_gen(f, ar, &key);
	return nir_validate(f, err, sizeof(err));
}

//---- keys that can't be , by reason
struct cant
{
	const char* w;
	u32 n;
	char ex[XK_NAME];
};
static cant cl[32];
static u32 cn;
static void cant_add(const char* w)
{
	u32 i = 0;
	while (i < cn && strcmp(cl[i].w, w))
		i++;
	if (i == cn && cn < 32)
	{
		cl[i].n = 0;
		cl[cn++].w = w;
		xk_name(&key, cl[i].ex);
	}
	if (i < 32)
		cl[i].n++;
}

//a good key , one thing changed : the reason there is for it
static void t_refused()
{
	xk_key g = {};
	g.vb = 24;
	g.nc = g.nt = g.ncol = 1;
	g.pos = { 1, 4, 3, 0, 0 };
	g.nrm = { 1, 4, 3, 0, 12 };
	g.clr[0] = { 1, 5, 1, 0, 24 };
	g.tex[0] = { 1, 4, 2, 0, 28 };
	g.ch[0].msrc = 3;
	g.tg[0] = { XG_REG, 5, 0, 0, 0, 0, 1, 0 };
	CHECK(!xk_cant(&g));
	u32 n = 0;
	auto no = [&](const char* w, auto ch) {
		xk_key k = g;
		ch(k);
		const char* x = xk_cant(&k);
		n++;
		if (!x || strcmp(x, w))
			fails++, printf("gx_vgen : \"%s\" , not \"%s\"\n", x ? x : "it can be", w);
	};
	no("counts that don't fit together", [](xk_key& k) { k.vb = 32; });
	no("counts that don't fit together", [](xk_key& k) { k.nc = 3; });
	no("counts that don't fit together", [](xk_key& k) { k.nt = 9; });
	no("a mode there isn't", [](xk_key& k) { k.pos.mode = 4; });
	no("a count of components there isn't", [](xk_key& k) { k.tex[0].cnt = 0; });
	no("more than 31 fraction bits", [](xk_key& k) { k.pos.fb = 32; });
	no("a normal w/o 3 components", [](xk_key& k) { k.tg[0].row = 1; k.nrm.cnt = 2; });
	no("a texgen of another kind (emboss)", [](xk_key& k) { k.tg[0].kind = 3; });
	no("a texgen from the binormal or tangent", [](xk_key& k) { k.tg[0].row = 3; });
	no("a texgen from the binormal or tangent", [](xk_key& k) { k.tg[0].row = 4; });
	no("a texgen form there isn't", [](xk_key& k) { k.tg[0].post = 5; });
	no("a color texgen of no channel", [](xk_key& k) { k.tg[0] = { XG_CLR, 34, 0, 0, 0, 0, 1, 0 }; });
	no("a q and no place for it", [](xk_key& k) { k.tg[0].r3 = 1; });
	no("too many constants", [](xk_key& k) {
		k.nc = k.ncol = 2;
		k.vb = 32;
		for (xk_ch& h : k.ch)
		{
			h = {};
			h.lit = 3;
			h.at[0] = h.at[1] = 3;
			memset(h.l, 3, 8);
		}
	});
	printf("gx_vgen : %u refused keys\n", n);
}

static u32 most_n, most_v, most_g;
//(what xk_sched has room for : 1024 ops , 768 values)
static u32 neon_values(const nfn& f)
{
	u32 v = 0;
	for (u32 i = 0; i < f.nseq; i++)
		v += xv_size(f.n[f.seq[i]].ty) ? kOps[f.n[f.seq[i]].op].nr : 0;
	return v;
}
static void sizes(const nfn& f)
{
	//ops , neon's values , groups as the scheduler counts them
	u32 g = 0, lx = 0;
	const u32 v = neon_values(f);
	static u8 seen[NIR_JIT_MAXPOOL];
	memset(seen, 0, sizeof(seen));
	for (u32 i = 0; i < f.nseq; i++)
	{
		const irn& n = f.n[f.seq[i]];
		if (n.op == OP_a32_vstl && !seen[pool_idx(n.a[0])])
			seen[pool_idx(n.a[0])] = 1, g++;
		if (n.op == OP_a32_vldc && xvm_x(f.aux[f.seq[i]]) > lx)
			lx = xvm_x(f.aux[f.seq[i]]), g++;
	}
	static const bool say = getenv("NGC_VGEN_SAY");
	char nm[XK_NAME];
	if (say)
		printf("size %u %u %u : %s\n", f.nseq, v, g, xk_name(&key, nm));
	most_n = f.nseq > most_n ? f.nseq : most_n;
	most_v = v > most_v ? v : most_v;
	most_g = g > most_g ? g : most_g;
}

//---- .. and to code
#define V_CODE 16384
static xk_bw* bw;//0 : not to code
static u8* cmem;
static u32 cd_n[2], cd_spill, cd_runs, cd_bytes, cd_most;
//f's code to cmem , false : it can't yet (counted)
static bool code_of(nfn& f, u32 i)
{
	//(most of them the quick way : 2000 moves are the scheduler's , not another way through the back end)
	const qs_par p = { i % 8 ? 2u : 8u, i % 8 ? 20u : 2000u, i + 1, { (u8)(i % 5 == 1 ? 28 : 0) } };
	xk_bres r;
	cbuf c;
	cb_init(c, cmem, V_CODE, (u64)(uintptr_t)cmem);
	const bool ok = xk_back(f, &p, c, &r, bw);
	cd_n[ok]++;
	if (!ok)
	{
		cant_add(r.why);
		//(what it had begun is in f)
		xk_gen(f, ar, &key);
		return false;
	}
	cd_spill += r.spills != 0;
	cd_bytes += c.len;
	cd_most = c.len > cd_most ? c.len : cd_most;
#ifdef __arm__
	__builtin___clear_cache((char*)cmem, (char*)cmem + c.len);
#endif
	return true;
}
//the code on the constants gen_run left
static void code_run()
{
#ifdef __arm__
	memset(&ob, 0xA5, sizeof(ob));
	const xk_out b = { ob.o, ob.p, ob.xy, ob.ins };
	((xk_fn*)(void*)cmem)(vs, (s32)vn, kb, &b);
	cd_runs++;
#endif
}

//the position kernel of key , the window ref_run had : its three results , no byte of a vertex . f : its rows , made for a new type (nw)
static nfn fp;
static u8* pmem;
static u32 pn;
static const char* pos_same(bool nw)
{
	static bool code;
	const xk_key full = key;
	xk_pos_key(&full, &key);
	const char* w = xk_cant(&key);
	if (!w && nw)
	{
		xk_gen(fp, arp, &key);
		pn++;
		code = false;
		if (!nir_validate(fp, err, sizeof(err)))
			w = err;
		else if (bw)
		{
			const qs_par p = { pn % 8 ? 2u : 8u, pn % 8 ? 20u : 2000u, pn };
			xk_bres r;
			cbuf c;
			cb_init(c, pmem, V_CODE, (u64)(uintptr_t)pmem);
			code = xk_back(fp, &p, c, &r, bw);
			w = code ? 0 : r.why;//(there's none it can't)
#ifdef __arm__
			__builtin___clear_cache((char*)pmem, (char*)pmem + c.len);
#endif
		}
	}
	static u8 was[sizeof(oa.o)];
	memcpy(was, oa.o, sizeof(was));
	memset(oa.o, 0xA5, sizeof(oa.o));
	if (!w)
		w = gen_run(fp) ? where() : err;
#ifdef __arm__
	if (!w && code)
	{
		memset(&ob, 0xA5, sizeof(ob));
		const xk_out b = { 0, ob.p, ob.xy, ob.ins };
		((xk_fn*)(void*)pmem)(vs, (s32)vn, kb, &b);
		w = where();
	}
#endif
	memcpy(oa.o, was, sizeof(was));
	key = full;
	return w;
}

static void t_same(u32 mul)
{
	static const u32 cnt[F_N] = { 150, 300, 150, 250, 250, 150, 250, 400, 400, 250 };
	static const u32 h_rate[4] = { 0, 200, 40, 8 };
	nfn f;
	vg::xc_cov = true;
	for (u32 fam = 0; fam < F_N; fam++)
	{
		u32 bad = 0, made = 0, no = 0, big = 0;
		bool code = false, pnw = false;
		for (u32 i = 0; i < cnt[fam] * mul && bad < 3; i++)
		{
			state(fam);
			const u32 sel = fn(~0u);
			for (u32 r = 0; r < 4; r++)
			{
				v_hard = h_rate[r];
				values(fam, sel);
				vg::xf_no_reuse = fn(4) == 0;
				decode_now();
				const xk_key was = key;
				vg::key_of(&key);
				if (!r || memcmp(&was, &key, sizeof(key)))
				{
					//(a hard value made another type of it)
					if (const char* w = xk_cant(&key))
					{
						cant_add(w);
						no++;
						continue;
					}
					if (!make(f))
					{
						char nm[XK_NAME];
						printf("gx_vgen : %s\n  %s\n", err, xk_name(&key, nm));
						bad++;
						break;
					}
					made++;
					pnw = true;
					sizes(f);
					big += f.nseq > 1024 || neon_values(f) > 768;
					if (bw)
					{
						//(each row's result is the same in the back end's order)
						const u32 g = i % 4;
						vn = 1 + fn(V_N);
						vertices(vn);
						ref_run();
						if (g && (!gen_run(f) || where()))
							bad++, printf("gx_vgen : before the back end\n");
						code = code_of(f, i);
					}
				}
				else if (xk_cant(&key))
					continue;
				vn = 1 + fn(V_N);
				vertices(vn);
				ref_run();
				if (!gen_run(f))
				{
					printf("gx_vgen : %s\n", err);
					bad++;
					break;
				}
				if (const char* w = where())
				{
					show(fam, w);
					bad++;
					break;
				}
				if (const char* w = pos_same(pnw))
				{
					char nm[XK_NAME];
					printf("gx_vgen : %s , the position kernel of %s : %s\n", f_name[fam], xk_name(&key, nm), w);
					bad++;
					break;
				}
				pnw = false;
				if (!code)
					continue;
				//(pos_same's constants were there)
				gen_run(f);
				code_run();
				if (const char* w = where())
				{
					printf("gx_vgen : its code :\n");
					show(fam, w);
					bad++;
					break;
				}
			}
		}
		printf("gx_vgen : %-14s %5u kernels , %u can't be , %u too large for the scheduler%s\n", f_name[fam], made, no, big, bad ? " , WRONG" : "");
		fails += bad != 0;
	}
	vg::xc_cov = false;
	printf("gx_vgen : the largest : %u ops , %u values , %u groups\n", most_n, most_v, most_g);
	CHECK(most_g <= 16);
}
//today's kernels a kernel stands for : each one was the reference at least once
static void t_cover()
{
	const char* const in[] = { "read vec", "read clr", "pos", "light", "light pos", "light nrm", "texgen", "tex id", "tex zero", "fuse", "misc" };
	for (const char* w : in)
	{
		const char* nm;
		u32 n;
		const u32* h;
		for (u32 g = 0; vg::xc_cov_get(g, &nm, &n, &h); g++)
		{
			if (strcmp(nm, w))
				continue;
			u32 miss = 0;
			char l[256] = "";
			for (u32 i = 0; i < n; i++)
			{
				//(places found before are for arrays that end behind ram , OUT is the clipper's , a tangent's length nobody wants)
				if (!strcmp(w, "read vec") || !strcmp(w, "read clr") ? i >= n / 4 * 3 : !strcmp(w, "texgen")                               ? i / 5 & 1
				                                                                        : !strcmp(w, "light nrm")                          ? !(i & 1)
				                                                                          : !strcmp(w, "tex id") || !strcmp(w, "tex zero") ? i & 1
				                                                                                                                           : !strcmp(w, "misc") && i == 2)
					continue;
				if (!h[i])
				{
					miss++;
					const size_t e = strlen(l);
					snprintf(l + e, sizeof(l) - e, " %u", i);
				}
			}
			if (miss)
				printf("gx_vgen : %s : never used :%s\n", w, l);
			CHECK(!miss);
		}
	}
}

//---- faults
enum
{
	P_AUX,//another aux
	P_OP,//another op
	P_ARG,//its operand k instead of it
	P_LANE,//operand k's other lane
	P_SWAP//operands 0 and 1 , 1 and 2 of three
};
struct fault
{
	const char* name;
	u32 fam;
	u32 op, ty;//T_NONE : any
	u32 aux;//~0u : any
	u32 how, x;
};
static const fault fl[] = {
	{ "the lights' sum held to 254", F_GREY, OP_a32_vimm, T_V4I32, 255, P_AUX, 254 },
	{ "grey sums that don't saturate", F_GREY, OP_a32_vqadd, T_V4I32, 0, P_OP, OP_a32_vadd },
	{ "the ambient on top w/o saturating", F_GREY, OP_a32_vqadd, T_V16I8, XVA_U, P_OP, OP_a32_vadd },
	{ "colored sums that don't saturate", F_LIGHT, OP_a32_vqadd, T_D8I8, XVA_U, P_OP, OP_a32_vadd },
	{ "no clamp of a factor below 0", F_GREY, OP_a32_vmax, T_V4F32, ~0u, P_ARG, 0 },
	{ "sums held to -128 , not -256", F_LIGHT, OP_a32_vshl, T_V8I16, 8, P_AUX, 7 },
	{ "an attenuation where n.l is below 0", F_LIGHT, OP_a32_vbic, T_V4I32, ~0u, P_ARG, 0 },
	{ "a * m >> 8 w/o the + m", F_GREY, OP_a32_vaddw, T_V8I16, ~0u, P_ARG, 0 },
	{ "a > 126 for a > 127", F_GREY, OP_a32_vshr, T_V16I8, 7, P_AUX, 6 },
	{ "inside : below , not up to w", F_HB, OP_a32_vcabs, T_V4I32, XVC_GE, P_AUX, XVC_GT },
	{ "inside : z up to 0", F_HB, OP_a32_vcmpz, T_V4I32, XVC_LT, P_AUX, XVC_LE },
	{ "one step less for 1 / w", F_HB, OP_a32_vrecps, T_V4F32, ~0u, P_ARG, 1 },
	{ "one step less for a root", F_GREY, OP_a32_vrsqrts, T_V4F32, ~0u, P_ARG, 1 },
	{ "z to 0xFFFFFE", F_HB, OP_a32_vimm, T_V4I32, 0xFFFFFF, P_AUX, 0xFFFFFFFE },
	{ "x to 0x3FFE", F_HB, OP_a32_vimm, T_V4I32, 0x3FFF, P_AUX, 0x3EFF },
	{ "x signed , then held from above", F_HB, OP_a32_vcvti, T_V4I32, XVA_U, P_AUX, 0 },
	{ "a nan's 1 / w stays one", F_HB, OP_a32_vand, T_V4I32, ~0u, P_ARG, 0 },
	{ "texcoords 0 below 2^-20", F_HB, OP_a32_vimm, T_V4F32, 0x35000000, P_AUX, 0x35800000 },
	{ "a texcoord's exponent up to 6", F_HB, OP_a32_vimm, T_V4I32, 7, P_AUX, 6 },
	{ "a texcoord by the other size", F_TG, OP_a32_vmul, T_V4F32, ~0u, P_LANE, 1 },
	{ "a negative texcoord like a positive one", F_HB, OP_a32_veor, T_V4I32, ~0u, P_ARG, 0 },
	{ "one more fraction bit", F_READ, OP_a32_vcvtf, T_V4F32, ~0u, P_AUX, ~0u },
	{ "no alpha for a 565", F_CLR, OP_a32_vorri, T_V4I32, 0xFF000000, P_ARG, 0 },
	{ "the longest root's end", F_LIGHT, OP_a32_vmin, T_V4F32, ~0u, P_ARG, 0 },
	{ "k1 and k2 the other way", F_LIGHT, OP_a32_vmla, T_V4F32, ~0u, P_LANE, 2 },
	{ "x and y the other way in a matrix", F_TG, OP_a32_vmla, T_V4F32, ~0u, P_SWAP, 0 },
	{ "s and t the other way", F_READ, OP_a32_vuzp, T_V4F32, ~0u, P_SWAP, 0 },
	{ "an index of 16 bits , 8 read", F_READ, OP_a32_xldh, T_I32, ~0u, P_OP, OP_a32_xldb },
	{ "a matrix index not cut to 6 bits", F_PM, OP_a32_xand, T_I32, 63, P_AUX, 255 },
};
#define FAULTS (sizeof(fl) / sizeof(fl[0]))
static void instead(nfn& f, u32 id, opnd o)
{
	const opnd v = mk_val(id, 0);
	for (u32 i = 0; i < f.nseq; i++)
	{
		irn& n = f.n[f.seq[i]];
		for (u32 k = 0; k < 3; k++)
			if (okind(n.a[k]) == K_POOL)
				for (u32 j = 0, l = pool_idx(n.a[k]); j < list_len(f, l); j++)
				{
					if ((opnd)f.pool[l + 1 + j] == v)
						f.pool[l + 1 + j] = o;
				}
			else if (n.a[k] && mk_sel(n.a[k], 0) == v)
				n.a[k] = val_sel(o) ? o : mk_sel(o, val_sel(n.a[k]));
	}
}
//in one of the nodes it's for , false : there is none
static bool plant(nfn& f, const fault& x)
{
	u32 id = 0, c = 0;
	for (u32 i = 0; i < f.nseq; i++)
	{
		const u32 k = f.seq[i];
		const irn& n = f.n[k];
		if (n.op != x.op || (x.ty && n.ty != x.ty) || (x.aux != ~0u && f.aux[k] != x.aux))
			continue;
		if (x.how == P_LANE && val_sel(n.a[x.x]) < XS_LANE)
			continue;
		if (!fn(++c))
			id = k;
	}
	if (!c)
		return false;
	irn& n = f.n[id];
	switch (x.how)
	{
	case P_AUX:
		f.aux[id] = x.x == ~0u ? f.aux[id] ^ 1 : x.x;
		break;
	case P_OP:
		n.op = (u16)x.x;
		break;
	case P_ARG:
		instead(f, id, n.a[x.x]);
		break;
	case P_LANE:
		n.a[x.x] = mk_lane(n.a[x.x], (val_sel(n.a[x.x]) - XS_LANE) ^ 1);
		break;
	case P_SWAP: {
		const opnd a = n.a[0];
		n.a[0] = n.a[1];
		n.a[1] = a;
	}
	}
	return true;
}
static void t_faults()
{
	static const u32 h_rate[4] = { 0, 40, 40, 8 };
	nfn f;
	u32 found = 0;
	for (u32 i = 0; i < FAULTS; i++)
	{
		u32 runs = 0, had = 0;
		bool hit = false;
		for (u32 t = 0; t < 600 && !hit; t++)
		{
			state(fl[i].fam);
			v_hard = h_rate[t & 3];
			values(fl[i].fam, fn(~0u));
			decode_now();
			vg::key_of(&key);
			if (xk_cant(&key))
				continue;
			xk_gen(f, ar, &key);
			if (!plant(f, fl[i]))
				continue;
			had++;
			for (u32 r = 0; r < 4 && !hit; r++, runs++)
			{
				vn = V_N;
				vertices(vn);
				ref_run();
				hit = !gen_run(f) || where();
			}
		}
		found += hit;
		if (!hit)
			printf("gx_vgen : not found : %s (%u kernels , %u windows)\n", fl[i].name, had, runs);
		CHECK(hit);
	}
	printf("gx_vgen : %u of %u planted faults found\n", found, (u32)FAULTS);
}
//every node of a kernel changed in some way , one at a time : what no window shows
static void t_sweep(u32 per)
{
	nfn f;
	u32 all = 0, live = 0;
	for (u32 fam = 0; fam < F_N; fam++)
		for (u32 t = 0; t < per; t++)
		{
			state(fam);
			const u32 sel = fn(~0u);
			v_hard = 0;
			values(fam, sel);
			decode_now();
			vg::key_of(&key);
			if (xk_cant(&key))
				continue;
			const xk_key k0 = key;
			xk_gen(f, ar, &key);
			const u32 nn = f.nseq;
			static u8 hit[4096][3], can[4096][3];
			memset(hit, 0, sizeof(hit));
			memset(can, 0, sizeof(can));
			for (u32 r = 0; r < 40; r++)
			{
				static const u32 h[4] = { 0, 200, 40, 8 };
				v_hard = h[r & 3];
				values(fam, sel);
				decode_now();
				vg::key_of(&key);
				if (memcmp(&k0, &key, sizeof(key)))
					continue;
				vn = V_N;
				vertices(vn);
				ref_run();
				for (u32 i = 0; i < nn; i++)
					for (u32 q = 0; q < 3; q++)
					{
						if (hit[i][q] || (r && !can[i][q]))
							continue;
						xk_gen(f, ar, &key);
						const u32 id = f.seq[i];
						irn& n = f.n[id];
						u32& x = f.aux[id];
						if (kOps[n.op].fl & OF_SIDE || n.op == OP_a32_xarg)
							continue;
						if (!q)
						{
							//the insn away
							if (okind(n.a[0]) != K_VAL || val_sel(n.a[0]) || kOps[n.op].nr != 1 || res_ty(f.n[val_id(n.a[0])], val_res(n.a[0])) != n.ty || n.op == OP_a32_vmov)
								continue;
							instead(f, id, n.a[0]);
						}
						else if (q == 1)
						{
							//another number
							if (!x)
								continue;
							if (n.op == OP_a32_vimm)
								x = x == ~0u ? x << 8 : x + (x & -x);
							else if (n.op == OP_a32_vorri || n.op == OP_a32_vbici)
								x ^= x & -x;
							else if (n.op == OP_a32_vldc || n.op == OP_a32_xldc || n.op == OP_a32_xld)
								x ^= 8;
							else if (n.op == OP_a32_vcmp || n.op == OP_a32_vcabs || n.op == OP_a32_vcmpz)
								x = x == XVC_GE ? XVC_GT : x == XVC_GT     ? XVC_GE
								                           : x == XVC_LT   ? XVC_LE
								                             : x == XVC_LE ? XVC_LT
								                                           : XVC_GE;
							else if (n.op == OP_a32_vrev)
								x ^= 0x30;
							else if (n.op == OP_a32_vldl)
								x ^= XVM(1, 0);
							else
								//(signed or not , or a shift)
								x ^= x & (XVA_U | XVA_SU) && !(x & 0xFF) ? x & (XVA_U | XVA_SU) : 1;
						}
						else
						{
							//operands the other way , or the other lane
							if (val_sel(n.a[1]) >= XS_LANE)
								n.a[1] = mk_lane(n.a[1], (val_sel(n.a[1]) - XS_LANE) ^ 1);
							else if (val_sel(n.a[2]) >= XS_LANE)
								n.a[2] = mk_lane(n.a[2], (val_sel(n.a[2]) - XS_LANE) ^ 1);
							else if (val_sel(n.a[0]) >= XS_LANE)
								n.a[0] = mk_lane(n.a[0], (val_sel(n.a[0]) - XS_LANE) ^ 1);
							else if (okind(n.a[0]) == K_VAL && okind(n.a[1]) == K_VAL && !(kOps[n.op].fl & OF_COMM) && res_ty(f.n[val_id(n.a[0])], val_res(n.a[0])) != T_PTR && res_ty(f.n[val_id(n.a[1])], val_res(n.a[1])) != T_PTR && n.op != OP_a32_vins && n.op != OP_a32_vmul)
							{
								const opnd a = n.a[0];
								n.a[0] = n.a[1];
								n.a[1] = a;
							}
							else
								continue;
						}
						can[i][q] = 1;
						//(an address out of nowhere isn't tried)
						if (n.op >= OP_a32_xarg && n.op != OP_a32_xand)
						{
							can[i][q] = 0;
							continue;
						}
						hit[i][q] = !gen_run(f) || where();
					}
			}
			xk_gen(f, ar, &k0);
			char nm[XK_NAME];
			bool head = false;
			for (u32 i = 0; i < nn; i++)
				for (u32 q = 0; q < 3; q++)
				{
					all += can[i][q];
					if (can[i][q])
						printf("  %s : %s %s aux %X\n", hit[i][q] ? "seen" : "missed", q == 0 ? "gone" : q == 1 ? "number"
						                                                                                        : "swapped",
						       op_name(f.n[f.seq[i]].op), f.aux[f.seq[i]]);
					if (!can[i][q] || hit[i][q])
						continue;
					live++;
					if (!head)
						printf("%s : %s\n", f_name[fam], xk_name(&k0, nm));
					head = true;
					const u32 id = f.seq[i];
					printf("  not seen : %s %%%u %s aux %X\n", q == 0 ? "gone" : q == 1 ? "number"
					                                                                    : "swapped",
					       id, op_name(f.n[id].op), f.aux[id]);
				}
		}
	printf("gx_vgen : %u changes , %u not seen\n", all, live);
}

static void t_all(bool code)
{
	//the state is the emulator's : as it was afterwards
	static gx_cp_regs cp;
	static gx_xf_regs xf;
	static gx_snap bp;
	cp = gx_cpr;
	xf = gx_xf;
	bp = gx_bp;
	const u32 rn = V_MEM + 0x4000 - V_ARR;
	u8* ram = (u8*)malloc(rn);
	memcpy(ram, gptr(V_ARR, rn), rn);
	memset(gx_xf.mem, 0, sizeof(gx_xf.mem));
	ar = nir_arena_new();
	arp = nir_arena_new();
	pn = 0;
	vg::v_base = sizeof(void*) == 4 ? 0 : (u64)(uintptr_t)mem_base - 0x7FFFFFFF;
	const char *n = getenv("NGC_VGEN_N"), *w = getenv("NGC_VGEN_SWEEP");
	cn = 0;
	if (code)
	{
		bw = (xk_bw*)malloc(xk_bw_size);
#ifdef __linux__
		cmem = (u8*)mmap(0, V_CODE * 2, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		pmem = cmem + V_CODE;
#endif
		memset(cd_n, 0, sizeof(cd_n));
		cd_spill = cd_runs = cd_bytes = cd_most = 0;
		t_same(n ? (u32)atoi(n) : 1);
		printf("xk_all : %u kernels to code (%u bytes each , %u at most , %u w/ values out of the registers) , %u can't yet , %u windows by code\n", cd_n[1], cd_n[1] ? cd_bytes / cd_n[1] : 0, cd_most, cd_spill, cd_n[0], cd_runs);
		CHECK(cd_n[1] > cd_n[0] * 20 && cd_most <= XK_ROOM);
		for (u32 i = 0; i < cn; i++)
			printf("xk_all : can't , %u : %s : %s\n", cl[i].n, cl[i].w, cl[i].ex);
#ifdef __linux__
		munmap(cmem, V_CODE * 2);
#endif
		free(bw);
		bw = 0;
	}
	else if (w)
		t_sweep((u32)atoi(w));
	else
	{
		t_refused();
		t_same(n ? (u32)atoi(n) : 1);
		t_cover();
		t_faults();
		for (u32 i = 0; i < cn; i++)
			printf("gx_vgen : can't be , %u : %s : %s\n", cl[i].n, cl[i].w, cl[i].ex);
	}
	printf("gx_vgen : %u position kernels\n", pn);
	nir_arena_free(ar);
	nir_arena_free(arp);
	memcpy(gptr(V_ARR, rn), ram, rn);
	free(ram);
	gx_cpr = cp;
	gx_xf = xf;
	gx_bp = bp;
}
#else
static void t_all(bool code)
{
	printf("gx_vgen : no reference on this host\n");
}
#endif

static int t_vgen()
{
	fails = 0;
	fesetround(FE_TONEAREST);//(the last fpscr of who ran before : the pc's neon follows it)
	t_name();
	t_all(false);
	return fails;
}
UNIT_TEST(gx_vgen, t_vgen);

static int t_vtri()
{
	fails = 0;
#if defined(__ARM_NEON) || defined(__x86_64__)
	const char* e = getenv("NGC_VGEN_N");
	const u32 *n = vg::vt_n, rs = rs_;
	rs_ = 1;
	vg::vt_all(60000 * (e ? (u32)atoi(e) : 1));
	//(gx_vgen's keys behind it are what they are w/o it : they have to use every kernel)
	rs_ = rs;
	printf("gx_vtri : %u windows , %u wrong : %u triangles drawn , %u culled , %u rejected , %u windows for the clipper , %u references , %u far groups\n", n[0], n[7], n[1], n[2], n[3], n[4], n[5], n[6]);
	CHECK(!n[7] && n[1] > 10000 && n[2] > 10000 && n[3] > 1000 && n[4] > 1000 && n[6] > 1000);
#endif
	return fails;
}
UNIT_TEST(gx_vtri, t_vtri);

static int t_xk_all()
{
	fails = 0;
	fesetround(FE_TONEAREST);//(the last fpscr of who ran before : the pc's neon follows it)
	t_all(true);
	return fails;
}
UNIT_TEST(xk_all, t_xk_all);
