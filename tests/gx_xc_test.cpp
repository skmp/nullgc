//gx xf/xc.h (arm) : the compact prims that --xf-fast makes right from the stream against the scalar way (loader , xf_assemble ,
//setup/compact.cpp) , random states , vertex formats , prims , pieces , segments . the same triangles in the same order w/ the
//same boxes , x and y ; z , colors , texcoords , 1/w up to the rounding of the float math . and every kernel there is has to run
#include "unit.h"
#include "gx_util.h"
#include "nt_code.h"
#include "gc/jit/jit.h"
#include "gc/gx/gx.h"
#include "gc/gx/gx_cp.h"
#include "gc/gx/backend.h"
#include "gc/gx/xf/xf.h"
#include "gc/gx/xf/xk.h"
#include "gc/gx/setup/setup.h"
#include "gc/gx/setup/compact.h"
#include "gc/gx/clipper/crl_enc.h"
#include "gc/gx/gx_stream.h"
#include "gc/gx/gx_fifo.h"
#include "gc/gx/gx_note.h"
#include "gc/gx/vtx/vtx.h"
#include "gc/mem/gmem.h"
#include "gc/gc_config.h"
#include "gc/gc.h"
#include "gc/gc_context.h"
#include "gc/mem/gpipe.h"
#include "gc/mem/mem.h"
#include "gc/pi/pi.h"
#include "platform/plat.h"
#include <math.h>
#include <vector>
#include <algorithm>
#include <map>

#ifdef __ARM_NEON
#include "gx_recs.h"
void wpar_write(u32 v);//(gc/gekko/cpu_ops_ls.h : its macros are for the interpreter)
static int fails;
#define CHECK GXT_CHECK
#define CHECK_EQ GXT_EQ

static u32 rs_ = 1;
//the vertex kernels (xf/xk.h) from here on : mode , who makes them
static void kern(u8 mode, xk_make_fn* by)
{
	xf_term();
	xk_mode = mode;
	xk_by = by;
	xf_init();
	xf_reset();
}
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
	bool blend;//a prim's state : BP_BLEND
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
	//(e_part leaves any size)
	if (n + 15 > v.size())
		v.resize(n * 2 + 15);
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
	if (q.blend)
		q.s.st = (gx_bp.bp[BP_BLEND] & 0x7FFF) << 8;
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
			if (q.blend && gv_pe_regs[i] == BP_BLEND)
				got[at].st = g[i] & 0x7FFF;
			else
				e.bad += gv_pe_regs[i] == BP_BLEND && g[i] != ((u32)BP_BLEND << 24 | gx_bp.bp[BP_BLEND]);
	}
}
static const crl_sink e_sink = { e_seginfo, e_ddr, e_cmd, e_closed, 0, 0, e_map, e_mapped };
static gx_csink* e_begin(const gx_snap* st, u32 cnt, u32 flags)
{
	cnt_look(cnt);
	//(a segment's vertices and headers are looked at as the last draw's)
	const suc_draw n = { cnt >> 4, cnt & 15, flags, 0, 0 };
	if (q.blend && (suc_vwords(&n) != q.vw || flags != q_d.flags))
		crl_enc_close(0);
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
		//(half of them grey : xl_grey)
		const u32 lc = fn(65536) << 16 | fn(65536), g = lc >> 24;
		xf_u(b + 3, lc & 1 ? g * 0x01010100u | (lc & 2 ? g : 0) : lc);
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
		gx_draw_state();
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
			//(q_d is the last draw's , one w/o the attributes can have no q)
			const bool qo = g.v[k].size() > tw + d.ntex * 2;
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
				f64 q0 = i < nx ? t.v[k].tex[i][2] : 1, q1 = qo ? fl(v[tw + d.ntex * 2 + i]) / fl(v[3]) : 1;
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
			if (qo && d.ntex & 1)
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
static u32 mtx_n = 3;//position matrices the indices name
static void verts(const attr a[13], u32 lo, u32 nv, std::vector<u8>& b)
{
	b.clear();
	std::vector<u32> ends;
	for (u32 i = 0; i < nv; i++)
	{
		for (u32 k = 0; k < 9; k++)
			if (lo >> k & 1)
				b.push_back((u8)((k ? 9 + fn(4) * 3 : fn(mtx_n) * 3) | (fn(4) ? 0 : 0xC0)));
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
		//every other time only the lights' colors : all grey (a kernel may count on it) , one that isn't , ..
		const bool lt = n % 4 > 1;
		for (u32 s = 0; s < 8; s++)
		{
			if (lt)
			{
				for (u32 t = 0; t < 8; t++)
					xf_u(XF_LIGHTS + t * 16 + 3, fn(256) * 0x01010101 ^ (s & 1 ? fn(1 << 24) << 8 : 0));
				gxt_flush();
			}
			else if (s)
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

//the vertex xc_one.h has a kernel for (and xc_find9) : position , normal , color , texcoord , and a state it takes
static void one_fmt(attr a[13], u32* lo, u32* hi, u32 vat[3])
{
	memset(a, 0, 13 * sizeof(attr));
	a[0] = { 1, 4, 3, 0, -0.7f, 0.7f, false, false, false };
	a[1] = { 1, 4, 3, 0, -1, 1, false, false, false };
	a[2] = { 1, 5, 1, 0, 0, 0, true, false, false };
	a[4] = { 1, 4, 2, 0, -2, 2, false, false, false };
	*lo = 1 << 9 | 1 << 11 | 1 << 13;
	*hi = 1;
	vat[0] = 1 | 4 << 1 | 4 << 10 | 1 << 13 | 5 << 14 | 1 << 21 | 4 << 22 | 1u << 30;
	vat[1] = vat[2] = 0;
}
static void one_state()
{
	xf_f(XF_PROJ, { 1, 0, 1, 0, -0.5f, -1.5f });
	xf_u(XF_PROJ_TYPE, 0);
	for (u32 r = 2; r < 9; r += 3)
		xf_f(r * 4 + 3, { fr(-3, -1.5f) });
	for (u32 r = 9; r < 21; r++)
		xf_f(r * 4, { r % 3 == 0 ? 1.0f : 0, r % 3 == 1 ? 1.0f : 0, 0, r % 3 == 2 ? 1.0f : 0 });
	xf_u(XF_NUM_COLORS, 1);
	xf_u(XF_NUM_TEXGENS, 1);
	xf_u(XF_DUALTEX, 0);
	xf_u(XF_TEXGEN, 5 << 7);
	const u32 l = fn(8), all = 0x3F & ~(1u << l) & ~(1u << (l + 1) % 6) & ~(1u << (l + 3) % 6), m = fn(3) ? 7u << fn(6) : all;
	xf_u(XF_COLOR_CTRL0, (fn(3) ? 0x502u | (m & 15) << 2 | (m >> 4 & 15) << 11 : 0x400) | fn(2) | (u32)!fn(4) << 6);
	xf_u(XF_ALPHA_CTRL0, 0x400 | fn(2));
	for (u32 i = 0; i < 8; i++)
		xf_u(XF_LIGHTS + i * 16 + 3, fn(fn(2) ? 256 : 100) * 0x01010100u | fn(256));
	gxt_bp(BP_GENMODE, fn(3) << 14 | 1 | 1 << 4);
	gxt_flush();
}

//---- draws in a row (xf_join) : a stream of small ones , w/ something written between them or not , through gx_cp_exec w/ its
//bytes there up to any place , a breakpoint anywhere , the ring's end anywhere . the same prims , bit by bit , the same counts at
//every stop as w/ each draw alone , and the plain xf's triangles
struct jn_run
{
	std::vector<prim> g;
	std::vector<gx_tri> t;
	std::vector<u32> at;//at every stop : bytes taken , the counts
	gx_stats_t st;
	u32 skipped, raw, begins;
};
#define JN_RING 0x00440000
//a copy loop's note (gx_note.h) for the stream's bytes from at on
struct jn_note
{
	u32 at, pass, rest;
	u32 n;//passes that are its own , it said ix.size() : it was left there
	std::vector<u16> ix;
};
//the loops' part for the bytes up to e : numbers in time or some later , the end before anything behind it
static void jn_notes(const std::vector<jn_note>& l, u32 key0, u32 e)
{
	static u16* x;
	static u32 i, at;
	if (!e)
	{
		i = at = 0;
		x = 0;
		return;
	}
	for (; i < l.size() && l[i].at < e; i++, at = 0)
	{
		const jn_note& o = l[i];
		if (!at)
		{
			gx_nt.on = 1;
			gx_nt.k = key0;
			x = gx_note_open(o.at, (u32)o.ix.size(), o.pass, o.rest);
			at = 1;
		}
		for (; at <= o.n && o.at + (at - 1) * o.pass < e; at++)
			if (x)
				x[at - 1] = o.ix[at - 1];
		if (o.at + o.n * o.pass >= e)
			return;
		if (o.n < o.ix.size())
			gx_note_end(o.at + o.n * o.pass + fn(o.pass));
	}
}
//cut : where the bytes there end , then where a breakpoint is (0 : none) , for each of its pairs ; then all of them
static void jn_feed(gx_backend* be, const std::vector<u8>& b, u32 first, u32 size, const std::vector<u32>& cut, u32 seed, bool xc, bool no, jn_run* o, const std::vector<jn_note>* nt = 0)
{
	rs_ = seed;
	be->cbegin = xc ? q_begin : 0;
	be->pend = q_end;
	xf_no_join = true;
	primer();
	if (xc)
	{
		q_close();
		q_open();
	}
	if (xc && real)
	{
		be->cbegin = e_begin;
		be->pend = crl_enc_pend;
	}
	got.clear();
	tris.clear();
	memset(&gx_stats, 0, sizeof(gx_stats));
	const u32 sk = vtx_stats.skipped, raw = vtx_stats.raw, bg = q.begins;
	//(and no search for equal vertices)
	xf_no_join = xf_no_reuse = no;
	for (u32 i = 0; i < b.size(); i++)
		g_w8(JN_RING + (first + i) % size, b[i]);
	u32 at = 0;
	o->at.clear();
	gx_note_reset();
	if (nt)
		jn_notes(*nt, 0, 0);
	for (u32 c = 0; c <= cut.size(); c += 2)
	{
		const u32 e = c < cut.size() ? cut[c] : (u32)b.size(), bp = c < cut.size() ? cut[c + 1] : 0;
		if (nt)
			jn_notes(*nt, JN_RING + first, e);
		while (at < e)
		{
			gx_src s;
			s.base = JN_RING;
			s.top = JN_RING + size;
			s.pos = JN_RING + (first + at) % size;
			s.avail = s.lim = e - at;
			s.dl = false;
			s.nt = gx_note_any();
			s.lap = gx_nt.rlap;
			if (bp > at && bp - at < s.lim)
				s.lim = bp - at;
			u32 n = gx_cp_exec(&s);
			if ((first + at) % size + n >= size)
				gx_note_lap();
			at += n;
			//(over the breakpoint : it stops there)
			if (!n || (bp && at >= bp && at - n < bp))
				break;
		}
		gx_tri_flush();
		//nothing that was drawn is held back (the prims in the backend are counted by q)
		o->at.insert(o->at.end(), { at, gx_stats.draws, gx_stats.cmds, gx_stats.vertices, gx_stats.tris, gx_stats.tris_rej, gx_stats.tris_cull, gx_stats.tris_clip, (u32)gx_cp_draw_pending(), xc && !real ? (u32)got.size() + q.np : 0 });
	}
	CHECK_EQ(at, b.size());
	CHECK(!gx_cp_draw_pending());
	if (xc && real)
		crl_enc_close(0);
	else if (xc)
		q_close();
	q_open();
	xf_no_join = xf_no_reuse = false;
	o->g = got;
	o->t = tris;
	o->st = gx_stats;
	o->skipped = vtx_stats.skipped - sk;
	o->raw = vtx_stats.raw - raw;
	o->begins = q.begins - bg;
}
static bool jn_same(const jn_run& a, const jn_run& b)
{
	if (a.at != b.at || memcmp(&a.st, &b.st, sizeof(a.st)) || a.skipped != b.skipped || a.raw != b.raw || a.g.size() != b.g.size())
		return false;
	for (size_t i = 0; i < a.g.size(); i++)
	{
		const prim &x = a.g[i], &y = b.g[i];
		if (x.p.x0 != y.p.x0 || x.p.y0 != y.p.y0 || x.p.x1 != y.p.x1 || x.p.y1 != y.p.y1 || x.st != y.st)
			return false;
		for (u32 k = 0; k < 3; k++)
			if (x.v[k] != y.v[k])
				return false;
	}
	return true;
}
static void jn_reg(std::vector<u8>& b, u32 op, u32 a, u32 an, u32 v)
{
	b.push_back((u8)op);
	if (an)
		put_n(b, a, an);
	put_n(b, v, 4);
}
//something between two draws : all of it is set at the stream's start too
static void jn_state(std::vector<u8>& b, u32 k)
{
	f32 f = fr(-0.3f, 0.3f);
	u32 w;
	memcpy(&w, &f, 4);
	if (k == 0)
		jn_reg(b, GXC_LOAD_BP, 0, 0, BP_BLEND << 24 | fn(65536));
	else if (k == 1)
		jn_reg(b, GXC_LOAD_XF, XF_MATERIAL0, 4, fn(65536) << 16 | fn(65536));
	else if (k == 2)
	{
		//(the first row's x of each of the 3 matrices , a whole pair)
		b.push_back(GXC_LOAD_XF);
		put_n(b, 1 << 16 | 2, 4);
		put_n(b, w, 4);
		put_n(b, w ^ 0x80000000, 4);
	}
	else
		b.push_back(GXC_NOP);
}
static std::vector<u8> jn_old;//the last draw's vertices
struct jn_lst
{
	u32 at, n, sz;
};
static std::vector<jn_lst> jn_l;//the lists' , where they are in the stream (rq_notes)
static void jn_draw(std::vector<u8>& b, const attr a[13], u32 lo, u32 pr, u32 nv)
{
	std::vector<u8> v;
	b.push_back((u8)(GXC_DRAW | pr << 3 | 1));
	put_n(b, nv, 2);
	if (nv)
		verts(a, lo, nv, v);
	//some are there already , in this draw or in the one before
	std::vector<u8>& old = jn_old;
	const u32 sz = nv ? (u32)v.size() / nv : 0;
	const size_t no = old.size();
	std::vector<u8> all = old;
	all.insert(all.end(), v.begin(), v.end());
	for (u32 i = 0; i < nv && sz && no % sz == 0; i++)
	{
		const size_t at = no + i * sz, k = (1 + fn(fn(3) ? 6 : 90)) * sz;
		if (k > at || fn(5) < 2)
			continue;
		std::copy(all.begin() + (long)(at - k), all.begin() + (long)(at - k + sz), all.begin() + (long)at);
		//(nearly)
		if (!fn(6))
			all[at + fn(sz)] ^= 1;
	}
	v.assign(all.begin() + (long)no, all.end());
	if (nv)
		old = v;
	if (sz && pr < GX_PRIM_STRIP)
		jn_l.push_back({ (u32)b.size(), nv, sz });
	b.insert(b.end(), v.begin(), v.end());
}
static void jn_stream(std::vector<u8>& b, const attr a[13], u32 lo, const u32 vat[3], u32 nd)
{
	b.clear();
	jn_old.clear();
	for (u32 k = 0; k < 3; k++)
		jn_state(b, k);
	const u32 how = fn(4);//0 strips and nothing else , 1 .. 3 : mixed
	u32 pr = how == 1 ? (fn(2) ? GX_PRIM_TRIS : fn(2)) : GX_PRIM_STRIP;
	for (u32 i = 0; i < nd; i++)
	{
		if (how && !fn(8))
			pr = fn(4) ? GX_PRIM_STRIP : fn(8);
		u32 nv = fn(20) ? 3 + fn(fn(2) ? 3 : 18) : fn(3) ? fn(3)
		                                                 : 50 + fn(80);
		if ((pr == GX_PRIM_TRIS || pr < 2) && fn(12))
			nv = (1 + fn(fn(8) ? 4 : 22)) * (pr < 2 ? 4 : 3);
		if (!fn(12))
			nv = 0;
		if (how && !fn(6))
			jn_state(b, fn(4));
		//(right behind a vat a write : the old one's)
		if (how && !fn(40))
			jn_reg(b, GXC_LOAD_CP, CPR_VAT_A + 1, 1, vat[0]);
		if (how && !fn(20))
		{
			//another one's written before , this one right in front of a row of draws : the first is still by the other one , they
			//can't go together
			jn_reg(b, GXC_LOAD_CP, CPR_VAT_A + 1, 1, vat[0] ^ 1u << 4);
			b.push_back(GXC_NOP);
			jn_reg(b, GXC_LOAD_CP, CPR_VAT_A + 1, 1, vat[0]);
			for (u32 k = 0; k < 3; k++)
				jn_draw(b, a, lo, GX_PRIM_STRIP, 4);
		}
		jn_draw(b, a, lo, pr, nv);
		//another one's , or another vat , empty
		if (how && !fn(12))
			b.insert(b.end(), { (u8)(GXC_DRAW | fn(64)), 0, 0 });
	}
	//what the last vertices left for a draw w/o their attributes
	jn_reg(b, GXC_LOAD_CP, CPR_VCD_LO, 1, 1 << 9);
	jn_reg(b, GXC_LOAD_CP, CPR_VCD_HI, 1, 0);
	jn_reg(b, GXC_LOAD_CP, CPR_VAT_A + 1, 1, 1 | 4 << 1 | 1u << 30);
	b.push_back(GXC_NOP);
	attr x = { 1, 4, 3, 0, -0.7f, 0.7f, false, false, false };
	b.push_back(GXC_DRAW | GX_PRIM_TRIS << 3 | 1);
	put_n(b, 9, 2);
	for (u32 i = 0; i < 9; i++)
		elem(b, x, 3);
}
static void t_join(gx_backend* be)
{
	rs_ = 0x2345678;
	u32 wrong = 0, runs = 0, bj = 0, ba = 0;
	q.blend = true;
	crl_enc_init(&e_sink, true);
	for (u32 n = 0; n < 600; n++)
	{
		const bool easy = n % 4 != 0, all = n % 150 == 7;
		gxt_fifo(0x00400000, 0x40000);
		state(easy);
		attr a[13];
		u32 lo, hi, vat[3];
		formats(easy, a, &lo, &hi, vat);
		//(each has a table of its own , the first ones today's kernels alone)
		if (n % 100 == 0)
			kern(n ? XKM_SYNC : XKM_OFF, 0);
		if (n % 3 == 1)
		{
			one_fmt(a, &lo, &hi, vat);
			one_state();
		}
		arrays(a);
		//(as the prims' ends are looked at w/ one state)
		std::vector<u8> b, h;
		for (u32 k = 0; k < 3; k++)
			jn_reg(h, GXC_LOAD_CP, CPR_VAT_A + 1 + k * 16, 1, vat[k]);
		jn_reg(h, GXC_LOAD_CP, CPR_VCD_LO, 1, lo);
		jn_reg(h, GXC_LOAD_CP, CPR_VCD_HI, 1, hi);
		h.push_back(GXC_NOP);
		jn_stream(b, a, lo, vat, all ? 5 : 4 + fn(60));
		b.insert(b.begin(), h.begin(), h.end());
		const u32 seed = rs_, nb = (u32)b.size();
		real = n % 5 == 3;
		if (real)
		{
			e.map = fn(2);
			e.lw = 2400 + fn(3000);
			e.lc = (GV_LIST_SIZE - GV_TT_SIZE) / 64;
			crl_enc_limit(e.lw, e.lc);
		}
		for (u32 c = 0; c < (all ? nb : 4u); c++)
		{
			rs_ = seed + c * 77 + 1;
			std::vector<u32> cut;
			u32 size = (nb + 63) & ~31u, first = all ? size - c : fn(size);
			first %= size;
			if (all)
				cut = { c + 1, c / 2 };
			else if (c)
				for (u32 at = 0; at < nb;)
				{
					u32 l = 1 + fn(c == 1 ? 3000 : c == 2 ? 200
					                                      : 40);
					at = at + l < nb ? at + l : nb;
					cut.push_back(at);
					cut.push_back(fn(3) ? 0 : at - fn(l));
				}
			jn_run r[3];
			for (u32 k = 0; k < 3; k++)
			{
				if (k == 2 && (c || real))
					break;
				jn_feed(be, b, first, size, cut, seed, k != 2, k == 1, &r[k]);
			}
			runs++;
			if (!c)
			{
				bj += r[0].begins;
				ba += r[1].begins;
			}
			bool ok = jn_same(r[0], r[1]);
			if (!c && !real)
			{
				//(what is drawn , not how : a run's place in the segments)
				got = r[0].g;
				tris = r[2].t;
				ok = compare(r[0].st.tris_clip != 0) && ok && !memcmp(&r[0].st, &r[2].st, sizeof(gx_stats_t)) && r[0].skipped == r[2].skipped;
			}
			if (!ok && wrong++ < 12)
				printf("join : n %u cut %u : %u bytes , ring %X + %X , vcd %05X %04X , %zu %zu prims , draws %u %u , cmds %u %u , tris %u %u , raw %u %u , stops %s , bad %u %u %u %u %u %u %u\n", n, c, nb, first, size, lo, hi, r[0].g.size(), r[1].g.size(), r[0].st.draws, r[1].st.draws, r[0].st.cmds, r[1].st.cmds, r[0].st.tris, r[1].st.tris, r[0].raw, r[1].raw, r[0].at == r[1].at ? "same" : "differ", res.bad[0], res.bad[1], res.bad[2], res.bad[3], res.bad[4], res.bad[5], res.bad[6]);
		}
		real = false;
	}
	kern(XKM_OFF, 0);
	crl_enc_limit(0, 0);
	crl_enc_term();
	q.blend = false;
	q.s.st = 0x155 << 8;
	printf("gx_xc : draws in a row : %u streams , %u wrong ; the backend's begins %u for %u\n", runs, wrong, bj, ba);
	CHECK_EQ(wrong, 0);
	CHECK(bj * 3 < ba * 2);
}

//lists w/ notes of the loops that copied them (gx_note.h) against each vertex on its own : an array's elements by a list of
//numbers , all of the vertex or but some words of it , notes of other sizes , for a part of a draw , for two halves , loops that were
//left , w/o a note at all
struct nt_str
{
	std::vector<u8> b;
	std::vector<jn_note> l;
};
//lie : two numbers of a note are one , though their bytes differ
static void nt_stream(nt_str& o, const attr a[13], u32 lo, u32 nd, bool lie)
{
	o.b.clear();
	o.l.clear();
	for (u32 k = 0; k < 3; k++)
		jn_state(o.b, k);
	for (u32 i = 0; i < nd; i++)
	{
		static const u8 pt[8] = { GX_PRIM_TRIS, GX_PRIM_QUADS, GX_PRIM_TRIS, GX_PRIM_TRIS, GX_PRIM_TRIS, GX_PRIM_STRIP, GX_PRIM_QUADS, GX_PRIM_FAN };
		const u32 pr = pt[fn(8)], na = 2 + fn(fn(2) ? 40 : 400);
		u32 nv = fn(3) ? 12 + fn(200) : 3 + fn(fn(8) ? 20 : 900);
		if (fn(4))
			nv = nv / 12 * 12 + 12;
		std::vector<u8> v;
		verts(a, lo, na, v);
		const u32 sz = (u32)v.size() / na, nw = (sz + 3) / 4;
		u32 rest = fn(3) ? 0 : 1u << fn(nw);
		if (rest && !fn(3))
			rest |= 1u << fn(nw);
		if (fn(3) == 0)
			jn_state(o.b, fn(4));
		o.b.push_back((u8)(GXC_DRAW | pr << 3 | 1));
		put_n(o.b, nv, 2);
		const u32 at = (u32)o.b.size(), base = fn(65535 - na);
		std::vector<u16> ix;
		for (u32 k = 0, c = 0; k < nv; k++)
		{
			const u32 x = k > 3 && fn(5) < 3 ? ix[k - 1 - fn(k < 8 ? k : 8)] - base : fn(4) ? c++ % na
			                                                                                : fn(na);
			ix.push_back((u16)(base + x));
			const size_t p = o.b.size();
			o.b.insert(o.b.end(), v.begin() + (long)(x * sz), v.begin() + (long)((x + 1) * sz));
			for (u32 r = rest; r; r &= r - 1)
				if (fn(2))
					o.b[p + std::min((u32)__builtin_ctz(r) * 4 + fn(4), sz - 1)] ^= 1;
		}
		if (!sz || !fn(10))
			continue;
		if (lie)
			for (u32 k = 1; k < nv; k++)
				if (ix[k] != ix[0])
				{
					ix[k] = ix[0];
					break;
				}
		jn_note t = { at, sz, rest, nv, ix };
		const u32 how = fn(8);
		if (how == 0 && nv > 30)
		{
			//two loops , the numbers mean other things in the second
			const u32 h = 12 + fn(nv - 24);
			jn_note s = { at + h * sz, sz, rest, nv - h, std::vector<u16>(ix.begin() + h, ix.end()) };
			for (u16& x : s.ix)
				x ^= 1;
			t.n = h;
			t.ix.resize(h);
			o.l.push_back(t);
			o.l.push_back(s);
			continue;
		}
		if (how == 1)
			//left in the middle
			t.n = fn(nv);
		if (how == 2)
		{
			//another size , its numbers mean nothing here
			t.pass = sz + 1;
			t.n = nv * sz / t.pass;
			t.ix.assign(t.n, 7);
			t.rest = 0;
		}
		if (how == 3)
			t.ix[fn(nv)] = NT_NONE;
		if (how == 4)
		{
			//not from the first vertex on
			t.at += sz;
			t.n--;
			t.ix.erase(t.ix.begin());
		}
		if (t.ix.size())
			o.l.push_back(t);
	}
	o.b.push_back(GXC_NOP);
}
static void nt_head(std::vector<u8>& h, u32 lo, u32 hi, const u32 vat[3])
{
	for (u32 k = 0; k < 3; k++)
		jn_reg(h, GXC_LOAD_CP, CPR_VAT_A + 1 + k * 16, 1, vat[k]);
	jn_reg(h, GXC_LOAD_CP, CPR_VCD_LO, 1, lo);
	jn_reg(h, GXC_LOAD_CP, CPR_VCD_HI, 1, hi);
	h.push_back(GXC_NOP);
}
static void nt_state(u32 n, attr a[13], u32* lo, u32* hi, u32 vat[3])
{
	gxt_fifo(0x00400000, 0x40000);
	state(n % 4 != 0);
	formats(n % 4 != 0, a, lo, hi, vat);
	while (n % 8 && a[0].mode != 1)
		formats(n % 4 != 0, a, lo, hi, vat);
	if (n % 3 == 1)
	{
		one_fmt(a, lo, hi, vat);
		one_state();
	}
	arrays(a);
}
static void t_note(gx_backend* be)
{
	rs_ = 0x3456789;
	u32 wrong = 0, runs = 0, seen = 0, lies = 0;
	u64 used = 0, all = 0;
	q.blend = true;
	for (u32 n = 0; n < 500; n++)
	{
		if (n % 100 == 0)
			kern(n ? XKM_SYNC : XKM_OFF, 0);
		attr a[13];
		u32 lo, hi, vat[3];
		nt_state(n, a, &lo, &hi, vat);
		const bool lie = n % 20 == 1;
		nt_str o;
		nt_stream(o, a, lo, 1 + fn(12), lie);
		std::vector<u8> h;
		nt_head(h, lo, hi, vat);
		o.b.insert(o.b.begin(), h.begin(), h.end());
		for (jn_note& x : o.l)
			x.at += (u32)h.size();
		const u32 seed = rs_, nb = (u32)o.b.size();
		for (u32 c = 0; c < 4; c++)
		{
			rs_ = seed + c * 77 + 1;
			const u32 size = (nb + 63) & ~31u, first = fn(size);
			std::vector<u32> cut;
			for (u32 at = 0; c && at < nb;)
			{
				u32 l = 1 + fn(c == 1 ? 3000 : c == 2 ? 300
				                                      : 60);
				at = at + l < nb ? at + l : nb;
				cut.push_back(at);
				cut.push_back(fn(3) ? 0 : at - fn(l));
			}
			jn_run r[3];
			const u32 u0 = gx_nt.used;
			jn_feed(be, o.b, first, size, cut, seed, true, false, &r[0], &o.l);
			used += gx_nt.used - u0;
			jn_feed(be, o.b, first, size, cut, seed, true, true, &r[1]);
			all += r[1].st.vertices;
			const bool ok = jn_same(r[0], r[1]);
			runs++;
			if (lie)
			{
				lies++;
				seen += !ok;
				continue;
			}
			if (!ok && wrong++ < 12)
				printf("note : n %u cut %u : %u bytes , ring %X + %X , vcd %05X %04X , %zu %zu prims , tris %u %u , stops %s\n", n, c, nb, first, size, lo, hi, r[0].g.size(), r[1].g.size(), r[0].st.tris, r[1].st.tris, r[0].at == r[1].at ? "same" : "differ");
		}
	}
	kern(XKM_OFF, 0);
	q.blend = false;
	q.s.st = 0x155 << 8;
	printf("gx_xc : notes : %u streams , %u wrong ; %.1f of %.1f k vertices had a number ; of %u w/ a wrong one %u were seen\n", runs, wrong, used / 1e3, all / 1e3, lies, seen);
	CHECK_EQ(wrong, 0);
	CHECK(used * 6 > all);
	CHECK(seen * 8 > lies);
}

//the same w/ the gx thread : this one is the cpu , its loops note and write the pipe , w/ and w/o anybody looking at the pipe in the
//middle , rings so small that they go round many times . code : a game's loops as aot code
enum
{
	NH_RUN,
	NH_MOVE,//the guest moves the pipe w/ a loop's last bytes in it : they never come (wpar) or go elsewhere (the pi's wptr) , other vertices are there
	NH_LEFT,//a loop is left in the pass that goes round the ring's end , the rest of it is another vertex's
};
static u32 nt_moved, nt_left, nt_bad;
//notes that are there w/ passes behind key . the prims say it now and then only : the number has to be another one's of the same window
static u32 nt_past(u32 key)
{
	u32 n = 0;
	for (u32 r = __atomic_load_n(&gx_nt.r, __ATOMIC_ACQUIRE); r != gx_nt.w;)
	{
		const gx_note* h = (const gx_note*)(gx_nt.b + (r & (NT_SIZE - 1)));
		n += h->pass && h->n && h->key >> NT_LAP == key >> NT_LAP && h->key + h->n * h->pass > key;
		r += h->pass ? (u32)sizeof(*h) + ((h->max * 2 + 15) & ~15u) : NT_SIZE - (r & (NT_SIZE - 1));
	}
	return n;
}
static void nt_cpu(const nt_str& o, bool notes, bool code, u32 seed, u32 looks, u32 how)
{
	rs_ = seed;
	gc_context* c = gc_ctx();
	if (how == NH_MOVE)
		wpar_write(GP_ADDR);
	u32 at = 0;
	const auto byte = [&] {
		gp_append<u8>(o.b[at]);
		at++;
	};
	const auto look = [&] {
		const u32 k = fn(looks);
		if (k == 0)
			gx_poll_irq();
		else if (k == 1)
			gp_settle();
		else if (k == 2)
			gx_poll();
		else if (k == 3)
		{
			gx_park();
			gx_unpark();
		}
		return k < 4;
	};
	for (const jn_note& l : o.l)
	{
		const auto other = [&](u32 i) {
			return (i * 7 + 3) % (l.n / 2 + 1);
		};
		while (at < l.at)
			byte();
#if NGC_AOT && NGC_JIT_A32
		if (code && nt_code_run(&o.b[at], l.n, l.pass, l.rest, l.ix.data(), seed + at))
		{
			at += l.n * l.pass;
			continue;
		}
#endif
		u16* x = notes ? gx_note_open(c->gp_fill, (u32)l.ix.size(), l.pass, l.rest) : 0;
		for (u32 i = 0; i < l.n; i++)
		{
			//the loop's event head
			if (look() && !gx_nt.last)
				x = 0;
			if (x)
				x[i] = l.ix[i];
			const u32 lap = gx_nt.lap;
			bool oth = false;
			for (u32 k = 0; k < l.pass; k++)
			{
				if (oth)
				{
					gp_append<u8>(o.b[l.at + other(i) * l.pass + k]);
					at++;
				}
				else
					byte();
				if (how == NH_LEFT && !oth && gx_nt.lap != lap)
				{
					gp_settle();
					x = 0;
					oth = true;
					nt_left += k + 1 < l.pass;
				}
			}
		}
		if (l.n < l.ix.size() && notes)
			gx_note_end(c->gp_fill);
		const u32 p = gp_part(c);
		if (how != NH_MOVE || !l.n || p < l.pass || at + GP_BURST > o.b.size())
			continue;
		//(a byte of the burst that isn't full)
		const auto now = [&](u32 i) {
			const u32 r = at - p + i - l.at, v = r / l.pass;
			return i >= p % l.pass && i < p ? o.b[l.at + other(v) * l.pass + r % l.pass] : o.b[at - p + i];
		};
		if (fn(2))
			gp_settle();
		//(where the burst that isn't full goes)
		const u32 to = gx_nt.k + c->gp_fill - p;
		if (fn(2))
		{
			wpar_write(GP_ADDR);
			nt_bad += nt_past(to);
			for (u32 i = 0; i < p; i++)
				gp_append<u8>(now(i));
		}
		else
		{
			//(the link is on : the cp's wptr moves on w/ a burst that went elsewhere , and it reads what was there)
			const u32 w = ReadMem32(0xCC003014) & PI_FIFO_ADDR;
			for (u32 i = 0; i < GP_BURST; i++)
				g_w8(w + i, now(i));
			WriteMem32(0xCC003014, 0x00500000);
			nt_bad += nt_past(to);
			for (u32 i = p; i < GP_BURST; i++)
				gp_append<u8>(0);
			gp_settle();
			at += GP_BURST - p;
			WriteMem32(0xCC003014, c->gx.wptr);
		}
		nt_moved++;
	}
	while (at < o.b.size())
		byte();
	while (gp_part(c))
		gp_append<u8>(GXC_NOP);
	gx_sync();
	gx_tri_flush();
}
static void t_note2(gx_backend* be, u32 how)
{
	rs_ = 0x4567891;
	u32 wrong = 0, runs = 0, made = 0;
	u64 used = 0, all = 0, cused = 0;
	kern(XKM_OFF, 0);
	gc_cfg.gx_relaxed = true;
#if NGC_AOT && NGC_JIT_A32
	nt_code_begin();
#endif
	static const u32 sizes[] = { 1024, 4096, 0x4000, 0x20000 };
	for (u32 n = 0; n < 120; n++)
	{
		const u32 s0 = rs_;
		attr a[13];
		u32 lo, hi, vat[3], v[2];
		nt_str o;
		std::vector<prim> g[2];
		for (u32 f = 0; f < 2; f++)
		{
			//(a reset , the same state again)
			rs_ = s0;
			be->cbegin = 0;
			gxt_mode(false, 0x00400000, 0x40000);
			nt_state(n, a, &lo, &hi, vat);
			primer();
			if (!f)
				nt_stream(o, a, lo, 20 + fn(40), false);
			std::vector<u8> h;
			nt_head(h, lo, hi, vat);
			gxt_fifo(0x00440000, sizes[n / 2 % 4]);
			be->cbegin = q_begin;
			be->pend = q_end;
			for (u8 x : h)
				gp_append<u8>(x);
			gx_sync();
			q_close();
			q_open();
			got.clear();
			xf_no_reuse = xf_no_join = f != 0;
			const u32 u0 = gx_nt.used, m0 = gx_nt.made, v0 = gx_stats.vertices;
			nt_cpu(o, !f, !f && n % 2 && !how, s0, n % 3 ? 1000 : 40, how);
			v[f] = gx_stats.vertices - v0;
			used += gx_nt.used - u0;
			cused += n % 2 ? gx_nt.used - u0 : 0;
			made += gx_nt.made - m0;
			q_close();
			q_open();
			g[f] = got;
		}
		xf_no_reuse = xf_no_join = false;
		all += v[1];
		runs++;
		jn_run r[2];
		r[0].g = g[0];
		r[1].g = g[1];
		memset(&r[0].st, 0, sizeof(r[0].st));
		r[1].st = r[0].st;
		r[0].skipped = r[1].skipped = r[0].raw = r[1].raw = 0;
		if ((!jn_same(r[0], r[1]) || v[0] != v[1]) && wrong++ < 12)
			printf("note , threads : n %u ring %X : %zu bytes , vcd %05X %04X , %zu %zu prims , vertices %u %u\n", n, sizes[n / 2 % 4], o.b.size(), lo, hi, g[0].size(), g[1].size(), v[0], v[1]);
	}
	gc_cfg.gx_relaxed = false;
	gxt_mode(true, 0x00400000, 0x40000);
	static const char* const hn[] = { "", " , the pipe moved", " , left at the ring's end" };
	printf("gx_xc : notes , two threads%s : %u streams , %u wrong , %u notes , %.1f of %.1f k vertices had a number\n", hn[how], runs, wrong, made, used / 1e3, all / 1e3);
	CHECK_EQ(wrong, 0);
	CHECK(used * 8 > all);
#if NGC_AOT && NGC_JIT_A32
	u32 loops, left;
	CHECK_EQ(nt_code_end(&loops, &left), 0);
	if (how)
		return;
	printf("gx_xc : notes , two threads : %u loops were aot code , left %u times in the middle , %.1f k vertices of these had a number\n", loops, left, cused / 1e3);
	CHECK(loops && left && cused);
#endif
}

//lists of equal vertices (xf/xc_list.h) against the same w/o the search and the loops by hand : the same prims in the same order ,
//every word of their vertices , and by the vertex kernels (how) against today's . equal ones 1 to 300 back , or w/ a bit of any byte changed , in one piece or several , then a
//draw that leaves attributes out
enum
{
	H_NONE,
	H_GEN,
	H_LATE//they come while it's drawn , a reset now and then
};
//a wait of n looks of the kernels' maker
static bool wait_n(void* n)
{
	return --*(u32*)n;
}
static void late(u32 n)
{
	u32 w = 1 + n * 7919 % 5000;
	xk_idle(wait_n, &w);
}
static void t_reuse(gx_backend* be, u32 how)
{
	static const char* const hn[] = { "none", "all", "late" };
	printf("gx_xc : vertex kernels : %s\n", hn[how]);
	kern(how == H_NONE ? XKM_OFF : how == H_LATE ? XKM_ON
	                                             : XKM_SYNC,
	     0);
	static const u32 back[] = { 1, 2, 3, 3, 3, 4, 4, 4, 5, 6, 7, 8, 9, 12, 17, 33, 63, 64, 65, 100, 143, 144, 145, 200, 300 };
	u32 wrong = 0, prims = 0, nv0 = 0, nv1 = 0, clipped = 0;
	for (u32 n = 0; n < 1500; n++)
	{
		const bool easy = n % 3 == 0;
		gxt_fifo(0x00400000, 0x40000);
		state(easy);
		if (n & 1)
			xf_u(XF_CLIP_DISABLE, 0);
		if (n % 4 == 1)
			//all of it in view
			xf_f(0, { 0.3f, 0, 0, 0, 0, 0.3f, 0, 0, 0, 0, 0.1f, gx_xf_reg(XF_PROJ_TYPE) ? -0.25f : -2 });
		attr a[13];
		u32 lo, hi, vat[3];
		formats(easy, a, &lo, &hi, vat);
		//(another table , the old one full or not)
		if (how > H_NONE && n % 200 == 199)
			kern(xk_mode, xk_by);
		if (n % 5 == 0)
		{
			one_fmt(a, &lo, &hi, vat);
			if (fn(4))
				one_state();
		}
		arrays(a);
		format_regs(lo, hi, vat);
		gxt_flush();
		static const u8 pt[8] = { GX_PRIM_TRIS, GX_PRIM_QUADS, GX_PRIM_TRIS, GX_PRIM_QUADS2, GX_PRIM_TRIS, GX_PRIM_STRIP, GX_PRIM_TRIS, GX_PRIM_FAN };
		const u32 pr = pt[fn(8)], nv = fn(4) ? 3 + fn(600) : 1 + fn(12);
		std::vector<u8> b;
		verts(a, lo, nv, b);
		const u32 sz = (u32)(b.size() / nv);
		for (u32 i = 1; i < nv && sz; i++)
		{
			const u32 k = back[fn(sizeof(back) / sizeof(back[0]))];
			if (k > i || !fn(3))
				continue;
			std::copy(b.begin() + (long)((i - k) * sz), b.begin() + (long)((i - k + 1) * sz), b.begin() + (long)(i * sz));
			//(not an index's upper bits : what's there isn't for sure a number)
			if (!fn(4))
				b[i * sz + fn(sz)] ^= 1;
		}
		if (sz == 36 && nv > 1 && !fn(3))
			//two that aren't the same but have one key (xc_find9's : the last word turned by 9 is xored w/ the 5th)
			for (u32 i = 0; i < 4; i++)
			{
				const u32 x = 1 + fn(nv - 1), k = 1 + fn(x < 8 ? x : 8), bit = 12 + fn(10), o = bit - 9;
				std::copy(b.begin() + (long)((x - k) * sz), b.begin() + (long)((x - k + 1) * sz), b.begin() + (long)(x * sz));
				b[x * sz + 35 - bit / 8] ^= (u8)(1 << bit % 8);
				b[x * sz + 19 - o / 8] ^= (u8)(1 << o % 8);
			}
		if (n % 5 == 0 && !fn(3))
			//positions that aren't numbers , or nearly : the loop by hand
			for (u32 i = 0; i < 6; i++)
			{
				static const u32 odd[] = { 0x7F800000, 0xFF800000, 0x7FC00000, 0x80000000, 0x7F7FFFFF, 0x00000001, 0xFFFFFFFF, 0x4B000000 };
				const u32 w = odd[fn(8)], at = fn(nv) * sz + fn(3) * 4;
				for (u32 k = 0; k < 4; k++)
					b[at + k] = (u8)(w >> (24 - k * 8));
			}
		one o = { pr, nv, &b, fn(3) };
		const attr x = { 1, 4, 3, 0, -0.7f, 0.7f, false, false, false };
		std::vector<u8> b2;
		for (u32 i = 0; i < 9; i++)
			elem(b2, x, 3);
		const one o2 = { GX_PRIM_TRIS, 9, &b2, 0 };
		std::vector<prim> g[2], h[2];
		std::vector<gx_tri> t;
		u32 st[2][5], s2[2][5];
		const u32 seed = rs_;
		for (u32 f = 0; f < 2; f++)
		{
			xf_no_reuse = f;
			if (how == H_LATE && n % 7 == 3)
				xf_reset();
			late(n);
			rs_ = seed;
			//(what a draw leaves out is from here)
			primer();
			format_regs(lo, hi, vat);
			gxt_flush();
			run(be, true, &g[f], &t, st[f], &o);
			gxt_cp(CPR_VCD_LO, 1 << 9);
			gxt_cp(CPR_VCD_HI, 0);
			gxt_cp(CPR_VAT_A + 1, 1 | 4 << 1 | 1u << 30);
			gxt_flush();
			run(be, true, &h[f], &t, s2[f], &o2);
		}
		xf_no_reuse = false;
		auto same = [](const std::vector<prim>& c, const std::vector<prim>& e) {
			if (c.size() != e.size())
				return false;
			for (size_t i = 0; i < c.size(); i++)
			{
				const suc_prim &p = c[i].p, &q = e[i].p;
				if (p.x0 != q.x0 || p.y0 != q.y0 || p.x1 != q.x1 || p.y1 != q.y1 || p.st != q.st)
					return false;
				for (u32 k = 0; k < 3; k++)
					if (c[i].v[k] != e[i].v[k])
						return false;
			}
			return true;
		};
		prims += (u32)g[0].size();
		clipped += st[0][2];
		if (same(g[0], g[1]) && same(h[0], h[1]) && !memcmp(st[0], st[1], sizeof(st[0])))
			continue;
		if (wrong++ < 12)
			printf("reuse : n %u prim %u nv %u cut %u vcd %05X %04X : %zu %zu prims , the next draw's %d : stats %u %u %u %u %u / %u %u %u %u %u\n", n, pr, nv, o.cut, lo, hi, g[0].size(), g[1].size(), same(h[0], h[1]), st[0][0], st[0][1], st[0][2], st[0][3], st[0][4], st[1][0], st[1][1], st[1][2], st[1][3], st[1][4]);
	}
	//what it finds : a grid's triangles , each vertex 6 times (all of these in reach) , in view
	gxt_fifo(0x00400000, 0x40000);
	state(true);
	xf_u(XF_CLIP_DISABLE, 0);
	gxt_bp(BP_GENMODE, gx_bp.bp[BP_GENMODE] & ~(3u << 14));
	format_regs(1 << 9, 0, (const u32[3]){ 1 | 4 << 1 | 1u << 30, 0, 0 });
	gxt_flush();
	std::vector<u8> b;
	for (u32 y = 0; y < 8; y++)
		for (u32 x = 0; x < 8; x++)
			for (u32 k = 0; k < 6; k++)
			{
				static const u8 q[6] = { 0, 1, 2, 2, 1, 3 };
				const f32 v[3] = { (f32)(x + (q[k] & 1)) * 0.05f - 0.2f, (f32)(y + (q[k] >> 1)) * 0.05f - 0.2f, 0 };
				for (f32 c : v)
				{
					u32 w;
					memcpy(&w, &c, 4);
					put_n(b, w, 4);
				}
			}
	const one o = { GX_PRIM_TRIS, 8 * 8 * 6, &b, 0 };
	std::vector<prim> g;
	std::vector<gx_tri> t;
	for (u32 f = 0; f < 2; f++)
	{
		u32 st[5];
		xf_no_reuse = f;
		run(be, true, &g, &t, st, &o);
		std::vector<u32> at;
		for (const prim& p : g)
			at.insert(at.end(), p.p.v, p.p.v + 3);
		std::sort(at.begin(), at.end());
		(f ? nv1 : nv0) = (u32)(std::unique(at.begin(), at.end()) - at.begin());
	}
	xf_no_reuse = false;
	printf("gx_xc : equal vertices : %u prims (%u triangles clipped) , %u draws wrong ; a grid of 81 : %u , w/o the search first %u\n", prims, clipped, wrong, nv0, nv1);
	CHECK_EQ(wrong, 0);
	CHECK(prims > 50000 && clipped > 1000);
	CHECK(nv0 < 150);
	kern(XKM_OFF, 0);
}

//the xf and the backend of these tests , back to what was there
static struct
{
	gx_backend* old;
	bool fast;
	u8 km;
} was;
static gx_backend* t_begin()
{
	static gx_backend be;
	fails = 0;
	rs_ = 1;
	was = { gx_be, gc_cfg.xf_fast, xk_mode };
	gxt_mode(true, 0x00400000, 0x40000);
	xf_term();
	gc_cfg.xf_fast = true;
	xf_init();
	xf_reset();
	be = gx_be_null;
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
	return &be;
}
static void t_end()
{
	gx_be = was.old;
	xf_term();
	gc_cfg.xf_fast = was.fast;
	xk_mode = was.km;
	xk_by = 0;
	xf_init();
	gxt_mode(true);
}

//---- records of 8 triangles (CRL_RECS , COMMANDS.md 5.4.2) against prims (CRL_COMPACT) : streams of draws w/ something written between
//them , each way the xf has , through the encoder ; then triangle by triangle in every tile (gx_recs.h)
static struct
{
	std::vector<rc_seg> s;
	std::vector<std::vector<u32>> sc;//the draws' scissors
	std::vector<u32> arena;
	rc_seg c;
	bool map;
	u32 set, prims, split, lc, over;//lc : chunks the lists have , over : segments w/ more
	u32 st[4];//triangles drawn , rejected , culled , clipped
} rq;
static void rq_seginfo(u32 id, u32 flags, u32 nprim, u32, u32 nref, u32)
{
	rq.c = rc_seg();
	rq.c.recs = flags & GV_SI_RECS;
	rq.c.nprim = nprim;
	rq.c.nref = nref;
	rq.set = id & 1;
	rq.prims += nprim;
	rq.split += (flags & GV_SI_SPLIT) != 0;
}
static u32* rq_map(u32, u32 n)
{
	if (!rq.map)
		return 0;
	if (rq.arena.empty())
		rq.arena.resize(n / 4 + 8);
	return (u32*)(((uintptr_t)rq.arena.data() + 31) & ~(uintptr_t)31);
}
static void rq_ddr(u32 phys, const u32* w, u32 n)
{
	if (phys == GV_PRIM_BASE(rq.set))
		rq.c.prim.assign(w, w + n);
	else if (phys == GV_STATE_BASE(rq.set))
		rq.c.state.assign(w, w + n);
	else
	{
		rq.c.lb = phys;
		rq.c.list.assign(w, w + n);
		rq.over += n > GV_TT_SIZE / 4 + rq.lc * 16;
	}
}
static void rq_mapped(u32 phys, u32 n)
{
	rq_ddr(phys, (u32*)(((uintptr_t)rq.arena.data() + 31) & ~(uintptr_t)31), n);
}
static void rq_cmd(const u32* w, u32)
{
	if (w[0] >> 24 != GV_OP_SEGMENT)
		return;
	CHECK_EQ(w[0], GV_CMD_HDR(GV_OP_SEGMENT, GV_SEG_COMPACT, 8));
	rq.c.nt = w[6] & 0xFFFF;
	rq.s.push_back(rq.c);
}
static const crl_sink rq_sink = { rq_seginfo, rq_ddr, rq_cmd, 0, 0, 0, rq_map, rq_mapped };
static gx_csink* rq_begin(const gx_snap* st, u32 cnt, u32 flags)
{
	gx_rs rs;
	gx_rs_setup(&rs, st);
	const std::vector<u32> sc = { (u32)rs.sc_x0, (u32)rs.sc_y0, (u32)rs.sc_x1, (u32)rs.sc_y1 };
	if (std::find(rq.sc.begin(), rq.sc.end(), sc) == rq.sc.end())
		rq.sc.push_back(sc);
	return crl_enc_cbegin(st, cnt, flags, 0);
}
//the ways
enum
{
	RW_REC = 1,//.. records
	RW_OLD = 2,//no kernels
	RW_ONE = 4,//each draw alone
	RW_NOFIND = 8,//lists' vertices as they come , no kernels
	RW_CUT = 16,//the stream comes in pieces
	RW_NOTE = 32,//the lists' vertices have numbers (gx_note.h)
	RW_LIE = 64//.. a wrong one in each
};
//notes as the lists' loops would have made them : the same bytes have one number or , now and then , another one ; some words of a vertex
//may not be by it ; some loops were left
static void rq_notes(std::vector<jn_note>& l, const std::vector<u8>& b, bool lie)
{
	for (const jn_lst& d : jn_l)
	{
		const u32 nw = (d.sz + 3) / 4, rest = fn(3) || d.sz < 8 ? 0 : 1u << fn(nw), base = fn(30000);
		std::map<std::vector<u8>, u32> seen;
		jn_note o = { d.at, d.sz, rest, fn(8) ? d.n : fn(d.n), {} };
		for (u32 i = 0; i < d.n; i++)
		{
			std::vector<u8> v(b.begin() + (long)(d.at + i * d.sz), b.begin() + (long)(d.at + (i + 1) * d.sz));
			for (u32 k = 0; k < d.sz; k++)
				v[k] = rest >> k / 4 & 1 ? 0 : v[k];
			const auto e = seen.emplace(v, i);
			o.ix.push_back((u16)(base + (fn(20) ? e.first->second : d.n + i)));
		}
		for (u32 i = 1; lie && i < d.n; i++)
			if (o.ix[i] != o.ix[0])
			{
				o.ix[i] = o.ix[0];
				break;
			}
		l.push_back(o);
	}
}
static u64 rq_used, rq_lies, rq_seen;//vertices w/ a number , streams w/ a wrong one , .. that were found
static void rq_run(gx_backend* be, const std::vector<u8>& b, u32 seed, u32 way, u32 lw, u32 lc)
{
	rs_ = seed;
	be->cbegin = 0;
	be->pend = crl_enc_pend;
	xf_no_join = true;
	primer();
	rq.s.clear();
	rq.sc.clear();
	rq.prims = rq.split = rq.over = 0;
	rq.lc = lc ? lc : (GV_LIST_SIZE - GV_TT_SIZE) / 64;
	crl_enc_init(&rq_sink, way & RW_REC ? CRL_RECS : CRL_COMPACT);
	crl_enc_limit(lw, lc);
	be->cbegin = rq_begin;
	const gx_stats_t g = gx_stats;
	const u8 km = xk_mode;
	xk_mode = way & RW_OLD ? (u8)XKM_OFF : km;
	xf_no_join = way & RW_ONE;
	xf_no_reuse = way & RW_NOFIND;
	const u32 size = 0x001C0000;
	verify(b.size() < size);
	for (u32 i = 0; i < b.size(); i++)
		g_w8(JN_RING + i, b[i]);
	std::vector<jn_note> l;
	gx_note_reset();
	jn_notes(l, 0, 0);
	if (way & RW_NOTE)
		rq_notes(l, b, way & RW_LIE);
	const u32 u0 = gx_nt.used;
	for (u32 at = 0, e = 0; e < b.size();)
	{
		e = way & RW_CUT ? std::min(e + 1 + fn(fn(3) ? 400 : 4000), (u32)b.size()) : (u32)b.size();
		jn_notes(l, JN_RING, e);
		while (at < e)
		{
			gx_src s;
			s.base = JN_RING;
			s.top = JN_RING + size;
			s.pos = JN_RING + at;
			s.avail = s.lim = e - at;
			s.dl = false;
			s.nt = gx_note_any();
			s.lap = gx_nt.rlap;
			const u32 n = gx_cp_exec(&s);
			if (!n)
				break;
			at += n;
		}
		CHECK(e < b.size() || at == e);
	}
	rq_used += way & RW_LIE ? 0 : gx_nt.used - u0;
	gx_note_reset();
	gx_tri_flush();
	CHECK(!gx_cp_draw_pending());
	crl_enc_close(0);
	rq.st[0] = gx_stats.tris - g.tris;
	rq.st[1] = gx_stats.tris_rej - g.tris_rej;
	rq.st[2] = gx_stats.tris_cull - g.tris_cull;
	rq.st[3] = gx_stats.tris_clip - g.tris_clip;
	xf_no_join = xf_no_reuse = false;
	xk_mode = km;
}
static void rq_bp(std::vector<u8>& b, u32 r, u32 v)
{
	jn_reg(b, GXC_LOAD_BP, 0, 0, r << 24 | v);
}
//how large the triangles are and where , k : 0 a few pixels .. 3 larger than the screen ; the scissor , the cull mode , multisampling
static void rq_view(std::vector<u8>& b, u32 k, bool here = false)
{
	static const f32 sz[4] = { 60, 400, 2500, 40000 };
	const bool in = here || fn(5) != 0;
	const f32 v[6] = { sz[k], -sz[k], 16777215.0f, 342 + (in ? fr(80, 560) : fr(-40, 700)), 342 + (in ? fr(80, 440) : fr(-40, 560)), 16777215.0f };
	b.push_back(GXC_LOAD_XF);
	put_n(b, 5 << 16 | XF_VIEWPORT, 4);
	for (f32 f : v)
	{
		u32 w;
		memcpy(&w, &f, 4);
		put_n(b, w, 4);
	}
}
static void rq_scis(std::vector<u8>& b)
{
	const u32 k = fn(6), x = k < 3 ? 0 : fn(600), y = k < 3 ? 0 : fn(500), w = k < 3 ? 639 : k == 3 ? fn(40)
	                                                                                                : fn(640),
	          h = k < 3 ? 527 : k == 3 ? fn(40)
			                           : fn(528);
	const u32 of = fn(3) ? 171 | 171 << 10 : (fn(200) + 100) | (fn(200) + 100) << 10;
	rq_bp(b, BP_SCISSOR_TL, (342 + y) | (342 + x) << 12);
	rq_bp(b, BP_SCISSOR_BR, (342 + y + h) | (342 + x + w) << 12);
	rq_bp(b, BP_SCISSOR_OFS, of);
}
static void rq_any(std::vector<u8>& b, u32 big)
{
	const u32 k = fn(12), g = gx_bp.bp[BP_GENMODE];
	if (k < 3)
		jn_state(b, k);
	else if (k < 6)
		rq_view(b, fn(big + 1));
	else if (k < 9)
		rq_scis(b);
	else if (k == 9)
		rq_bp(b, BP_GENMODE, (g & ~(3u << 14 | 1u << 9)) | (fn(2) ? 0 : fn(5) ? fn(3)
		                                                                      : 3u)
		                     << 14 | (u32)!fn(3) << 9);
	else if (k == 10)
		rq_bp(b, BP_PE_CTRL, fn(4) ? 0 : 2);
	else
	{
		jn_reg(b, GXC_LOAD_XF, XF_CLIP_DISABLE, 4, fn(3) ? 0 : fn(4));
		b.push_back(GXC_NOP);
	}
}

//a stream of the new kind w/ one thing wrong , as it could go wrong : k , where . false : nothing there to change
#define RQ_PLANTS 16
static bool rq_plant(std::vector<rc_seg>& v, u32 k)
{
	//where a reference's first triangle is
	auto first = [](const rc_seg* s, u32 x) {
		const u32* w = &s->prim[(x >> GV_REF_AT_SH & GV_REF_AT) * 4];
		suc_draw d;
		suc_prim p;
		suc_hdr_get(&s->state[suc_rec_st(w) * 8 + 6], &d);
		if (w[1] >> 30)
			suc_rec_tri(w, suc_vwords(&d), (u32)__builtin_ctz(x), p.v);
		else
			suc_unpack(w, &p);
		return std::vector<u32>{ s->prim[p.v[0] * 2], s->prim[p.v[1] * 2], s->prim[p.v[2] * 2] };
	};
	//every reference , from a random one on
	struct at
	{
		rc_seg* s;
		u32 i;//its word in list
	};
	std::vector<at> r;
	for (rc_seg& s : v)
		for (u32 e = 0; e < s.nt; e++)
		{
			u32 c = (s.list[e * 4 + 1] - s.lb) / 4;
			for (u32 i = 0; i < s.list[e * 4 + 2]; i++)
			{
				if (i && i % 15 == 0)
					c = (s.list[c + 15] - s.lb) / 4;
				r.push_back({ &s, c + i % 15 });
			}
		}
	const u32 n = (u32)r.size(), f = n ? fn(n) : 0;
	for (u32 j = 0; j < n; j++)
	{
		const at &a = r[(f + j) % n], &a1 = r[(f + j + 1) % n];
		u32 &x = a.s->list[a.i], &y = a1.s->list[a1.i];
		u32* w = &a.s->prim[(x >> GV_REF_AT_SH & GV_REF_AT) * 4];
		const u32 kind = w[1] >> 30, low = x & (0 - x) & 255, bit = (u32)__builtin_ctz(x);
		u32* h = &a.s->state[suc_rec_st(w) * 8];
		switch (k)
		{
		case 0://a triangle is missing
			if (!(x & 255 & (x - 1)))
				continue;
			x &= x - 1;
			return true;
		case 1://one too many , another one of the record
			if (!kind || (x & 255) == 255)
				continue;
			x |= ~x & (x + 1) & 255;
			return true;
		case 2://a flip
			if (kind != 2)
				continue;
			w[0] ^= low;
			return true;
		case 3://two references the other way around
			if (a1.i != a.i + 1 || a.s != a1.s || (a.i & 15) == 14 || !y || (x ^ y) < 256 || first(a.s, x) == first(a.s, y))
				continue;
			std::swap(x, y);
			return true;
		case 4://the next record
			if (!kind)
				continue;
			x += (kind == 1 ? 2 : 1) << GV_REF_AT_SH;
			return true;
		case 5://not said to be a list
			if (kind != 1)
				continue;
			x ^= GV_REF_LIST;
			return true;
		case 6://a strip's third vertex
			if (kind != 2)
				continue;
			w[2] += 1u << 21;
			return true;
		case 7: {//a list's place
			if (kind != 1)
				continue;
			const std::vector<u32> was = first(a.s, x);
			u8* const c = (u8*)(w + 2) + bit * 3 + fn(3);
			*c ^= 1;
			if (first(a.s, x) != was)
				return true;
			//(the same vertex again)
			*c ^= 1;
			continue;
		}
		case 8://a list's first vertex
			if (kind != 1)
				continue;
			w[0]--;
			return true;
		case 9: {//the scissor , smaller
			u32 sc[4];
			suc_sc_get(h, sc);
			if (!kind || sc[0] == sc[2])
				continue;
			sc[2]--;
			suc_sc_put(sc, h);
			return true;
		}
		case 10://not there at all
			if (!(h[5] >> 27))
				continue;
			h[5] &= 0x07FFFFFF;
			return true;
		case 11://a prim w/ a bit of another
			if (kind)
				continue;
			x ^= 3;
			return true;
		case 12://a prim's old reference
			if (kind)
				continue;
			x = (x >> GV_REF_AT_SH) * 4;
			return true;
		case 13: {//another state
			const u32 o = suc_rec_st(w) * 8;
			if (o + 16 > a.s->state.size() || !memcmp(h, h + 8, 20))
				continue;
			w[1] += 1 << 8;
			return true;
		}
		case 14://a prim's box
			if (kind)
				continue;
			w[0] ^= 1;
			return true;
		case 15: {//a vertex
			suc_draw d;
			u32 q[3];
			if (!kind || !suc_hdr_get(h + 6, &d) || !suc_rec_tri(w, suc_vwords(&d), bit, q))
				continue;
			a.s->prim[q[fn(3)] * 2 + 2] ^= 1;
			return true;
		}
		}
	}
	return false;
}

struct rq_sum
{
	u64 tris, kind[3], refs[2], words[2], part, twice, vtx, miss[2], segs[2];
	u32 top, streams, wrong, split, same;
	u32 plant[RQ_PLANTS], found[RQ_PLANTS];
};
static void rq_look(gx_backend* be, const std::vector<u8>& b, u32 seed, u32 lw, u32 lc, u32 plants, rq_sum* z, const char* name, u32 n)
{
	static const u8 ways[] = { 0, RW_REC, RW_REC | RW_OLD, RW_REC | RW_CUT, RW_REC | RW_ONE, RW_REC | RW_NOTE, RW_REC | RW_NOTE | RW_CUT, RW_REC | RW_OLD | RW_NOFIND, RW_OLD };
	rc_states st;
	static rc_tiles t[2];
	char why[160] = "";
	u32 np = 0, s0[4] = {};
	z->streams++;
	//(twice : what the last window left for the first one is then the same for all of them)
	rq_run(be, b, seed, 0, lw, lc);
	for (u32 k = 0; k < (lw ? 9u : 8u); k++)
	{
		rq.map = fn(2);
		rq_run(be, b, seed, ways[k], lw, lc);
		rc_tiles* x = &t[k > 0];
		rc_open(x, &st);
		for (const rc_seg& s : rq.s)
			if (!rc_add(x, &s, &rq.sc))
				break;
		np = k ? np : rq.prims;
		if (!k)
			memcpy(s0, rq.st, sizeof(s0));
		if (x->bad || (k && !rc_same(&t[0], x, why)) || np != rq.prims || rq.over || memcmp(s0, rq.st, sizeof(s0)))
			if (z->wrong++ < 12)
				printf("recs : %s %u way %u : %u %u prims , %u w/ too many chunks , %s%s\n", name, n, ways[k], np, rq.prims, rq.over, x->bad ? x->why : "", why);
		if (k < 2)
		{
			z->refs[k] += x->refs;
			z->words[k] += x->words;
			z->segs[k] += x->segs;
		}
		if (k != 1)
		{
			//(100s of MB , the next one's run needs the room)
			if (k)
				rc_open(x, 0);
			continue;
		}
		z->tris += x->tris;
		z->vtx += x->vtx;
		z->part += x->part;
		z->twice += x->twice;
		z->split += rq.split;
		z->top = x->top > z->top ? x->top : z->top;
		for (u32 i = 0; i < 3; i++)
			z->kind[i] += x->kind[i];
		//(where the segments are the same ones)
		if (t[0].segs == 1 && x->segs == 1)
		{
			z->miss[0] += t[0].miss;
			z->miss[1] += x->miss;
			z->same += t[0].miss == x->miss;
			z->same -= t[0].miss != x->miss ? 1000000 : 0;
		}
		rc_open(x, 0);
		for (u32 p = 0; p < plants && !z->wrong; p++)
		{
			std::vector<rc_seg> v = rq.s;
			const u32 q = (n + p) % RQ_PLANTS;
			if (!rq_plant(v, q))
				continue;
			rc_tiles y;
			rc_open(&y, &st);
			for (const rc_seg& s : v)
				if (!rc_add(&y, &s, &rq.sc))
					break;
			z->plant[q]++;
			z->found[q] += y.bad || !rc_same(&t[0], &y, why);
		}
	}
	if (n % 8 == 1 && jn_l.size())
	{
		//(what comes behind it stays what it was : gx_xc's streams have to use every kernel)
		const u32 rs = rs_;
		rq_run(be, b, seed, RW_REC | RW_NOTE | RW_CUT | RW_LIE, lw, lc);
		rc_open(&t[1], &st);
		for (const rc_seg& s : rq.s)
			if (!rc_add(&t[1], &s, &rq.sc))
				break;
		rq_lies++;
		rq_seen += t[1].bad || !rc_same(&t[0], &t[1], why) || memcmp(s0, rq.st, sizeof(s0));
		rc_open(&t[1], 0);
		rs_ = rs;
	}
	rc_open(&t[0], 0);
}
static void t_recs(gx_backend* be, u32 nn)
{
	rs_ = 0x3456789;
	kern(XKM_SYNC, 0);
	rq_sum z;
	memset(&z, 0, sizeof(z));
	rq_used = rq_lies = rq_seen = 0;
	for (u32 n = 0; n < nn; n++)
	{
		jn_l.clear();
		const bool easy = n % 4 != 0;
		//small ones w/ few chunks or words , or up to larger than the screen
		//(near : a window's references are more than the lists have left , before they are full)
		const bool near = n % 96 == 9;
		const u32 big = near ? 2 : n % 6 == 3 ? 0
		                                      : 1 + n % 3;
		if (n % 100 == 99)
			kern(XKM_SYNC, 0);
		gxt_fifo(0x00400000, 0x40000);
		state(easy);
		attr a[13];
		u32 lo, hi, vat[3];
		formats(easy, a, &lo, &hi, vat);
		if (n % 5 == 1)
		{
			one_fmt(a, &lo, &hi, vat);
			one_state();
		}
		if (n & 3)
			//all of it in view
			for (u32 k = 0; k < 3; k++)
				xf_f(k * 12, { 0.3f, 0, 0, 0, 0, 0.3f, 0, 0, 0, 0, 0.1f, gx_xf_reg(XF_PROJ_TYPE) ? -0.25f : -2 });
		//no position , a matrix for each vertex (20 , all of them elsewhere) : triangles and quads in pieces are kept from window to window
		const bool nopos = n % 12 == 7;
		mtx_n = nopos ? 20 : 3;
		if (nopos)
		{
			a[0].mode = 0;
			lo = (lo & ~(3u << 9)) | 1;
			for (u32 k = 0; k < 20; k++)
				xf_f(k * 12, { 0.3f, 0, 0, fr(-0.5f, 0.5f), 0, 0.3f, 0, fr(-0.5f, 0.5f), 0, 0, 0.1f, gx_xf_reg(XF_PROJ_TYPE) ? -0.25f : -2 });
		}
		arrays(a);
		std::vector<u8> b;
		for (u32 k = 0; k < 3; k++)
			jn_reg(b, GXC_LOAD_CP, CPR_VAT_A + 1 + k * 16, 1, vat[k]);
		jn_reg(b, GXC_LOAD_CP, CPR_VCD_LO, 1, lo);
		jn_reg(b, GXC_LOAD_CP, CPR_VCD_HI, 1, hi);
		b.push_back(GXC_NOP);
		for (u32 k = 0; k < 3; k++)
			jn_state(b, k);
		rq_view(b, near ? 2 : fn(big + 1), near);
		rq_scis(b);
		if (near)
		{
			rq_bp(b, BP_SCISSOR_TL, 342 | 342 << 12);
			rq_bp(b, BP_SCISSOR_BR, (342 + 527) | (342 + 639) << 12);
			rq_bp(b, BP_SCISSOR_OFS, 171 | 171 << 10);
		}
		//(half of them culled : a window goes by the kernels or not , by chance)
		rq_bp(b, BP_GENMODE, gx_bp.bp[BP_GENMODE] & ~(near || fn(3) ? 3u << 14 : 0) & ~(near ? 1u << 9 : 0));
		rq_bp(b, BP_PE_CTRL, gx_bp.bp[BP_PE_CTRL]);
		jn_reg(b, GXC_LOAD_XF, XF_CLIP_DISABLE, 4, 0);
		jn_old.clear();
		const u32 nd = near ? 90 : 2 + fn(40), how = fn(5);
		u32 pr = GX_PRIM_STRIP;
		for (u32 i = 0; i < nd; i++)
		{
			if (how && !near && !fn(3))
				rq_any(b, big);
			pr = how == 0 || fn(2) ? pr : fn(8) ? fn(5)
			                                    : 5 + fn(3);
			u32 nv = 3 + fn(fn(3) ? 12 : fn(4) ? 70
			                                   : 300);
			if (near)
				nv += 200;
			if (nopos && fn(4))
			{
				pr = fn(2) ? GX_PRIM_TRIS : GX_PRIM_QUADS;
				nv += 60;
			}
			if (n % 5 == 1)
			{
				//(out of view , more or less of them)
				const bool out = fn(8) < n / 5 % 8;
				a[0].lo = out ? 8 : -0.7f;
				a[0].hi = out ? 9 : 0.7f;
			}
			if (pr < 3 && fn(8))
				nv = (nv + 3) / (pr == GX_PRIM_TRIS ? 3 : 4) * (pr == GX_PRIM_TRIS ? 3 : 4);
			jn_draw(b, a, lo, pr, nv);
		}
		const u32 lw = n % 6 == 0 ? 2400 + fn(3000) : 0, lc = near ? 9000 + fn(3000) : n % 6 == 3 ? 700 + fn(200)
		                                                                                          : 0;
		rq_look(be, b, rs_, lw, lc, 3, &z, "stream", n);
	}
	//a segment as full as they get : 28 words a vertex , one byte in the stream
	{
		gxt_fifo(0x00400000, 0x40000);
		one_state();
		attr a[13];
		memset(a, 0, sizeof(a));
		a[0] = { GX_VA_INDEX8, 4, 3, 0, -0.7f, 0.7f, false, false, false };
		//(not past the end of ram)
		do
			arrays(a);
		while (at_end != ~0u);
		xf_u(XF_NUM_TEXGENS, 8);
		for (u32 i = 0; i < 8; i++)
			xf_u(XF_TEXGEN + i, 5 << 7);
		for (u32 k = 0; k < 3; k++)
			xf_f(k * 12, { 0.3f, 0, 0, 0, 0, 0.3f, 0, 0, 0, 0, 0.1f, -2 });
		gxt_flush();
		std::vector<u8> b;
		jn_reg(b, GXC_LOAD_CP, CPR_VAT_A + 1, 1, 1 | 4 << 1 | 1u << 30);
		jn_reg(b, GXC_LOAD_CP, CPR_VCD_LO, 1, (u32)GX_VA_INDEX8 << 9);
		jn_reg(b, GXC_LOAD_CP, CPR_VCD_HI, 1, 0);
		b.push_back(GXC_NOP);
		for (u32 k = 0; k < 3; k++)
			jn_state(b, k);
		rq_bp(b, BP_SCISSOR_TL, 342 | 342 << 12);
		rq_bp(b, BP_SCISSOR_BR, (342 + 527) | (342 + 639) << 12);
		rq_bp(b, BP_SCISSOR_OFS, 171 | 171 << 10);
		rq_bp(b, BP_PE_CTRL, 0);
		rq_bp(b, BP_GENMODE, 8 | 2 << 4);
		rq_view(b, 0, true);
		for (u32 i = 0; i < 60; i++)
		{
			const u32 pr = i & 1 ? GX_PRIM_STRIP : GX_PRIM_TRIS, nv = 3999;
			b.push_back((u8)(GXC_DRAW | pr << 3 | 1));
			put_n(b, nv, 2);
			for (u32 k = 0; k < nv; k++)
				b.push_back((u8)fn(255));
		}
		const u32 w = z.wrong;
		jn_l.clear();
		rq_look(be, b, rs_, 0, 0, 0, &z, "full", 0);
		CHECK_EQ(z.wrong, w);
	}
	mtx_n = 3;
	crl_enc_limit(0, 0);
	crl_enc_term();
	rq.s.clear();
	rq.arena.clear();
	rq.arena.shrink_to_fit();
	printf("gx_xc : records : %u streams , %u wrong , %llu triangles in tiles : %llu in strips , %llu in lists , %llu alone ; %llu references (%llu w/o) , %llu words (%llu) , %llu not whole , %llu twice in a row , the last place %X , segments %llu (%llu) , %u split\n", z.streams, z.wrong, (unsigned long long)z.tris, (unsigned long long)z.kind[1], (unsigned long long)z.kind[2], (unsigned long long)z.kind[0], (unsigned long long)z.refs[1], (unsigned long long)z.refs[0], (unsigned long long)z.words[1], (unsigned long long)z.words[0], (unsigned long long)z.part, (unsigned long long)z.twice, z.top / 4, (unsigned long long)z.segs[1], (unsigned long long)z.segs[0], z.split);
	printf("gx_xc : records : the core's 16 vertices , asked for %llu , read %llu (%llu w/o) , plants found", (unsigned long long)z.vtx, (unsigned long long)z.miss[1], (unsigned long long)z.miss[0]);
	for (u32 i = 0; i < RQ_PLANTS; i++)
		printf(" %u/%u", z.found[i], z.plant[i]);
	printf("\n");
	printf("gx_xc : records : w/ notes : %.1f k vertices had a number ; of %llu streams w/ wrong ones %llu were seen\n", rq_used / 1e3, (unsigned long long)rq_lies, (unsigned long long)rq_seen);
	CHECK(rq_used > nn * 100 && rq_seen * 4 > rq_lies);
	CHECK_EQ(z.wrong, 0);
	CHECK(z.kind[0] > 1000 && z.kind[1] > 1000 && z.kind[2] > 1000 && z.part > 1000 && z.twice > 10 && z.split > 10);
	CHECK(z.top / 4 > GV_REF_AT - 1200);
	CHECK(z.miss[0] == z.miss[1] && z.same < 1000000);
	for (u32 i = 0; i < RQ_PLANTS; i++)
	{
		CHECK(z.plant[i] > nn / 40);
		CHECK_EQ(z.found[i], z.plant[i]);
	}
	kern(XKM_OFF, 0);
}
static int gx_xrec_tests()
{
	gx_backend* be = t_begin();
	t_recs(be, 1200);
	t_end();
	return fails;
}
UNIT_TEST(gx_xrec, gx_xrec_tests);

//---- any registers between the draws , there and back , masked , by lists , copies , tmem loads ; against a run where each draw makes all
//anew (gx_all_new)
static u32 rv_bv[256][3], rv_xv[0x100][3], rv_ncopy;
static u32 rv_dl;
static bool rv_hard;//w through 0 , infinities , nans
#define RV_DL 0x00580000
static const u8 rv_xr[] = { 0x05, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x10, 0x11, 0x12, 0x18, 0x19, 0x3F, 0x40, 0x41, 0x42, 0x43, 0x44, 0x45, 0x46, 0x47, 0x50, 0x51, 0x52, 0x53, 0x54, 0x55, 0x56, 0x57 };
static void rv_op(const gx_snap* st, u32 reg)
{
	if (reg == BP_COPY)
	{
		crl_enc_close(0);
		crl_enc_copy(st);
		rv_ncopy++;
	}
	else if (reg == BP_PRELOAD || reg == BP_TLUT_LOAD)
	{
		crl_enc_tmem_close();
		crl_enc_tmem(st, reg);
	}
	else if (reg == BP_TEX_INVAL)
		crl_enc_tex_inval(st);
}
static u32 rv_bpr()
{
	static const u8 a[] = { 0x00, 0x00, 0x27, 0x28, 0x2A, 0x2F, 0x30, 0x31, 0x35, 0x3F, 0x40, 0x41, 0x42, 0x43, 0x44, 0x06, 0x10, 0x1F, 0x25, 0x8C, 0x90, 0x8D, 0x91, 0xAF, 0xB3, 0x80, 0x84, 0x88, 0x94, 0x98, 0xBB, 0xC0, 0xC1, 0xDE, 0xDF, 0xE0, 0xE1, 0xE2, 0xE7, 0xE0, 0xE1, 0xE8, 0xE9, 0xEE, 0xF1, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xFD };
	return a[fn(sizeof(a))];
}
static void rv_init(std::vector<u8>& b)
{
	for (u32 r = 0; r < 256; r++)
		for (u32 k = 0; k < 3; k++)
		{
			u32 v = fn(4096) << 12 | fn(4096);
			if (r == BP_GENMODE)
				v = (v & 0x07FC00 & ~(3u << 14)) | fn(9) | fn(3) << 4 | (fn(3) ? 0 : fn(4)) << 14;
			if (r == BP_PE_CTRL)
				v = (v & ~7u) | (k == 1 ? 2 : 0);
			//(image 1 , 2 : one differs in the place alone , the preload bit in one of them)
			if (k && ((r & 0xDC) == 0x8C || (r & 0xDC) == 0x90))
				v = (rv_bv[r][0] & ~0x7FFFu) | (v & 0x7FFF);
			if ((r & 0xDC) == 0x8C)
				v = (v & ~(1u << 21)) | (u32)(k == 2) << 21;
			rv_bv[r][k] = v;
		}
	static const u8 a[] = { 0x00, 0x27, 0x28, 0x2A, 0x2F, 0x30, 0x31, 0x35, 0x3F, 0x40, 0x41, 0x42, 0x43, 0x44, 0x06, 0x10, 0x1F, 0x25, 0x8C, 0x90, 0x8D, 0x91, 0xAF, 0xB3, 0x80, 0x84, 0x88, 0x94, 0x98, 0xBB, 0xC0, 0xC1, 0xDE, 0xDF, 0xE8, 0xE9, 0xEE, 0xF1, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xFD };
	for (u8 r : a)
		rq_bp(b, r, rv_bv[r][0]);
	for (u32 i = 0; i < 8; i++)
		rq_bp(b, 0xE0 + i, rv_bv[0xE0 + i][0] & 0x7FFFFF), rq_bp(b, 0xE0 + i, rv_bv[0xE0 + i][0] | 0x800000);
	for (u8 r : rv_xr)
	{
		for (u32 k = 0; k < 3; k++)
		{
			u32 v = gx_xf.reg[r];
			if (k)
				v = r == 0x05 ? fn(4) : r == 0x09              ? fn(3)
				                        : r < 0x0E             ? fn(65536) << 16 | fn(65536)
				                          : r < 0x12           ? fn(0x8000)
				                            : r == 0x12        ? fn(2)
				                              : r == 0x18      ? fn(3) * 3 | (9 + fn(4) * 3) * 0x01041040u
				                                : r == 0x19    ? (9 + fn(4) * 3) * 0x00041041u
				                                  : r == 0x3F  ? fn(9)
				                                    : r < 0x48 ? fn(13) << 7 | fn(4) << 1 | (fn(5) ? 0 : 2 << 4)
				                                               : fn(10) * 3 | fn(2) << 8;
			rv_xv[r][k] = v;
		}
		jn_reg(b, GXC_LOAD_XF, XF_REG_BASE + r, 4, rv_xv[r][0]);
	}
	jn_reg(b, GXC_LOAD_CP, CPR_ARRAY_BASE + 12, 1, ARR);
	jn_reg(b, GXC_LOAD_CP, CPR_ARRAY_STRIDE + 12, 1, 16);
	//(the matrices and lights that are written)
	for (u32 k = 0; k < 12; k++)
	{
		b.push_back(GXC_LOAD_XF);
		put_n(b, 3 << 16 | k * 4, 4);
		for (u32 i = 0; i < 4; i++)
			put_n(b, gx_xf.mem[k * 4 + i], 4);
	}
	b.push_back(GXC_LOAD_XF);
	put_n(b, 7 << 16 | XF_LIGHTS, 4);
	for (u32 i = 0; i < 8; i++)
		put_n(b, gx_xf.mem[XF_LIGHTS + i], 4);
}
static void rv_some(std::vector<u8>& b, u32 big, u32 vat0)
{
	for (u32 n = fn(2) ? 1 : fn(fn(3) ? 6 : 60); n; n--)
	{
		const u32 k = fn(24), r = rv_bpr(), x = rv_xr[fn(sizeof(rv_xr))];
		if (k < 6)
			rq_bp(b, r, rv_bv[r][fn(3)]);
		else if (k < 9)
		{
			//there and back
			rq_bp(b, r, rv_bv[r][1 + fn(2)]);
			if (fn(3) == 0)
				rq_bp(b, BP_COPY, fn(2) << 11);
			rq_bp(b, r, rv_bv[r][0]);
		}
		else if (k == 9)
		{
			rq_bp(b, BP_MASK, fn(4) ? 0xFF << fn(16) : fn(4096) << 12);
			rq_bp(b, r == 0x43 || r == 0 ? 0x41 : r, rv_bv[r == 0x43 || r == 0 ? 0x41 : r][fn(3)]);
			//(a whole one again : the next run starts w/ it)
		}
		else if (k < 13)
			jn_reg(b, GXC_LOAD_XF, XF_REG_BASE + x, 4, rv_xv[x][fn(3)]);
		else if (k < 15)
		{
			jn_reg(b, GXC_LOAD_XF, XF_REG_BASE + x, 4, rv_xv[x][1 + fn(2)]);
			jn_reg(b, GXC_LOAD_XF, XF_REG_BASE + x, 4, rv_xv[x][0]);
		}
		else if (k == 15 && !fn(3))
			rq_any(b, big);
		else if (k == 16)
			rq_bp(b, fn(2) ? BP_COPY : fn(3)   ? BP_TEX_INVAL
			                           : fn(2) ? BP_TLUT_LOAD
			                                   : BP_PRELOAD,
			      fn(2) << 11 | fn(64));
		else if (k == 17)
			rq_bp(b, BP_TOKEN, fn(65536));
		else if (k == 18)
		{
			b.push_back(GXC_LOAD_XF);
			const u32 a = fn(24) * 2;
			put_n(b, 1 << 16 | a, 4);
			static const u32 hv[] = { 0, 0x80000000, 0x7FC00000, 0x7F800000, 0xFF800000, 0x7F7FFFFF, 1, 0x4B000000, 0xCF000000, 0x3F800000 };
			put_n(b, rv_hard && !fn(3) ? hv[fn(10)] : gx_xf.mem[a] ^ fn(2) << 20, 4);
			put_n(b, gx_xf.mem[a + 1] ^ fn(2) << 20, 4);
		}
		else if (k == 19)
			jn_reg(b, GXC_LOAD_XF, XF_LIGHTS + 3, 4, fn(2) ? fn(256) * 0x01010101u : fn(65536) << 16);
		else if (k == 20)
			b.push_back(GXC_NOP);
		else if (k == 21)
			jn_reg(b, GXC_LOAD_INDX_A, 0, 0, fn(64) << 16 | 3 << 12 | (XF_LIGHTS + 16 + fn(4) * 4));
		else if (k == 22 && !fn(4))
			rq_scis(b);
		else
			jn_reg(b, GXC_LOAD_CP, CPR_VAT_A + 1, 1, vat0 ^ fn(4) << 26);
	}
}
static int gx_xstate_tests()
{
	gx_backend* be = t_begin();
	be->op = rv_op;
	const char* e = getenv("NGC_XSTATE_N");
	const u32 N = e ? (u32)atoi(e) : 400;
	rs_ = 0x5A5A123;
	kern(XKM_SYNC, 0);
	u32 wrong = 0, prims = 0, diff = 0;
	for (u32 n = 0; n < N; n++)
	{
		jn_l.clear();
		rv_hard = n % 4 == 3;
		if (n % 100 == 99)
			kern(XKM_SYNC, 0);
		gxt_fifo(0x00400000, 0x40000);
		const bool easy = n % 3 != 0;
		state(easy);
		attr a[13];
		u32 lo, hi, vat[3];
		formats(easy, a, &lo, &hi, vat);
		if (n % 5 == 1)
		{
			one_fmt(a, &lo, &hi, vat);
			one_state();
		}
		for (u32 k = 0; k < 3; k++)
			xf_f(k * 12, { 0.3f, 0, 0, 0, 0, 0.3f, 0, 0, 0, 0, 0.1f, gx_xf_reg(XF_PROJ_TYPE) ? -0.25f : -2 });
		if (rv_hard)
		{
			for (u32 k = 0; k < 3; k++)
				xf_f(k * 12 + 8, { fr(-1, 1), 0, fn(2) ? 2.0f : 0.1f, fn(3) ? 0.0f : fr(-1, 0.3f) });
			if (fn(2))
				a[0].lo = -3, a[0].hi = 3;
		}
		mtx_n = 3;
		arrays(a);
		std::vector<u8> b;
		for (u32 k = 0; k < 3; k++)
			jn_reg(b, GXC_LOAD_CP, CPR_VAT_A + 1 + k * 16, 1, vat[k]);
		jn_reg(b, GXC_LOAD_CP, CPR_VCD_LO, 1, lo);
		jn_reg(b, GXC_LOAD_CP, CPR_VCD_HI, 1, hi);
		b.push_back(GXC_NOP);
		for (u32 k = 0; k < 3; k++)
			jn_state(b, k);
		rv_init(b);
		rq_view(b, fn(3), true);
		if (fn(2))
			rq_scis(b);
		else
			rq_bp(b, BP_SCISSOR_TL, 342 | 342 << 12), rq_bp(b, BP_SCISSOR_BR, (342 + 527) | (342 + 639) << 12), rq_bp(b, BP_SCISSOR_OFS, 171 | 171 << 10);
		jn_old.clear();
		rv_dl = RV_DL;
		for (u32 i = 0, nd = 4 + fn(40); i < nd; i++)
		{
			const bool dl = !fn(6) && rv_dl < 0x005F0000;
			std::vector<u8> c;
			std::vector<jn_lst> keep = jn_l;
			std::vector<u8>& o = dl ? c : b;
			for (u32 j = dl ? 1 + fn(3) : 1; j; j--)
			{
				if (fn(8))
					rv_some(o, 2, vat[0]);
				if (!fn(4))
					jn_reg(o, GXC_LOAD_CP, CPR_VAT_A + 1, 1, vat[0] ^ fn(4) << 26);
				const u32 pr = fn(8) ? fn(5) == 4 ? (u32)GX_PRIM_FAN : fn(2)   ? (u32)GX_PRIM_TRIS
				                                                       : fn(2) ? (u32)GX_PRIM_STRIP
				                                                               : (u32)GX_PRIM_QUADS
				                     : 5 + fn(3);
				jn_draw(o, a, lo, pr, fn(3) ? 3 + fn(60) : fn(200));
			}
			if (dl)
			{
				jn_l = keep;
				while (c.size() & 31)
					c.push_back(GXC_NOP);
				for (size_t k = 0; k < c.size(); k++)
					g_w8(rv_dl + (u32)k, c[k]);
				if (!fn(3))
					jn_reg(b, GXC_LOAD_CP, CPR_VAT_A + 1, 1, vat[0] ^ fn(4) << 26);
				b.push_back(GXC_CALL_DL);
				put_n(b, rv_dl, 4);
				put_n(b, (u32)c.size(), 4);
				rv_dl += (u32)c.size();
			}
		}
		//(the mask is through)
		rq_bp(b, 0x41, rv_bv[0x41][0]);
		rq_bp(b, 0x41, rv_bv[0x41][0]);
		const u32 seed = rs_;
		static const u32 ways[] = { RW_REC | 0x100, RW_REC, RW_REC | RW_CUT, RW_REC | RW_NOTE, RW_REC | RW_NOTE | RW_CUT, 0, RW_REC | RW_OLD | RW_NOFIND };
		rc_states st;
		static rc_tiles t[2];
		char why[160] = "";
		u32 s0[4] = {};
		gx_all_new = true;
		rq_run(be, b, seed, 0, 0, 0);
		const gx_snap bp0 = gx_bp;
		static gx_xf_regs xf0;
		xf0 = gx_xf;
		for (u32 k = 0; k < 7; k++)
		{
			gx_all_new = ways[k] >> 8;
			rq.map = k & 1;
			rq_run(be, b, seed, ways[k] & 255, 0, 0);
			rc_tiles* x = &t[k > 0];
			rc_open(x, &st);
			for (const rc_seg& s : rq.s)
				if (!rc_add(x, &s, 0))
					break;
			if (!k)
				memcpy(s0, rq.st, sizeof(s0)), prims += rq.prims;
			why[0] = 0;
			const bool regs = memcmp(bp0.bp, gx_bp.bp, sizeof(bp0.bp)) || memcmp(bp0.tevreg, gx_bp.tevreg, sizeof(bp0.tevreg)) || memcmp(&xf0, &gx_xf, sizeof(xf0));
			if (x->bad || regs || (k && !rc_same(&t[0], x, why)) || memcmp(s0, rq.st, sizeof(s0)))
				if (wrong++ < 20)
					printf("gx_xstate : n %u way %X : %u prims , regs %u , stats %u %u %u %u / %u %u %u %u : %s%s\n", n, ways[k], rq.prims, regs, s0[0], s0[1], s0[2], s0[3], rq.st[0], rq.st[1], rq.st[2], rq.st[3], x->bad ? x->why : "", why);
			if (k)
				rc_open(x, 0);
		}
		diff += (u32)st.size();
		rc_open(&t[0], 0);
	}
	gx_all_new = false;
	crl_enc_term();
	rq.s.clear();
	printf("gx_xstate : %u streams , %u wrong , %u prims , %u states , %u copies , %u vertices w/ a number\n", N, wrong, prims, diff, rv_ncopy, (u32)rq_used);
	CHECK_EQ(wrong, 0);
	kern(XKM_OFF, 0);
	t_end();
	return fails;
}
UNIT_TEST(gx_xstate, gx_xstate_tests);

static int gx_xc_tests()
{
	gx_backend& be = *t_begin();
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
	t_join(&be);
	t_recs(&be, 300);
	be.pend = q_end;
	xc_cov = false;
	kern(XKM_OFF, 0);
	t_small(&be);
	kern(XKM_SYNC, 0);
	t_small(&be);
	for (u32 h = H_NONE; h <= H_LATE; h++)
		t_reuse(&be, h);
	t_enc(&be);
	kern(XKM_SYNC, 0);
	t_enc(&be);
	kern(XKM_OFF, 0);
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
	t_end();
	return fails;
}
UNIT_TEST(gx_xc, gx_xc_tests);

static int gx_note_tests()
{
	gx_backend& be = *t_begin();
	t_note(&be);
	for (u32 h = NH_RUN; h <= NH_LEFT; h++)
		t_note2(&be, h);
	printf("gx_xc : the pipe moved %u times w/ vertices in it , %u notes had them still , %u passes left at the ring's end\n", nt_moved, nt_bad, nt_left);
	CHECK(nt_moved > 100 && nt_left > 1000);
	CHECK_EQ(nt_bad, 0);
	CHECK_EQ(q.bad, 0);
	t_end();
	return fails;
}
UNIT_TEST(gx_note, gx_note_tests);

//---- the vertex kernels against today's on one state that lasts : each draw twice , all bits the same . what a kernel keeps of the
//state (x1_mem , xc_state) has to be new after any write
static u32 tw_draws, tw_wrong;
static bool twice(gx_backend* be, u8 on, const one* o, const char* say)
{
	std::vector<prim> g[2];
	std::vector<gx_tri> t;
	u32 st[2][5];
	const u32 seed = rs_, first = fn(4) == 0;
	for (u32 i = 0; i < 2; i++)
	{
		const u32 m = i ^ first;//0 : kernels
		rs_ = seed;
		xk_mode = m ? XKM_OFF : on;
		run(be, true, &g[m], &t, st[m], o);
	}
	xk_mode = on;
	tw_draws++;
	const char* bad = memcmp(st[0], st[1], sizeof(st[0])) ? "stats" : g[0].size() != g[1].size() ? "count"
	                                                                                             : 0;
	u32 at = 0, w = 0, is = 0, want = 0;
	for (u32 i = 0; i < g[0].size() && !bad; i++)
	{
		const suc_prim &p = g[0][i].p, &r = g[1][i].p;
		at = i;
		if (p.x0 != r.x0 || p.y0 != r.y0 || p.x1 != r.x1 || p.y1 != r.y1 || p.st != r.st)
			bad = "box";
		for (u32 k = 0; k < 3 && !bad; k++)
			for (u32 j = 0; j < g[0][i].v[k].size() && !bad; j++)
				if (g[0][i].v[k][j] != g[1][i].v[k][j])
				{
					bad = "word";
					w = k << 8 | j;
					is = g[0][i].v[k][j];
					want = g[1][i].v[k][j];
				}
	}
	if (bad && tw_wrong++ < 12)
		printf("%s : prim %u nv %u cut %u : %s , prim %u at %X : %08X , today %08X\n", say, o->pr, o->nv, o->cut, bad, at, w, is, want);
	return !bad;
}
static u32 tw_val()
{
	const u32 k = fn(6);
	const f32 f = k == 0 ? 0 : k == 1   ? 1
	                           : k == 2 ? fr(-4, 4)
	                                    : fr(-1, 1);
	u32 w;
	memcpy(&w, &f, 4);
	return w;
}
static u32 tw_row()
{
	return fn(4) ? 9 + fn(4) * 3 : fn(64);
}
static u32 tw_rows()
{
	return tw_row() | tw_row() << 6 | tw_row() << 12 | tw_row() << 18;
}
//a write anywhere in the xf : over the borders of its memories , matrices anywhere in them , all of the regs
static void wild()
{
	u32 w[16], n = 1 + fn(fn(3) ? 4 : 16), a = 0;
	for (u32 i = 0; i < 16; i++)
		w[i] = tw_val();
	const u32 v = fn(65536) << 16 | fn(65536), c = fn(2), k = fn(20);
	switch (k)
	{
	case 0:
		a = fn(256);
		break;
	case 1:
		a = 0xF8 + fn(16);
		break;
	case 2:
		a = 0x3F8 + fn(12);
		break;
	case 3:
		a = 0x4F8 + fn(12);
		break;
	case 4:
		a = XF_POST_MTX + fn(0x100);
		break;
	case 5:
		a = 0x5F0 + fn(32);
		break;
	case 6:
		a = XF_NRM_MTX + fn(0x68);
		break;
	case 7:
		a = XF_LIGHTS + fn(128);
		n = 1;
		if ((a & 15) == 3)
			w[0] = v;
		break;
	case 8:
		a = XF_LIGHTS + fn(8) * 16 + 3;
		n = 1;
		w[0] = fn(2) ? v : (v & 255) * 0x01010101u;
		break;
	case 9:
	case 10:
		a = (k == 9 ? XF_AMBIENT0 : XF_MATERIAL0) + c;
		n = 1;
		w[0] = v;
		break;
	case 11:
		a = XF_COLOR_CTRL0 + fn(4);
		n = 1;
		w[0] = fn(0x8000);
		break;
	case 12:
		a = XF_AMBIENT0;
		n = 8;
		for (u32 i = 0; i < 4; i++)
			w[i] = v * (2 * i + 1);
		for (u32 i = 4; i < 8; i++)
			w[i] = fn(0x8000);
		break;
	case 13:
		a = XF_MATIDX_A;
		n = 1 + c;
		w[0] = (fn(3) ? fn(3) * 3 : fn(64)) | tw_rows() << 6;
		w[1] = tw_rows();
		break;
	case 14: {
		const f32 s = fr(-1.5f, 1.5f);
		a = XF_PROJ + fn(4);
		n = 1;
		memcpy(w, &s, 4);
		break;
	}
	case 15: {
		const bool o = fn(2);
		xf_f(XF_PROJ, { 1, 0, 1, 0, o ? 1 : -0.5f, o ? -0.5f : -1.5f });
		xf_u(XF_PROJ_TYPE, o);
		gxt_flush();
		return;
	}
	case 16: {
		const u32 ty = fn(8);
		a = XF_TEXGEN + fn(8);
		n = 1;
		w[0] = ty == 2 || ty == 3 ? ty << 4 | 2 << 7 : fn(13) << 7 | fn(4) << 1;
		break;
	}
	case 17:
		a = XF_POST + fn(8);
		n = 1;
		w[0] = (fn(3) ? fn(4) * 3 : fn(64)) | (fn(3) == 0) << 8;
		break;
	case 18:
		a = XF_DUALTEX;
		n = 1;
		w[0] = fn(3) != 0;
		break;
	default: {
		const u32 nt = fn(9), nc = fn(3);
		xf_u(XF_NUM_TEXGENS, nt);
		xf_u(XF_NUM_COLORS, nc);
		gxt_bp(BP_GENMODE, (gx_bp.bp[BP_GENMODE] & ~0x7Fu) | nt | nc << 4);
		gxt_flush();
		return;
	}
	}
	//a row of the identity
	if (k < 6 && !fn(3))
	{
		a &= ~3u;
		n = 4;
		for (u32 i = 0, o = fn(3); i < 4; i++)
			w[i] = i == o ? 0x3F800000 : 0;
	}
	gxt_xf(a, n, w);
	gxt_flush();
}
//up to 3 changes between draws
static void t_wild(gx_backend* be, u8 on, u32 nn)
{
	for (u32 n = 0; n < nn; n++)
	{
		rs_ = n * 104729 + 7920;
		if (n % 25 == 0)
			kern(on, 0);
		const bool easy = n % 3 == 0;
		gxt_fifo(0x00400000, 0x40000);
		state(easy);
		if (n % 2)
			xf_u(XF_CLIP_DISABLE, 0);
		attr a[13];
		u32 lo, hi, vat[3];
		formats(easy, a, &lo, &hi, vat);
		arrays(a);
		be->cbegin = 0;
		primer();
		format_regs(lo, hi, vat);
		gxt_flush();
		for (u32 s = 0; s < 24; s++)
		{
			xk_mode = on;
			for (u32 c = s ? fn(4) : 0; c; c--)
				if (fn(3))
					wild();
				else
					small(fn(SMALL_N), easy, a, &lo, &hi, vat);
			if (!fn(60))
				xf_reset();
			late(s);
			u32 pr = fn(5) ? 2 + fn(3) : fn(8), nv = 1 + fn(fn(3) ? 40 : 300);
			pr = pr == 1 ? 0 : pr;
			if (fn(3))
				nv = pr == GX_PRIM_TRIS ? (nv + 2) / 3 * 3 : pr == GX_PRIM_QUADS ? (nv + 3) & ~3u
				                                                                 : nv;
			std::vector<u8> b;
			verts(a, lo, nv, b);
			const one o = { pr, nv, &b, fn(3) };
			char say[64];
			snprintf(say, sizeof(say), "wild %u %u vcd %05X %04X", n, s, lo, hi);
			twice(be, on, &o, say);
		}
	}
}
//lights grey or not , written in one piece or their color alone , unlit draws between : the type's grey
static void t_grey(gx_backend* be)
{
	kern(XKM_SYNC, 0);
	for (u32 n = 0; n < 120; n++)
	{
		rs_ = n * 7907 + 4001;
		gxt_fifo(0x00400000, 0x40000);
		attr a[13];
		u32 lo, hi, vat[3];
		state(true);
		one_fmt(a, &lo, &hi, vat);
		one_state();
		xf_f(0, { 0.3f, 0, 0, 0, 0, 0.3f, 0, 0, 0, 0, 0.1f, -2 });
		xf_u(XF_CLIP_DISABLE, 0);
		gxt_bp(BP_GENMODE, 1 | 1 << 4);
		u32 ctl[2];
		for (u32 i = 0, m = 0, f = fn(4) ? 0x500 : fn(16) << 7; i < 2; i++)
		{
			m = i && fn(2) ? m : i ? fn(256)
			                       : 1 + fn(255);
			ctl[i] = (m ? 2 | (m & 15) << 2 | (m >> 4) << 11 | f : 0) | fn(2);
		}
		xf_u(XF_AMBIENT0, 0x10203040);
		xf_u(XF_MATERIAL0, 0xF0E0D0FF);
		format_regs(lo, hi, vat);
		for (u32 s = 0; s < 14; s++)
		{
			const bool g = fn(2);
			for (u32 l = 0; l < 8; l++)
			{
				const u32 k = fn(256), c = g || (fn(3) && l) ? k * 0x01010101u : fn(65536) << 16 | fn(65536);
				if (s && !fn(3))
					continue;
				u32 w[16];
				memcpy(w, &gx_xf.mem[XF_LIGHTS + l * 16], sizeof(w));
				w[3] = c;
				if (fn(2))
					gxt_xf(XF_LIGHTS + l * 16, 16, w);
				else
					xf_u(XF_LIGHTS + l * 16 + 3, c);
			}
			for (u32 p = fn(3) ? 1 : 0; p < 2; p++)
			{
				xf_u(XF_COLOR_CTRL0, p ? ctl[0] : 0);
				xf_u(XF_ALPHA_CTRL0, p ? ctl[1] : 0);
				gxt_flush();
				std::vector<u8> b;
				const u32 nv = 3 * (6 + fn(20)), pr = fn(2) ? GX_PRIM_TRIS : GX_PRIM_STRIP;
				verts(a, lo, nv, b);
				const one o = { pr, nv, &b, 0 };
				char say[32];
				snprintf(say, sizeof(say), "grey %u %u", n, s);
				twice(be, XKM_SYNC, &o, say);
			}
		}
	}
}
//no position in the vertex but a matrix for each : triangles and quads that come in pieces go the windows' way , w/ vertices kept
static void t_nopos(gx_backend* be)
{
	kern(XKM_SYNC, 0);
	for (u32 n = 0; n < 60; n++)
	{
		rs_ = n * 977 + 5;
		gxt_fifo(0x00400000, 0x40000);
		state(true);
		xf_u(XF_CLIP_DISABLE, 0);
		xf_f(XF_PROJ, { 1, 0, 1, 0, -0.5f, -1.5f });
		xf_u(XF_PROJ_TYPE, 0);
		for (u32 r = 0; r < 63; r++)
			xf_f(r * 4, { 0, 0, 0, r % 3 == 2 ? -2.0f : fr(-1, 1) });
		gxt_bp(BP_GENMODE, 1 << 4);
		xf_u(XF_NUM_COLORS, 1);
		xf_u(XF_NUM_TEXGENS, 0);
		const u32 vat[3] = { 1u << 30 | 1 << 13 | 5 << 14, 0, 0 };
		format_regs(1 | 1 << 13, 0, vat);
		gxt_flush();
		const u32 nv = 12 * (3 + fn(20));
		std::vector<u8> b;
		for (u32 i = 0; i < nv; i++)
		{
			b.push_back((u8)(fn(21) * 3));
			put_n(b, fn(65536) << 16 | fn(65536), 4);
		}
		const one o = { (u32)(n & 1 ? GX_PRIM_QUADS : GX_PRIM_TRIS), nv, &b, 2 };
		twice(be, XKM_SYNC, &o, "no position");
	}
}
//the last post matrices' rows go on in the first light's words
static void t_postl(gx_backend* be)
{
	for (u32 pm = 61; pm < 64; pm++)
	{
		kern(XKM_SYNC, 0);
		rs_ = 77;
		gxt_fifo(0x00400000, 0x40000);
		attr a[13];
		u32 lo, hi, vat[3];
		state(true);
		one_fmt(a, &lo, &hi, vat);
		one_state();
		xf_u(XF_CLIP_DISABLE, 0);
		xf_u(XF_COLOR_CTRL0, 0);
		xf_u(XF_ALPHA_CTRL0, 0);
		gxt_bp(BP_GENMODE, 1 | 1 << 4);
		xf_f(0, { 0.3f, 0, 0, 0, 0, 0.3f, 0, 0, 0, 0, 0.1f, -2 });
		xf_u(XF_MATIDX_A, 9 << 6);
		xf_u(XF_DUALTEX, 1);
		xf_u(XF_POST, pm);
		for (u32 i = 0x5F0; i < 0x608; i++)
			xf_f(i, { fr(0.1f, 1) });
		format_regs(lo, hi, vat);
		for (u32 s = 0; s < 9; s++)
		{
			if (s)
				xf_f(XF_LIGHTS + s - 1, { fr(0.1f, 1) });
			gxt_flush();
			std::vector<u8> b;
			verts(a, lo, 60, b);
			const one o = { GX_PRIM_TRIS, 60, &b, 0 };
			char say[32];
			snprintf(say, sizeof(say), "post matrix %u , %X", pm, XF_LIGHTS + s - 1);
			twice(be, XKM_SYNC, &o, say);
		}
	}
}
//positions first (XKK_POS) : a window after one that was mostly rejected . pieces of a draw in view , out of it or across its edges ,
//sh of 8 out ; every kind of primitive , state that lasts and is written between . rj_n : vertices through the position kernels , all
static u64 rj_n[2][9];
static void rj_verts(attr a[13], u32 lo, u32 pr, u32 nv, u32 sh, std::vector<u8>& b)
{
	b.clear();
	while (nv)
	{
		u32 n = 12 * (1 + fn(fn(2) ? 4 : 14));
		n = n < nv ? n : nv;
		const bool out = fn(8) < sh, x = !fn(8);
		a[0].lo = out ? 8 : x ? -9
		                      : -0.7f;
		a[0].hi = out || x ? 9 : 0.7f;
		std::vector<u8> v;
		verts(a, lo, n, v);
		b.insert(b.end(), v.begin(), v.end());
		nv -= n;
	}
	a[0].lo = -0.7f;
	a[0].hi = 0.7f;
}
static void t_rej(gx_backend* be, u8 on, u32 nn)
{
	memset(rj_n, 0, sizeof(rj_n));
	for (u32 n = 0; n < nn; n++)
	{
		rs_ = n * 6101 + 17;
		if (n % 9 == 0)
			kern(on, 0);
		gxt_fifo(0x00400000, 0x40000);
		attr a[13];
		u32 lo, hi, vat[3];
		state(true);
		one_fmt(a, &lo, &hi, vat);
		one_state();
		const bool pm = n / 9 % 3 == 1;
		lo |= pm;
		for (u32 k = 0; k < 3; k++)
			xf_f(k * 12, { 0.3f, 0, 0, k * 0.1f, 0, 0.3f, 0, 0, 0, 0, 0.1f, -2 });
		xf_u(XF_MATIDX_A, 9 << 6);
		xf_u(XF_CLIP_DISABLE, 0);
		if (n % 4)
			gxt_bp(BP_GENMODE, gx_bp.bp[BP_GENMODE] & ~(3u << 14));
		format_regs(lo, hi, vat);
		gxt_flush();
		xk_key f = {}, k;
		f.pm = pm;
		f.pos = { 1, 4, 3, 0, (u8)pm };
		xk_pos_key(&f, &k);
		for (u32 s = 0; s < 12; s++)
		{
			const u32 pr = fn(4) ? 2 + fn(3) : fn(2) ? 0
			                                         : 5 + fn(3),
			          nv = 12 * (2 + fn(fn(3) ? 12 : 50)) + (fn(4) ? 0 : fn(12)), sh = n % 9;
			if (s && fn(2))
				switch (fn(5))
				{
				case 0:
					//(a word alone is dropped there)
					xf_f(fn(3) * 12, { 0.3f, 0, 0, fr(-0.2f, 0.2f) });
					break;
				case 1:
					xf_f(XF_PROJ, { fr(0.9f, 1.1f) });
					break;
				case 2:
					xf_f(XF_LIGHTS + fn(8) * 16 + 10, { fr(-1, 1) });
					break;
				case 3:
					xf_u(XF_MATERIAL0, fn(65536) << 16 | 255);
					break;
				default:
					xf_f(XF_VIEWPORT, { fr(100, 300) });
				}
			gxt_flush();
			late(n * 12 + s);
			std::vector<u8> b;
			rj_verts(a, lo, pr, nv, sh, b);
			const one o = { pr, nv, &b, fn(3) };
			char say[48];
			snprintf(say, sizeof(say), "rejected %u of 8 , %u %u", sh, n, s);
			xk_mode = on;
			xk_ent* e = xk_get(&k);
			const u64 w = e->vtx[0];
			twice(be, on, &o, say);
			rj_n[0][sh] += e->vtx[0] - w;
			rj_n[1][sh] += nv;
		}
	}
	printf("gx_xk : %% of the vertices by a position kernel , 0 .. 8 of 8 rejected :");
	for (u32 i = 0; i < 9; i++)
		printf(" %u", (u32)(rj_n[0][i] * 100 / (rj_n[1][i] + 1)));
	printf("\n");
	//(late ones : as many as there is time for)
	CHECK(rj_n[0][8] * 20 > rj_n[1][8] * (on == XKM_ON ? 1 : 10) && rj_n[0][4] * (on == XKM_ON ? 50 : 5) > rj_n[1][4]);
}
static int gx_xk_tests()
{
	gx_backend* be = t_begin();
	static const char* const nm[] = { "any write between draws", ".. kernels that come late", "grey lights", "no position", "post matrices into the lights", "mostly rejected", ".. kernels that come late" };
	for (u32 t = 0; t < 7; t++)
	{
		tw_draws = tw_wrong = 0;
		q.bad = 0;
		switch (t)
		{
		case 0:
			t_wild(be, XKM_SYNC, 400);
			break;
		case 1:
			t_wild(be, XKM_ON, 100);
			break;
		case 2:
			t_grey(be);
			break;
		case 3:
			t_nopos(be);
			break;
		case 4:
			t_postl(be);
			break;
		default:
			t_rej(be, t == 5 ? XKM_SYNC : XKM_ON, t == 5 ? 540 : 108);
		}
		printf("gx_xk : %s : %u draws , %u wrong\n", nm[t], tw_draws, tw_wrong);
		CHECK(tw_draws != 0);
		CHECK_EQ(tw_wrong, 0);
		CHECK_EQ(q.bad, 0);
	}
	t_end();
	return fails;
}
UNIT_TEST(gx_xk, gx_xk_tests);
#endif
