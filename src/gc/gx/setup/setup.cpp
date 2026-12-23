//triangle setup , tile binning , the per pixel fixed point model (the spec is in setup.h)
#include "setup.h"
#include "fog.h"
#include "gc/gx/gx_regs.h"
#include "gc/gx/gx_efb.h"
#include "gc/gx/xf/xf_fp.h"
#include <stddef.h>
#ifdef __ARM_NEON
#include <arm_neon.h>
#endif

static_assert(offsetof(gx_prim, z) == GX_PRIM_W_Z * 4 && offsetof(gx_prim, c) == GX_PRIM_W_C * 4 && offsetof(gx_prim, tk) == GX_PRIM_W_TK * 4 && offsetof(gx_prim, t) == GX_PRIM_W_T * 4 && GX_PRIM_WORDS == 192, "gx_prim layout (common.wgsl)");

//rcp.h , fitted to a wii's 1/w and 1/area (253440 probes , entry 26's slope can be 255 or 256)
const u16 gx_rcp_tab[64][2] = {
	{ 32766, 504 },
	{ 32262, 488 },
	{ 31774, 475 },
	{ 31299, 460 },
	{ 30839, 447 },
	{ 30392, 434 },
	{ 29958, 422 },
	{ 29536, 410 },
	{ 29126, 398 },
	{ 28728, 390 },
	{ 28338, 377 },
	{ 27961, 368 },
	{ 27593, 358 },
	{ 27235, 350 },
	{ 26885, 340 },
	{ 26545, 332 },
	{ 26213, 324 },
	{ 25889, 314 },
	{ 25575, 310 },
	{ 25265, 300 },
	{ 24965, 293 },
	{ 24672, 288 },
	{ 24384, 280 },
	{ 24104, 273 },
	{ 23831, 269 },
	{ 23562, 262 },
	{ 23300, 256 },
	{ 23044, 250 },
	{ 22794, 245 },
	{ 22549, 239 },
	{ 22310, 236 },
	{ 22074, 230 },
	{ 21844, 224 },
	{ 21620, 221 },
	{ 21399, 216 },
	{ 21183, 212 },
	{ 20971, 209 },
	{ 20762, 202 },
	{ 20560, 200 },
	{ 20360, 196 },
	{ 20164, 192 },
	{ 19972, 188 },
	{ 19784, 185 },
	{ 19599, 181 },
	{ 19418, 179 },
	{ 19239, 175 },
	{ 19064, 172 },
	{ 18892, 168 },
	{ 18724, 167 },
	{ 18557, 162 },
	{ 18395, 159 },
	{ 18236, 159 },
	{ 18077, 153 },
	{ 17924, 152 },
	{ 17772, 150 },
	{ 17622, 146 },
	{ 17476, 145 },
	{ 17331, 143 },
	{ 17188, 139 },
	{ 17049, 137 },
	{ 16912, 136 },
	{ 16776, 132 },
	{ 16644, 132 },
	{ 16512, 128 },
};

//the texcoord divide's (every one of the 2^20 mantissas measured)
const u16 gx_rcp_px_tab[32][2] = {
	{ 8190, 248 },
	{ 7942, 233 },
	{ 7709, 221 },
	{ 7488, 208 },
	{ 7280, 196 },
	{ 7084, 187 },
	{ 6897, 177 },
	{ 6720, 168 },
	{ 6552, 160 },
	{ 6392, 152 },
	{ 6240, 144 },
	{ 6096, 140 },
	{ 5956, 132 },
	{ 5824, 128 },
	{ 5697, 121 },
	{ 5576, 116 },
	{ 5460, 112 },
	{ 5348, 107 },
	{ 5241, 101 },
	{ 5140, 100 },
	{ 5040, 95 },
	{ 4945, 92 },
	{ 4853, 88 },
	{ 4765, 85 },
	{ 4680, 81 },
	{ 4599, 80 },
	{ 4519, 77 },
	{ 4442, 74 },
	{ 4368, 72 },
	{ 4296, 68 },
	{ 4228, 68 },
	{ 4160, 64 },
};

void gx_rs_setup(gx_rs* rs, const gx_snap* st)
{
	const u32* bp = st->bp;
	rs->ofs_x = (s32)(bp[BP_SCISSOR_OFS] & 0x3FF) * 2;
	rs->ofs_y = (s32)((bp[BP_SCISSOR_OFS] >> 10) & 0x3FF) * 2;
	rs->sc_y0 = (s32)(bp[BP_SCISSOR_TL] & 0x7FF) - rs->ofs_y;
	rs->sc_x0 = (s32)((bp[BP_SCISSOR_TL] >> 12) & 0x7FF) - rs->ofs_x;
	rs->sc_y1 = (s32)(bp[BP_SCISSOR_BR] & 0x7FF) - rs->ofs_y;
	rs->sc_x1 = (s32)((bp[BP_SCISSOR_BR] >> 12) & 0x7FF) - rs->ofs_x;
	rs->by0 = (s32)(bp[BP_SCISSOR_TL] & 0x7FF);
	rs->bx0 = (s32)((bp[BP_SCISSOR_TL] >> 12) & 0x7FF);
	rs->by1 = (s32)(bp[BP_SCISSOR_BR] & 0x7FF);
	rs->bx1 = (s32)((bp[BP_SCISSOR_BR] >> 12) & 0x7FF);
	if (rs->sc_x0 < 0)
		rs->sc_x0 = 0;
	if (rs->sc_y0 < 0)
		rs->sc_y0 = 0;
	if (rs->sc_x1 > GX_EFB_W - 1)
		rs->sc_x1 = GX_EFB_W - 1;
	if (rs->sc_y1 > GX_EFB_H - 1)
		rs->sc_y1 = GX_EFB_H - 1;
	//rgb565_z16 : 264 lines (gx_efb.h) , w/ multisampling (BP_GENMODE bit 9) the samples reach 1/4 px past the pixel
	bool z16 = (bp[BP_PE_CTRL] & 7) == 2;
	if (z16 && rs->sc_y1 > GX_F2_H - 1)
		rs->sc_y1 = GX_F2_H - 1;
	rs->aa = z16 && ((bp[BP_GENMODE] >> 9) & 1);
	rs->ntex = bp[BP_GENMODE] & 15;
	if (rs->ntex > 8)
		rs->ntex = 8;
	rs->ncol = (bp[BP_GENMODE] >> 4) & 7;
	if (rs->ncol > 2)
		rs->ncol = 2;
	for (u32 i = 0; i < 8; i++)
	{
		rs->tcs[i][0] = (bp[BP_TC_SCALE + i * 2] & 0xFFFF) + 1;
		rs->tcs[i][1] = (bp[BP_TC_SCALE + i * 2 + 1] & 0xFFFF) + 1;
	}
}

//v >> n , floor , n < 0 : v << -n
static INLINE s64 shr(s64 v, s32 n)
{
	return n >= 0 ? v >> n : (s64)((u64)v << -n);
}

//floor(v / 12) , v >= -12 * 1024
static INLINE s32 fdiv12(s32 v)
{
	return (s32)((u32)(v + 12 * 1024) / 12) - 1024;
}

static INLINE u32 bits64(u64 v)
{
	return v ? 64 - (u32)__builtin_clzll(v) : 0;
}

static INLINE u32 fbits(f32 v)
{
	u32 b;
	memcpy(&b, &v, 4);
	return b;
}

//floor(v) clamped to 0 .. m , nan : 0
static INLINE s32 qint(f32 v, s32 m)
{
	return v >= (f32)m ? m : v > 0 ? (s32)v
	                               : 0;
}

//xf_rcp on the bits
static INLINE u32 rcp_bits(u32 b)
{
	u32 s = b & 0x80000000, e = (b >> 23) & 0xFF, m = b & 0x7FFFFF;
	if (e - 1 < 252)
		return s | (253 - e) << 23 | (gx_rcp_xf((m | 0x800000) << 1) & 0x7FFFFF);
	return !e ? s | 0x7F800000 : e == 255 && m ? 0x7FC00000
	                                           : s;
}

//the triangle's plane weights
struct su_tri
{
	s32 x0, y0;//v0 , su
	s32 ex;
	s32 w[4];//w(y2 - y0) w(y0 - y1) w(x0 - x2) w(x1 - x0) : 15 bits of su by the 25 bit 1/area , >> 15
	s32 qx, qy;//the first quad , su pixels
	u32 iw[3];//rcp(w) of the vertices , f32 bits (w/ texcoords)
};

static INLINE void pl_put(u32 o[2], u64 v)
{
	o[0] = (u32)v;
	o[1] = (u32)(v >> 32);
}

//the plane of q (z : floor 1/2 of the constant from the 2^-15 slopes , tc : anchored at the quad's even pixel)
static void plane(const su_tri* t, const s32 q[3], bool tc, gx_pl* o)
{
	//27 bits at most (tc_st)
	s32 d1 = q[1] - q[0], d2 = q[2] - q[0];
	//flat : no slopes , the constant is the value
	if (!(d1 | d2))
	{
		pl_put(o->k, (u64)(s64)q[0] << 15);
		pl_put(o->sx, 0);
		pl_put(o->sy, 0);
		return;
	}
	u64 sx = (u64)shr((s64)d1 * t->w[0] + (s64)d2 * t->w[1], t->ex - 5), sy = (u64)shr((s64)d1 * t->w[2] + (s64)d2 * t->w[3], t->ex - 5);
	u64 b = ((u64)(s64)q[0] << 15) + ((0 - (sx * (u64)(s64)t->x0 + sy * (u64)(s64)t->y0)) & ~(u64)0x3FFF);
	u32 cx = (u32)(tc ? 12 * (t->qx & ~1) + 6 : 12 * (t->qx | 1)), cy = (u32)(tc ? 12 * (t->qy & ~1) + 6 : 12 * (t->qy | 1));
	pl_put(o->k, b + sx * cx + sy * cy);
	pl_put(o->sx, sx);
	pl_put(o->sy, sy);
}

#ifndef __ARM_NEON
//a color's , the constant from 2^-31 slopes : 2^16 times the 2^-15 one + the rest
static void plane_c(const su_tri* t, const s32 q[3], gx_plc* o)
{
	s32 d1 = q[1] - q[0], d2 = q[2] - q[0];
	//flat (an alpha of 255 , mostly) : the same as below w/ no slopes
	if (!(d1 | d2))
	{
		o->k = (s32)((u32)q[0] << 15);
		o->sx = o->sy = 0;
		return;
	}
	s64 fx = shr((s64)d1 * t->w[0] + (s64)d2 * t->w[1], t->ex - 21), fy = shr((s64)d1 * t->w[2] + (s64)d2 * t->w[3], t->ex - 21);
	u32 sx = (u32)(fx >> 16), sy = (u32)(fy >> 16);
	s64 r = ((fx & 0xFFFF) * t->x0 + (fy & 0xFFFF) * t->y0 + 0xFFFF) >> 16;
	u32 b = ((u32)q[0] << 15) + ((0 - (sx * (u32)t->x0 + sy * (u32)t->y0 + (u32)r)) & ~0x3FFFu);
	o->k = (s32)(b + sx * (u32)(12 * (t->qx | 1)) + sy * (u32)(12 * (t->qy | 1)));
	o->sx = (s32)sx;
	o->sy = (s32)sy;
}
#endif

#ifdef __ARM_NEON
//floor clamped to 0 .. m , as qint : vcvt cuts toward 0 and saturates , a nan is 0
static INLINE int32x4_t qint4(const f32* v, s32 m)
{
	return vmaxq_s32(vminq_s32(vcvtq_s32_f32(vld1q_f32(v)), vdupq_n_s32(m)), vdupq_n_s32(0));
}

//a w0 + b w1 , >> n (vshl by -n , either sign) : 2^-31 slopes
static INLINE int64x2_t slope2(int32x2_t a, int32x2_t b, s32 w0, s32 w1, int64x2_t n)
{
	return vshlq_s64(vmlal_n_s32(vmull_n_s32(a, w0), b, w1), n);
}

//plane_c on the 4 components of a channel at once , the same bits
static void plane_c4(const su_tri* t, const f32* a, const f32* b, const f32* c, gx_plc* o)
{
	int32x4_t q0 = qint4(a, 255), d1 = vsubq_s32(qint4(b, 255), q0), d2 = vsubq_s32(qint4(c, 255), q0);
	int64x2_t n = vdupq_n_s64(21 - t->ex);
	int64x2_t fx0 = slope2(vget_low_s32(d1), vget_low_s32(d2), t->w[0], t->w[1], n), fx1 = slope2(vget_high_s32(d1), vget_high_s32(d2), t->w[0], t->w[1], n);
	int64x2_t fy0 = slope2(vget_low_s32(d1), vget_low_s32(d2), t->w[2], t->w[3], n), fy1 = slope2(vget_high_s32(d1), vget_high_s32(d2), t->w[2], t->w[3], n);
	int32x4_t sx = vcombine_s32(vshrn_n_s64(fx0, 16), vshrn_n_s64(fx1, 16)), sy = vcombine_s32(vshrn_n_s64(fy0, 16), vshrn_n_s64(fy1, 16));
	//the rest , (fx & 0xFFFF) x0 + (fy & 0xFFFF) y0 , rounded up
	int32x2_t lo = vdup_n_s32(0xFFFF);
	int64x2_t up = vdupq_n_s64(0xFFFF);
	int64x2_t r0 = vmlal_n_s32(vmlal_n_s32(up, vand_s32(vmovn_s64(fx0), lo), t->x0), vand_s32(vmovn_s64(fy0), lo), t->y0);
	int64x2_t r1 = vmlal_n_s32(vmlal_n_s32(up, vand_s32(vmovn_s64(fx1), lo), t->x0), vand_s32(vmovn_s64(fy1), lo), t->y0);
	int32x4_t s = vcombine_s32(vshrn_n_s64(r0, 16), vshrn_n_s64(r1, 16));
	s = vmlaq_n_s32(vmlaq_n_s32(s, sx, t->x0), sy, t->y0);
	int32x4x3_t p;
	p.val[0] = vaddq_s32(vshlq_n_s32(q0, 15), vbicq_s32(vnegq_s32(s), vdupq_n_s32(0x3FFF)));
	p.val[0] = vmlaq_n_s32(vmlaq_n_s32(p.val[0], sx, 12 * (t->qx | 1)), sy, 12 * (t->qy | 1));
	p.val[1] = sx;
	p.val[2] = sy;
	vst3q_s32((s32*)o, p);
}
#endif

//a finite f32 as m 2^e , m 24 bits (0 for 0 , nan)
struct su_f
{
	bool s;
	u32 m;
	s32 e;
};
static INLINE su_f fdec(u32 b)
{
	u32 x = b >> 23 & 0xFF;
	su_f r = { (b >> 31) != 0, (b & 0x7FFFFF) | 0x800000, (s32)x - 150 };
	if (!x || (x == 255 && b << 9))
	{
		r.s = false;
		r.m = 0;
	}
	return r;
}

#ifndef __ARM_NEON
//floor(s 2^20) , 36 bits , wraps . 0 under |s| 2^-21
static INLINE s64 tc_fix(const su_f* s)
{
	s32 k = s->e + 20;
	if (!s->m || k < -24 || k >= 36)
		return 0;
	s64 a = s->s ? ~(s64)s->m : s->m;
	return (s64)((u64)shr(a, -k) << 28) >> 28;
}

//s (texels / n) , W 2^25 of the 3 vertices -> plane integers , returns the shift's K
static u32 tc_st(const f32 v[3], const s32 w[3], u32 n, s32 o[3])
{
	s64 b[3];
	u64 m = 0;
	for (u32 i = 0; i < 3; i++)
	{
		su_f s = fdec(fbits(v[i]));
		b[i] = (s64)((u64)(tc_fix(&s) * n) << 26) >> 26;
		m |= (u64)(b[i] ^ b[i] >> 63);
	}
	s32 l = (s32)bits64(m), k = l > 30 ? 44 - l : 14, hi = k + 2 < 15 ? k + 2 : 15;
	for (u32 i = 0; i < 3; i++)
		o[i] = (s32)(((b[i] >> (20 - hi)) * w[i]) >> (25 + hi - k));
	//from 65536 texels up the pixels get half the coordinate
	return (u32)(k + (k == 7));
}
#endif

#ifdef __ARM_NEON
//tc_fix and tc_st of lanes 0-2 (3 : 0) , the same bits . v : f32 bits
static INLINE int64x2_t tc_fix2(int32x2_t a, int32x2_t k, u32 n)
{
	int64x2_t v = vshlq_s64(vmovl_s32(a), vmovl_s32(k));
	v = vshrq_n_s64(vshlq_n_s64(v, 28), 28);
	int32x2_t hi = vmul_n_s32(vshrn_n_s64(v, 32), (s32)n);
	v = vaddq_s64(vreinterpretq_s64_u64(vmull_n_u32(vreinterpret_u32_s32(vmovn_s64(v)), n)), vshlq_n_s64(vmovl_s32(hi), 32));
	return vshrq_n_s64(vshlq_n_s64(v, 26), 26);
}
static u32 tc_st4(uint32x4_t v, int32x4_t w, u32 n, s32 o[4])
{
	//e + 20 , past -24 .. 35 (0 , inf , nan too) it's 0
	int32x4_t k4 = vsubq_s32(vreinterpretq_s32_u32(vandq_u32(vshrq_n_u32(v, 23), vdupq_n_u32(255))), vdupq_n_s32(130));
	int32x4_t ok = vreinterpretq_s32_u32(vcltq_u32(vreinterpretq_u32_s32(vaddq_s32(k4, vdupq_n_s32(24))), vdupq_n_u32(60)));
	int32x4_t a = vreinterpretq_s32_u32(vorrq_u32(vandq_u32(v, vdupq_n_u32(0x7FFFFF)), vdupq_n_u32(0x800000)));
	a = vandq_s32(veorq_s32(a, vshrq_n_s32(vreinterpretq_s32_u32(v), 31)), ok);
	k4 = vandq_s32(k4, ok);
	int64x2_t b0 = tc_fix2(vget_low_s32(a), vget_low_s32(k4), n), b1 = tc_fix2(vget_high_s32(a), vget_high_s32(k4), n);
	int64x2_t m2 = vorrq_s64(veorq_s64(b0, vshrq_n_s64(b0, 63)), veorq_s64(b1, vshrq_n_s64(b1, 63)));
	u64 m = (u64)vget_lane_s64(vorr_s64(vget_low_s64(m2), vget_high_s64(m2)), 0);
	s32 l = (s32)bits64(m), k = l > 30 ? 44 - l : 14, hi = k + 2 < 15 ? k + 2 : 15;
	int64x2_t s0 = vdupq_n_s64(hi - 20), s1 = vdupq_n_s64(k - hi - 25);
	int32x2_t r0 = vmovn_s64(vshlq_s64(vmull_s32(vmovn_s64(vshlq_s64(b0, s0)), vget_low_s32(w)), s1));
	int32x2_t r1 = vmovn_s64(vshlq_s64(vmull_s32(vmovn_s64(vshlq_s64(b1, s0)), vget_high_s32(w)), s1));
	vst1q_s32(o, vcombine_s32(r0, r1));
	return (u32)(k + (k == 7));
}
#endif

static void tc_setup(const gx_rs* rs, const gx_tri* t, const su_tri* su, u32 i, gx_prim* p)
{
	const gx_svtx* v = t->v;
	su_f f[3];
	s32 m = -1000, q[3], w[4], o[2][4];
	for (u32 k = 0; k < 3; k++)
	{
		//on the bits : a trip through the fpu's registers is slow on an a9
		u32 qk = fbits(v[k].tex[i][2]);
		f[k] = fdec(qk == 0x3F800000 ? su->iw[k] : fbits(xf_mul(xf_f32(su->iw[k]), xf_f32(qk))));
		m = f[k].m && f[k].e > m ? f[k].e : m;
	}
	for (u32 k = 0; k < 3; k++)
	{
		s32 a = f[k].s ? ~(s32)f[k].m : (s32)f[k].m, d = f[k].m && m - f[k].e < 31 ? m - f[k].e : 31;
		q[k] = a >> d;
		w[k] = (a * 2) >> d;
	}
	u32 nz = 0;
#ifdef __ARM_NEON
	w[3] = 0;
	int32x4_t w4 = vld1q_s32(w);
	uint32x4x2_t st = vuzpq_u32(vcombine_u32(vld1_u32((const u32*)v[0].tex[i]), vld1_u32((const u32*)v[1].tex[i])), vcombine_u32(vld1_u32((const u32*)v[2].tex[i]), vdup_n_u32(0)));
	for (u32 j = 0; j < 2; j++)
	{
		p->tk[j] |= tc_st4(st.val[j], w4, rs->tcs[i][j], o[j]) << (i * 4);
		nz |= (u32)(o[j][0] | o[j][1] | o[j][2]);
	}
#else
	for (u32 j = 0; j < 2; j++)
	{
		f32 st[3] = { v[0].tex[i][j], v[1].tex[i][j], v[2].tex[i][j] };
		p->tk[j] |= tc_st(st, w, rs->tcs[i][j], o[j]) << (i * 4);
		nz |= (u32)(o[j][0] | o[j][1] | o[j][2]);
	}
#endif
	//q the same everywhere : a shorter way w/ the same result
	bool c = q[0] == q[1] && q[0] == q[2] && q[0] >= 0;
	if (c && !nz)
	{
		memset(p->t[i], 0, sizeof(p->t[i]));
		p->flags |= GX_PF_TC0 << i;
		p->tk[0] &= ~(15u << (i * 4));
		p->tk[1] &= ~(15u << (i * 4));
		return;
	}
	if (c && q[0] >> 3 == 0x1FFFFF)
	{
		p->flags |= GX_PF_TCA << i;
		memset(&p->t[i][2], 0, sizeof(gx_pl));
	}
	else
		plane(su, q, true, &p->t[i][2]);
	plane(su, o[0], true, &p->t[i][0]);
	plane(su, o[1], true, &p->t[i][1]);
}

bool gx_prim_setup(const gx_rs* rs, const gx_tri* t, gx_prim* p, bool all)
{
	const gx_svtx* v = t->v;
	s32 x[3] = { v[0].x, v[1].x, v[2].x }, y[3] = { v[0].y, v[1].y, v[2].y };
	s32 area = (x[1] - x[0]) * (y[2] - y[0]) - (x[2] - x[0]) * (y[1] - y[0]);
	if (area == 0 || gx_su_lost(rs, x, y))
		return false;
	s32 mx0 = x[0], mx1 = x[0], my0 = y[0], my1 = y[0];
	for (u32 k = 1; k < 3; k++)
	{
		mx0 = x[k] < mx0 ? x[k] : mx0;
		mx1 = x[k] > mx1 ? x[k] : mx1;
		my0 = y[k] < my0 ? y[k] : my0;
		my1 = y[k] > my1 ? y[k] : my1;
	}
	//pixels whose sample (px * 12 + 6) can be in [min , max]
	s32 px0 = fdiv12(mx0 + 5) - rs->ofs_x, px1 = fdiv12(mx1 - 6) - rs->ofs_x;
	s32 py0 = fdiv12(my0 + 5) - rs->ofs_y, py1 = fdiv12(my1 - 6) - rs->ofs_y;
	if (rs->aa)
	{
		px0--, py0--;
		px1++, py1++;
	}
	p->x0 = px0 > rs->sc_x0 ? px0 : rs->sc_x0;
	p->y0 = py0 > rs->sc_y0 ? py0 : rs->sc_y0;
	p->x1 = px1 < rs->sc_x1 ? px1 : rs->sc_x1;
	p->y1 = py1 < rs->sc_y1 ? py1 : rs->sc_y1;
	if (p->x0 > p->x1 || p->y0 > p->y1)
		return false;
	//planes : the original order
	su_tri su;
	u32 a = (u32)(area < 0 ? -area : area);
	su.x0 = x[0];
	su.y0 = y[0];
	su.ex = 31 - __builtin_clz(a);
	s64 m = gx_rcp_su(su.ex > 24 ? a >> (su.ex - 24) : a << (24 - su.ex));
	m = area < 0 ? -m : m;
	su.w[0] = (s32)(((y[2] - y[0]) * m) >> 15);
	su.w[1] = (s32)(((y[0] - y[1]) * m) >> 15);
	su.w[2] = (s32)(((x[0] - x[2]) * m) >> 15);
	su.w[3] = (s32)(((x[1] - x[0]) * m) >> 15);
	su.qx = (p->x0 & ~1) + rs->ofs_x;
	su.qy = (p->y0 & ~1) + rs->ofs_y;
	//edges : clockwise (y down)
	if (area < 0)
	{
		s32 s = x[1];
		x[1] = x[2];
		x[2] = s;
		s = y[1];
		y[1] = y[2];
		y[2] = s;
	}
	s32 rx = (p->x0 + rs->ofs_x) * GX_SU_ONE + GX_SU_HALF, ry = (p->y0 + rs->ofs_y) * GX_SU_ONE + GX_SU_HALF;
	p->bias = 0;
	for (u32 k = 0; k < 3; k++)
	{
		u32 a = (k + 1) % 3, b = (k + 2) % 3;
		s32 dx = x[b] - x[a], dy = y[b] - y[a];
		p->e[k] = (s32)((s64)dx * (ry - y[a]) - (s64)dy * (rx - x[a]));
		p->dx[k] = -dy * GX_SU_ONE;
		p->dy[k] = dx * GX_SU_ONE;
		if (!(dy < 0 || (dy == 0 && dx > 0)))
			p->bias |= 1 << k;
	}
	p->st = 0;
	p->flags = rs->ntex | rs->ncol << GX_PF_NCOL_SH;
	s32 q[3];
	for (u32 k = 0; k < 3; k++)
		q[k] = qint(v[k].z, 0xFFFFFF);
	plane(&su, q, false, &p->z);
	if (all)
	{
		memset(p->c, 0, sizeof(p->c));
		memset(p->t, 0, sizeof(p->t));
	}
	for (u32 c = 0; c < rs->ncol; c++)
#ifdef __ARM_NEON
		plane_c4(&su, v[0].clr[c], v[1].clr[c], v[2].clr[c], p->c[c]);
#else
		for (u32 j = 0; j < 4; j++)
		{
			for (u32 k = 0; k < 3; k++)
				q[k] = qint(v[k].clr[c][j], 255);
			plane_c(&su, q, &p->c[c][j]);
		}
#endif
	p->tk[0] = p->tk[1] = 0;
	if (rs->ntex)
		for (u32 k = 0; k < 3; k++)
			su.iw[k] = rcp_bits(fbits(v[k].w));
	for (u32 i = 0; i < rs->ntex; i++)
		tc_setup(rs, t, &su, i, p);
	return true;
}

void gx_bins_init(gx_bins* b)
{
	memset(b, 0, sizeof(*b));
}

void gx_bins_free(gx_bins* b)
{
	free(b->idx);
	gx_bins_init(b);
}

bool gx_bin(gx_bins* b, const gx_prim* p, u32 n)
{
	memset(b->count, 0, sizeof(b->count));
	b->lo = GX_TILES;
	b->hi = 0;
	u32 tot = 0;
	for (u32 i = 0; i < n; i++)
		for (s32 ty = p[i].y0 / GX_TILE; ty <= p[i].y1 / GX_TILE; ty++)
			for (s32 tx = p[i].x0 / GX_TILE; tx <= p[i].x1 / GX_TILE; tx++)
			{
				u32 t = (u32)(ty * GX_TILES_X + tx);
				b->count[t]++;
				b->lo = t < b->lo ? t : b->lo;
				b->hi = t > b->hi ? t : b->hi;
				tot++;
			}
	if (tot > b->cap)
	{
		u32 c = tot + tot / 2 + 1024;
		u32* m = (u32*)realloc(b->idx, c * 4);
		if (!m)
			return false;
		b->idx = m;
		b->cap = c;
	}
	u32 s = 0;
	for (u32 t = 0; t < GX_TILES; t++)
	{
		b->start[t] = s;
		s += b->count[t];
		b->count[t] = 0;
	}
	for (u32 i = 0; i < n; i++)
		for (s32 ty = p[i].y0 / GX_TILE; ty <= p[i].y1 / GX_TILE; ty++)
			for (s32 tx = p[i].x0 / GX_TILE; tx <= p[i].x1 / GX_TILE; tx++)
			{
				u32 t = (u32)(ty * GX_TILES_X + tx);
				b->idx[b->start[t] + b->count[t]++] = i;
			}
	b->n = tot;
	return true;
}

void gx_px_edges(const gx_prim* p, s32 px, s32 py, s32 e[3])
{
	u32 ox = (u32)(px - p->x0), oy = (u32)(py - p->y0);
	for (u32 k = 0; k < 3; k++)
		e[k] = (s32)((u32)p->e[k] + (u32)p->dx[k] * ox + (u32)p->dy[k] * oy);
}

//the quad of pixel (px , py) from the first one
#define PL_QX(p, px) (((px) >> 1) - ((p)->x0 >> 1))
#define PL_QY(p, py) (((py) >> 1) - ((p)->y0 >> 1))

static s64 pl_at(const gx_pl* l, s32 qx, s32 qy)
{
	return (s64)((u64)gx_s64(l->k) + (u64)gx_s64(l->sx) * (u64)(s64)(24 * qx) + (u64)gx_s64(l->sy) * (u64)(s64)(24 * qy));
}

static INLINE s64 addw(s64 a, s64 b)
{
	return (s64)((u64)a + (u64)b);
}

u32 gx_px_z(const gx_prim* p, s32 px, s32 py)
{
	s64 o = gx_pl_ofs(gx_s64(p->z.sx), gx_s64(p->z.sy), GX_PL_Z, (px & 1) | (py & 1) << 1);
	return gx_z_clamp(addw(pl_at(&p->z, PL_QX(p, px), PL_QY(p, py)), o));
}

void gx_px_zf(const gx_prim* p, s32 px, s32 py, u32 zf[6])
{
	s64 o[4];
	for (u32 i = 0; i < 4; i++)
		o[i] = gx_pl_ofs(gx_s64(p->z.sx), gx_s64(p->z.sy), GX_PL_Z, i);
	gx_fz_set(zf, pl_at(&p->z, PL_QX(p, px), PL_QY(p, py)), o);
}

s32 gx_px_color(const gx_prim* p, u32 c, u32 j, s32 px, s32 py)
{
	const gx_plc* l = &p->c[c][j];
	u32 v = (u32)l->k + (u32)l->sx * (u32)(24 * PL_QX(p, px)) + (u32)l->sy * (u32)(24 * PL_QY(p, py));
	return gx_c_clamp((s32)(v + (u32)gx_pl_ofs(l->sx, l->sy, GX_PL_C, (px & 1) | (py & 1) << 1)));
}

void gx_px_tc(const gx_prim* p, u32 t, s32 px, s32 py, s32 out[2])
{
	out[0] = out[1] = 0;
	if (p->flags & (GX_PF_TC0 << t))
		return;
	s64 v[3];
	for (u32 j = 0; j < 3; j++)
	{
		const gx_pl* l = &p->t[t][j];
		v[j] = addw(pl_at(l, PL_QX(p, px), PL_QY(p, py)), gx_pl_ofs_t(gx_s64(l->sx), gx_s64(l->sy), (px & 1) | (py & 1) << 1));
	}
	u32 r = 0, e = 0;
	bool aff = p->flags & (GX_PF_TCA << t);
	if (!aff)
		r = gx_tc_rcp(v[2], &e);
	for (u32 j = 0; j < 2; j++)
	{
		u32 k = p->tk[j] >> (t * 4) & 15;
		out[j] = aff ? gx_tc_aff(v[j], k) : gx_tc_mul(v[j], v[2] < 0, r, e, k);
	}
}
