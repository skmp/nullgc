//triangle setup unit : gx_prim_setup (setup.h has the formulas) in port sized products , what it takes to move the setup
//from the arm into the fpga . not part of the v0.1 command stream (the arm sends prim records , COMMANDS.md 5.4) , the
//fuzz (gx_model --fuzz) holds it to gx_prim_setup's bits , gx_model --mults prints its products
//
//number formats : floats are taken apart once , 24 bit mantissas from there . products by n (a BP_TC_SCALE size , 17 bits
//unsigned) are 25x17 , the spec's wraps just drop bits
#include "mdl.h"
#include "gc/gx/setup/rcp.h"
#include "gc/gx/xf/xf_fp.h"

static INLINE u32 bits64(u64 v)
{
	return v ? 64 - (u32)__builtin_clzll(v) : 0;
}

static INLINE s64 shr(s64 v, s32 n)
{
	return n >= 0 ? v >> n : (s64)((u64)v << -n);
}

//m 2^e , m 24 bits (0 : 0 , nan)
struct su_f
{
	bool s;
	u32 m;
	s32 e;
};
static su_f fdec(f32 v)
{
	u32 b;
	memcpy(&b, &v, 4);
	u32 x = b >> 23 & 0xFF;
	if (!x || (x == 255 && b << 9))
		return { false, 0, (s32)x - 150 };
	return { (b >> 31) != 0, (b & 0x7FFFFF) | 0x800000, (s32)x - 150 };
}

//1/a , a 25 bits : the table (64x14 , the slope is the difference of two entries , 16384 after the last , 9x8) , a newton step
//on the residual : d = floor((2^39 - 1 - a g) / 2^sh) is small (14 bits signed , the setup's 15) , so only bits sh .. 27 of a g
//count (25x15) and g (2^(39 - sh) + d) is a shift and a 15x15 . sh 14 : the xf's , 13 : the setup's
static u32 rcp(u32 u, u32 a, u32 sh)
{
	u32 f = (a >> 10) - 16384, i = f >> 8, b = gx_rcp_tab[i][0], s = b - (i < 63 ? gx_rcp_tab[i + 1][0] : 16384);
	u32 g = (b * 256u - (u32)mul(u, s, -9, f & 255, -8)) >> 8;
	s32 d = cuts((s32) ~(u32)mul(u, a, -25, g, -15), 28) >> sh;
	return (g << (23 - sh)) + (u32)(s32)(mul(u, d, sh == 14 ? 14 : 15, g, -15) >> 16);
}

u32 mdl_rcp25(u32 a, bool su)
{
	return rcp(MU_SU, a, su ? 13 : 14);
}

//the xf's 1/w and product on floats (xf_fp.h)
static f32 fput(bool s, s32 e, u32 m)
{
	u32 b = (u32)s << 31 | (u32)e << 23 | (m & 0x7FFFFF);
	f32 v;
	memcpy(&v, &b, 4);
	return v;
}
static f32 fnan()
{
	return fput(false, 255, 0x400000);
}
static f32 f_rcp(u32 u, f32 w)
{
	u32 b;
	memcpy(&b, &w, 4);
	bool s = b >> 31;
	u32 e = b >> 23 & 0xFF, m = b & 0x7FFFFF;
	if (e == 255 && m)
		return fnan();
	if (!e)
		return fput(s, 255, 0);
	if (e > 252)
		return fput(s, 0, 0);
	return fput(s, 253 - (s32)e, rcp(u, (m | 0x800000) << 1, 14));
}
static f32 f_mul(u32 u, f32 a, f32 b)
{
	u32 x, y;
	memcpy(&x, &a, 4);
	memcpy(&y, &b, 4);
	//nan , inf , 0 , denormals : the reference's (not a datapath)
	if ((x >> 23 & 0xFF) % 255 == 0 || (y >> 23 & 0xFF) % 255 == 0)
		return xf_mul(a, b);
	su_f f = fdec(a), g = fdec(b);
	u64 p = (u64)mul(u, f.m, -24, g.m, -24);
	u32 h = (u32)(p >> 47);
	s32 e = f.e + g.e + 23 + 150 + (s32)h;
	if (e <= 0 || e >= 255)
		return fput(f.s != g.s, e <= 0 ? 0 : 255, 0);
	return fput(f.s != g.s, e, (u32)(p >> (23 + h)));
}

struct su_t
{
	s32 x0, y0, ex;
	s64 w[4];//25 bits signed , 26 for lines
	s32 qx, qy;
};

//slopes : d 27 bits , four products , sums of ws bits . n fraction bits under 2^-15 : 16 for the colors
static void slopes(const su_t* t, u32 u, const s32 q[3], s32 wd, u32 ws, s32 n, s64* sx, s64* sy)
{
	s64 d1 = (s64)q[1] - q[0], d2 = (s64)q[2] - q[0];
	*sx = shr(mdl_sx((u64)(mul(u, d1, wd, t->w[0], 26) + mul(u, d2, wd, t->w[1], 26)), ws), t->ex - 5 - n);
	*sy = shr(mdl_sx((u64)(mul(u, d1, wd, t->w[2], 26) + mul(u, d2, wd, t->w[3], 26)), ws), t->ex - 5 - n);
}
//a constant : the plane from v0 to the first quad's anchor (cx , cy : 16 bits) , less the bits the floor to 2^-1 at v0 drops
//(the low 14 of Sx x0 + Sy y0 + r)
static u64 konst(const su_t* t, u32 u, s32 q0, u64 sx, u64 sy, u64 r, bool tc, u32 w)
{
	s32 cx = (tc ? 12 * (t->qx & ~1) + 6 : 12 * (t->qx | 1)) - t->x0, cy = (tc ? 12 * (t->qy & ~1) + 6 : 12 * (t->qy | 1)) - t->y0;
	u32 lo = (u32)mul(u, sx & 0x3FFF, -14, t->x0 & 0x3FFF, -14) + (u32)mul(u, sy & 0x3FFF, -14, t->y0 & 0x3FFF, -14) + (u32)r;
	u64 c = w <= 32 ? (u64)mul(u, sx & 0xFFFF, -16, cx, 16) + ((u64)mul(u, (s16)(sx >> 16), 16, cx, 16) << 16) + (u64)mul(u, sy & 0xFFFF, -16, cy, 16) + ((u64)mul(u, (s16)(sy >> 16), 16, cy, 16) << 16)
	                : mulw(u, sx, w, cx, 16) + mulw(u, sy, w, cy, 16);
	return ((u64)(s64)q0 << 15) + c - r - ((0 - lo) & 0x3FFF);
}

static void put64(u32 o[2], u64 v)
{
	o[0] = (u32)v;
	o[1] = (u32)(v >> 32);
}
static void plane(const su_t* t, u32 u, const s32 q[3], bool tc, gx_pl* o)
{
	s64 sx, sy;
	u32 w = tc ? MDL_TW : MDL_ZW;
	slopes(t, u, q, tc ? 27 : 25, tc ? 51 : 50, 0, &sx, &sy);
	//texcoords : the whole slopes , the uncovered pixels' offsets need them
	put64(o->k, (u64)mdl_sx(konst(t, u, q[0], (u64)sx, (u64)sy, 0, tc, w), w));
	put64(o->sx, (u64)(tc ? sx : mdl_sx((u64)sx, w)));
	put64(o->sy, (u64)(tc ? sy : mdl_sx((u64)sy, w)));
}
static void plane_c(const su_t* t, const s32 q[3], gx_plc* o)
{
	s64 fx, fy;
	slopes(t, MU_SU_C, q, 9, 34, 16, &fx, &fy);
	s64 r = (mul(MU_SU_C, fx & 0xFFFF, -16, t->x0, 16) + mul(MU_SU_C, fy & 0xFFFF, -16, t->y0, 16) + 0xFFFF) >> 16;
	o->sx = cuts((s32)(fx >> 16), MDL_CW);
	o->sy = cuts((s32)(fy >> 16), MDL_CW);
	o->k = cuts((s32)konst(t, MU_SU_C, q[0], (u64)(s64)o->sx, (u64)(s64)o->sy, (u64)r, false, MDL_CW), MDL_CW);
}

//one component of a texcoord : s n (25x17) , wrapped to 38 bits as T n of setup.h is , w : 1/w q , 25 bits and a sign ->
//the plane integers (27x26) , returns K'
static u32 tc_st(const f32 v[3], const s32 w[3], u32 n, s32 o[3])
{
	const u32 u = MU_SU_T;
	s64 b[3];
	u64 m = 0;
	for (u32 i = 0; i < 3; i++)
	{
		su_f s = fdec(v[i]);
		s32 k = s.e + 20;
		b[i] = 0;
		if (s.m && k >= -24 && k < 36)
		{
			s32 a = s.s ? ~(s32)s.m : (s32)s.m;
			//left shifts : T's wrap to 36 bits comes first
			a = k < 0 ? a >> -k : (s32)mdl_sx((u64)(s64)a, k > 11 ? (u32)(36 - k) : 25);
			b[i] = mdl_sx((u64)mul(u, a, 25, n, -17) << (k > 0 ? k : 0), 38);
		}
		m |= (u64)(b[i] < 0 ? ~b[i] : b[i]);
	}
	s32 l = (s32)bits64(m), k = l > 30 ? 44 - l : 14, hi = k + 2 < 15 ? k + 2 : 15;
	for (u32 i = 0; i < 3; i++)
		o[i] = (s32)(mul(u, b[i] >> (20 - hi), 27, w[i], 26) >> (25 + hi - k));
	return (u32)(k + (k == 7));
}

//texcoord i : iw : 1/w of the vertices (the xf has them already , the window transform's)
static void su_tc(const gx_rs* rs, const gx_tri* t, const su_t* su, const f32 iw[3], u32 i, gx_prim* p)
{
	const gx_svtx* v = t->v;
	const u32 u = MU_SU_T;
	su_f f[3];
	s32 m = -1000, q[3], w[3], o[2][3];
	for (u32 k = 0; k < 3; k++)
	{
		f32 c = v[k].tex[i][2];
		f[k] = fdec(c == 1.0f ? iw[k] : f_mul(u, iw[k], c));
		m = f[k].m && f[k].e > m ? f[k].e : m;
	}
	for (u32 k = 0; k < 3; k++)
	{
		s32 d = f[k].m && m - f[k].e < 31 ? m - f[k].e : 31;
		s32 a = (s32)(f[k].m << 1);
		w[k] = (f[k].s ? ~a - 1 : a) >> d;
		q[k] = w[k] >> 1;
	}
	bool z = true;
	for (u32 j = 0; j < 2; j++)
	{
		f32 st[3] = { v[0].tex[i][j], v[1].tex[i][j], v[2].tex[i][j] };
		p->tk[j] |= tc_st(st, w, rs->tcs[i][j], o[j]) << (i * 4);
		z = z && !o[j][0] && !o[j][1] && !o[j][2];
	}
	bool c = q[0] == q[1] && q[0] == q[2] && q[0] >= 0;
	if (c && z)
	{
		p->flags |= GX_PF_TC0 << i;
		p->tk[0] &= ~(15u << (i * 4));
		p->tk[1] &= ~(15u << (i * 4));
		return;
	}
	if (c && q[0] >> 3 == 0x1FFFFF)
		p->flags |= GX_PF_TCA << i;
	else
		plane(su, u, q, true, &p->t[i][2]);
	plane(su, u, o[0], true, &p->t[i][0]);
	plane(su, u, o[1], true, &p->t[i][1]);
}

static INLINE s32 qint(f32 v, s32 m)
{
	return v >= (f32)m ? m : v > 0 ? (s32)v
	                               : 0;
}

//v / 12 : a third (a constant) and 2 bits
static INLINE s32 fdiv12(s32 v)
{
	return (s32)((u32)(v + 12 * 1024) / 12) - 1024;
}

//the scissor limit (gx_su_lost) : 14 bit clamped coords , a 3 entry sort , 2 products (an 18x18 block , only for a
//triangle over row 1364)
static bool su_lost(const gx_rs* rs, const s32 x[3], const s32 y[3])
{
	s32 cx[3], cy[3], mx = 0, my = 0;
	for (u32 k = 0; k < 3; k++)
	{
		cx[k] = mdl_clampi(x[k], 0, GX_SU_MAX);
		cy[k] = mdl_clampi(y[k], 0, GX_SU_MAX);
		mx = cx[k] > mx ? cx[k] : mx;
		my = cy[k] > my ? cy[k] : my;
	}
	const s32 e = GX_SC_LIM * GX_SU_ONE + GX_SU_HALF;
	if (rs->by0 > GX_SC_LIM || rs->by1 < GX_SC_LIM || my < e || (rs->bx0 <= GX_SC_LIM && rs->bx1 >= GX_SC_LIM && mx >= e))
		return false;
	u32 l = 0, m = 1, r = 2, t;
	if (cx[m] < cx[l])
		t = l, l = m, m = t;
	if (cx[r] < cx[m] || (cx[r] == cx[m] && r < m))
		t = m, m = r, r = t;
	if (cx[m] < cx[l] || (cx[m] == cx[l] && m < l))
		t = l, l = m, m = t;
	return mul(MU_SU, cy[r] - cy[l], 15, cx[m] - cx[l], 15) > mul(MU_SU, cx[r] - cx[l], 15, cy[m] - cy[l], 15);
}

bool mdl_su_prim(const gx_rs* rs, const gx_tri* t, gx_prim* p)
{
	const gx_svtx* v = t->v;
	const u32 u = MU_SU;
	memset(p, 0, sizeof(*p));
	s32 x[3] = { v[0].x, v[1].x, v[2].x }, y[3] = { v[0].y, v[1].y, v[2].y };
	s32 area = cuts((s32)(mul(u, x[1] - x[0], 16, y[2] - y[0], 16) - mul(u, x[2] - x[0], 16, y[1] - y[0], 16)), 29);
	if (!area || su_lost(rs, x, y))
		return false;
	s32 x0 = x[0], x1 = x[0], y0 = y[0], y1 = y[0];
	for (u32 k = 1; k < 3; k++)
	{
		x0 = x[k] < x0 ? x[k] : x0;
		x1 = x[k] > x1 ? x[k] : x1;
		y0 = y[k] < y0 ? y[k] : y0;
		y1 = y[k] > y1 ? y[k] : y1;
	}
	x0 = fdiv12(x0 + 5) - rs->ofs_x;
	x1 = fdiv12(x1 - 6) - rs->ofs_x;
	y0 = fdiv12(y0 + 5) - rs->ofs_y;
	y1 = fdiv12(y1 - 6) - rs->ofs_y;
	//multisampling : 1 px wider (the samples reach 1/4 px past a pixel)
	if (rs->aa)
	{
		x0--, y0--;
		x1++, y1++;
	}
	p->x0 = x0 > rs->sc_x0 ? x0 : rs->sc_x0;
	p->y0 = y0 > rs->sc_y0 ? y0 : rs->sc_y0;
	p->x1 = x1 < rs->sc_x1 ? x1 : rs->sc_x1;
	p->y1 = y1 < rs->sc_y1 ? y1 : rs->sc_y1;
	if (p->x0 > p->x1 || p->y0 > p->y1)
		return false;
	//1/area and the weights
	su_t su;
	u32 a = (u32)(area < 0 ? -area : area);
	su.x0 = x[0];
	su.y0 = y[0];
	su.ex = (s32)bits64(a) - 1;
	s64 m = rcp(u, su.ex > 24 ? a >> (su.ex - 24) : a << (24 - su.ex), 13);
	m = area < 0 ? -m : m;
	su.w[0] = mul(u, y[2] - y[0], 16, m, 26) >> 15;
	su.w[1] = mul(u, y[0] - y[1], 16, m, 26) >> 15;
	su.w[2] = mul(u, x[0] - x[2], 16, m, 26) >> 15;
	su.w[3] = mul(u, x[1] - x[0], 16, m, 26) >> 15;
	su.qx = (p->x0 & ~1) + rs->ofs_x;
	su.qy = (p->y0 & ~1) + rs->ofs_y;
	//edges : v1 , v2 swapped when the area is negative . the three add up to |area|
	s32 rx = (p->x0 + rs->ofs_x) * GX_SU_ONE + GX_SU_HALF, ry = (p->y0 + rs->ofs_y) * GX_SU_ONE + GX_SU_HALF;
	for (u32 k = 0; k < 3; k++)
	{
		static const u8 next[2][3] = { { 1, 2, 0 }, { 2, 0, 1 } };
		//edge k goes from the vertex after k to the one before it
		u32 b = k && area < 0 ? 3 - k : k, i = next[area < 0][b], j = next[area > 0][b];
		s32 dx = x[j] - x[i], dy = y[j] - y[i];
		p->e[k] = k < 2 ? (s32)(mul(u, dx, 16, ry - y[i], 16) - mul(u, dy, 16, rx - x[i], 16)) : (s32)(a - (u32)p->e[0] - (u32)p->e[1]);
		p->dx[k] = -dy * GX_SU_ONE;
		p->dy[k] = dx * GX_SU_ONE;
		p->bias |= (u32) !(dy < 0 || (dy == 0 && dx > 0)) << k;
	}
	p->flags = rs->ntex | rs->ncol << GX_PF_NCOL_SH;
	s32 q[3];
	for (u32 k = 0; k < 3; k++)
		q[k] = qint(v[k].z, 0xFFFFFF);
	plane(&su, u, q, false, &p->z);
	for (u32 c = 0; c < rs->ncol; c++)
		for (u32 j = 0; j < 4; j++)
		{
			for (u32 k = 0; k < 3; k++)
				q[k] = qint(v[k].clr[c][j], 255);
			plane_c(&su, q, &p->c[c][j]);
		}
	if (!rs->ntex)
		return true;
	f32 iw[3];
	for (u32 k = 0; k < 3; k++)
		iw[k] = f_rcp(MU_SU_T, v[k].w);
	for (u32 i = 0; i < rs->ntex; i++)
		su_tc(rs, t, &su, iw, i, p);
	return true;
}
