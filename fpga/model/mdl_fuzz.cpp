//differential fuzz (gx_model --fuzz n) : the model's setup unit and plane evaluation against setup.cpp on random
//triangles (slivers , lines , extreme depths and coordinates) , its tev , fog , texture unit , pe and copy unit against
//tev_shade , gx_fog_factor , tex_sample , sw_pe_quad , sw_copy on random state , the parts homebrew programs leave out (every
//texture format , tlut format , wrap / filter / mip mode , level outside ram , blend / logic , dither ,
//dst alpha , fog , efb formats , every copy format , box filter , gamma , y scale , z source , intensity , clears
//w/ pending tiles) . needs the emulator's guest ram and sw backend (gc_init) for the sw side
#include "mdl.h"
#include "mdl_suc.h"
#include "gc/gc.h"
#include "gc/gc_config.h"
#include "gc/gx/sw/sw_int.h"
#include "gc/gx/tex/tex_int.h"
#include "gc/mem/gmem.h"
#include <math.h>

static u64 rs;

static u32 rnd()
{
	rs ^= rs << 13;
	rs ^= rs >> 7;
	rs ^= rs << 17;
	return (u32)(rs >> 16);
}

static u32 rn(u32 n)
{
	return n ? rnd() % n : 0;
}

static u32 fails, shown;
static bool fz_verbose;

static void fail(const char* what)
{
	fails++;
	if (shown++ < 20 || fz_verbose)
		printf("gx_model fuzz: %s\n", what);
}

//texture maps : random map state over random ram / tmem bytes
static void fuzz_tex(mdl* m, tex_ctx* tx, u32 iters)
{
	static const u8 fm[] = { 0, 1, 2, 3, 4, 5, 6, 8, 9, 10, 14, 7, 11, 15 };
	u32 rsz = (u32)m->ram.size();
	for (u32 it = 0; it < iters; it++)
	{
		gx_snap st;
		memset(&st, 0, sizeof(st));
		for (u32 n = 0; n < 8; n++)
		{
			u32 fmt = fm[rn(100) < 95 ? rn(11) : 11 + rn(3)];
			u32 w = rn(8) ? 1 + rn(rn(4) ? 64 : 300) : 1 << rn(8), h = rn(8) ? 1 + rn(rn(4) ? 64 : 300) : 1 << rn(8);
			u32 bias = rn(4) ? rn(64) - 32 : rn(256);
			bool full = !rn(16);//the largest sizes , every level
			if (full)
				w = rn(2) ? 1024 : 512 + rn(513), h = rn(2) ? 1024 : 512 + rn(513);
			u32 m0 = rn(4) | rn(4) << 2 | rn(2) << 4 | rn(8) << 5 | rn(2) << 8 | (bias & 0xFF) << 9;
			u32 lo = rn(4) ? 0 : rn(160), hi = rn(3) ? rn(176) : 0xFF;
			if (full && rn(2))
				lo = 0, hi = 160, m0 = (m0 & ~0xE0u) | (rn(2) ? 6 : 5) << 5, m0 = rn(2) ? (m0 & ~0x1FE00u) | 0x80 << 9 : m0;//bias -128
			u32 m1 = lo | hi << 8;
			u32 tm = rn(3) == 0;
			u32 pa = rn(8) ? rn(rsz) & ~31u : rsz - (rn(64) << 5);
			st.bp[BP_TX(BP_TX_MODE0, n)] = m0;
			st.bp[BP_TX(BP_TX_MODE1, n)] = m1;
			st.bp[BP_TX(BP_TX_IMAGE0, n)] = (w - 1) | (h - 1) << 10 | fmt << 20;
			st.bp[BP_TX(BP_TX_IMAGE1, n)] = rn(0x8000) | tm << 21;
			st.bp[BP_TX(BP_TX_IMAGE2, n)] = rn(0x8000);
			st.bp[BP_TX(BP_TX_IMAGE3, n)] = pa >> 5;
			st.bp[BP_TX(BP_TX_TLUT, n)] = rn(0x400) | rn(4) << 10;
		}
		st.bp[BP_FIELD_MODE] = rn(4);
		st.seq = it + 1;
		tex_setup(tx, &st);
		mdl_map mp[8];
		for (u32 n = 0; n < 8; n++)
			mdl_tex_setup(&mp[n], &st, n, m);
		for (u32 q = 0; q < 16; q++)
		{
			u32 n = rn(8);
			s32 c[4][2];
			s32 sc = rn(4) ? 1 << rn(12) : rn(1 << 20);
			s32 bs = (s32)rn(1 << 17) - (1 << 16), bt = (s32)rn(1 << 17) - (1 << 16);
			if (!rn(8))
				bs *= 128, bt *= 128;
			u32 ext = rn(16);//3 : rho 2^20 .. 2^21 ; 0 : anywhere , 1 : the lod's end , steps of up to 1024 texels
			if (ext == 1)
				sc = (s32)(1024u << GX_TC_FRAC >> rn(3)) - (s32)rn(3), bs = (s32)rn(1 << 17), bt = (s32)rn(1 << 17);
			for (u32 i = 0; i < 4; i++)
			{
				c[i][0] = bs + (s32)(i & 1) * sc + (s32)rn(1 + sc / 4);
				c[i][1] = bt + (s32)(i >> 1) * sc + (s32)rn(1 + sc / 4);
				if (ext == 1)
					c[i][0] = bs + (s32)(i & 1) * sc, c[i][1] = bt;
				else if (ext == 3)
					c[i][0] = (bs >> 4) + (s32)(i & 1) * ((1 << 20) + (sc & 0xFFFFF)), c[i][1] = bt;
				else if (ext == 2)//from one end to the other
					c[i][0] = i == 1 ? (1 << 24) - 1 : -(1 << 24), c[i][1] = bt;
				else if (!ext)
					for (u32 j = 0; j < 2; j++)
						c[i][j] = rn(2) ? cuts((1 << 24) - (s32)rn(2), 25) : cuts((s32)(rnd() << 9), 25);
			}
			u32 mask = 1 + rn(15);
			u8 a[4][4], b[4][4];
			memset(a, 0, sizeof(a));
			memset(b, 0, sizeof(b));
			tex_sample(tx, n, c, mask, a);
			mdl_tex_sample(m, &mp[n], c, mask, b);
			for (u32 i = 0; i < 4; i++)
				if ((mask >> i & 1) && memcmp(a[i], b[i], 4))
				{
					char e[200];
					snprintf(e, sizeof(e), "tex iter %u : map %u fmt %u %ux%u mode0 %06X mode1 %04X tmem %u px %u : sw %u %u %u %u model %u %u %u %u",
					         it, n, mp[n].fmt, mp[n].l[0].w, mp[n].l[0].h, st.bp[BP_TX(BP_TX_MODE0, n)], st.bp[BP_TX(BP_TX_MODE1, n)], mp[n].tmem, i,
					         a[i][0], a[i][1], a[i][2], a[i][3], b[i][0], b[i][1], b[i][2], b[i][3]);
					fail(e);
					break;
				}
		}
	}
}

//setup and planes : a random triangle through mdl_su_prim and gx_prim_setup , then the prim's pixels in a few tiles it
//touches through the walker / attribute unit and gx_px_*
static f32 rf(s32 lo, s32 hi)//2^lo .. 2^hi
{
	return ldexpf(1.0f + (f32)rn(1 << 23) / (1 << 23), lo + (s32)rn((u32)(hi - lo)));
}
static f32 rodd(f32 v)//rarely something that isn't a number a game sends
{
	static const u32 b[] = { 0, 0x80000000, 0x7F800000, 0xFF800000, 0x7FC00000, 1, 0x807FFFFF, 0x7F7FFFFF, 0x00800000 };
	if (!rn(200))
		memcpy(&v, &b[rn(9)], 4);
	return v;
}

//a long triangle of doubled area n or so (the cut of the weights puts its planes far off) : the widths' worst case
static void thin(s32 x[3], s32 y[3], s32 n)
{
	s32 a = 1 + (s32)rn(GX_SU_MAX), b = 1 + (s32)rn(GX_SU_MAX), r0 = a, r1 = b, s0 = 1, s1 = 0, t0 = 0, t1 = 1;
	while (r1)
	{
		s32 q = r0 / r1, t = r0 - q * r1;
		r0 = r1, r1 = t;
		t = s0 - q * s1, s0 = s1, s1 = t;
		t = t0 - q * t1, t0 = t1, t1 = t;
	}
	//a s0 + b t0 = r0 , so (-t0 n , s0 n) is n off the line along (a , b) , moved along it
	s32 da = a / r0, db = b / r0, cx = -t0 * n, cy = s0 * n, k = (s32)rn((u32)r0) - cx / da;
	const s32 px[3] = { 0, cx + k * da, a }, py[3] = { 0, cy + k * db, b };
	u32 fx = rn(2), fy = rn(2), o = rn(3);
	for (u32 i = 0; i < 3; i++)
	{
		s32 X = mdl_clampi(px[i], 0, GX_SU_MAX), Y = mdl_clampi(py[i], 0, GX_SU_MAX);
		x[(i + o) % 3] = fx ? GX_SU_MAX - X : X;
		y[(i + o) % 3] = fy ? GX_SU_MAX - Y : Y;
	}
}

static void rtri(gx_tri* t, gx_rs* rs)
{
	memset(rs, 0, sizeof(*rs));
	rs->ofs_x = rn(4) ? 342 : (s32)rn(1024) * 2;
	rs->ofs_y = rn(4) ? 342 : (s32)rn(1024) * 2;
	if (!rn(8))//the scissor limit (gx_su_lost) : the box over su pixel 1364 , in x or y or both
	{
		u32 k = rn(3);
		if (k != 1)
			rs->ofs_x = (GX_SC_LIM - (s32)rn(GX_EFB_W)) & ~1;
		if (k != 0)
			rs->ofs_y = (GX_SC_LIM - (s32)rn(GX_EFB_H)) & ~1;
	}
	rs->sc_x1 = GX_EFB_W - 1;
	rs->sc_y1 = GX_EFB_H - 1;
	if (!rn(3))
	{
		rs->sc_x0 = (s32)rn(GX_EFB_W);
		rs->sc_y0 = (s32)rn(GX_EFB_H);
		rs->sc_x1 = rs->sc_x0 + (s32)rn((u32)(GX_EFB_W - rs->sc_x0));
		rs->sc_y1 = rs->sc_y0 + (s32)rn((u32)(GX_EFB_H - rs->sc_y0));
	}
	//the box as set : su pixels
	rs->bx0 = rs->sc_x0 + rs->ofs_x;
	rs->by0 = rs->sc_y0 + rs->ofs_y;
	rs->bx1 = rs->sc_x1 + rs->ofs_x;
	rs->by1 = rs->sc_y1 + rs->ofs_y;
	rs->ntex = rn(4) ? rn(3) : rn(9);
	rs->ncol = rn(3);
	for (u32 i = 0; i < 16; i++)
		rs->tcs[i >> 1][i & 1] = rn(3) ? 1u << rn(11) : 1 + rn(rn(8) ? 1024 : 65536);
	//position : a size from under a pixel to the whole 14 bit space , sometimes a sliver
	u32 sz = 8u << rn(12), sliver = rn(4) == 0;
	s32 bx = (rs->ofs_x + (s32)rn(GX_EFB_W)) * GX_SU_ONE, by = (rs->ofs_y + (s32)rn(GX_EFB_H)) * GX_SU_ONE;
	s32 dx = (s32)rn(sz) - (s32)(sz / 2), dy = (s32)rn(sz) - (s32)(sz / 2);
	bool same = rn(2), qone = rn(4) != 0, qsame = rn(2);
	s32 te = (s32)rn(24) - 14, we = (s32)rn(40) - 20, wr = 1 + (s32)rn(rn(4) ? 4 : 24);
	f32 w = rf(we, we + wr), q = rf(-4, 4);
	for (u32 k = 0; k < 3; k++)
	{
		gx_svtx* v = &t->v[k];
		v->x = bx + (sliver ? dx * (s32)k + (s32)rn(5) - 2 : (s32)rn(sz) - (s32)(sz / 2));
		v->y = by + (sliver ? dy * (s32)k + (s32)rn(5) - 2 : (s32)rn(sz) - (s32)(sz / 2));
		//the xf's clamp , corners of widened lines up to 255 outside
		v->x = mdl_clampi(v->x, -255, GX_SU_MAX + 255);
		v->y = mdl_clampi(v->y, -255, GX_SU_MAX + 255);
		v->z = rodd(rn(8) ? (f32)rn(1 << 24) : (f32)(rn(2) * 0xFFFFFF));
		v->w = rodd(same ? w : rf(we, we + wr));
		for (u32 i = 0; i < 8; i++)
			v->clr[i >> 2][i & 3] = rodd(rn(8) ? (f32)rn(65536) / 256 : (f32)rn(2) * 255);
		for (u32 i = 0; i < 8; i++)
		{
			for (u32 j = 0; j < 2; j++)
			{
				f32 s = rn(8) ? rf(te - 4, te) : (f32)((s32)rn(9) - 4);
				v->tex[i][j] = rodd(rn(2) ? s : -s);
			}
			v->tex[i][2] = rodd(qone ? 1.0f : qsame ? q
			                                        : (rn(8) ? 1.0f : -1.0f) * rf(-4, 4));
		}
	}
}

//the triangles that need every bit of a width (docs/fpga/COMMANDS.md 6.8) , su coordinates
static const s32 worst[][6] = {
	{ 16383, 16382, 5, 5, 6, 6 },
	{ 16379, 0, 8190, 8190, 2, 16379 },
	{ 10931, 0, 5466, 5466, 2, 10931 },
	{ 0, 0, 16383, 0, 0, 16383 },
	{ 8947, 2141, 15395, 5824, 4619, 10674 },
	{ 5537, 9433, 3936, 16172, 2149, 7766 },
	{ 16371, 16307, 65, 65, 16291, 95 },
};
static void rthin(gx_tri* t, gx_rs* rs)
{
	s32 x[3], y[3];
	thin(x, y, (s32)rn(rn(2) ? 4 : 64));
	if (!rn(4))
	{
		const s32* w = worst[rn(sizeof(worst) / sizeof(worst[0]))];
		for (u32 k = 0; k < 3; k++)
			x[k] = w[k * 2], y[k] = w[k * 2 + 1];
	}
	//half of a widened line , up to 255 outside : the same attributes along each end
	u32 end[3] = { 0, 1, 2 };
	if (!rn(6))
	{
		bool far = rn(2);
		s32 ax = far ? (s32)rn(2) : (s32)rn(GX_SU_MAX + 1), ay = far ? (s32)rn(2) : (s32)rn(GX_SU_MAX + 1);
		s32 bx = far ? GX_SU_MAX - (s32)rn(2) : (s32)rn(GX_SU_MAX + 1), by = far ? GX_SU_MAX - (s32)rn(2) : (s32)rn(GX_SU_MAX + 1);
		s32 w = rn(2) ? 1 + (s32)rn(255) : (1 << rn(8)) + 1;
		bool wy = abs(bx - ax) > abs(by - ay);
		u32 h = rn(2);
		for (u32 k = 0; k < 3; k++)
		{
			//a- a+ b+ , a- b+ b-
			bool b = k + h > 1, p = h ? k == 1 : k > 0;
			x[k] = (b ? bx : ax) + (wy ? 0 : p ? w
			                                   : -w);
			y[k] = (b ? by : ay) + (!wy ? 0 : p ? w
			                                    : -w);
			end[k] = b;
		}
		end[1] = end[1] == end[0] ? 0 : 1;
		end[2] = end[2] == end[0] ? 0 : end[2] == end[1] ? 1
		                                                 : 2;
	}
	//a window on one of the vertices or between two
	u32 a = rn(3), b = rn(3);
	s32 f = (s32)rn(5), cx = (x[a] * f + x[b] * (4 - f)) / 48, cy = (y[a] * f + y[b] * (4 - f)) / 48;
	rs->ofs_x = mdl_clampi(cx - (s32)rn(GX_EFB_W), 0, 2046) & ~1;
	rs->ofs_y = mdl_clampi(cy - (s32)rn(GX_EFB_H), 0, 2046) & ~1;
	rs->sc_x0 = rs->sc_y0 = 0;
	rs->sc_x1 = GX_EFB_W - 1;
	rs->sc_y1 = GX_EFB_H - 1;
	bool big = rn(2), q1 = rn(2);
	for (u32 k = 0; k < 3; k++)
	{
		gx_svtx* v = &t->v[k];
		v->x = x[k], v->y = y[k];
		if (!big)
			continue;
		//the ends of every range
		v->z = (f32)(rn(2) * 0xFFFFFF);
		v->w = q1 ? 1.0f : 1.0f / (f32)(1 + rn(3));
		for (u32 i = 0; i < 8; i++)
			v->clr[i >> 2][i & 3] = (f32)(rn(2) * 255);
		for (u32 i = 0; i < 8; i++)
		{
			v->tex[i][0] = rn(2) ? 127.9999f : -127.9999f;
			v->tex[i][1] = rn(2) ? 127.9999f : -127.9999f;
			v->tex[i][2] = rn(16) ? 1.0f : -1.0f;
		}
	}
	if (big)
		for (u32 i = 0; i < 16; i++)
			rs->tcs[i >> 1][i & 1] = 1024;
	for (u32 k = 1; k < 3; k++)
		if (end[k] != k)
		{
			s32 vx = t->v[k].x, vy = t->v[k].y;
			t->v[k] = t->v[end[k]];
			t->v[k].x = vx, t->v[k].y = vy;
		}
}

static u32 su_px, su_tri, su_lost;
static void cut64(u32 v[2], u32 w)
{
	u64 x = (u64)mdl_sx((u64)v[1] << 32 | v[0], w);
	v[0] = (u32)x;
	v[1] = (u32)(x >> 32);
}
//crl_su's model (mdl_suc.cpp) on the same triangle : every word of the record , no width cut . the vertices through the
//packed prim and vertex formats
static u32 suc_n[3][9], rec_n[2];
static void bwr(gold_ddr* d, u32 a, const u32* w, u32 n)
{
	u8 b[GV_REC_LIST_WORDS * 4 + SUC_VMAX * 4];
	for (u32 i = 0; i < n * 4; i++)
		b[i] = (u8)(w[i >> 2] >> (i & 3) * 8);
	gold_ddr_write(d, a, b, n * 4);
}
//the triangle as one of a strip's or a list's record (COMMANDS.md 5.4.2) in memory , through the readers : the box from the vertices and
//the header's scissor is suc_box's , the prim gx_prim_setup's (r)
static void rec_check(const gx_rs* rs, const suc_draw* dr, const suc_prim* c, const u32 v[3][SUC_VMAX], const gx_prim* r)
{
	static gold_ddr d;
	static bool on;
	const u32 pb = GV_PRIM_BASE(0), sb = GV_STATE_BASE(0), n = suc_vwords(dr), k = rn(8);
	if (!on)
		gold_ddr_write(&d, pb, (const u8*)"", 1);
	on = true;
	gold_su = suc_setup;
	//its header , what is free is anything where it may be
	u32 h[8], w[GV_REC_LIST_WORDS], rf;
	for (u32& x : h)
		x = rnd();
	suc_hdr(dr, h + 6);
	const u32 sc[4] = { (u32)rs->sc_x0, (u32)rs->sc_y0, (u32)rs->sc_x1, (u32)rs->sc_y1 };
	suc_sc_put(sc, h);
	bwr(&d, sb + c->st * 32, h, 8);
	const bool list = rn(2);
	u32 at = rn(1 << 12), p[3];
	if (list)
	{
		u8 ix[24];
		for (u8& x : ix)
			x = (u8)rnd();
		//(three places of their own)
		const u32 a = rn(256), b = (a + 1 + rn(254)) & 255;
		u32 e = rn(256);
		while (e == a || e == b)
			e = (e + 1) & 255;
		ix[k * 3] = (u8)a, ix[k * 3 + 1] = (u8)b, ix[k * 3 + 2] = (u8)e;
		const u32 v0 = 0x10000 + rn((1 << 21) - 0x10000 - 256 * n / 2);
		suc_list_pack(v0, c->st, ix, w);
		p[0] = v0 + a * n / 2, p[1] = v0 + b * n / 2, p[2] = v0 + e * n / 2;
	}
	else
	{
		const u32 fl = rn(256), v0 = 0x10000 + rn(0x80000), v2 = 0x100000 + rn(0x100000 - 8 * n / 2);
		suc_strip_pack(fl, c->st, v0, v2, w);
		for (u32 j = 0; j < 3; j++)
		{
			const u32 q = k + (j == 2 ? 2 : fl >> k & 1 ? 1 - j
			                                            : j);
			p[j] = q < 2 ? v0 + q * n / 2 : v2 + (q - 2) * n / 2;
		}
	}
	//the last place in the arena , what 20 bits reach (when no vertex is there)
	const u32 end = (1u << 20) - (list ? 2 : 1);
	u32 top = 0;
	for (u32 x : p)
		top = x > top ? x : top;
	if (!rn(8) && top * 8 + n * 4 <= end * 16)
		at = end;
	bwr(&d, pb + at * 16, w, list ? GV_REC_LIST_WORDS : GV_REC_STRIP_WORDS);
	for (u32 j = 0; j < 3; j++)
		bwr(&d, pb + p[j] * 8, v[j], n);
	rf = at << GV_REF_AT_SH | 1u << k | (list ? GV_REF_LIST : 0);
	gold_seg s = {};
	s.prim_base = pb, s.prim_size = GV_PRIM_SIZE, s.state_base = sb, s.state_size = GV_STATE_SIZE;
	s.compact = s.recs = true;
	gold_cprim g;
	gx_prim o;
	rec_n[list]++;
	const u32 er = gold_tri(&d, &s, rf, k, &g);
	if (er || g.p.st != c->st || g.p.x0 != c->x0 || g.p.y0 != c->y0 || g.p.x1 != c->x1 || g.p.y1 != c->y1 || g.p.v[0] != p[0] || g.p.v[1] != p[1] || g.p.v[2] != p[2])
	{
		fail("suc : a record's triangle (its error , box or vertices)");
		return;
	}
	if (!gold_prim(&d, &s, rf, &o) || memcmp(r, &o, sizeof(o)))
		fail("suc : a record's prim");
	//the wrong kind of reference , no triangle , both kinds
	const u32 b1 = pb + at * 16 + 4, both = w[1] | GV_REC_STRIP | GV_REC_LIST;
	if (gold_tri(&d, &s, rf ^ GV_REF_LIST, k, &g) != 4 || gold_tri(&d, &s, rf & ~GV_REF_TRIS, k, &g) != 4)
		fail("suc : a bad reference isn't one");
	if (list && gold_tri(&d, &s, rf | GV_REF_AT << GV_REF_AT_SH, k, &g) != 4)
		fail("suc : a record past the arena isn't bad");
	bwr(&d, b1, &both, 1);
	if (gold_tri(&d, &s, rf, k, &g) != 4)
		fail("suc : a record of both kinds isn't bad");
	if (d.pg.size() > 4096)
		d.pg.clear();
}
static void suc_check(const gx_rs* rs, const gx_tri* t, const gx_prim* ref, u32 it)
{
	suc_draw d;
	suc_prim c, c2;
	u32 v[3][SUC_VMAX], w[4];
	const u32* vp[3] = { v[0], v[1], v[2] };
	gx_prim r = *ref, o;
	suc_draw_get(rs, t, 1, &d);
	if (!rn(16))
		d.flags |= SUC_QO;
	if (!suc_box(rs, t, &c))
	{
		fail("suc : the box drops a triangle");
		return;
	}
	c.st = r.st = rn(1 << 15);
	for (u32 i = 0; i < 3; i++)
	{
		c.v[i] = rn(1 << 21);
		suc_vtx(rs, &d, &t->v[i], v[i]);
	}
	suc_pack(&c, w);
	suc_unpack(w, &c2);
	suc_setup(&d, &c2, vp, &o);
	suc_ref(&r);
	suc_n[rs->ncol][rs->ntex]++;
	if (memcmp(&c, &c2, sizeof(c)))
		fail("suc : the packed prim");
	if (memcmp(&r, &o, sizeof(r)))
	{
		char e[200];
		u32 i = 0;
		while (((u32*)&r)[i] == ((u32*)&o)[i])
			i++;
		snprintf(e, sizeof(e), "suc iter %u : word %u : setup.cpp %08X unit %08X", it, i, ((u32*)&r)[i], ((u32*)&o)[i]);
		fail(e);
	}
	//(w/ multisampling the core can't make the box)
	if (!rs->aa)
		rec_check(rs, &d, &c, v, &r);
}
void mdl_fuzz_seed(u64 s)
{
	rs = 0x9E3779B97F4A7C15ull ^ s;
}
//both ends of every range at once , the whole space or a sliver : the slope sums' and the slopes' top bits
void mdl_fuzz_ext(gx_tri* t, gx_rs* r)
{
	static const s32 e[] = { -255, 0, 1, GX_SU_MAX - 1, GX_SU_MAX, GX_SU_MAX + 255 };
	gx_prim p;
	do
	{
		rtri(t, r);
		s32 a = (s32)rn(GX_SU_MAX), b = (s32)rn(GX_SU_MAX);
		bool th = rn(2), wy = rn(2);
		for (u32 k = 0; k < 3; k++)
		{
			gx_svtx* v = &t->v[k];
			s32 l = e[rn(6)], h = th ? (l > a ? a + 1 : a) + (s32)rn(3) - 1 : e[rn(6)];
			v->x = wy ? h : l;
			v->y = wy ? l : h;
			v->z = rn(8) ? (f32)(rn(2) * 0xFFFFFF) : (f32)b;
			v->w = 1;
			for (u32 i = 0; i < 8; i++)
			{
				v->clr[i >> 2][i & 3] = (f32)(rn(2) * 255);
				for (u32 j = 0; j < 2; j++)
				{
					//the most of a K : just under a power of 2 , either sign
					f32 m = (f32)(1 << rn(17)) * (rn(2) ? 1.0f : 0.99999994f);
					v->tex[i][j] = rn(2) ? m : -m;
				}
				v->tex[i][2] = rn(16) ? 1.0f : -1.0f;
			}
		}
		if (rn(2))
			for (u32 i = 0; i < 16; i++)
			{
				f32 m = t->v[0].tex[i >> 1][i & 1];
				m = m < 0 ? -m : m;
				for (u32 k = 0; k < 3; k++)
					t->v[k].tex[i >> 1][i & 1] = rn(2) ? m : -m;
			}
	}
	while (!gx_prim_setup(r, t, &p));
}
void mdl_fuzz_tri(gx_tri* t, gx_rs* r)
{
	rtri(t, r);
	if (!rn(3))
		rthin(t, r);
}

//mdl_su_prim's record vs gx_prim_setup's , the planes cut to the unit's widths
static void su_check(const gx_rs* rs, const gx_prim* p, const gx_prim* o, u32 it)
{
	gx_prim z = *p;
	cut64(z.z.k, MDL_ZW);
	cut64(z.z.sx, MDL_ZW);
	cut64(z.z.sy, MDL_ZW);
	for (u32 c = 0; c < rs->ncol * 4; c++)
	{
		gx_plc* l = &z.c[c >> 2][c & 3];
		l->k = cuts(l->k, MDL_CW);
		l->sx = cuts(l->sx, MDL_CW);
		l->sy = cuts(l->sy, MDL_CW);
	}
	for (u32 c = 0; c < rs->ntex * 3; c++)
		cut64(z.t[c / 3][c % 3].k, MDL_TW);
	if (memcmp(&z, o, sizeof(z)))
	{
		char e[200];
		u32 i = 0;
		while (((u32*)&z)[i] == ((u32*)o)[i])
			i++;
		snprintf(e, sizeof(e), "setup iter %u : word %u : setup.cpp %08X unit %08X", it, i, ((u32*)&z)[i], ((u32*)o)[i]);
		fail(e);
	}
}

static void fuzz_su(u32 iters)
{
	for (u32 i = 0; i < iters * 8; i++)
	{
		gx_tri t;
		gx_rs r;
		gx_prim p, o;
		memset(&p, 0, sizeof(p));
		//(the triangles that need the slope sums' top bits : 6.8)
		mdl_fuzz_ext(&t, &r);
		gx_prim_setup(&r, &t, &p);
		suc_check(&r, &t, &p, i);
		//(only the halves of lines reach outside 0 .. GX_SU_MAX , thin ones : the area has 29 bits)
		const gx_svtx* v = t.v;
		if (llabs((s64)(v[1].x - v[0].x) * (v[2].y - v[0].y) - (s64)(v[2].x - v[0].x) * (v[1].y - v[0].y)) >= 1 << 28)
			continue;
		if (!mdl_su_prim(&r, &t, &o))
			fail("setup : the model drops a triangle");
		su_check(&r, &p, &o, i);
	}
	for (u32 q = 1 << 20; q < 1 << 21; q++)
		if (mdl_rcp21(q) != gx_rcp_px(q))
		{
			fail("rcp21 : not gx_rcp_px");
			break;
		}
	for (u32 a = 1 << 24; a < 1 << 25; a++)
		if (mdl_rcp25(a, true) != gx_rcp_su(a) || (!(a & 1) && mdl_rcp25(a, false) != gx_rcp_xf(a)))
		{
			fail("rcp25 : not gx_rcp_su , gx_rcp_xf");
			break;
		}
	for (u32 it = 0; it < iters; it++)
	{
		gx_tri t;
		gx_rs rs;
		rtri(&t, &rs);
		if (!rn(3))
			rthin(&t, &rs);
		gx_prim p, o;
		memset(&p, 0, sizeof(p));
		bool ok = gx_prim_setup(&rs, &t, &p);
		if (mdl_su_prim(&rs, &t, &o) != ok)
			fail("setup : one drops the triangle");
		s32 lx[3] = { t.v[0].x, t.v[1].x, t.v[2].x }, ly[3] = { t.v[0].y, t.v[1].y, t.v[2].y };
		su_lost += gx_su_lost(&rs, lx, ly);
		if (!ok)
			continue;
		su_tri++;
		suc_check(&rs, &t, &p, it);
		su_check(&rs, &p, &o, it);
		for (u32 n = 0; n < 3; n++)
		{
			s32 X0 = (p.x0 + (s32)rn((u32)(p.x1 - p.x0 + 1))) & ~31, Y0 = (p.y0 + (s32)rn((u32)(p.y1 - p.y0 + 1))) & ~31;
			if (n)
			{
				//a point of an edge : slivers have most of their box empty
				const gx_svtx *va = &t.v[rn(3)], *vb = &t.v[rn(3)];
				s32 f = (s32)rn(9);
				X0 = mdl_clampi((va->x * f + vb->x * (8 - f)) / 96 - rs.ofs_x, p.x0, p.x1) & ~31;
				Y0 = mdl_clampi((va->y * f + vb->y * (8 - f)) / 96 - rs.ofs_y, p.y0, p.y1) & ~31;
			}
			s32 y0 = p.y0 > Y0 ? p.y0 : Y0, y1 = p.y1 < Y0 + 31 ? p.y1 : Y0 + 31;
			mdl_walk w;
			mdl_att a;
			mdl_walk_start(&w, &p, X0, y0);
			mdl_att_start(&a, &p, X0, Y0);
			u32 cov[32] = {}, nb = 0;
			for (s32 y = y0; y <= y1; y++, mdl_walk_next(&w))
			{
				u32 lz[32], in = mdl_walk_row(&w, lz);
				for (s32 x = p.x0 > X0 ? p.x0 : X0; x <= p.x1 && x < X0 + 32; x++)
				{
					s32 ev[3];
					gx_px_edges(&p, x, y, ev);
					bool c = gx_px_in(&p, ev);
					nb += c != (in >> (x & 31) & 1) || (c && lz[x & 31] != gx_px_z(&p, x, y));
					cov[y & 31] |= (u32)c << (x & 31);
				}
			}
			for (u32 i = 0; i < 256; i++)
			{
				u32 qx = i & 15, qy = i >> 4, m = (cov[qy * 2] >> (qx * 2) & 3) | (cov[qy * 2 + 1] >> (qx * 2) & 3) << 2;
				if (!m)
					continue;
				gx_quad q;
				mdl_att_quad(&a, &p, qx, qy, m, &q);
				u32 zf[6];
				gx_px_zf(&p, X0 + (s32)qx * 2, Y0 + (s32)qy * 2, zf);
				nb += memcmp(zf, q.zf, sizeof(zf)) != 0;
				for (u32 k = 0; k < 4; k++)
				{
					s32 x = X0 + (s32)(qx * 2 + GX_QUAD_PX(k)), y = Y0 + (s32)(qy * 2 + GX_QUAD_PY(k)), tc[2];
					su_px += m >> k & 1;
					nb += (m >> k & 1) && q.z[k] != gx_px_z(&p, x, y);
					//the tev takes the covered pixels' colors only
					for (u32 c = 0; c < rs.ncol * 4 && (m >> k & 1); c++)
						nb += q.clr[c >> 2][k][c & 3] != gx_px_color(&p, c >> 2, c & 3, x, y);
					for (u32 c = 0; c < rs.ntex; c++)
					{
						gx_px_tc(&p, c, x, y, tc);
						nb += memcmp(tc, q.tc[c][k], 8) != 0;
					}
				}
			}
			if (nb)
			{
				char e[200];
				snprintf(e, sizeof(e), "planes iter %u : tile %d,%d : %u values differ", it, X0, Y0, nb);
				fail(e);
			}
		}
	}
}

//the products of one triangle , one prim in a tile , one pixel , by what it has
void mdl_mults()
{
	static const char* nm[] = { "no attributes", "1 color", "1 texcoord , w 1", "1 texcoord , divide", "2 texcoords , w 1", "2 texcoords , divide" };
	printf("products (18x18 + 27x27) : setup unit , isp start a tile , tsp start a tile , a textured pixel's divide\n");
	for (u32 i = 0; i < 6; i++)
	{
		gx_tri t;
		gx_rs rs;
		memset(&t, 0, sizeof(t));
		memset(&rs, 0, sizeof(rs));
		rs.sc_x1 = rs.sc_y1 = 31;
		rs.ncol = i == 1;
		rs.ntex = i / 2;
		rs.tcs[0][0] = rs.tcs[0][1] = rs.tcs[1][0] = rs.tcs[1][1] = 64;
		for (u32 k = 0; k < 3; k++)
		{
			t.v[k].x = k == 1 ? 384 : 0;
			t.v[k].y = k == 2 ? 384 : 0;
			t.v[k].w = i & 1 ? (f32)(1 + k) : 1;
			for (u32 c = 0; c < 2; c++)
			{
				t.v[k].tex[c][0] = (f32)(k + 1) * 0.3f;
				t.v[k].tex[c][1] = (f32)(k + 1) * 0.7f;
				t.v[k].tex[c][2] = 1;
			}
		}
		memset(&mdl_ms, 0, sizeof(mdl_ms));
		gx_prim p;
		mdl_walk w;
		mdl_att a;
		gx_quad q;
		mdl_su_prim(&rs, &t, &p);
		mdl_walk_start(&w, &p, 0, 0);
		mdl_att_start(&a, &p, 0, 0);
		mdl_att_quad(&a, &p, 0, 0, 15, &q);
		u64 s[2] = {};
		for (u32 u = MU_SU; u <= MU_SU_T; u++)
			for (u32 k = 0; k < 2; k++)
				s[k] += mdl_ms.n[u][k];
		printf("  %-22s setup %3llu + %3llu , isp %llu + %llu , tsp %llu + %llu , pixel %llu + %llu\n", nm[i], (unsigned long long)s[0],
		       (unsigned long long)s[1], (unsigned long long)mdl_ms.n[MU_ISP][0], (unsigned long long)mdl_ms.n[MU_ISP][1],
		       (unsigned long long)mdl_ms.n[MU_ATT][0], (unsigned long long)mdl_ms.n[MU_ATT][1],
		       (unsigned long long)mdl_ms.n[MU_DIV][0] / 4, (unsigned long long)mdl_ms.n[MU_DIV][1] / 4);
	}
}

//pe : random pe / fog state , dst words and tev outputs , one quad
static u8 pe_c[4][4];
static u32 pe_z[4], pe_zf;

static void pe_hook(const gx_quad* in, gx_quad_out* out)
{
	memcpy(out->c, pe_c, sizeof(pe_c));
	memcpy(out->z, pe_z, sizeof(pe_z));
	out->zf = pe_zf;
	out->mask = in->mask;
}

static void fuzz_pe(mdl* m, u32 iters)
{
	sw_shade_hook = pe_hook;
	for (u32 it = 0; it < iters; it++)
	{
		gx_snap st;
		memset(&st, 0, sizeof(st));
		u32 fmt = rn(2);//rgb565_z16 is not modelled (mdl_copy.cpp)
		st.bp[BP_PE_CTRL] = fmt;
		st.bp[BP_ZMODE] = 0;
		st.bp[BP_BLEND] = rnd() & 0xFFFF;
		st.bp[BP_CONST_ALPHA] = rnd() & 0x1FF;
		st.bp[BP_FIELD_MASK] = 3;
		st.bp[BP_SCISSOR_OFS] = rnd() & 0xFFFFF;
		st.bp[BP_SCISSOR_TL] = 0;
		st.bp[BP_SCISSOR_BR] = 0x7FF7FF;
		for (u32 r = 0xE8; r <= 0xF2; r++)
			st.bp[r] = rnd() & 0xFFFFFF;
		if (rn(2))
			st.bp[0xF1] &= ~(7u << 21);//fog off
		st.seq = it + 1;
		sw_pe_setup(&st);
		sw_raster_setup(&st);
		mdl_state s;
		memset(&s, 0, sizeof(s));
		mdl_pe_setup(&s, &st);
		s.wmask = gv_wmask(st.bp[BP_PE_CTRL], st.bp[BP_BLEND]);
		gx_quad q;
		memset(&q, 0, sizeof(q));
		q.x = (s32)rn(320) * 2;
		q.y = (s32)rn(264) * 2;
		q.mask = 15;
		m->tile = (u32)(q.y >> 5) * MDL_TX + (u32)(q.x >> 5);
		for (u32 i = 0; i < 4; i++)
		{
			u32 x = (u32)q.x + GX_QUAD_PX(i), y = (u32)q.y + GX_QUAD_PY(i), d = rnd() & 0xFFFFFF;
			sw_efb[y * SW_EFB_W + x] = d;
			m->tb_c[(y & 31) * 32 + (x & 31)] = d;
			for (u32 c = 0; c < 4; c++)
				pe_c[i][c] = (u8)(rn(4) ? rnd() : rn(2) * 255);
			pe_z[i] = rnd() & 0xFFFFFF;
		}
		pe_zf = rn(2) ? rnd() & 0xFFFFFF : (st.bp[0xEF] >> (st.bp[0xF0] & 31)) + rn(64);
		sw_pe_quad(&q);
		u32 f = s.fog.type ? mdl_fog_factor(&s.fog, q.x, s.ofs_x, pe_zf) : 0;
		for (u32 i = 0; i < 4; i++)
		{
			u32 x = (u32)q.x + GX_QUAD_PX(i), y = (u32)q.y + GX_QUAD_PY(i);
			mdl_pe_px(m, &s, x, y, pe_c[i], f);
			u32 a = sw_efb[y * SW_EFB_W + x], b = m->tb_c[(y & 31) * 32 + (x & 31)];
			if (a != b)
			{
				char e[160];
				snprintf(e, sizeof(e), "pe iter %u : blend %04X fmt %u const %03X fog %06X px %u : sw %06X model %06X", it, st.bp[BP_BLEND], fmt,
				         st.bp[BP_CONST_ALPHA], st.bp[0xF1], i, a, b);
				fail(e);
				break;
			}
		}
	}
	sw_shade_hook = 0;
}

//the fog registers (0xE8 - 0xF2) : random , a and c near each other most of the time
static void rfog(gx_snap* sp)
{
	gx_snap& st = *sp;
	memset(&st, 0, sizeof(st));
	for (u32 r = 0xE8; r <= 0xF2; r++)
		st.bp[r] = rnd() & 0xFFFFFF;
	u32 e = 110 + rn(40);
	if (rn(4))
	{
		st.bp[BP_FOG0] = (st.bp[BP_FOG0] & ~(0xFFu << 11)) | e << 11;
		st.bp[BP_FOG0 + 3] = (st.bp[BP_FOG0 + 3] & ~(0xFFu << 11)) | (e - 8 + rn(16)) << 11;
	}
	if (!rn(16))
		st.bp[BP_FOG0 + (rn(2) ? 3 : 0)] &= ~0x7FFFFu;
	//the exponent range's ends : held at 255 , carries out of it , wraps under 0
	for (u32 k = 0; k < 4; k += 3)
		if (!rn(8))
			st.bp[BP_FOG0 + k] = (st.bp[BP_FOG0 + k] & ~(0xFFu << 11)) | (rn(2) ? rn(24) : 232 + rn(24)) << 11;
	if (!rn(32))//ze = c or a step off : b a power of 2 , z 0
	{
		st.bp[BP_FOG0 + 1] = 0x800000;
		st.bp[BP_FOG0 + 3] = (st.bp[BP_FOG0] & 0x7FFFF) + rn(3) + (st.bp[BP_FOG0 + 3] & 0xF00000);
		st.bp[BP_FOG_RANGE] &= ~0x400u;
	}
	if (!rn(4))
		st.bp[0xE9 + rn(5)] = rn(16) << (rn(2) * 12);
}

//fog : the factor alone , random registers , a and c near each other half of the time
static void fuzz_fog(u32 iters)
{
	for (u32 dm = 2048; dm < 4096; dm++)
	{
		gx_fog f;
		memset(&f, 0, sizeof(f));
		f.type = 2;
		f.am = 4095;
		f.ae = 128;
		f.b = dm << 12;
		f.cs = 1;
		if (mdl_fog_factor(&f, 0, 0, 0) != gx_fog_factor(&f, 0, 0, 0))
			fail("fog : the reciprocal");
	}
	for (u32 it = 0; it < iters; it++)
	{
		gx_snap st;
		rfog(&st);
		gx_fog f;
		gx_fog_setup(&f, &st);
		for (u32 i = 0; i < 16; i++)
		{
			s32 x = (s32)rn(640), ofs = (s32)rn(1024) * 2;
			u32 z = rn(2) ? rnd() & 0xFFFFFF : rn(2) ? (f.b << (f.bsh & 15)) + rn(1 << rn(16))
			                                         : rn(4) * rn(1 << rn(24));
			if (!rn(16))//den 0
				z = f.bsh > 23 && !f.b ? rnd() : f.b << f.bsh;
			z &= 0xFFFFFF;
			u32 a = gx_fog_factor(&f, x, ofs, z), b = mdl_fog_factor(&f, x, ofs, z);
			if (a != b)
			{
				char e2[160];
				snprintf(e2, sizeof(e2), "fog iter %u : a %06X b %06X sh %X c %06X range %06X x %d + %d z %06X : fog.cpp %u model %u", it,
				         st.bp[BP_FOG0], st.bp[BP_FOG0 + 1], st.bp[BP_FOG0 + 2], st.bp[BP_FOG0 + 3], st.bp[BP_FOG_RANGE], x, ofs, z, a, b);
				fail(e2);
			}
		}
	}
}

//tev : random stages , texels made from the coordinates sampled (so those are compared too) , all 4 of them as w/ a lod
static void smp_px(u32 map, const s32 st[4][2], u32 mask, u8 out[4][4])
{
	u32 q = 0;
	for (u32 p = 0; p < 4; p++)
		q = q * 33 + (u32)st[p][0] * 5 + (u32)st[p][1];
	for (u32 p = 0; p < 4; p++)
	{
		if (!(mask >> p & 1))
			continue;
		u32 h = ((u32)st[p][0] * 0x9E3779B1 ^ (u32)st[p][1] * 0x85EBCA77 ^ map << 28 ^ q) * 0xC2B2AE3D;
		h ^= h >> 15;
		for (u32 c = 0; c < 4; c++)
			out[p][c] = (h >> 30) == 3 ? (u8)(h >> c & 1 ? 255 : 0) : (u8)(h >> (c * 7));
	}
}
static void smp_sw(const tex_ctx*, u32 map, const s32 st[4][2], u32 mask, u8 out[4][4])
{
	smp_px(map, st, mask, out);
}
static void smp_mdl(mdl*, u32 map, const s32 st[4][2], u32 mask, u8 out[4][4])
{
	smp_px(map, st, mask, out);
}

static void fuzz_tev(u32 iters)
{
	tev_ctx* tv = tev_create();
	tev_set_sampler(tv, smp_sw);
	for (u32 it = 0; it < iters; it++)
	{
		gx_snap st;
		memset(&st, 0, sizeof(st));
		for (u32 i = 0; i < 256; i++)
			st.bp[i] = (rnd() ^ rnd() << 12) & 0xFFFFFF;
		st.bp[BP_GENMODE] = rn(rn(2) ? 4 : 16) << 10 | rn(6) << 16;
		for (u32 i = 0; i < 16; i++)
			if (rn(2))
				st.bp[BP_IND_CMD + i] &= rn(2) ? 0 : 0x1FF;
		if (!rn(3))//exponents games use
			for (u32 i = 0; i < 9; i++)
				st.bp[BP_IND_MTX + i] = (st.bp[BP_IND_MTX + i] & 0x3FFFFF) | (i % 3 == 2 ? 1u : rn(4)) << 22;
		if (!rn(4))//the largest sums
			for (u32 i = 0; i < 9; i++)
				st.bp[BP_IND_MTX + i] = (st.bp[BP_IND_MTX + i] & 0xC00000) | (rn(8) ? 0x3FF : 0x400) | (rn(2) ? 0x3FF : 0x400) << 11;
		for (u32 i = 0; i < 16; i++)
			st.tevreg[i >> 3][i & 7] = (rnd() ^ rnd() << 12) & 0xFFFFFF;
		st.seq = it + 1;
		tev_setup(tv, &st);
		mdl_tev t;
		mdl_tev_setup(&t, &st);
		for (u32 n = 0; n < 4; n++)
		{
			gx_quad q;
			memset(&q, 0, sizeof(q));
			q.mask = 1 + rn(15);
			for (u32 i = 0; i < 6; i++)
				q.zf[i] = rnd() & 0xFFFFFF;
			u32 sh = rn(20);
			for (u32 p = 0; p < 4; p++)
			{
				q.z[p] = rnd() & 0xFFFFFF;
				for (u32 i = 0; i < 8; i++)
				{
					q.clr[i >> 2][p][i & 3] = (s32)(rn(4) ? rn(256) : rn(2) * 255);
					q.tc[i][p][0] = cuts((s32)(rnd() ^ rnd() << 16), 25) >> sh;
					q.tc[i][p][1] = cuts((s32)(rnd() ^ rnd() << 16), 25) >> sh;
				}
			}
			gx_quad_out a, b;
			memset(&a, 0, sizeof(a));
			memset(&b, 0, sizeof(b));
			tev_shade(tv, 0, &q, &a);
			mdl_tev_shade(&t, 0, smp_mdl, &q, &b);
			bool bad = a.mask != b.mask || a.zf != b.zf;
			for (u32 p = 0; p < 4; p++)
				bad |= (q.mask >> p & 1) && (a.z[p] != b.z[p] || memcmp(a.c[p], b.c[p], 4));
			if (bad)
			{
				char e[120];
				snprintf(e, sizeof(e), "tev iter %u : genmode %06X mask %X : mask %X %X zf %06X %06X", it, st.bp[BP_GENMODE], q.mask, a.mask, b.mask, a.zf, b.zf);
				fail(e);
			}
		}
	}
	tev_destroy(tv);
}

//a copy's random registers , for a ram of rsz bytes (fuzz_copy , the copy exports) . npe : the efb formats drawn
//besides z (fuzz_copy 0-1 : the sw renderer copies rgb565 w/ its rgb565_z16 taps , not the model's ; the rtl bench 0-2)
static void rcopy(gx_snap* st, u32 rsz, u32 npe)
{
	memset(st, 0, sizeof(*st));
	u32 x0 = rn(8) ? rn(640) : rn(1024), y0 = rn(8) ? rn(528) : rn(1024);
	u32 w = rn(4) ? 1 + rn(64) : 1 + rn(rn(2) ? 640 : 1024), h = rn(4) ? 1 + rn(64) : 1 + rn(rn(2) ? 528 : 1024);
	bool tall = !rn(16);//the line position's last bit
	if (tall)
		w = 1 + rn(16), h = 1024;
	u32 dst = rn(8) ? rn(rsz) & ~31u : rsz - (rn(256) << 5);
	st->bp[BP_COPY_SRC] = x0 | y0 << 10;
	st->bp[BP_COPY_SIZE] = (w - 1) | (h - 1) << 10;
	st->bp[BP_COPY_DST] = dst >> 5;
	st->bp[BP_COPY_STRIDE] = rn(4) ? (w * 4 + 31) / 32 + rn(4) : rn(0x400);
	st->bp[BP_COPY_YSCALE] = rnd() & 0x1FF;
	st->bp[BP_CLEAR_AR] = rnd() & 0xFFFF;
	st->bp[BP_CLEAR_GB] = rnd() & 0xFFFF;
	st->bp[BP_CLEAR_Z] = rnd() & 0xFFFFFF;
	if (rn(3))
	{
		st->bp[BP_COPY_FILTER0] = rnd() & 0xFFFFFF;
		st->bp[BP_COPY_FILTER1] = rnd() & 0x3FFFF;
	}
	else
	{
		st->bp[BP_COPY_FILTER0] = 21 << 12 | 22 << 18;
		st->bp[BP_COPY_FILTER1] = 21;
	}
	st->bp[BP_PE_CTRL] = rn(3) == 2 ? 3 : rn(npe);
	st->bp[BP_BLEND] = rnd() & 0x18;
	st->bp[BP_ZMODE] = rnd() & 0x1F;
	st->bp[BP_COPY] = rnd() & 0x1CFFB;
	if (!rn(4))//field mode
		st->bp[BP_COPY] |= rn(4) << 12;
	if (tall)
	{
		st->bp[BP_COPY_YSCALE] = rn(2) ? 256 : 256 - rn(8);
		st->bp[BP_COPY] = (st->bp[BP_COPY] & ~0x800u) | 0x4400;
	}
}

//copies : random efb (some model tiles w/ pending clears , the sw efb the same) and copy registers
static void fuzz_copy(mdl* m, u32 iters)
{
	u32 rsz = (u32)m->ram.size();
	for (u32 it = 0; it < iters; it++)
	{
		if (it % 16 == 0)
		{
			for (u32 t = 0; t < MDL_TILES; t++)
			{
				mdl_tst* ts = &m->ts[t];
				memset(ts, 0, sizeof(*ts));
				for (u32 i = 0; i < 1024; i++)
				{
					m->sd_c[t][i] = rnd() & 0xFFFFFF;
					m->sd_z[t][i] = rnd() & 0xFFFFFF;
				}
				if (!rn(4))
				{
					ts->cpend = true;
					ts->cmask = rn(2) ? 0xFFFFFF : rnd() & 0xFFFFFF;
					ts->cval = rnd() & ts->cmask;
				}
				if (!rn(4))
				{
					ts->zpend = true;
					ts->zval = rnd() & 0xFFFFFF;
				}
			}
			for (u32 y = 0; y < SW_EFB_H; y++)
				for (u32 x = 0; x < SW_EFB_W; x++)
				{
					sw_efb[y * SW_EFB_W + x] = mdl_efb_rd(m, x, y, false);
					SW_EFB_Z[y * SW_EFB_W + x] = mdl_efb_rd(m, x, y, true);
				}
		}
		gx_snap st;
		rcopy(&st, rsz, 2);
		sw_copy(&st);
		mdl_copy(m, &st);
		//guest ram around the destination , the efb
		u32 nb = 0;
		for (u32 a = 0; a < rsz; a++)
			if (g_r8(a) != m->ram[a])
			{
				nb++;
				m->ram[a] = g_r8(a);
			}
		u32 ne = 0;
		for (u32 y = 0; y < SW_EFB_H; y++)
			for (u32 x = 0; x < SW_EFB_W; x++)
				ne += sw_efb[y * SW_EFB_W + x] != mdl_efb_rd(m, x, y, false) || SW_EFB_Z[y * SW_EFB_W + x] != mdl_efb_rd(m, x, y, true);
		u8 ring[SW_RING_BYTES];
		sw_copy_ring(ring, 0);
		if (memcmp(ring, m->cring, sizeof(ring)))
		{
			nb++;
			memcpy(m->cring, ring, sizeof(ring));
		}
		if (nb || ne)
		{
			char e[200];
			snprintf(e, sizeof(e), "copy iter %u : src %u,%u size %ux%u dst %08X copy %04X pe_ctrl %u : %u ram bytes , %u efb pixels differ", it,
			         st.bp[BP_COPY_SRC] & 0x3FF, st.bp[BP_COPY_SRC] >> 10 & 0x3FF, (st.bp[BP_COPY_SIZE] & 0x3FF) + 1,
			         (st.bp[BP_COPY_SIZE] >> 10 & 0x3FF) + 1, st.bp[BP_COPY_DST] << 5, st.bp[BP_COPY], st.bp[BP_PE_CTRL], nb, ne);
			fail(e);
			//resync to the sw efb
			for (u32 y = 0; y < SW_EFB_H; y++)
				for (u32 x = 0; x < SW_EFB_W; x++)
				{
					u32 t = (y >> 5) * MDL_TX + (x >> 5), i = (y & 31) * 32 + (x & 31);
					m->sd_c[t][i] = sw_efb[y * SW_EFB_W + x];
					m->sd_z[t][i] = SW_EFB_Z[y * SW_EFB_W + x];
				}
			for (u32 t = 0; t < MDL_TILES; t++)
				m->ts[t].cpend = m->ts[t].zpend = false;
		}
	}
}

u32 mdl_fuzz(u32 iters, u32 seed, bool verbose)
{
	fz_verbose = verbose;
	rs = 0x9E3779B97F4A7C15ull ^ seed;
	fuzz_su(iters * 50);
	u32 fs = fails;
	printf("gx_model fuzz: setup : %u triangles (%u lost at the scissor limit) , %u pixels , divides : covered %llu + %llu in two passes , uncovered %llu + %llu\n",
	       su_tri, su_lost, su_px, (unsigned long long)mdl_ms.div[0][0], (unsigned long long)mdl_ms.div[0][1], (unsigned long long)mdl_ms.div[1][0],
	       (unsigned long long)mdl_ms.div[1][1]);
	printf("gx_model fuzz: crl_su's model , triangles w/ 0 .. 8 texcoords :");
	for (u32 c = 0; c < 3; c++)
	{
		printf("%s %u colors", c ? " ," : "", c);
		for (u32 k = 0; k < 9; k++)
			printf(" %u", suc_n[c][k]);
	}
	printf(" ; as records : %u in strips , %u in lists\n", rec_n[0], rec_n[1]);
	fuzz_tev(iters * 16);
	u32 fv = fails - fs;
	fuzz_fog(iters * 64);
	u32 ff = fails - fs - fv;
	gc_config_init(&gc_cfg);
	gc_cfg.gx_inline = true;
	gc_set_cpu_core(GC_CPU_INTERPRETER);
	if (!gc_init())
	{
		printf("gx_model fuzz: gc_init failed\n");
		return 1;
	}
	gc_reset(0x80003100);
	mdl_cfg cfg;
	mdl_cfg_default(&cfg);
	cfg.tex_kb = 4;//small : evictions inside a quad too
	cfg.tex_ways = 2;
	mdl* m = new mdl;
	mdl_init(m, &cfg, RAM_SIZE);
	for (u32 a = 0; a < RAM_SIZE; a++)
	{
		u8 v = (u8)rnd();
		g_w8(a, v);
		m->ram[a] = v;
	}
	for (u32 i = 0; i < TEX_TMEM_SIZE / 4; i++)
	{
		u32 v = rnd() ^ rnd() << 16;
		tex_tmem[i] = v;
		for (u32 k = 0; k < 4; k++)
			m->tmem[i * 4 + k] = (u8)(v >> (24 - k * 8));
	}
	tex_ctx* tx = tex_create();
	fuzz_tex(m, tx, iters);
	tex_destroy(tx);
	u32 ft = fails - fs - fv - ff;
	fuzz_pe(m, iters * 16);
	u32 fp = fails - fs - fv - ff - ft;
	fuzz_copy(m, iters / 4 ? iters / 4 : 1);
	u32 fc = fails - fs - fv - ff - ft - fp;
	if (mdl_ms.wide)
		fail("an operand didn't fit its multiplier");
	printf("gx_model fuzz: %u iterations , seed %u : setup %u , tev %u , fog %u , texture %u , pe %u , copy %u : %u failures\n", iters, seed, fs, fv, ff, ft, fp, fc, fails);
	mdl_term(m);
	delete m;
	gc_term();
	return fails;
}

//isp_raster / tsp_att exports (fpga/sim/isp_raster , fpga/sim/tsp_att ; mdl_isp_raster.h , mdl_tsp_att.h) : the
//setup fuzz's random triangles (rtri , rthin)
void mdl_fz_seed(u64 s)
{
	rs = s ? s : 1;
}
void mdl_fz_tri(gx_tri* t, gx_rs* r)
{
	rtri(t, r);
	if (!rn(3))
		rthin(t, r);
}

//fog exports (fpga/sim/fog , mdl_fog.h) : fuzz_fog's random fog registers
void mdl_fz_fog(u32 seed, gx_snap* st)
{
	rs = 0x9E3779B97F4A7C15ull ^ seed;
	rfog(st);
}

//copy exports (fpga/sim/copy) : fuzz_copy's random copy registers (rcopy) , for a ram of RAM_SIZE ; the file's rng
//state is kept
void mdl_fz_copy(u32 seed, gx_snap* st);
void mdl_fz_copy(u32 seed, gx_snap* st)
{
	u64 sv = rs;
	rs = 0x9E3779B97F4A7C15ull ^ seed;
	rcopy(st, RAM_SIZE, 3);
	rs = sv;
}
