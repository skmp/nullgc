#pragma once
//--xf-fast's setup : a culled triangle straight into its clipper record (docs/fpga/COMMANDS.md 5.4 , the words crl_enc's
//prim_put writes) , from what the xf keeps of a vertex (xf/xf_dir.h) . setup.h's planes w/ these differences :
//  z , texcoords : the constant from the first vertex , w/o the cut to 1/2 units (an average 1/4 unit higher)
//  colors : 24 bit float slopes
//  texcoords : S = s n W 2^K in f32 , W = q / w from the xf's estimate . 3 equal W : no divide (GX_PF_TCA) , whatever W is
//edges , bbox and fill rule : the same bits . so no bit exact picture , but the same everywhere this code runs
//in two steps , for an a9 : su_edges in integers only , su_planes on neon only , fed from memory (su_ent) . no fpu register is read
//back
#include "setup.h"
#ifdef __ARM_NEON
#include <arm_neon.h>

//a transformed vertex , a cache line
struct su_fv
{
	f32 p[4];//clip space
	u32 code;//SU_* below
	u32 xy;//su x | y << 16
	s32 z;//window z , 24 bits
	f32 iw;//1 / w
};
#define SU_OC 0x3F//xf_vert oc
#define SU_RJ_SH 8//rj , 6 bits
#define SU_PEND 0x10000//the attributes aren't there yet

//s or t -> s n for a record , 0 where |s / q| is under 2^-21 (setup.h , and su_floor makes -0 a -1)
static INLINE float32x4_t su_tc(float32x4_t s, float32x4_t q, f32 n)
{
	return vreinterpretq_f32_u32(vandq_u32(vreinterpretq_u32_f32(vmulq_n_f32(s, n)), vcageq_f32(s, vmulq_n_f32(q, 1.0f / 2097152))));
}

//what a draw's records have in common
struct su_draw
{
	const gx_rs* rs;
	u32 ncol, ntex;
	u32 flags;//GX_PF_NTEX , NCOL
	bool aff;//w is 1 everywhere
	u32 q1;//bit i : q of texcoord i is 1 everywhere
};
//a vertex's attributes : colors (r g b a , 0-255 , whole numbers) , then texcoords (s n , t n (su_tc) , q , -) , 4 floats each , 16
//byte aligned
#define SU_ATTR_MAX (10 * 4)

static INLINE u32 su_nw(const su_draw* d)
{
	return 21 + 12 * d->ncol + 18 * d->ntex;
}

//efb pixels whose sample can be in the triangle , scissored , false : none
struct su_box
{
	s32 x0, y0, x1, y1;
};
//floor(v / 12) , v -12 .. 16400
static INLINE s32 su_div12(s32 v)
{
	return (s32)((u32)(v + 12) * 43691 >> 19) - 1;
}
static INLINE bool su_bbox(const gx_rs* rs, u32 a, u32 b, u32 c, su_box* o)
{
	s32 xa = a & 0xFFFF, xb = b & 0xFFFF, xc = c & 0xFFFF;
	s32 l = xa < xb ? xa : xb, h = xa < xb ? xb : xa, aa = rs->aa;
	l = xc < l ? xc : l;
	h = xc > h ? xc : h;
	l = su_div12(l + 5) - rs->ofs_x - aa;
	h = su_div12(h - 6) - rs->ofs_x + aa;
	o->x0 = l > rs->sc_x0 ? l : rs->sc_x0;
	o->x1 = h < rs->sc_x1 ? h : rs->sc_x1;
	if (o->x0 > o->x1)
		return false;
	s32 ya = a >> 16, yb = b >> 16, yc = c >> 16;
	l = ya < yb ? ya : yb;
	h = ya < yb ? yb : ya;
	l = yc < l ? yc : l;
	h = yc > h ? yc : h;
	l = su_div12(l + 5) - rs->ofs_y - aa;
	h = su_div12(h - 6) - rs->ofs_y + aa;
	o->y0 = l > rs->sc_y0 ? l : rs->sc_y0;
	o->y1 = h < rs->sc_y1 ? h : rs->sc_y1;
	return o->y0 <= o->y1;
}

//a triangle between the two
struct su_ent
{
	u32 w[12];//the record's first words , 11 : the fill rule's bits (24-26) and the counts
	const su_fv *a, *b, *c;
	s32 m;//1 / area , 2^-(25 + ex) , signed
	s32 ns, nk;//shifts to 2^-15 units : of the slopes , of the constants
	s32 su;//of v1's and v2's weights at the reference point , to 31 bits
	u32 sc;//2^(5 - ex) , f32 bits
	s32 rx, ry;//the center of the bbox's first quad's first pixel , from v0
	u32 nw;
	u32 pad;
};

//the plane weights of a triangle : d n (2^-(ex + 10)) , n 1 / area , of v1 - v0 and v2 - v0
struct su_w
{
	int32x2_t d1, d2;//x y
	int64x2_t ns, nk;
};

//2 planes , q0 and the differences of v1 , v2 ; u1 , u2 : v1's weight , less v2's , at each one's reference point
struct su_pl2
{
	int64x2_t k, sx, sy;
};
static INLINE su_pl2 su_plane2(const su_w& t, int32x2_t q0, int32x2_t d1, int32x2_t d2, int32x2_t u1, int32x2_t u2)
{
	int64x2_t sx = vmull_lane_s32(d1, t.d2, 1), sy = vmull_lane_s32(d2, t.d1, 0), k = vmull_s32(d1, u1);
	sx = vmlsl_lane_s32(sx, d2, t.d1, 1);
	sy = vmlsl_lane_s32(sy, d1, t.d2, 0);
	k = vmlsl_s32(k, d2, u2);
	return { vaddq_s64(vshlq_s64(k, t.nk), vshll_n_s32(q0, 15)), vshlq_s64(sx, t.ns), vshlq_s64(sy, t.ns) };
}
static INLINE void su_put(u32* w, int64x1_t k, int64x1_t sx, int64x1_t sy)
{
	vst1_s32((s32*)w, vreinterpret_s32_s64(k));
	vst1_s32((s32*)w + 2, vreinterpret_s32_s64(sx));
	vst1_s32((s32*)w + 4, vreinterpret_s32_s64(sy));
}

//floor : vcvt cuts toward 0 , 1 less for a negative one (a whole number too)
static INLINE int32x2_t su_floor(float32x2_t v)
{
	return vsra_n_s32(vcvt_s32_f32(v), vreinterpret_s32_f32(v), 31);
}

static INLINE u32 su_abs(s32 v)
{
	return (u32)(v ^ v >> 31);
}

//the integer half , false : no pixel (a small one that misses every sample , 1 of 7 in a game's models) . area : twice the
//su area , not 0
static INLINE bool su_edges(const su_draw* d, const su_fv* a, const su_fv* b, const su_fv* c, s32 area, const su_box* bx, su_ent* o)
{
	const gx_rs* rs = d->rs;
	u32 pa = a->xy, pb = b->xy, pc = c->xy;
	s32 xa = pa & 0xFFFF, ya = pa >> 16;
	s32 x2 = (s32)(pb & 0xFFFF) - xa, y2 = (s32)(pb >> 16) - ya, x1 = xa - (s32)(pc & 0xFFFF), y1 = ya - (s32)(pc >> 16);
	u32 mg = su_abs(x1) | su_abs(y1) | su_abs(x2) | su_abs(y2);
	s32 sg = area >> 31;
	u32 A = (u32)((area ^ sg) - sg);
	//edges : v2 -> v0 and v0 -> v1 (both through v0) , v1 -> v2 is the area less these . the other way around w/ v1 , v2
	//swapped (area < 0)
	x1 = (x1 ^ sg) - sg;
	y1 = (y1 ^ sg) - sg;
	x2 = (x2 ^ sg) - sg;
	y2 = (y2 ^ sg) - sg;
	s32 x0 = -(x1 + x2), y0 = -(y1 + y2);
	s32 rx = (bx->x0 + rs->ofs_x) * GX_SU_ONE + GX_SU_HALF - xa, ry = (bx->y0 + rs->ofs_y) * GX_SU_ONE + GX_SU_HALF - ya;
	s32 e1 = (s32)((u32)x1 * (u32)ry - (u32)y1 * (u32)rx), e2 = (s32)((u32)x2 * (u32)ry - (u32)y2 * (u32)rx), e0 = (s32)A - e1 - e2;
	//not top left : dy > 0 , or dy 0 and dx <= 0
	u32 b0 = ~(u32)(y0 * 65536 - x0) >> 31, b1 = ~(u32)(y1 * 65536 - x1) >> 31, b2 = ~(u32)(y2 * 65536 - x2) >> 31;
	x0 *= GX_SU_ONE;
	x1 *= GX_SU_ONE;
	x2 *= GX_SU_ONE;
	y0 *= -GX_SU_ONE;
	y1 *= -GX_SU_ONE;
	y2 *= -GX_SU_ONE;
	s32 bw = bx->x1 - bx->x0, bh = bx->y1 - bx->y0;
	if ((bw | bh) <= 1 && !rs->aa)
	{
		s32 f0 = e0 - (s32)b0, f1 = e1 - (s32)b1, f2 = e2 - (s32)b2, out = f0 | f1 | f2;
		if (bw)
			out &= (f0 + y0) | (f1 + y1) | (f2 + y2);
		if (bh)
		{
			f0 += x0;
			f1 += x1;
			f2 += x2;
			out &= f0 | f1 | f2;
			if (bw)
				out &= (f0 + y0) | (f1 + y1) | (f2 + y2);
		}
		if (out < 0)
			return false;
	}
	u32 *o1 = o->w + 1 - sg, *o2 = o->w + 2 + sg;
	o->w[0] = (u32)bx->x0 | (u32)bx->y0 << 16;
	o->w[1] = (u32)bx->x1 | (u32)bx->y1 << 16;
	o->w[2] = (u32)e0;
	o1[2] = (u32)e1;
	o2[2] = (u32)e2;
	o->w[5] = (u32)y0;
	o1[5] = (u32)y1;
	o2[5] = (u32)y2;
	o->w[8] = (u32)x0;
	o1[8] = (u32)x1;
	o2[8] = (u32)x2;
	o->w[11] = d->flags | b0 << 24 | b1 << (25 - sg) | b2 << (26 + sg);
	o->a = a;
	o->b = b;
	o->c = c;
	s32 cz = __builtin_clz(A), ex = 31 - cz;
	s32 m = (s32)gx_rcp_su(cz < 7 ? A >> (7 - cz) : A << (cz - 7));
	o->m = (m ^ sg) - sg;
	o->ns = 5 - ex;
	o->sc = (u32)(127 + 5 - ex) << 23;
	rx -= (bx->x0 & 1) * GX_SU_ONE;
	ry -= (bx->y0 & 1) * GX_SU_ONE;
	o->rx = rx;
	o->ry = ry;
	//a weight there is under 2^10 (|d| |r| + |d| |r|) , 31 bits w/ the sign after the shift
	s32 sh = 10 + 1 + (32 - __builtin_clz(mg | 1)) + (32 - __builtin_clz((su_abs(rx) + 7) | (su_abs(ry) + 7))) - 31;
	sh = sh > 0 ? sh : 0;
	o->su = -sh;
	o->nk = 5 - ex + sh;
	return true;
}

//the rest , the whole record into w (su_nw words) . nc , nt : the counts , ta .. : the attributes , hdr : the state header's
//offset
static INLINE void su_planes(const su_draw* d, const u32 nc, const u32 nt, const su_ent* e, const f32* ta, const f32* tb, const f32* tc, u32 hdr, u32* w)
{
	const su_fv *a = e->a, *b = e->b, *c = e->c;
	vst1q_u32(w, vld1q_u32(e->w));
	vst1q_u32(w + 4, vld1q_u32(e->w + 4));
	vst1q_u32(w + 8, vld1q_u32(e->w + 8));
	w[13] = hdr;
	u32 flags = 0;
	const int32x2_t zero = vdup_n_s32(0);
	int32x2_t p0 = vget_low_s32(vreinterpretq_s32_u32(vmovl_u16(vreinterpret_u16_u32(vld1_dup_u32(&a->xy)))));
	int32x2_t p1 = vget_low_s32(vreinterpretq_s32_u32(vmovl_u16(vreinterpret_u16_u32(vld1_dup_u32(&b->xy)))));
	int32x2_t p2 = vget_low_s32(vreinterpretq_s32_u32(vmovl_u16(vreinterpret_u16_u32(vld1_dup_u32(&c->xy)))));
	int32x2_t m = vld1_dup_s32(&e->m), r = vld1_s32(&e->rx);
	su_w t;
	t.d1 = vshrn_n_s64(vmull_s32(vsub_s32(p1, p0), m), 15);
	t.d2 = vshrn_n_s64(vmull_s32(vsub_s32(p2, p0), m), 15);
	t.ns = vmovl_s32(vld1_dup_s32(&e->ns));
	t.nk = vmovl_s32(vld1_dup_s32(&e->nk));
	//v1's weight and less v2's : at the first quad's first pixel (texcoords) , 1/2 pixel on (z , colors)
	int32x2x2_t dt = vtrn_s32(t.d2, t.d1);
	int64x2_t ut = vmlsl_lane_s32(vmull_lane_s32(dt.val[1], r, 0), dt.val[0], r, 1);
	int64x2_t uz = vmlal_s32(ut, vsub_s32(dt.val[1], dt.val[0]), vdup_n_s32(6));
	int64x2_t sh = vmovl_s32(vld1_dup_s32(&e->su));
	int32x2_t un = vmovn_s64(vshlq_s64(ut, sh)), zn = vmovn_s64(vshlq_s64(uz, sh));
	int32x2x2_t zu = vtrn_s32(zn, un);
	int32x2_t U1 = vdup_lane_s32(un, 0), U2 = vdup_lane_s32(un, 1), Z1 = zu.val[0], Z2 = zu.val[1];
	u32* o = w + 21 + nc * 12;
	//z , w/ the plane of W when the texcoords share it
	bool aff = d->aff;
	float32x4_t W = vdupq_n_f32(1);
	int32x4_t Q = vdupq_n_s32(0);
	if (nt && !aff)
	{
		u32 ia, ib, ic;
		memcpy(&ia, &a->iw, 4);
		memcpy(&ib, &b->iw, 4);
		memcpy(&ic, &c->iw, 4);
		aff = ia == ib && ia == ic;
		W = vld1q_lane_f32(&c->iw, vcombine_f32(vld1_lane_f32(&b->iw, vld1_dup_f32(&a->iw), 1), vdup_n_f32(0)), 2);
	}
	//W by the power of 2 that brings the largest to [0.5 , 1) , its q plane
	//(a w under 0 : clipping is off)
	float32x4_t Wa = vabsq_f32(W);
	float32x2_t mx = vpmax_f32(vget_low_f32(Wa), vget_high_f32(Wa));
	int32x2_t e2 = vand_s32(vreinterpret_s32_f32(vpmax_f32(mx, mx)), vdup_n_s32(0x7F800000));
	float32x4_t Wn = vmulq_lane_f32(W, vreinterpret_f32_s32(vsub_s32(vdup_n_s32(0x7E800000), e2)), 0);
	if (aff)
	{
		//just under 1 : a coordinate a unit under its value , as W 1 - 2^-24 gives
		Wn = vdupq_n_f32(1);
	}
	else
		Q = vcvtq_n_s32_f32(Wn, 24);
	int32x2x2_t zq0 = vtrn_s32(vld1_dup_s32(&a->z), vget_low_s32(Q));
	int32x2_t z0 = zq0.val[0], q1 = vext_s32(vget_low_s32(Q), vget_low_s32(Q), 1), q2 = vget_high_s32(Q);
	int32x2_t zb = vld1_lane_s32(&b->z, vrev64_s32(q1), 0), zc = vld1_lane_s32(&c->z, vdup_lane_s32(q2, 0), 0);
	su_pl2 p = su_plane2(t, z0, vsub_s32(zb, z0), vsub_s32(zc, z0), Z1, Z2);
	int32x2_t tk = zero;
	su_put(w + 15, vget_low_s64(p.k), vget_low_s64(p.sx), vget_low_s64(p.sy));
	int64x1_t qk = vget_high_s64(p.k), qx = vget_high_s64(p.sx), qy = vget_high_s64(p.sy);
	//colors
	u32* oc = w + 21;
	if (nc)
	{
		float32x2_t sc = vld1_dup_f32((const f32*)&e->sc);
		float32x2_t f1 = vmul_f32(vcvt_f32_s32(t.d1), sc), f2 = vmul_f32(vcvt_f32_s32(t.d2), sc);
		int32x2_t rz = vadd_s32(r, vdup_n_s32(6));
		u32 i = nc;
		do
		{
			float32x4_t c0 = vld1q_f32(ta), c1 = vsubq_f32(vld1q_f32(tb), c0), c2 = vsubq_f32(vld1q_f32(tc), c0);
			float32x4_t fx = vmulq_lane_f32(c1, f2, 1), fy = vmulq_lane_f32(c2, f1, 0);
			fx = vmlsq_lane_f32(fx, c2, f1, 1);
			fy = vmlsq_lane_f32(fy, c1, f2, 0);
			int32x4x3_t v;
			v.val[1] = vcvtq_s32_f32(fx);
			v.val[2] = vcvtq_s32_f32(fy);
			//in integers : it wraps
			int32x4_t k = vcvtq_n_s32_f32(c0, 15);
			k = vmlaq_lane_s32(k, v.val[1], rz, 0);
			v.val[0] = vmlaq_lane_s32(k, v.val[2], rz, 1);
			vst3q_s32((s32*)oc, v);
			oc += 12;
			ta += 4;
			tb += 4;
			tc += 4;
		}
		while (--i);
	}
	for (u32 i = 0; i < nt; i++, o += 18, ta += 4, tb += 4, tc += 4)
	{
		float32x4_t v0 = vld1q_f32(ta), v1 = vld1q_f32(tb), v2 = vld1q_f32(tc);
		float32x2_t s0 = vget_low_f32(v0), s1 = vget_low_f32(v1), s2 = vget_low_f32(v2);
		float32x2_t mg = vmax_f32(vmax_f32(vabs_f32(s0), vabs_f32(s1)), vabs_f32(s2));
		float32x4_t wn = Wn;
		int64x1_t k = qk, x = qx, y = qy;
		bool own = !(d->q1 >> i & 1);
		if (own)
		{
			//its own W , the size of s / q
			float32x2_t qa = vget_high_f32(v0), qb = vget_high_f32(v1), qc = vget_high_f32(v2);
			float32x4_t q = vcombine_f32(vtrn_f32(qa, qb).val[0], vdup_lane_f32(qc, 0));
			float32x4_t r = vabsq_f32(vrecpeq_f32(q));
			mg = vmax_f32(vmax_f32(vmul_lane_f32(vabs_f32(s0), vget_low_f32(r), 0), vmul_lane_f32(vabs_f32(s1), vget_low_f32(r), 1)), vmul_lane_f32(vabs_f32(s2), vget_high_f32(r), 0));
			//a bit up for the estimate
			mg = vmul_n_f32(mg, 1.01f);
			float32x4_t W2 = vmulq_f32(q, W);
			float32x4_t aw = vabsq_f32(W2);
			float32x2_t mw = vpmax_f32(vget_low_f32(aw), vget_high_f32(aw));
			int32x2_t em = vand_s32(vreinterpret_s32_f32(vpmax_f32(mw, mw)), vdup_n_s32(0x7F800000));
			float32x2_t sc = vreinterpret_f32_s32(vsub_s32(vdup_n_s32(0x7E800000), em));
			int32x4_t qi = vcvtq_n_s32_f32(vmulq_lane_f32(W2, sc, 0), 24);
			//s n q (1 / w) : the q is in s n already
			wn = vmulq_lane_f32(W, sc, 0);
			int32x2_t i0 = vdup_lane_s32(vget_low_s32(qi), 0), i1 = vdup_lane_s32(vget_low_s32(qi), 1), i2 = vdup_lane_s32(vget_high_s32(qi), 0);
			su_pl2 pq = su_plane2(t, i0, vsub_s32(i1, i0), vsub_s32(i2, i0), U1, U2);
			k = vget_low_s64(pq.k);
			x = vget_low_s64(pq.sx);
			y = vget_low_s64(pq.sy);
		}
		else if (aff)
			flags |= GX_PF_TCA << i;
		//K : 14 under 1024 texels , one less per power of 2 above , 7 at least (8 for the pixels then)
		int32x2_t K = vsub_s32(vdup_n_s32(150), vshr_n_s32(vreinterpret_s32_f32(mg), 23));
		K = vmax_s32(vmin_s32(K, vdup_n_s32(14)), vdup_n_s32(7));
		int32x2_t K1 = vsub_s32(K, vreinterpret_s32_u32(vceq_s32(K, vdup_n_s32(7))));
		tk = vorr_s32(tk, vshl_s32(K1, vdup_n_s32((s32)i * 4)));
		//2^K , a bit less : see aff
		float32x2_t f = vreinterpret_f32_s32(vadd_s32(vshl_n_s32(K, 23), vdup_n_s32(0x3F7FFFFF)));
		int32x2_t i0 = su_floor(vmul_f32(vmul_lane_f32(s0, vget_low_f32(wn), 0), f));
		int32x2_t i1 = su_floor(vmul_f32(vmul_lane_f32(s1, vget_low_f32(wn), 1), f));
		int32x2_t i2 = su_floor(vmul_f32(vmul_lane_f32(s2, vget_high_f32(wn), 0), f));
		p = su_plane2(t, i0, vsub_s32(i1, i0), vsub_s32(i2, i0), U1, U2);
		su_put(o, vget_low_s64(p.k), vget_low_s64(p.sx), vget_low_s64(p.sy));
		su_put(o + 6, vget_high_s64(p.k), vget_high_s64(p.sx), vget_high_s64(p.sy));
		su_put(o + 12, k, x, y);
	}
	if (flags)
		w[11] = e->w[11] | flags;
	vst1_lane_s32((s32*)w + 12, tk, 0);
	vst1_lane_s32((s32*)w + 14, tk, 1);
}
#endif
