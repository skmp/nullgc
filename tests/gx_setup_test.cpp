//gx setup/ : the shared triangle setup , tile binning and the per pixel integer model (setup/setup.h)
//  binning : every tile's list is exactly the prims whose bbox touches it , in prim order
//  exactness : flat attributes come out exact (z , colors floored , texcoords one unit under the value , as on the wii) ,
//    a 1:1 texel mapping gives the texel
//  divide : flat triangles of any s , w , q , size against the measured rule written out plainly
//  accuracy : random triangles vs an f64 evaluation of the exact planes , within the bound the weights' cut gives
//    (setup.h : 2^-(ex + 10) units each) , texcoords w/ a divide alike
//  neon (arm) : --xf-fast's records , the edges the same bits , the planes within the same bound
//  projective : s/q w/ non dyadic q (q keeps its own exponent) vs a long double model
//  wrap : a coordinate past +-131072 texels is the one 262144 nearer to 0 , from 65536 up the pixels get its half
//  limits : the su extremes don't overflow (edges , z , colors , texcoords)
//  fog : the factor at powers of 2 , vs values from a wii , and near an f64 model (the unit has 12 bit numbers)
#include <initializer_list>
#include "unit.h"
#include "gx_util.h"
#include "gc/gx/setup/setup.h"
#include "gc/gx/setup/setup_neon.h"
#include "gc/gx/setup/fog.h"
#include "gx_fog_vec.h"
#include "gc/gx/xf/xf_fp.h"
#include <math.h>
#include <stddef.h>

static int fails;
#define CHECK GXT_CHECK
#define CHECK_EQ GXT_EQ

static u32 rs = 0x9E3779B9;
static u32 rnd()
{
	rs ^= rs << 13;
	rs ^= rs >> 17;
	rs ^= rs << 5;
	return rs;
}
static f64 frnd(f64 lo, f64 hi)
{
	return lo + (hi - lo) * (f64)(rnd() & 0xFFFFFF) / 16777216.0;
}

static gx_snap S;
static gx_rs R;
static void st(u32 ntex, u32 ncol, u32 scale)
{
	memset(&S, 0, sizeof(S));
	S.bp[BP_SCISSOR_TL] = 342 | 342 << 12;
	S.bp[BP_SCISSOR_BR] = (342 + 527) | (342 + 639) << 12;
	S.bp[BP_SCISSOR_OFS] = 171 | 171 << 10;
	S.bp[BP_GENMODE] = ntex | ncol << 4;
	for (u32 i = 0; i < 16; i++)
		S.bp[BP_TC_SCALE + i] = scale - 1;
	gx_rs_setup(&R, &S);
}

//efb pixel coords (+ the 342 bias) , 1/12 px
static gx_svtx V(f64 x, f64 y, f32 z, f32 w, f32 c)
{
	gx_svtx v;
	memset(&v, 0, sizeof(v));
	v.x = (s32)floor((x + 342) * 12 + 0.5);
	v.y = (s32)floor((y + 342) * 12 + 0.5);
	v.z = z;
	v.w = w;
	for (u32 j = 0; j < 4; j++)
		v.clr[0][j] = v.clr[1][j] = c;
	for (u32 t = 0; t < 8; t++)
		v.tex[t][2] = 1;
	return v;
}

struct px_out
{
	bool in;
	u32 z;
	s32 c, tc[2];
};
static px_out eval(const gx_prim* p, s32 x, s32 y, u32 t = 0)
{
	px_out o;
	s32 e[3];
	gx_px_edges(p, x, y, e);
	o.in = gx_px_in(p, e);
	o.z = gx_px_z(p, x, y);
	o.c = gx_px_color(p, 0, 0, x, y);
	o.tc[0] = o.tc[1] = 0;
	if ((p->flags & GX_PF_NTEX) > t)
		gx_px_tc(p, t, x, y, o.tc);
	return o;
}

static void t_bins()
{
	st(0, 1, 1);
	static gx_prim p[300];
	u32 n = 0;
	for (u32 i = 0; i < 600 && n < 300; i++)
	{
		gx_tri t;
		f64 cx = frnd(-50, 700), cy = frnd(-50, 600), r = (rnd() & 3) ? 20 : 300;
		for (u32 k = 0; k < 3; k++)
			t.v[k] = V(cx + frnd(-r, r), cy + frnd(-r, r), 0, 1, 0);
		n += gx_prim_setup(&R, &t, &p[n]);
	}
	gx_bins b;
	gx_bins_init(&b);
	CHECK(gx_bin(&b, p, n));
	u32 tot = 0;
	for (u32 tl = 0; tl < GX_TILES; tl++)
	{
		s32 tx0 = (s32)(tl % GX_TILES_X) * GX_TILE, ty0 = (s32)(tl / GX_TILES_X) * GX_TILE;
		u32 k = 0;
		for (u32 i = 0; i < n; i++)
		{
			if (p[i].x1 < tx0 || p[i].x0 > tx0 + GX_TILE - 1 || p[i].y1 < ty0 || p[i].y0 > ty0 + GX_TILE - 1)
				continue;
			if (k >= b.count[tl] || b.idx[b.start[tl] + k] != i)
			{
				fails++;
				printf("FAIL gx_setup bins : tile %u entry %u\n", tl, k);
				break;
			}
			k++;
		}
		CHECK_EQ(k, b.count[tl]);
		tot += b.count[tl];
		if (b.count[tl])
			CHECK(tl >= b.lo && tl <= b.hi);
	}
	CHECK_EQ(tot, b.n);
	gx_bins_free(&b);
}

static void t_exact()
{
	//flat : any w for z and colors , every covered pixel
	st(1, 1, 64);
	for (u32 r = 0; r < 100; r++)
	{
		gx_tri t;
		f32 z = (f32)(rnd() & 0xFFFFFF), c = (f32)(rnd() & 255) + 0.75f, w = (r & 2) ? (f32)frnd(0.01, 100) : ldexpf(1, (s32)(rnd() % 12) - 6);
		s32 s = (s32)(rnd() % 1024) - 512;
		for (u32 k = 0; k < 3; k++)
		{
			t.v[k] = V(frnd(0, 640), frnd(0, 528), z, (r & 1) ? (f32)frnd(0.01, 100) : w, c);
			t.v[k].tex[0][0] = (f32)s / 128;
			t.v[k].tex[0][1] = (f32)-s / 128;
		}
		gx_prim p;
		if (!gx_prim_setup(&R, &t, &p))
			continue;
		u32 bad = 0;
		//a coordinate is one plane unit under its value , w/ a w that isn't a power of 2 (a divide) a unit off
		s32 tc = s ? s * 64 - 1 : 0, tn = s ? -s * 64 - 1 : 0;
		for (s32 y = p.y0; y <= p.y1; y++)
			for (s32 x = p.x0; x <= p.x1; x++)
			{
				px_out o = eval(&p, x, y);
				bad += o.z != (u32)z || o.c != (s32)c;
				if (!(r & 1))
					bad += (r & 2) ? abs(o.tc[0] - tc) > 1 || abs(o.tc[1] - tn) > 1 : o.tc[0] != tc || o.tc[1] != tn;
			}
		CHECK_EQ(bad, 0);
	}
	//s 0 -> 1 over 64 pixels w/ 64 texels , equal w : texel x for pixel x
	st(1, 1, 64);
	gx_tri t;
	t.v[0] = V(0, 0, 0, 2, 0);
	t.v[1] = V(64, 0, 64, 2, 64);
	t.v[2] = V(0, 64, 0, 2, 0);
	t.v[1].tex[0][0] = 1;
	gx_prim p;
	CHECK(gx_prim_setup(&R, &t, &p));
	CHECK(p.flags & GX_PF_TCA);
	for (s32 x = 0; x < 63; x++)
	{
		px_out o = eval(&p, x, 0);
		CHECK_EQ(o.tc[0] >> GX_TC_FRAC, (u32)x);
		CHECK((o.tc[0] & 127) >= 62 && (o.tc[0] & 127) <= 64);
		CHECK_EQ(o.tc[1], 0);
		//z , colors 0 -> 64 : the center of a quad is at x | 1 (one slope cut under it) , a pixel's +-6/12 slope is cut to
		//half units , here to -1 and 0 : both columns are the even one's
		CHECK_EQ(o.c, (u32)x & ~1u);
		CHECK_EQ(o.z, (u32)x & ~1u);
	}
}

//the exact plane of q at pixel x , y , and what the setup's cuts can make of it : a weight is off by < 1 + 2^-24 |n| 2
//(2^-(ex + 10) units)
static f64 plane(const gx_tri* t, const f64 q[3], s32 x, s32 y, f64* err)
{
	const gx_svtx* v = t->v;
	f64 x1 = v[1].x - v[0].x, y1 = v[1].y - v[0].y, x2 = v[2].x - v[0].x, y2 = v[2].y - v[0].y;
	f64 a = x1 * y2 - x2 * y1, d1 = q[1] - q[0], d2 = q[2] - q[0];
	f64 dx = (x + 342) * 12 + 6 - v[0].x, dy = (y + 342) * 12 + 6 - v[0].y;
	f64 u = 2 * ldexp(1, 1 - (s32)ilogb(a) - 10);
	*err = (fabs(d1) + fabs(d2)) * (fabs(dx) + fabs(dy) + 24) * u;
	return q[0] + ((d1 * y2 - d2 * y1) * dx + (d2 * x1 - d1 * x2) * dy) / a;
}

#ifdef __ARM_NEON
//the clipper record of --xf-fast (setup_neon.h) , as a gx_prim . false : nothing to draw
static bool su_setup(const gx_tri* t, gx_prim* p)
{
	su_draw d = { &R, R.ncol, R.ntex, R.ntex | R.ncol << GX_PF_NCOL_SH, false, 0 };
	alignas(32) su_fv v[3];
	alignas(16) f32 at[3][SU_ATTR_MAX];
	d.aff = true;
	d.q1 = 0xFF;
	for (u32 k = 0; k < 3; k++)
	{
		const gx_svtx* s = &t->v[k];
		v[k].code = 0;
		v[k].xy = (u32)s->x | (u32)s->y << 16;
		v[k].z = (s32)s->z;
		v[k].iw = 1 / s->w;
		d.aff = d.aff && s->w == 1;
		f32* o = at[k];
		for (u32 c = 0; c < R.ncol; c++, o += 4)
			for (u32 j = 0; j < 4; j++)
				o[j] = floorf(s->clr[c][j]);
		for (u32 i = 0; i < R.ntex; i++, o += 4)
		{
			//(an xf_vert's s t have the q in them)
			float32x4_t q = vdupq_n_f32(s->tex[i][2]);
			o[0] = vgetq_lane_f32(su_tc(vdupq_n_f32(s->tex[i][0] * s->tex[i][2]), q, (f32)R.tcs[i][0]), 0);
			o[1] = vgetq_lane_f32(su_tc(vdupq_n_f32(s->tex[i][1] * s->tex[i][2]), q, (f32)R.tcs[i][1]), 0);
			o[2] = s->tex[i][2];
			if (s->tex[i][2] != 1)
				d.q1 &= ~(1u << i);
		}
	}
	s32 xa = t->v[0].x, ya = t->v[0].y, area = (t->v[1].x - xa) * (t->v[2].y - ya) - (t->v[2].x - xa) * (t->v[1].y - ya);
	su_box bx;
	su_ent e;
	if (!area || !su_bbox(&R, v[0].xy, v[1].xy, v[2].xy, &bx) || !su_edges(&d, &v[0], &v[1], &v[2], area, &bx, &e))
		return false;
	u32 w[21 + 24 + 8 * 18];
	su_planes(&d, d.ncol, d.ntex, &e, at[0], at[1], at[2], 0x1234, w);
	CHECK_EQ(w[13], 0x1234);
	memset(p, 0, sizeof(*p));
	p->x0 = w[0] & 0xFFFF;
	p->y0 = w[0] >> 16;
	p->x1 = w[1] & 0xFFFF;
	p->y1 = w[1] >> 16;
	memcpy(p->e, w + 2, 9 * 4);
	p->bias = w[11] >> 24;
	p->flags = w[11] & 0xFFFFFF;
	p->tk[0] = w[12];
	p->tk[1] = w[14];
	memcpy(&p->z, w + 15, 6 * 4);
	memcpy(p->c, w + 21, d.ncol * 48);
	memcpy(p->t, w + 21 + d.ncol * 12, d.ntex * 72);
	return true;
}

//edges , bbox and fill rule : gx_prim_setup's bits , what's dropped covers no pixel
static void t_neon_edges()
{
	st(1, 1, 64);
	u32 n = 0, drop = 0, bad = 0;
	for (u32 i = 0; i < 60000; i++)
	{
		static const f64 sz[4] = { 0.7, 2, 20, 700 };
		f64 cx = frnd(-20, 660), cy = frnd(-20, 550), r = sz[i & 3];
		gx_tri t;
		for (u32 k = 0; k < 3; k++)
			t.v[k] = V(cx + frnd(-r, r), cy + frnd(-r, r), 0, 1, 0);
		if (i & 4)
			t.v[1].y = t.v[0].y;
		if (i & 8)
			t.v[2].x = t.v[1].x;
		for (u32 k = 0; k < 3; k++)
		{
			t.v[k].x = t.v[k].x < 0 ? 0 : t.v[k].x > GX_SU_MAX ? GX_SU_MAX
			                                                   : t.v[k].x;
			t.v[k].y = t.v[k].y < 0 ? 0 : t.v[k].y > GX_SU_MAX ? GX_SU_MAX
			                                                   : t.v[k].y;
		}
		gx_prim a, b;
		bool da = gx_prim_setup(&R, &t, &a), db = su_setup(&t, &b);
		n += db;
		if (db)
		{
			bad += !da || memcmp(&a, &b, offsetof(gx_prim, st));
			continue;
		}
		if (!da)
			continue;
		drop++;
		for (s32 y = a.y0; y <= a.y1; y++)
			for (s32 x = a.x0; x <= a.x1; x++)
				bad += eval(&a, x, y).in;
	}
	CHECK(n > 20000);
	CHECK(drop > 1000);
	CHECK_EQ(bad, 0);
}

//texcoords next to 0 , and w of any sign (clipping off) : near gx_prim_setup's
static void t_neon_tc()
{
	gx_prim a, b;
	st(1, 0, 64);
	static const f32 z[] = { 0.0f, -0.0f, -4e-8f, -2e-7f, 2e-7f, -4.7e-7f, -1e-6f, 1e-6f, -0.25f };
	for (f32 s : z)
		for (f32 q : { 1.0f, 2.0f, -3.0f })
		{
			gx_tri t;
			for (u32 k = 0; k < 3; k++)
			{
				t.v[k] = V(k == 1 ? 200 : 0, k == 2 ? 200 : 0, 0, 1, 0);
				t.v[k].tex[0][0] = s;
				t.v[k].tex[0][1] = -s;
				t.v[k].tex[0][2] = q;
			}
			CHECK(gx_prim_setup(&R, &t, &a) && su_setup(&t, &b));
			px_out o = eval(&a, 20, 20), r = eval(&b, 20, 20);
			//(the units round apart past that)
			s32 e = fabsf(s) < 4e-7f ? 0 : 1;
			CHECK(abs(o.tc[0] - r.tc[0]) <= e && abs(o.tc[1] - r.tc[1]) <= e);
		}
	static const f32 w[][3] = { { -1, -2, -3 }, { -0.002f, 1, 2 }, { -0.5f, 1, 1 }, { 1, -0.01f, 1 }, { 3, 2, -0.1f }, { -1, -1, -1 }, { 1, 2, 3 } };
	for (auto& c : w)
	{
		gx_tri t;
		for (u32 k = 0; k < 3; k++)
		{
			t.v[k] = V(k == 1 ? 200 : 0, k == 2 ? 200 : 0, 0, c[k], 0);
			t.v[k].tex[0][0] = 0.1f + 0.3f * (f32)k;
			t.v[k].tex[0][1] = 0.9f - 0.2f * (f32)k;
			t.v[k].tex[0][2] = 1;
		}
		CHECK(gx_prim_setup(&R, &t, &a) && su_setup(&t, &b));
		for (s32 x : { 20, 60, 90 })
		{
			px_out o = eval(&a, x, x), r = eval(&b, x, x);
			for (u32 k = 0; k < 2; k++)
				if (abs(o.tc[k] - r.tc[k]) > 2 + abs(o.tc[k]) / 512)
				{
					printf("w %g %g %g , %d : %d , %d\n", c[0], c[1], c[2], x, o.tc[k], r.tc[k]);
					fails++;
				}
		}
	}
}
#endif

//su : setup_neon.h's
static void t_accuracy(bool su)
{
	st(2, 1, 256);
	u32 n = 0, bad = 0;
	for (u32 r = 0; r < 600; r++)
	{
		gx_tri t;
		f64 qz[3], qc[3], s0[3], q0[3], s1[3], q1[3];
		for (u32 k = 0; k < 3; k++)
		{
			t.v[k] = V(frnd(-20, 660), frnd(-20, 550), (f32)frnd(0, 16777215), (f32)frnd(0.5, 20), (f32)frnd(0, 255));
			t.v[k].tex[0][0] = (f32)frnd(-4, 4);
			t.v[k].tex[0][1] = (f32)frnd(-4, 4);
			t.v[k].tex[1][0] = (f32)frnd(-1, 1);
			t.v[k].tex[1][2] = (f32)frnd(0.5, 2);//tex : s / q , t / q
			const gx_svtx* v = &t.v[k];
			qz[k] = floor(v->z);
			qc[k] = floor(v->clr[0][0]);
			q0[k] = 1 / (f64)v->w;
			s0[k] = v->tex[0][0] * q0[k];
			q1[k] = v->tex[1][2] / (f64)v->w;
			s1[k] = v->tex[1][0] * q1[k];
		}
		gx_prim p;
#ifdef __ARM_NEON
		if (su ? !su_setup(&t, &p) : !gx_prim_setup(&R, &t, &p))
			continue;
#else
		if (!gx_prim_setup(&R, &t, &p))
			continue;
#endif
		for (u32 i = 0; i < 20; i++)
		{
			s32 x = p.x0 + (s32)(rnd() % (u32)(p.x1 - p.x0 + 1)), y = p.y0 + (s32)(rnd() % (u32)(p.y1 - p.y0 + 1));
			px_out o0 = eval(&p, x, y, 0), o1 = eval(&p, x, y, 1);
			if (!o0.in)
				continue;
			n++;
			f64 ez, ec, es, eq, es1, eq1;
			f64 z = plane(&t, qz, x, y, &ez), c = plane(&t, qc, x, y, &ec);
			f64 s = plane(&t, s0, x, y, &es), q = plane(&t, q0, x, y, &eq);
			f64 sb = plane(&t, s1, x, y, &es1), qb = plane(&t, q1, x, y, &eq1);
			z = z < 0 ? 0 : z > 16777215 ? 16777215
			                             : z;
			c = c < 0 ? 0 : c > 255 ? 255
			                        : c;
			const f64 k = 256 * 128;
			s = s / q * k;
			sb = sb / qb * k;
			es = (es / q + eq / q * fabs(s) / k) * k + fabs(s) / 262144 + 2;
			es1 = (es1 / qb + eq1 / qb * fabs(sb) / k) * k + fabs(sb) / 262144 + 2;
			//z , colors : floor 1 , a slope's cut 2^-15 8000 each , the pixel offsets' 1.25
			if (fabs((f64)o0.z - z) > ez + 3 || fabs((f64)o0.c - c) > ec + 3 || fabs((f64)o0.tc[0] - s) > es || fabs((f64)o1.tc[0] - sb) > es1)
			{
				if (bad++ < 3)
					printf("FAIL gx_setup accuracy %d : z %u/%f (%f) c %d/%f (%f) s %d/%f (%f) %d/%f (%f)\n", su, o0.z, z, ez, o0.c, c, ec,
					       o0.tc[0], s, es, o1.tc[0], sb, es1);
			}
		}
	}
	CHECK(n > 1000);
	CHECK_EQ(bad, 0);
}

static void t_projective()
{
	st(1, 0, 1024);
	u32 n = 0, bad = 0;
	for (u32 r = 0; r < 600; r++)
	{
		gx_tri t;
		f64 s[3], q[3];
		u32 mode = r % 3;
		for (u32 k = 0; k < 3; k++)
		{
			t.v[k] = V(frnd(0, 640), frnd(0, 528), (f32)k, 1, 0);
			q[k] = mode == 0 ? frnd(0.5, 2) : mode == 1 ? 0.1
			                                            : frnd(1e-3, 3e-3);
			s[k] = (mode == 0 ? frnd(50, 60) : mode == 1 ? frnd(0, 60)
			                                             : frnd(-60, 60)) *
			       1;
			t.v[k].tex[0][0] = (f32)s[k];
			t.v[k].tex[0][1] = (f32)(-s[k]);
			t.v[k].tex[0][2] = (f32)q[k];
			q[k] = t.v[k].tex[0][2];
			s[k] = t.v[k].tex[0][0] * q[k];
		}
		gx_prim p;
		if (!gx_prim_setup(&R, &t, &p))
			continue;
		for (u32 i = 0; i < 40; i++)
		{
			s32 x = p.x0 + (s32)(rnd() % (u32)(p.x1 - p.x0 + 1)), y = p.y0 + (s32)(rnd() % (u32)(p.y1 - p.y0 + 1));
			px_out o = eval(&p, x, y, 0);
			if (!o.in)
				continue;
			f64 es, eq, sv = plane(&t, s, x, y, &es), qv = plane(&t, q, x, y, &eq);
			const f64 k = 1024 * 128;
			f64 want = sv / qv * k;
			if (fabs(want) >= 16777215)
				continue;
			f64 e = (es / qv + eq / qv * fabs(want) / k) * k + fabs(want) / 262144 + 2;
			n++;
			if (fabs((f64)o.tc[0] - want) > e || fabs((f64)o.tc[1] + want) > e)
			{
				if (bad++ < 3)
					printf("FAIL gx_setup projective : mode %u px %d,%d s %d t %d want %.2f (%.2f)\n", mode, x, y, o.tc[0], o.tc[1], want, e);
			}
		}
	}
	CHECK(n > 5000);
	CHECK_EQ(bad, 0);
}

//1:1 texels from s texels on (256 a 1.0) , w 1 or (prj , not measured on a wii from 65536 up) w a bit off at one vertex
static void wr(f64 s, bool prj, gx_prim* p)
{
	gx_tri t;
	t.v[0] = V(0, 0, 0, 1, 0);
	t.v[1] = V(64, 0, 0, 1, 0);
	t.v[2] = V(0, 64, 0, prj ? 1.5f : 1, 0);
	for (u32 k = 0; k < 3; k++)
	{
		t.v[k].tex[0][0] = (f32)((s + (k == 1 ? 64 : 0)) / 256);
		t.v[k].tex[0][1] = (f32)(-s / 256);
	}
	CHECK(gx_prim_setup(&R, &t, p));
	CHECK_EQ(!(p->flags & GX_PF_TCA), prj);
}
static void t_wrap()
{
	st(1, 0, 256);
	for (u32 prj = 0; prj < 2; prj++)
	{
		gx_prim a, b;
		static const s32 c[] = { 1040, 5000, 65400, 65600, 100000, 130944, -1040, -5000, -65400, -65700, -100000, -131000 };
		for (u32 i = 0; i < sizeof(c) / 4; i++)
		{
			wr(c[i], prj, &a);
			bool h = abs(c[i]) >= 65536;
			for (s32 k = 0; k < 4; k++)
			{
				static const s32 px[4][2] = { { 0, 0 }, { 17, 3 }, { 5, 40 }, { 62, 0 } };
				px_out o = eval(&a, px[k][0], px[k][1]);
				//s at the pixel's center
				f64 q = 1 - (prj ? (px[k][1] + 0.5) / 64 / 3 : 0), x = px[k][0] + 0.5;
				f64 w = ((c[i] * q + x) / q) * 128 / (h ? 2 : 1);
				CHECK(fabs(o.tc[0] - w) <= (prj ? fabs(w) / 262144 + 3 : 2));
			}
			//3 steps of 2^18 : the same planes , a negative coordinate's an ulp off (8 units at 3 2^18)
			for (s32 j = -3; j <= 3 && !prj; j++)
			{
				wr(c[i] + j * 262144.0, prj, &b);
				CHECK_EQ(b.tk[0], a.tk[0]);
				CHECK_EQ(b.tk[1], a.tk[1]);
				for (s32 k = 0; k < 4; k++)
				{
					px_out o = eval(&a, 10 * k, 9), r = eval(&b, 10 * k, 9);
					CHECK(abs(o.tc[0] - r.tc[0]) <= 9 && abs(o.tc[1] - r.tc[1]) <= 9);
				}
			}
		}
	}
}

//the divide of a flat triangle , the rule as it reads (docs/hw/GX_RASTER.md)
static s64 fl(f64 v)
{
	return (s64)floor(v);
}
static s64 wrap(s64 v, u32 b)
{
	s64 m = (s64)1 << b;
	v = (v % m + m) % m;
	return v >= m / 2 ? v - m : v;
}
static u32 bits(s64 v)
{
	u32 n = 0;
	for (v = v < 0 ? ~v : v; v; v >>= 1)
		n++;
	return n;
}
//W : 24 bits of mantissa , in +-[0.5 , 1)
static s32 ref_tc(f64 s, f64 W, u32 n, u32* tk)
{
	const f64 one = 1 / 16777216.0;//a negative number is the ones' complement of its 24 bits
	s32 e;
	f64 m = frexp(s, &e);
	f64 c = s < 0 ? ldexp(m - one, e) : s, w = W < 0 ? W - one : W;
	s64 T = fabs(s) < ldexp(1, -21) ? 0 : wrap(fl(ldexp(c, 20)), 36), B = wrap(T * n, 38);
	s32 b = (s32)bits(B), K = b > 30 ? 44 - b : 14, hi = K + 2 < 15 ? K + 2 : 15;
	s64 S = (s64)floorl(ldexpl((long double)(B >> (20 - hi)) * (long double)fl(w * 33554432), K - hi - 25));
	*tk = (u32)(K == 7 ? 8 : K);
	s64 q = fl(w * 16777216) * 2, p = S * 2;
	u64 a = (u64)(q < 0 ? ~q : q);
	a = a ? a : 1;
	s32 E = (s32)bits((s64)a);
	u64 M = E > 21 ? a >> (E - 21) : a << (21 - E), R = gx_rcp_px((u32)M);
	s64 P = (p * (s64)R) >> 19;//a flat triangle : p 27 bits , R 22
	P = q < 0 ? ~P : P;
	s32 sh = (s32)*tk + E - 30;
	return (s32)wrap(sh < 0 ? (s64)((u64)P << -sh) : P >> sh, 25);
}
static void t_divide()
{
	//the reciprocal : floor(2^41 / m) or one less
	u32 low = 0, bad = 0;
	for (u32 m = 1 << 20; m < 1 << 21; m++)
	{
		u32 d = (u32)(((u64)1 << 41) / m) - gx_rcp_px(m);
		low += d == 1;
		bad += d > 1;
	}
	CHECK_EQ(low, 233669);
	CHECK_EQ(bad, 0);
	gx_prim p;
	for (u32 r = 0; r < 20000; r++)
	{
		static const u32 N[] = { 1, 2, 3, 17, 100, 256, 742, 1000, 1024, 65536 };
		u32 n = N[rnd() % 10];
		st(1, 0, n);
		//up to 2^19 texels , tiny ones , powers of 2
		f32 s = (f32)ldexp((rnd() & 3) ? frnd(0.5, 1) : 0.5, (s32)(rnd() % ((rnd() & 3) ? 20 : 44)) - ((rnd() & 3) ? 0 : 24)) / (f32)n, w = (f32)ldexp(frnd(0.5, 1), (s32)(rnd() % 20) - 10);
		s = (rnd() & 1) ? -s : s;
		f32 q = (rnd() & 1) ? 1 : (f32)ldexp(frnd(0.5, 1), (s32)(rnd() % 20) - 10);
		q = (rnd() & 7) ? q : -q;
		w = (rnd() & 7) ? w : 1;
		gx_tri t;
		for (u32 k = 0; k < 3; k++)
		{
			t.v[k] = V(k == 1 ? 8 : 0, k == 2 ? 8 : 0, 0, w, 0);
			t.v[k].tex[0][0] = s;
			t.v[k].tex[0][1] = -s;
			t.v[k].tex[0][2] = q;
		}
		CHECK(gx_prim_setup(&R, &t, &p));
		//the xf's 1/w , the clipper's product : 24 bits , cut
		f64 W = q == 1 ? xf_rcp(w) : xf_mul(xf_rcp(w), q);
		s32 e;
		W = frexp(W, &e);
		px_out o = eval(&p, 1, 1);
		u32 tk[2];
		s32 a = ref_tc(s, W, n, &tk[0]), b = ref_tc(-s, W, n, &tk[1]);
		if (p.flags & GX_PF_TC0)
			tk[0] = tk[1] = 0;
		if ((o.tc[0] != a || o.tc[1] != b || p.tk[0] != tk[0] || p.tk[1] != tk[1]) && bad++ < 3)
			printf("FAIL gx_setup divide : s %.9g n %u w %.9g q %.9g : %d %d (%u %u) want %d %d (%u %u)\n", s, n, w, q, o.tc[0], o.tc[1], p.tk[0], p.tk[1], a, b, tk[0], tk[1]);
	}
	CHECK_EQ(bad, 0);
	//K : a power of 2 starts a new one , the negative one (an ulp past it) too
	st(1, 0, 256);
	static const struct
	{
		f32 s;
		u32 k;
		s32 v;
	} kb[] = {
		{ 1024, 13, 1024 * 128 - 1 },
		{ -1024, 13, -1024 * 128 - 1 },
		{ 1023.9375f, 14, 1024 * 128 - 9 },
		{ 32768, 8, 32768 * 128 - 1 },
		{ 65535, 8, 65535 * 128 - 1 },
		{ 65536, 8, 32768 * 128 - 1 },//half
		{ -65536, 8, -32768 * 128 - 1 },
		{ 131072, 8, -65536 * 128 },//wrapped to -131072 , half
		{ 262144 + 5, 14, 5 * 128 - 1 },
	};
	for (u32 i = 0; i < sizeof(kb) / sizeof(kb[0]); i++)
	{
		gx_tri t;
		for (u32 k = 0; k < 3; k++)
		{
			t.v[k] = V(k == 1 ? 8 : 0, k == 2 ? 8 : 0, 0, 1, 0);
			t.v[k].tex[0][0] = kb[i].s / 256;
		}
		CHECK(gx_prim_setup(&R, &t, &p));
		CHECK_EQ(p.tk[0], kb[i].k);
		CHECK_EQ(eval(&p, 1, 1).tc[0], kb[i].v);
	}
}

static void t_limits()
{
	//su corner to corner , w ratio 1e6 , z out of range , texcoords huge and tiny
	const f64 hi = GX_SU_MAX / 12.0 - 342;
	st(1, 1, 65536);
	gx_tri t;
	t.v[0] = V(-342, -342, -5e8f, 1e-3f, 0);
	t.v[1] = V(hi, -342, 5e8f, 1e3f, 255);
	t.v[2] = V(-342, hi, 16777215, 1, 128);
	t.v[0].tex[0][0] = 1e30f;
	t.v[1].tex[0][0] = -1e-30f;
	t.v[2].tex[0][2] = 0;
	gx_prim p;
	CHECK(gx_prim_setup(&R, &t, &p));
	u32 bad = 0;
	for (s32 y = -1; y <= 528; y += 7)
		for (s32 x = -1; x <= 640; x += 7)
		{
			px_out o = eval(&p, x, y);
			bad += o.z > 0xFFFFFF || o.c < 0 || o.c > 255 || o.tc[0] < -(1 << 24) || o.tc[0] >= (1 << 24);
		}
	CHECK_EQ(bad, 0);
	//edges at the extremes stay exact (wrapping 32 bit evaluation == 64 bit)
	for (u32 r = 0; r < 2000; r++)
	{
		for (u32 k = 0; k < 3; k++)
			t.v[k] = V(frnd(-342, hi), frnd(-342, hi), 0, 1, 0);
		if (!gx_prim_setup(&R, &t, &p))
			continue;
		const gx_svtx* v = t.v;
		s64 a = (s64)(v[1].x - v[0].x) * (v[2].y - v[0].y) - (s64)(v[2].x - v[0].x) * (v[1].y - v[0].y);
		s32 x = p.x0 - 1 + (s32)(rnd() % (u32)(p.x1 - p.x0 + 3)), y = p.y0 - 1 + (s32)(rnd() % (u32)(p.y1 - p.y0 + 3));
		s32 e[3];
		gx_px_edges(&p, x, y, e);
		s64 sum = (s64)e[0] + e[1] + e[2];
		CHECK_EQ(sum, a < 0 ? -a : a);
	}
}

static u32 fogreg(f32 f)
{
	u32 b;
	memcpy(&b, &f, 4);
	return (b >> 12 & 0x7FFFF) | (b >> 31) << 19;
}

static void t_fog()
{
	gx_snap s;
	memset(&s, 0, sizeof(s));
	gx_fog f;
	//ortho , a 1 , c 0 : f = z / 2^24
	//linear 128 , exp 255 - 255 / 16 , exp2 255 - 255 / 4 , the backward ones start at 1023 / 2048 ; + F >> 7
	const u32 want[8] = { 0, 129, 129, 129, 241, 193, 15, 63 };
	for (u32 ty = 1; ty < 8; ty++)
	{
		s.bp[BP_FOG0] = fogreg(1.0f);
		s.bp[BP_FOG0 + 3] = 1 << 20 | ty << 21;
		gx_fog_setup(&f, &s);
		CHECK_EQ(gx_fog_factor(&f, 0, 0, 0x800000), want[ty]);
	}
	//the wii's
	for (u32 i = 0; i < sizeof(gxt_fogs) / sizeof(gxt_fogs[0]) + sizeof(gxt_fogs2) / sizeof(gxt_fogs2[0]); i++)
	{
		const u32 n1 = sizeof(gxt_fogs) / sizeof(gxt_fogs[0]);
		const gxt_fog* v = i < n1 ? &gxt_fogs[i] : &gxt_fogs2[i - n1];
		const u32 r[4] = { v->a, v->b, v->sh, v->c };
		memcpy(&s.bp[BP_FOG0], r, sizeof(r));
		s.bp[BP_FOG_RANGE] = v->range;
		memcpy(&s.bp[BP_FOG_RANGE_K], v->k, sizeof(v->k));
		gx_fog_setup(&f, &s);
		for (s32 x = v->x; x < v->x + 2; x++)
			CHECK_EQ((255 * gx_fog_factor(&f, x, 342, v->z) + 128) >> 8, v->red);
	}
	s.bp[BP_FOG_RANGE] = 0;
	//den 0 : a 2^127 , by a's sign after c
	s.bp[BP_FOG0] = fogreg(1.0f);
	s.bp[BP_FOG0 + 1] = 0x1234;
	s.bp[BP_FOG0 + 2] = 0;
	s.bp[BP_FOG0 + 3] = fogreg(900.0f) | 2 << 21;
	gx_fog_setup(&f, &s);
	CHECK_EQ(gx_fog_factor(&f, 0, 0, 0x1234), 256);
	s.bp[BP_FOG0] = fogreg(-1.0f);
	gx_fog_setup(&f, &s);
	CHECK_EQ(gx_fog_factor(&f, 0, 0, 0x1234), 0);
	//a quad's z : the center w/ all 4 , else one of the covered pixels ; + 1/2
	const s64 o4[4] = { -3 * 32768, -32768, 32768, 3 * 32768 };
	u32 zf[6];
	gx_fz_set(zf, (s64)100 << 15 | 0x4000, o4);
	const u32 wz[16] = { 98, 98, 100, 98, 102, 98, 100, 98, 104, 98, 100, 100, 102, 102, 104, 101 };
	for (u32 m = 1; m < 16; m++)
		CHECK_EQ(gx_fog_z(zf, m), wz[m]);
	CHECK_EQ(zf[GX_FZ_FLOOR], 100);
	gx_fz_set(zf, -5 * 32768, o4);
	CHECK_EQ(gx_fog_z(zf, 1), 0);
	gx_fz_set(zf, (s64)0x1000001 << 15, o4);
	CHECK_EQ(gx_fog_z(zf, 15), 0xFFFFFF);
	//perspective vs f64 , random parameters . 12 bit cuts of a , the reciprocal , the product and c : up to about
	//4 / 4096 of ze each way , * 8 ln 2 by the curves , and 2 more steps from f's and F's own cuts
	u32 bad = 0;
	for (u32 r = 0; r < 20000; r++)
	{
		f32 a = (f32)frnd(0.01, 2), c = (f32)frnd(-1, 1);
		u32 bm = 0x400000 + (rnd() & 0x3FFFFF), bs = rnd() % 4, z = rnd() & 0xFFFFFF, ty = 2 + rnd() % 6;
		ty = ty == 3 ? 2 : ty;
		s.bp[BP_FOG0] = fogreg(a);
		s.bp[BP_FOG0 + 1] = bm;
		s.bp[BP_FOG0 + 2] = bs;
		s.bp[BP_FOG0 + 3] = fogreg(c) | ty << 21;
		gx_fog_setup(&f, &s);
		s32 den = (s32)((bm - (z >> bs)) & 0xFFFFFF);
		f64 af, cf;
		u32 ab = s.bp[BP_FOG0] << 12, cb = (s.bp[BP_FOG0 + 3] & 0x7FFFF) << 12;
		f32 t32;
		memcpy(&t32, &ab, 4);
		af = t32;
		memcpy(&t32, &cb, 4);
		cf = c < 0 ? -(f64)t32 : (f64)t32;
		f64 ze = den > 0 ? af * 16777216.0 / den : 1e30;
		f64 fv = ze - cf;
		fv = fv < 0 ? 0 : fv > 1 ? 1
		                         : fv;
		f64 g = ty == 2 ? fv : ty == 4     ? 1 - pow(2, -8 * fv)
		                       : ty == 5   ? 1 - pow(2, -8 * fv * fv)
		                         : ty == 6 ? pow(2, -8 * (1 - fv))
		                                   : pow(2, -8 * (1 - fv) * (1 - fv));
		f64 e = fabs((f64)gx_fog_factor(&f, 0, 0, z) - g * 256);
		f64 lim = 2 + (ty == 2 ? 1 : 5.6) * 256 * 4 / 4096 * (ze < 2 ? ze + 1 : 3);
		if (e > lim)
		{
			if (bad++ < 3)
				printf("FAIL gx_setup fog : type %u a %g c %g z %06X : %u vs %f\n", ty, af, cf, z, gx_fog_factor(&f, 0, 0, z), g * 256);
		}
	}
	CHECK_EQ(bad, 0);
}

#define T_BITS 0x814EFE12C7F40AFCull
//every bit of 200000 random triangles' setup : the hash is of the plain integer code , before any host simd
static u32 rs_;
static u32 rn(u32 n)
{
	rs_ = rs_ * 1664525 + 1013904223;
	return (u32)(((u64)rs_ * n) >> 32);
}
static f32 rf(f32 lo, f32 hi)
{
	return lo + (hi - lo) * (f32)rn(1 << 24) / 16777216.0f;
}
static void t_bits()
{
	u64 h = 0xCBF29CE484222325ull;
	u32 drawn = 0;
	rs_ = 1;
	for (u32 n = 0; n < 200000; n++)
	{
		if (n % 64 == 0)
		{
			u32 nt = rn(9), nc = rn(3), sc = rn(3) ? 1024 : 65536;
			st(nt, nc, 1 + rn(sc));
		}
		gx_tri t;
		gx_prim p;
		memset(&t, 0, sizeof(t));
		u32 sz = 1 + rn(rn(4) ? 600 : 16000), m = rn(32);
		s32 bx = 342 * 12 + (s32)rn(7000), by = 342 * 12 + (s32)rn(5500);
		for (u32 k = 0; k < 3; k++)
		{
			gx_svtx* v = &t.v[k];
			s32 x = bx + (s32)rn(sz) - (s32)(sz / 2), y = by + (s32)rn(sz) - (s32)(sz / 2);
			v->x = x < 0 ? 0 : x > GX_SU_MAX ? GX_SU_MAX
			                                 : x;
			v->y = y < 0 ? 0 : y > GX_SU_MAX ? GX_SU_MAX
			                                 : y;
			v->z = m & 1 && k ? t.v[0].z : rf(-1e5f, 17e6f);
			v->w = m & 2 ? 1 : rf(0.01f, rn(2) ? 4 : 4000.0f);
			for (u32 c = 0; c < 8; c++)
				v->clr[c >> 2][c & 3] = (c & 3) == 3 && m & 4 ? 255 : rf(-20, 280);
			for (u32 i = 0; i < 8; i++)
			{
				f32 r = rn(4) ? 4 : 5000.0f;
				v->tex[i][0] = m & 8 && i & 1 ? 0 : rf(-r, r);
				v->tex[i][1] = m & 8 && i & 1 ? 0 : rf(-r, r);
				v->tex[i][2] = m & 16 ? 1 : rf(-0.1f, 3);
			}
		}
		if (rn(100) == 0)
		{
			static const u32 odd[6] = { 0x7FC00000, 0x7F800000, 0xFF800000, 0x00000001, 0x80000000, 0x4F800000 };
			for (u32 k = 0; k < 6; k++)
				memcpy(&t.v[k % 3].clr[k & 1][k >> 1], &odd[k], 4);
			memcpy(&t.v[1].z, &odd[rn(6)], 4);
			memcpy(&t.v[2].tex[0][0], &odd[rn(6)], 4);
		}
		if (!gx_prim_setup(&R, &t, &p))
			continue;
		drawn++;
		u32 w[GX_PRIM_WORDS];
		memcpy(w, &p, sizeof(w));
		for (u32 i = 0; i < GX_PRIM_WORDS; i++)
			h = (h ^ w[i]) * 0x100000001B3ull;
	}
	CHECK(drawn > 100000);
	if (h != T_BITS)
	{
		fails++;
		printf("FAIL setup bits : %08X%08X , %u drawn\n", (u32)(h >> 32), (u32)h, drawn);
	}
}

static int gx_setup_tests()
{
	fails = 0;
	t_bins();
	t_exact();
	t_accuracy(false);
#ifdef __ARM_NEON
	t_neon_edges();
	t_neon_tc();
	t_accuracy(true);
#endif
	t_projective();
	t_wrap();
	t_divide();
	t_limits();
	t_bits();
	t_fog();
	return fails;
}
UNIT_TEST(gx_setup, gx_setup_tests);
