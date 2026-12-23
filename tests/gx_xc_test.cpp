//gx xf/xc.h (arm) : the compact prims that --xf-fast makes right from the stream against the scalar way (loader , xf_assemble ,
//setup/compact.cpp) , random states , vertex formats , prims , pieces , segments . the same triangles in the same order w/ the
//same boxes , x and y ; z , colors , texcoords , 1/w up to the rounding of the float math . and every kernel there is has to run
#include "unit.h"
#include "gx_util.h"
#include "gc/gx/gx.h"
#include "gc/gx/gx_cp.h"
#include "gc/gx/backend.h"
#include "gc/gx/xf/xf.h"
#include "gc/gx/setup/setup.h"
#include "gc/gx/setup/compact.h"
#include "gc/gx/clipper/crl_enc.h"
#include "gc/gx/gx_stream.h"
#include "gc/gx/vtx/vtx.h"
#include "gc/mem/gmem.h"
#include "gc/gc_config.h"
#include <math.h>
#include <vector>
#include <algorithm>

#ifdef __ARM_NEON
static int fails;
#define CHECK GXT_CHECK
#define CHECK_EQ GXT_EQ

static u32 rs_ = 1;
static u32 fn(u32 n)
{
	rs_ = rs_ * 1664525 + 1013904223;
	return (u32)((u64)(rs_ ^ rs_ >> 15) * n >> 32);
}
static f32 fr(f32 lo, f32 hi)
{
	return lo + (hi - lo) * ((f32)fn(1 << 20) / (1 << 20));
}

static void xf_f(u32 addr, std::initializer_list<f32> v)
{
	u32 w[16], n = 0;
	for (f32 f : v)
		memcpy(&w[n++], &f, 4);
	gxt_xf(addr, n, w);
}
static void xf_u(u32 addr, u32 v)
{
	gxt_xf(addr, 1, &v);
}

//---- the backends' ends : a segment's arena and lists , or triangles
struct prim
{
	suc_prim p;
	u32 st;
	std::vector<u32> v[3];
};
static std::vector<prim> got;
static std::vector<gx_tri> tris;
static struct
{
	gx_csink s;
	std::vector<u32> w;
	gx_tlist tl[GX_TILES];
	std::vector<u32> l[GX_TILES];
	alignas(32) u32 stage[8 + GX_CS_ROOM + 8];
	u32 np, nr;
	u32 atm, clm;
	u32 vw, st;
	u32 bad, segs, begins, ends;
} q;

static void q_open()
{
	q.w.clear();
	for (u32 t = 0; t < GX_TILES; t++)
	{
		if (q.l[t].empty())
			q.l[t].resize(60);
		q.tl[t] = { q.l[t].data(), q.l[t].data(), q.l[t].data(), 0 };
	}
	q.np = q.nr = 0;
	q.s.at = 0;
	q.s.w = q.stage;
	q.s.seg++;
	q.s.cl = q.clm;
	q.segs++;
}
//the segment's prims in order
static void q_close()
{
	std::vector<std::pair<u32, u32>> r;
	for (u32 t = 0; t < GX_TILES; t++)
		for (u32* p = q.l[t].data(); p < q.tl[t].p; p++)
		{
			q.bad += p > q.l[t].data() && *p <= p[-1];
			r.push_back({ *p, t });
		}
	q.bad += r.size() != q.nr;
	std::sort(r.begin(), r.end());
	u32 np = 0;
	for (size_t i = 0; i < r.size();)
	{
		u32 o = r[i].first;
		if (o & 3 || o + 4 > q.w.size())
		{
			q.bad++;
			break;
		}
		prim p;
		suc_unpack(&q.w[o], &p.p);
		p.st = p.p.st;
		//its box's tiles , each once
		for (u32 y = p.p.y0 / 32; y <= p.p.y1 / 32; y++)
			for (u32 x = p.p.x0 / 32; x <= p.p.x1 / 32; x++, i++)
				if (i >= r.size() || r[i].first != o || r[i].second != y * GX_TILES_X + x)
				{
					q.bad++;
					return;
				}
		for (u32 k = 0; k < 3; k++)
		{
			u32 a = p.p.v[k] * 2;
			if (a + q.vw > q.w.size())
			{
				q.bad++;
				return;
			}
			p.v[k].assign(q.w.begin() + a, q.w.begin() + a + q.vw);
		}
		got.push_back(p);
		np++;
	}
	q.bad += np != q.np;
}
static void q_room(gx_csink* s, u32 n, u32 r)
{
	if (s->at + n <= s->atm && r <= s->cl)
		return;
	q_close();
	q_open();
}
static void q_put(gx_csink* s, u32 n, u32 np, u32 nr)
{
	q.w.insert(q.w.end(), s->w, s->w + n);
	q.bad += q.w.size() > s->atm || n > GX_CS_ROOM || n & 1;
	s->at += n;
	s->w = q.stage + (s->at & 7);
	memset(q.stage, 0xCD, sizeof(q.stage));
	q.np += np;
	q.nr += nr;
}
static void q_chunk(gx_csink* s, gx_tlist* l)
{
	q.bad += !s->cl;
	s->cl--;
	std::vector<u32>& v = q.l[l - q.tl];
	size_t n = (size_t)(l->p - v.data());
	if (n == v.size())
		v.resize(n * 2);
	l->w = v.data();
	l->p = l->w + n;
	l->e = l->p + 15;
}
static suc_draw q_d;
//the counts of a draw are genmode's , not what the xf says they are
static u32 cnt_bad;
static void cnt_look(u32 cnt)
{
	const u32 g = gx_bp.bp[BP_GENMODE], t = g & 15, c = g >> 4 & 7;
	if (cnt != ((t < 8 ? t : 8) | (c < 2 ? c : 2) << 4) && !cnt_bad++)
		printf("gx_xc : counts %02X , genmode %06X\n", cnt, g);
}
static gx_csink* q_begin(const gx_snap*, u32 cnt, u32 flags)
{
	cnt_look(cnt);
	const suc_draw d = { cnt >> 4, cnt & 15, flags, 0, 0 };
	q.begins++;
	//(others' prims in between)
	if (!(q.begins & 3) || suc_vwords(&d) != q.vw || q.s.at + 4096 > q.s.atm)
	{
		q_close();
		q_open();
	}
	q_d = d;
	q.vw = suc_vwords(&d);
	return &q.s;
}
static void q_end()
{
	q.ends++;
}

//---- the clipper's own encoder at the end (crl_enc_cbegin) , its segments taken apart by q_close
static struct
{
	bool map;//the arena is mapped (crl_sink)
	std::vector<u32> arena, state, info;
	u32 part, segs, split, csplit, lw, lc;
	u32 bad;
} e;
static void e_seginfo(u32, u32 flags, u32 nprim, u32, u32 nref, u32)
{
	e.info = { flags, nprim, nref };
	e.part = 0;
}
static u32* e_map(u32, u32 n)
{
	if (!e.map)
		return 0;
	e.arena.assign(n / 4 + 8, 0xCDCDCDCD);
	return (u32*)(((uintptr_t)e.arena.data() + 31) & ~(uintptr_t)31);
}
static void e_part(const u32* w, u32 n)
{
	if (e.part == 0)
		q.w.assign(w, w + n);
	else if (e.part == 1)
		e.state.assign(w, w + n);
	else
	{
		//the tile table , chunks of 15 and the next one's address
		e.bad += (n - GV_TT_SIZE / 4) / 16 > e.lc;
		for (u32 t = 0; t < GX_TILES; t++)
			q.tl[t].p = q.l[t].data();
		u32 lb = w[1] - GV_TT_SIZE;
		for (u32 k = 0; k < GX_TILES && w[k * 4 + 2]; k++)
		{
			u32 t = w[k * 4], c = (w[k * 4 + 1] - lb) / 4, m = w[k * 4 + 2];
			q.l[t].resize(m > 60 ? m : 60);
			for (u32 i = 0; i < m; i++)
			{
				if (i && i % 15 == 0)
					c = (w[c + 15] - lb) / 4;
				q.l[t][i] = w[c + i % 15];
			}
			q.tl[t].p = q.l[t].data() + m;
		}
	}
	e.part++;
}
static void e_ddr(u32, const u32* w, u32 n)
{
	e_part(w, n);
}
static void e_mapped(u32, u32 n)
{
	e_part((u32*)(((uintptr_t)e.arena.data() + 31) & ~(uintptr_t)31), n);
}
static void e_cmd(const u32*, u32)
{
}
static void e_closed(const u16*, const u8*, u32)
{
	size_t at = got.size();
	q.np = e.info[1];
	q.nr = e.info[2];
	e.bad += q.w.size() > e.lw;
	q_close();
	e.segs++;
	e.split += (e.info[0] & GV_SI_SPLIT) != 0;
	e.csplit += (e.info[0] & GV_SI_SPLIT) != 0 && e.lw == GV_PRIM_SIZE / 4;
	//the state each prim names : this one's counts , this one's pe regs
	u32 h[2];
	suc_hdr(&q_d, h);
	for (; at < got.size(); at++)
	{
		u32 o = got[at].st * 8;
		if (o + 8 > e.state.size() || e.state[o + 6] != h[0] || e.state[o + 7] != h[1])
		{
			e.bad++;
			continue;
		}
		const u32* g = &e.state[e.state[o + 2] * 8];
		for (u32 i = 0; i < GV_PE_WORDS; i++)
			e.bad += gv_pe_regs[i] == BP_BLEND && g[i] != ((u32)BP_BLEND << 24 | gx_bp.bp[BP_BLEND]);
	}
}
static const crl_sink e_sink = { e_seginfo, e_ddr, e_cmd, e_closed, 0, 0, e_map, e_mapped };
static gx_csink* e_begin(const gx_snap* st, u32 cnt, u32 flags)
{
	cnt_look(cnt);
	q_d = { cnt >> 4, cnt & 15, flags, (s32)(st->bp[BP_SCISSOR_OFS] & 0x3FF) * 2, (s32)(st->bp[BP_SCISSOR_OFS] >> 10 & 0x3FF) * 2 };
	q.vw = suc_vwords(&q_d);
	return crl_enc_cbegin(st, cnt, flags, 0);
}
static void t_draw(const gx_snap*, const gx_tri* t, u32 n)
{
	tris.insert(tris.end(), t, t + n);
}

//---- vertices
#define ARR 0x00600000
#define ARR_SZ 0x40000
struct attr
{
	u32 mode, fmt, cnt, shift;
	f32 lo, hi;
	bool clr, idx3;
	bool far;//(set_array) index 0xFFFF is one too
};
static const u32 csz[8] = { 1, 1, 2, 2, 4, 4, 4, 4 }, clsz[8] = { 2, 3, 4, 2, 3, 4, 4, 4 };
static void put_n(std::vector<u8>& o, u32 v, u32 n)
{
	while (n--)
		o.push_back((u8)(v >> (n * 8)));
}
//an element's bytes
static void elem(std::vector<u8>& o, const attr& a, u32 cnt)
{
	if (a.clr)
	{
		for (u32 i = 0; i < clsz[a.fmt]; i++)
			o.push_back((u8)fn(256));
		return;
	}
	for (u32 i = 0; i < cnt; i++)
	{
		f32 v = fr(a.lo, a.hi);
		if (a.fmt >= 4)
		{
			u32 w;
			memcpy(&w, &v, 4);
			put_n(o, w, 4);
			continue;
		}
		bool sg = a.fmt & 1;
		s32 m = csz[a.fmt] == 1 ? (sg ? 127 : 255) : sg ? 32767
		                                                : 65535;
		s32 x = (s32)floorf(v * (f32)(1u << a.shift));
		x = x > m ? m : x < (sg ? -m - 1 : 0) ? (sg ? -m - 1 : 0)
		                                      : x;
		put_n(o, (u32)x, csz[a.fmt]);
	}
}
static void vert(std::vector<u8>& o, const attr& a, bool pos)
{
	if (!a.mode)
		return;
	if (a.mode == GX_VA_DIRECT)
	{
		elem(o, a, a.cnt);
		return;
	}
	for (u32 i = 0; i < (a.idx3 ? 3u : 1u); i++)
	{
		u32 m = a.mode == GX_VA_INDEX8 ? 0xFF : 0xFFFF, x = fn(m == 0xFF ? 256 : 400);
		if (pos && x == m)
			x = 0;
		if (!fn(pos ? 40 : 200) && (pos || m == 0xFF || a.far))
			x = m;
		put_n(o, x, m == 0xFF ? 1 : 2);
	}
}

//w/ all the attributes : what the later ones leave out is this one's
static void primer()
{
	gxt_cp(CPR_VCD_LO, 1 << 9 | 1 << 11 | 1 << 13);
	gxt_cp(CPR_VCD_HI, 0x5555);
	gxt_cp(CPR_VAT_A + 2, 1 | 4 << 1 | 4 << 10 | 1 << 13 | 5 << 14 | 1 << 21 | 4 << 22 | 1u << 30);
	gxt_cp(CPR_VAT_B + 2, 1 | 4 << 1 | 1 << 9 | 4 << 10 | 1 << 18 | 4 << 19 | 1 << 27 | 4 << 28);
	gxt_cp(CPR_VAT_C + 2, 1 << 5 | 4 << 6 | 1 << 14 | 4 << 15 | 1 << 23 | 4 << 24);
	gxt_draw(GX_PRIM_POINTS, 2, 19);
	for (u32 i = 0; i < 19; i++)
	{
		for (u32 k = 0; k < 6; k++)
			gxt_f32(fr(-1, 1));
		gxt_u32(fn(65536) << 16 | fn(65536));
		for (u32 k = 0; k < 16; k++)
			gxt_f32(fr(-1, 1));
	}
	gxt_flush();
}

//a random xf , easy : what games do most
static void state(bool easy)
{
	xf_f(XF_VIEWPORT, { 320, -240, 16777215.0f, 342 + 320, 342 + 240, 16777215.0f });
	bool pe = fn(3) != 0;
	if (pe)
		xf_f(XF_PROJ, { 1, 0, 1, 0, -0.5f, -1.5f });
	else
		xf_f(XF_PROJ, { 1, 0, 1, 0, 1, -0.5f });
	xf_u(XF_PROJ_TYPE, !pe);
	for (u32 r = 0; r < 21; r++)
	{
		bool z = r % 3 == 2;
		f32 s = r < 9 ? 1 : 2;
		if (r >= 9 && !fn(3))
			xf_f(r * 4, { r % 3 == 0 ? 1.0f : 0, r % 3 == 1 ? 1.0f : 0, 0, z ? 1.0f : 0 });
		else
			xf_f(r * 4, { fr(-s, s), fr(-s, s), fr(-s, s), r < 9 ? (z && pe ? fr(-3, -1.5f) : fr(-0.3f, 0.3f)) : (z ? fr(4, 6) : fr(-1, 1)) });
		if (r < 9)
			xf_f(XF_NRM_MTX + r * 3, { fr(-1, 1), fr(-1, 1), fr(-1, 1) });
	}
	for (u32 r = 0; r < 12; r++)
	{
		bool z = r % 3 == 2;
		if (r < 3 || (z && !fn(3)))
			xf_f(XF_POST_MTX + r * 4, { r == 0 ? 1.0f : 0, r == 1 ? 1.0f : 0, r == 2 ? 1.0f : 0, z && r > 2 ? 1.0f : 0 });
		else
			xf_f(XF_POST_MTX + r * 4, { fr(-1, 1), fr(-1, 1), fr(-1, 1), z ? 9.0f : fr(-1, 1) });
	}
	u32 mi[8];
	for (u32 i = 0; i < 8; i++)
		mi[i] = 9 + fn(4) * 3;
	xf_u(XF_MATIDX_A, fn(3) * 3 | mi[0] << 6 | mi[1] << 12 | mi[2] << 18 | mi[3] << 24);
	xf_u(XF_MATIDX_B, mi[4] | mi[5] << 6 | mi[6] << 12 | mi[7] << 18);
	for (u32 i = 0; i < 8; i++)
	{
		u32 b = XF_LIGHTS + i * 16;
		xf_u(b + 3, fn(65536) << 16 | fn(65536));
		xf_f(b + 4, { fr(-0.5f, 1), fr(-1, 2), fr(0, 2), fr(0.5f, 2), fr(0, 1), fr(0, 1) });
		xf_f(b + 10, { fr(-5, 5), fr(-5, 5), fr(-5, 5), fr(-1, 1), fr(-1, 1), fr(-1, 1) });
	}
	u32 nc = easy ? 1 : fn(3), nt = easy ? fn(3) : fn(3) ? fn(5)
	                                                     : fn(9);
	xf_u(XF_NUM_COLORS, nc);
	for (u32 c = 0; c < 2; c++)
	{
		//(unlit half of the time)
		u32 l = fn(4), a = fn(0x8000), b = fn(2) ? a : fn(0x8000);
		xf_u(XF_COLOR_CTRL0 + c, l & 1 ? a : a & ~2u);
		xf_u(XF_ALPHA_CTRL0 + c, l == 0 || l == 3 ? b : b & ~2u);
		xf_u(XF_AMBIENT0 + c, fn(65536) << 16 | fn(65536));
		xf_u(XF_MATERIAL0 + c, fn(65536) << 16 | fn(65536));
	}
	xf_u(XF_NUM_TEXGENS, nt);
	xf_u(XF_DUALTEX, !easy && fn(3) != 0);
	for (u32 i = 0; i < nt; i++)
	{
		u32 ty = fn(6), row = fn(12) ? fn(13) : fn(32);
		if (easy)
			xf_u(XF_TEXGEN + i, (5 + (fn(2) ? i : 0)) << 7 | (fn(4) == 0) << 1);
		else if (ty == 1 && fn(2))
			xf_u(XF_TEXGEN + i, 1 << 4 | row << 7 | fn(4) << 1 | (fn(4) ? fn(nt) : fn(8)) << 12 | fn(8) << 15);
		else
			xf_u(XF_TEXGEN + i, ty == 2 || ty == 3 ? ty << 4 | 2 << 7 : row << 7 | fn(4) << 1);
		xf_u(XF_POST + i, fn(4) * 3 | (fn(3) == 0) << 8);
	}
	xf_u(XF_CLIP_DISABLE, fn(12) ? 0 : fn(4));
	bool lim = !fn(5);
	if (lim)
	{
		//the scissor limit : a box around su row 1364
		gxt_bp(BP_SCISSOR_TL, (1364 - 200) | 800 << 12);
		gxt_bp(BP_SCISSOR_BR, (1364 + 200) | (800 + 500) << 12);
		gxt_bp(BP_SCISSOR_OFS, 390 | 550 << 10);
		xf_f(XF_VIEWPORT, { 320, -400, 16777215.0f, 342 + 700, 342 + 960, 16777215.0f });
	}
	else
	{
		u32 x = fn(3) ? 0 : fn(300), y = fn(3) ? 0 : fn(200);
		gxt_bp(BP_SCISSOR_TL, (342 + y) | (342 + x) << 12);
		gxt_bp(BP_SCISSOR_BR, (342 + 527 - y) | (342 + 639 - x) << 12);
		gxt_bp(BP_SCISSOR_OFS, 171 | 171 << 10);
	}
	for (u32 i = 0; i < 16; i++)
		gxt_bp(BP_TC_SCALE + i, ((8u << fn(8)) - 1) | (i & 1 ? 0 : fn(4) << 18));
	bool aa = !fn(10);
	gxt_bp(BP_PE_CTRL, aa ? 2 : 0);
	gxt_bp(BP_LINE_PT, fn(60) | fn(60) << 8 | fn(8) << 16 | fn(8) << 19 | fn(2) << 22);
	//the bp's counts , another number than the xf's now and then
	u32 gt = fn(12) ? nt : fn(9), gc = fn(12) ? nc : fn(3);
	gxt_bp(BP_GENMODE, (fn(8) ? fn(3) : 3u) << 14 | gt | gc << 4 | (u32)aa << 9);
	gxt_flush();
}

static u32 rate()
{
	return fn(4);
}

//a format for each attribute
static void formats(bool easy, attr a[13], u32* lo, u32* hi, u32 vat[3])
{
	memset(a, 0, 13 * sizeof(attr));
	*lo = *hi = 0;
	vat[0] = 1u << 30;
	vat[1] = vat[2] = 0;
	for (u32 i = 0; i < 9; i++)
		if (!easy && !fn(12))
			*lo |= 1u << i;
	if (!easy && !fn(4))
		*lo |= 1;
	auto fmt = [&](attr* t) {
		t->fmt = easy && fn(3) ? 4 : fn(12) ? fn(5)
		                                    : 5 + fn(3);
		t->shift = t->fmt >= 4 ? 0 : csz[t->fmt] == 1 ? 6
		                                              : 13;
	};
	for (u32 i = 0; i < 12; i++)
	{
		attr* t = &a[i];
		t->mode = easy ? (fn(3) ? 1 : 2 + fn(2)) : rate();
		if (easy && i > 5)
			t->mode = 0;
		if (i == 0 && !t->mode && fn(8))
			t->mode = 1;
		if (i == 0)
		{
			fmt(t);
			t->cnt = 2 + (fn(4) != 0);
			t->lo = -0.7f;
			t->hi = 0.7f;
			vat[0] |= (t->cnt - 2) | t->fmt << 1 | t->shift << 4;
			*lo |= t->mode << 9;
		}
		else if (i == 1)
		{
			fmt(t);
			t->cnt = fn(3) ? 3 : 9;
			t->idx3 = t->cnt == 9 && t->mode > 1 && fn(2);
			t->shift = t->fmt == 1 ? 6 : t->fmt == 3 ? 14
			                                         : 0;
			t->lo = t->fmt == 0 || t->fmt == 2 ? 0 : -1;
			t->hi = t->lo == 0 ? 4 : 1;
			vat[0] |= (u32)(t->cnt == 9) << 9 | t->fmt << 10 | (u32)t->idx3 << 31;
			*lo |= t->mode << 11;
		}
		else if (i < 4)
		{
			t->clr = true;
			t->fmt = easy && fn(2) ? 5 : fn(8);
			t->cnt = 1;
			vat[0] |= 1u << (13 + (i - 2) * 4) | t->fmt << (14 + (i - 2) * 4);
			*lo |= t->mode << (9 + i * 2);
		}
		else
		{
			static const u8 w[8] = { 0, 1, 1, 1, 1, 2, 2, 2 }, b[8] = { 21, 0, 9, 18, 27, 5, 14, 23 }, ws[8] = { 0, 1, 1, 1, 2, 2, 2, 2 }, bs[8] = { 25, 4, 13, 22, 0, 9, 18, 27 };
			u32 k = i - 4;
			fmt(t);
			t->cnt = 1 + (fn(6) != 0);
			t->lo = -2;
			t->hi = 2;
			vat[w[k]] |= (t->cnt - 1) << b[k] | t->fmt << (b[k] + 1);
			vat[ws[k]] |= t->shift << bs[k];
			*hi |= t->mode << (k * 2);
		}
	}
}

//array i : its regs , 400 elements , and the one an index of 0xFFFF means where it isn't among the others' (else the draw
//has garbage floats)
static void set_array(attr* t, u32 i, u32 at, u32 sd)
{
	gxt_cp(CPR_ARRAY_BASE + i, at | (fn(8) ? 0 : 0x80000000));
	gxt_cp(CPR_ARRAY_STRIDE + i, sd);
	const u32 f = at + 65534 * sd;//(and the one before)
	t->far = f >= RAM_SIZE || (f >= ARR + 12 * ARR_SZ && f < 0x01700000);
	for (u32 k = 0; k < 402; k++)
	{
		if (k == 400 && !t->far)
			break;
		std::vector<u8> e;
		elem(e, *t, t->cnt);
		u32 pa = k < 400 ? at + k * sd : f + (k - 400) * sd;
		for (u32 b = 0; b < e.size(); b++)
			if (pa + b < RAM_SIZE)
				g_w8(pa + b, e[b]);
	}
}
static u32 at_end;//the array that is at ram's end (one : they'd overlap)
static void arrays(attr a[13])
{
	at_end = ~0u;
	for (u32 i = 0; i < 12; i++)
	{
		attr* t = &a[i];
		if (t->mode < 2)
			continue;
		u32 sz = t->clr ? clsz[t->fmt] : t->cnt * csz[t->fmt], sd = sz + fn(12), at = ARR + i * ARR_SZ + fn(64);
		//past the end of ram
		if (!fn(5) && at_end == ~0u)
		{
			at = RAM_SIZE - sd * fn(300) - fn(sz + 1);
			at_end = i;
		}
		set_array(t, i, at, sd);
	}
}

//the draw's bytes : 0 a display list , 1 right to the fifo , it comes in pieces , 2 in pieces that are overwritten once they
//were taken (what a window keeps must be a copy)
static void feed(u32 pr, u32 nv, const std::vector<u8>& b, u32 cut)
{
	const u32 dl = 0x00500000;
	if (cut == 2 && gx_be->cbegin && b.size())
	{
		const vtx_plan* p = vtx_plan_of(1);
		const u32 sz = p->size;
		CHECK_EQ(sz * nv, b.size());
		vtx_begin(1);
		CHECK_EQ(xf_open(pr, p), XF_RAW);
		vtx_stats.raw++;
		for (u32 i = 0; i < nv;)
		{
			u32 k = 1 + fn(fn(3) ? 9 : 90);
			k = k < nv - i ? k : nv - i;
			for (u32 j = 0; j < k * sz; j++)
				g_w8(dl + j, b[i * sz + j]);
			gx_stream st;
			st.init_ram(dl, k * sz);
			i += k;
			xf_piece_raw(&st, k, i == nv);
			for (u32 j = 0; j < k * sz; j++)
				g_w8(dl + j, 0x5A);
		}
		return;
	}
	if (cut != 1)
	{
		g_w8(dl, (u8)(GXC_DRAW | pr << 3 | 1));
		g_w16(dl + 1, (u16)nv);
		u32 n = 3;
		for (u8 x : b)
			g_w8(dl + n++, x);
		while (n & 31)
			g_w8(dl + n++, 0);
		gxt_u8(GXC_CALL_DL);
		gxt_u32(dl);
		gxt_u32(n);
	}
	else
	{
		gxt_draw(pr, 1, nv);
		for (u8 x : b)
			gxt_u8(x);
	}
	gxt_flush();
	gx_tri_flush();
}

static f64 st_val(u32 w)
{
	u32 g = w >> 28 & 7;
	return (f64)((s32)(w << 5) >> 5) * (f64)(1u << (g > 1 ? g : 1)) / 65536;
}
static f64 fl(u32 w)
{
	f32 f;
	memcpy(&f, &w, 4);
	return f;
}

static struct
{
	u32 prims, clipped, bad[7];
	f64 worst[7];
} res;
enum
{
	R_COUNT,
	R_BOX,
	R_XY,
	R_Z,
	R_CLR,
	R_ST,
	R_W
};
static void worst(u32 i, f64 v, f64 lim)
{
	if (!(v <= res.worst[i]))
		res.worst[i] = v;
	res.bad[i] += !(v <= lim);
}

//the triangles' prims against got
static bool compare(bool loose)
{
	gx_rs rs;
	gx_rs_setup(&rs, &gx_bp);
	size_t at = 0;
	const u32 nx = gx_xf_reg(XF_NUM_TEXGENS) & 15;
	suc_draw d = q_d;
	d.flags = SUC_QO;
	const u32 tw = d.ncol == 2 ? 6 : 4, b0 = res.bad[0] + res.bad[1] + res.bad[2] + res.bad[3] + res.bad[4] + res.bad[5] + res.bad[6];
	for (const gx_tri& t : tris)
	{
		suc_prim p;
		if (!suc_box(&rs, &t, &p))
			continue;
		if (at == got.size())
		{
			res.bad[R_COUNT]++;
			return false;
		}
		const prim& g = got[at++];
		res.prims++;
		res.bad[R_BOX] += p.x0 != g.p.x0 || p.y0 != g.p.y0 || p.x1 != g.p.x1 || p.y1 != g.p.y1;
		for (u32 k = 0; k < 3; k++)
		{
			u32 w[SUC_VMAX];
			suc_vtx(&rs, &d, &t.v[k], w);
			const u32* v = g.v[k].data();
			res.bad[R_XY] += w[0] != v[0];
			f64 big = fabs(fl(w[3]));
			worst(R_Z, fabs((f64)(w[1] >> 1) - (f64)(v[1] >> 1)), loose ? 1e9 : 40);
			res.bad[R_Z] += v[1] & 1 || v[1] >> 25;
			for (u32 c = 0; c < d.ncol * 4; c++)
				worst(R_CLR, abs((s32)(w[c < 4 ? 2 : 4] >> (c & 3) * 8 & 255) - (s32)(v[c < 4 ? 2 : 4] >> (c & 3) * 8 & 255)), 2);
			res.bad[R_CLR] += (d.ncol == 0 && v[2]) || (d.ncol == 2 && v[5]);
			worst(R_W, fabs(fl(w[3]) - fl(v[3])) / (big + 1e-30), 3e-7);
			for (u32 i = 0; i < d.ntex; i++)
			{
				const u32 *a = &w[tw + i * 2], *b = &v[tw + i * 2];
				//w/o W the unit takes a q of 1
				f64 q0 = i < nx ? t.v[k].tex[i][2] : 1, q1 = q_d.flags & SUC_QO ? fl(v[tw + d.ntex * 2 + i]) / fl(v[3]) : 1;
				//(near 0 it's what's left of bigger numbers)
				bool tiny = fabs(q0) < 0.02;
				if (!tiny)
					worst(R_W, fabs(q0 - q1) / (fabs(q0) + 0.1), 4e-6);
				for (u32 j = 0; j < 2 && !tiny; j++)
				{
					//(what doesn't fit is a 0 , but not once a line's offset is on it)
					if (i < nx && !(fabsf(t.v[k].tex[i][j]) < 1e6f))
						continue;
					f64 x = i < nx ? st_val(a[j]) : 0, y = st_val(b[j]), n = rs.tcs[i][j];
					if (x != 0 || y != 0)
						worst(R_ST, fabs(x - y) / (fabs(x) + n * (1 + 1 / fabs(q0))), 3e-5);
				}
			}
			if (q_d.flags & SUC_QO && d.ntex & 1)
				res.bad[R_W] += v[tw + d.ntex * 3] != 0;
		}
	}
	res.bad[R_COUNT] += at != got.size();
	return b0 == res.bad[0] + res.bad[1] + res.bad[2] + res.bad[3] + res.bad[4] + res.bad[5] + res.bad[6];
}

struct one
{
	u32 pr, nv;
	const std::vector<u8>* b;
	u32 cut;
};

static bool real;//the end is e , not q
static void run(gx_backend* be, bool xc, std::vector<prim>* g, std::vector<gx_tri>* t, u32 st[5], const one* o)
{
	be->cbegin = !xc ? 0 : real ? e_begin
	                            : q_begin;
	be->pend = xc && real ? crl_enc_pend : q_end;
	if (xc && !real)
	{
		q_close();
		q_open();
	}
	got.clear();
	tris.clear();
	gx_stats_t s = gx_stats;
	u32 sk = vtx_stats.skipped;
	feed(o->pr, o->nv, *o->b, o->cut);
	if (xc && real)
		crl_enc_close(0);
	else if (xc)
	{
		q_close();
		q_open();
	}
	*g = got;
	*t = tris;
	st[0] = gx_stats.tris - s.tris;
	st[1] = gx_stats.tris_rej - s.tris_rej;
	st[2] = gx_stats.tris_clip - s.tris_clip;
	st[3] = gx_stats.tris_cull - s.tris_cull;
	st[4] = vtx_stats.skipped - sk;
}

//a draw's vertices , a part of them again , some of these w/ one bit of an attribute's last byte changed (the same but for an
//index)
static void verts(const attr a[13], u32 lo, u32 nv, std::vector<u8>& b)
{
	b.clear();
	std::vector<u32> ends;
	for (u32 i = 0; i < nv; i++)
	{
		for (u32 k = 0; k < 9; k++)
			if (lo >> k & 1)
				b.push_back((u8)((k ? 9 + fn(4) * 3 : fn(3) * 3) | (fn(4) ? 0 : 0xC0)));
		for (u32 k = 0; k < 12; k++)
		{
			size_t n = b.size();
			vert(b, a[k], k == 0);
			if (!i && b.size() != n)
				ends.push_back((u32)b.size() - 1);
		}
	}
	if (nv <= 3 || !b.size())
		return;
	size_t sz = b.size() / nv;
	for (u32 i = 1; i < nv; i++)
	{
		if (fn(3))
			continue;
		u32 f = fn(2) ? fn(i) : i - 1 - fn(i < 6 ? i : 6);
		std::copy(b.begin() + (long)(f * sz), b.begin() + (long)((f + 1) * sz), b.begin() + (long)(i * sz));
		if (ends.size() && fn(2))
			b[i * sz + ends[fn((u32)ends.size())]] ^= 1;
	}
}

static void format_regs(u32 lo, u32 hi, const u32 vat[3])
{
	gxt_cp(CPR_VCD_LO, lo);
	gxt_cp(CPR_VCD_HI, hi);
	for (u32 k = 0; k < 3; k++)
		gxt_cp(CPR_VAT_A + 1 + k * 16, vat[k]);
}

//one thing of the state another , as games do between draws
#define SMALL_N 26
static void row_any(u32 at, u32 r, bool post)
{
	bool z = r % 3 == 2;
	if (fn(2))
		xf_f(at, { r % 3 == 0 ? 1.0f : 0, r % 3 == 1 ? 1.0f : 0, post && r == 2 ? 1.0f : 0, z && !(post && r == 2) ? 1.0f : 0 });
	else
		xf_f(at, { fr(-1, 1), fr(-1, 1), fr(-1, 1), z ? (post ? 9.0f : fr(4, 6)) : fr(-1, 1) });
}
static void small(u32 k, bool easy, attr a[13], u32* lo, u32* hi, u32 vat[3])
{
	const u32 i = fn(8), c = fn(2), v = fn(65536) << 16 | fn(65536);
	switch (k)
	{
	case 0:
	case 1:
	case 2:
		//an array , its place , its stride , its place at ram's end
		for (u32 t = 0; t < 20; t++)
		{
			u32 j = fn(12), b = gx_cpr.array_base[j] & GX_PA_MASK, sd = gx_cpr.array_stride[j];
			if (a[j].mode < 2 || (k == 2 && at_end != ~0u && at_end != j))
				continue;
			if (k == 2)
				at_end = j;
			if (k == 1)
				sd += 1 + fn(3);
			else
				b = k == 0 ? ARR + j * ARR_SZ + fn(4096) : RAM_SIZE - sd * fn(300) - fn(sd);
			set_array(&a[j], j, b, sd);
			break;
		}
		break;
	case 3: {
		u32 r = 9 + fn(12);
		row_any(r * 4, r, false);
		break;
	}
	case 4: {
		u32 r = fn(12);
		row_any(XF_POST_MTX + r * 4, r, true);
		break;
	}
	case 5:
		xf_u(XF_LIGHTS + i * 16 + 3, v);
		break;
	case 6:
		xf_f(XF_LIGHTS + i * 16 + 10 + fn(6), { fr(-1, 1) });
		break;
	case 7:
		xf_u((c ? XF_COLOR_CTRL0 : XF_ALPHA_CTRL0) + fn(2), fn(0x8000));
		break;
	case 8:
		xf_u(XF_AMBIENT0 + c, v);
		break;
	case 9:
		xf_u(XF_MATERIAL0 + c, v);
		break;
	case 10:
		xf_u(XF_TEXGEN + i, fn(6) << 4 | fn(13) << 7 | fn(4) << 1 | fn(8) << 12 | fn(8) << 15);
		break;
	case 11:
		xf_u(XF_POST + i, fn(4) * 3 | (fn(3) == 0) << 8);
		break;
	case 12:
		xf_u(XF_MATIDX_A, fn(3) * 3 | (9 + fn(4) * 3) << 6 | (9 + fn(4) * 3) << 12 | (9 + fn(4) * 3) << 18 | (9 + fn(4) * 3) << 24);
		break;
	case 13:
		xf_u(XF_MATIDX_B, (9 + fn(4) * 3) | (9 + fn(4) * 3) << 6 | (9 + fn(4) * 3) << 12 | (9 + fn(4) * 3) << 18);
		break;
	case 14: {
		u32 n = fn(9);
		xf_u(XF_NUM_TEXGENS, n);
		if (fn(3))
			gxt_bp(BP_GENMODE, (gx_bp.bp[BP_GENMODE] & ~15u) | n);
		break;
	}
	case 15:
		xf_u(XF_NUM_COLORS, fn(3));
		break;
	case 16:
		xf_u(XF_DUALTEX, c);
		break;
	case 17:
		//any size (more than a texture has : a line's offset must not lose bits)
		gxt_bp(BP_TC_SCALE + fn(16), (fn(2) ? (8u << i) - 1 : fn(4) ? fn(65536)
		                                                            : 65535) |
		                             fn(4)
		                             << 18);
		break;
	case 18:
		//the cull mode , or the counts alone (the xf's stay)
		if (c)
			gxt_bp(BP_GENMODE, (gx_bp.bp[BP_GENMODE] & ~(3u << 14)) | fn(4) << 14);
		else
			gxt_bp(BP_GENMODE, (gx_bp.bp[BP_GENMODE] & ~0x7Fu) | fn(9) | fn(3) << 4);
		break;
	case 19:
		gxt_bp(BP_SCISSOR_TL, (342 + fn(100)) | (342 + fn(100)) << 12);
		break;
	case 20:
		gxt_bp(BP_LINE_PT, fn(60) | fn(60) << 8 | fn(8) << 16 | fn(8) << 19 | fn(2) << 22);
		break;
	case 21:
		xf_f(XF_VIEWPORT + 3, { 342 + fr(200, 400) });
		break;
	case 22:
		xf_u(XF_CLIP_DISABLE, fn(4));
		break;
	case 23:
		gxt_bp(BP_PE_CTRL, c ? 2 : 0);
		break;
	case 24:
		xf_f(fn(9) * 4 + fn(2), { fr(-1, 1) });
		xf_f(XF_NRM_MTX + fn(27), { fr(-1, 1) });
		break;
	case 25:
		formats(easy, a, lo, hi, vat);
		arrays(a);
		format_regs(*lo, *hi, vat);
		break;
	}
	gxt_flush();
}

//a state , then draws w/ one or two small changes between them or none : what is chosen for a draw is kept for the next ones
static void t_small(gx_backend* be)
{
	u32 draws = 0, wrong = 0;
	for (u32 n = 0; n < 700; n++)
	{
		const bool easy = n % 2 == 0;
		gxt_fifo(0x00400000, 0x40000);
		state(easy);
		attr a[13];
		u32 lo, hi, vat[3];
		formats(easy, a, &lo, &hi, vat);
		arrays(a);
		be->cbegin = 0;
		primer();
		format_regs(lo, hi, vat);
		gxt_flush();
		u32 k0 = SMALL_N, k1 = SMALL_N;
		for (u32 s = 0; s < 8; s++)
		{
			if (s)
			{
				k0 = fn(SMALL_N + 3);
				k1 = fn(3) ? SMALL_N : fn(SMALL_N);
				small(k0, easy, a, &lo, &hi, vat);
				small(k1, easy, a, &lo, &hi, vat);
			}
			std::vector<u8> b;
			u32 pr = fn(8), nv = 3 + fn(100), st[2][5];
			verts(a, lo, nv, b);
			std::vector<prim> g, x;
			std::vector<gx_tri> t[2];
			one o = { pr, nv, &b, fn(3) };
			run(be, true, &g, &t[0], st[0], &o);
			run(be, false, &x, &t[1], st[1], &o);
			got = g;
			tris = t[1];
			draws++;
			if (compare(st[0][2] != 0) && !memcmp(st[0], st[1], sizeof(st[0])))
				continue;
			if (wrong++ < 12)
				printf("small : n %u step %u prim %u nv %u cut %u , changes %u %u , vcd %05X %04X : stats %u %u %u %u %u / %u %u %u %u %u , bad %u %u %u %u %u %u %u\n", n, s, pr, nv, o.cut, k0, k1, lo, hi, st[0][0], st[0][1], st[0][2], st[0][3], st[0][4], st[1][0], st[1][1], st[1][2], st[1][3], st[1][4], res.bad[0], res.bad[1], res.bad[2], res.bad[3], res.bad[4], res.bad[5], res.bad[6]);
		}
	}
	printf("gx_xc : %u draws w/ small changes between , %u wrong\n", draws, wrong);
	CHECK_EQ(wrong, 0);
}

//long draws through crl_enc_cbegin w/ small arenas : segments end in the middle , by words or by chunks
static void t_enc(gx_backend* be)
{
	//(its limits are by this sequence , whatever ran before)
	rs_ = 0x1234567;
	real = true;
	crl_enc_init(&e_sink, true);
	for (u32 n = 0; n < 60; n++)
	{
		gxt_fifo(0x00400000, 0x40000);
		state(true);
		//small triangles
		const f32 vs = n & 8 ? 100 : 60;
		xf_f(XF_VIEWPORT, { vs, -vs, 16777215.0f, 342 + fr(100, 500), 342 + fr(100, 400), 16777215.0f });
		attr a[13];
		u32 lo, hi, vat[3];
		formats(true, a, &lo, &hi, vat);
		arrays(a);
		format_regs(lo, hi, vat);
		gxt_flush();
		static const u8 pt[8] = { GX_PRIM_TRIS, GX_PRIM_STRIP, GX_PRIM_QUADS, GX_PRIM_FAN, GX_PRIM_STRIP, GX_PRIM_TRIS, GX_PRIM_LINESTRIP, GX_PRIM_POINTS };
		u32 pr = pt[n & 7], nv = (n & 8 ? 5000 : 1500) + fn(1500), st[2][5];
		std::vector<u8> b;
		verts(a, lo, nv, b);
		b.resize(b.size() / nv * nv);
		e.map = fn(2);
		e.lw = n & 8 ? GV_PRIM_SIZE / 4 : 2400 + fn(3000);
		e.lc = n & 8 ? 700 + fn(200) : (GV_LIST_SIZE - GV_TT_SIZE) / 64;
		crl_enc_limit(e.lw, e.lc);
		std::vector<prim> g, x;
		std::vector<gx_tri> t[2];
		one o = { pr, nv, &b, n % 3 == 0 ? 2u : 0 };
		//another state's header first
		gxt_bp(BP_BLEND, 0x18 | n << 12);
		gxt_flush();
		crl_enc_cbegin(&gx_bp, 1, 0, 0);
		gxt_bp(BP_BLEND, 0x10 | n << 12);
		gxt_flush();
		run(be, true, &g, &t[0], st[0], &o);
		run(be, false, &x, &t[1], st[1], &o);
		got = g;
		tris = t[1];
		if (!compare(st[0][2] != 0) || memcmp(st[0], st[1], sizeof(st[0])))
		{
			printf("enc : n %u prim %u nv %u map %u , %zu prims , limits %u %u\n", n, pr, nv, e.map, g.size(), e.lw, e.lc);
			fails++;
		}
	}
	crl_enc_limit(0, 0);
	crl_enc_term();
	real = false;
	printf("gx_xc : the encoder : %u segments , %u split (%u by their lists) , %u off\n", e.segs, e.split, e.csplit, e.bad);
	CHECK_EQ(e.bad, 0);
	CHECK(e.split - e.csplit > 100);
	CHECK(e.csplit > 10);
	CHECK_EQ(cnt_bad, 0);
}

static int gx_xc_tests()
{
	fails = 0;
	bool was = gc_cfg.xf_fast;
	gxt_mode(true, 0x00400000, 0x40000);
	xf_term();
	gc_cfg.xf_fast = true;
	xf_init();
	xf_reset();
	gx_backend *old = gx_be, be = gx_be_null;
	be.draw = t_draw;
	be.pend = q_end;
	be.pbegin = 0;
	gx_be = &be;
	q.s = {};
	q.s.st = 0x155 << 8;
	q.s.tl = q.tl;
	q.s.room = q_room;
	q.s.put = q_put;
	q.s.chunk = q_chunk;
	q.atm = q.s.atm = 8192;
	q.clm = 3000 + 60 * GX_TILES;
	q_open();
	memset(&res, 0, sizeof(res));
	xc_cov = true;
	u32 stats = 0, shown = 0, raw0 = vtx_stats.raw, draws = 0;
	const u32 N = 3400;
	for (u32 n = 0; n < N; n++)
	{
		const bool easy = n % 3 == 0;
		gxt_fifo(0x00400000, 0x40000);
		state(easy);
		attr a[13];
		u32 lo, hi, vat[3];
		formats(easy, a, &lo, &hi, vat);
		arrays(a);
		const u32 seed = rs_;
		std::vector<prim> g;
		std::vector<gx_tri> t[2];
		u32 pr = fn(8), nv = fn(12) ? 1 + fn(30) : 50 + fn(260);
		std::vector<u8> b;
		verts(a, lo, nv, b);
		const u32 s2 = rs_;
		for (u32 pass = 0; pass < 2; pass++)
		{
			//the draw , then one w/o most of the attributes
			u32 st[2][5];
			for (u32 f = 0; f < 2; f++)
			{
				rs_ = seed;
				be.cbegin = f ? 0 : q_begin;
				primer();
				rs_ = s2 + f;
				format_regs(lo, hi, vat);
				gxt_flush();
				one o = { pr, nv, &b, fn(3) };
				if (pass)
				{
					feed(pr, nv, b, o.cut);
					gxt_cp(CPR_VCD_LO, 1 << 9);
					gxt_cp(CPR_VCD_HI, 0);
					gxt_cp(CPR_VAT_A + 1, 1 | 4 << 1 | 1u << 30);
					gxt_flush();
				}
				static std::vector<u8> b2;
				if (pass)
				{
					rs_ = s2 + 7;
					b2.clear();
					attr x = { 1, 4, 3, 0, -0.7f, 0.7f, false, false, false };
					for (u32 i = 0; i < 9; i++)
						elem(b2, x, 3);
					o = { GX_PRIM_TRIS, 9, &b2, 0 };
				}
				std::vector<prim> tmp;
				run(&be, !f, f ? &tmp : &g, &t[f], st[f], &o);
				if (!f)
					CHECK_EQ(t[0].size(), 0);
			}
			draws++;
			got = g;
			tris = t[1];
			res.clipped += st[0][2];
			bool ok = compare(st[0][2] != 0);
			if (memcmp(st[0], st[1], sizeof(st[0])))
			{
				stats++;
				ok = false;
			}
			if (!ok && shown++ < 12)
				printf("n %u pass %u prim %u nv %u : %zu prims , vcd %05X %04X genmode %06X clip %u xf nc %u nt %u : stats %u %u %u %u %u / %u %u %u %u %u , bad %u %u %u %u %u %u %u\n", n, pass, pr, nv, got.size(), lo, hi, gx_bp.bp[BP_GENMODE], gx_xf_reg(XF_CLIP_DISABLE), gx_xf_reg(XF_NUM_COLORS), gx_xf_reg(XF_NUM_TEXGENS), st[0][0], st[0][1], st[0][2], st[0][3], st[0][4], st[1][0], st[1][1], st[1][2], st[1][3], st[1][4], res.bad[0], res.bad[1], res.bad[2], res.bad[3], res.bad[4], res.bad[5], res.bad[6]);
		}
	}
	xc_cov = false;
	t_small(&be);
	t_enc(&be);
	printf("gx_xc : %u draws , %u prims (%u triangles clipped) , %u segments , off : count %u box %u xy %u z %u color %u st %u w %u , stats %u , arena %u , worst z %g color %g st %g w %g\n", draws, res.prims, res.clipped, q.segs, res.bad[0], res.bad[1], res.bad[2], res.bad[3], res.bad[4], res.bad[5], res.bad[6], stats, q.bad, res.worst[R_Z], res.worst[R_CLR], res.worst[R_ST], res.worst[R_W]);
	CHECK(res.prims > 10000 && res.clipped > 500 && vtx_stats.raw != raw0);
	for (u32 i = 0; i < 7; i++)
		CHECK_EQ(res.bad[i], 0);
	CHECK_EQ(stats, 0);
	CHECK_EQ(q.bad, 0);
	CHECK_EQ(q.begins, q.ends);
	//every kernel ran
	const char* name;
	const u32* h;
	u32 k, all = 0, none = 0;
	for (u32 i = 0; xc_cov_get(i, &name, &k, &h); i++)
		for (u32 j = 0; j < k; j++)
		{
			all++;
			if (!h[j])
			{
				none++;
				printf("gx_xc : %s %u never ran\n", name, j);
			}
		}
	printf("gx_xc : %u kernels\n", all);
	CHECK_EQ(none, 0);
	gx_be = old;
	xf_term();
	gc_cfg.xf_fast = was;
	xf_init();
	gxt_mode(true);
	return fails;
}
UNIT_TEST(gx_xc, gx_xc_tests);
#endif
