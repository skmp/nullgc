//primitive assembly , clipping , culling , setup (module xf/)
//
//measured on a wii (docs/hw/GX_RASTER.md , not confirmed on a gamecube) but where marked (*) , our choices
//
//assembly : quads (and 0x88) split (0 1 2) (0 2 3) , odd triangles of a strip are (i-1 i-2 i) , fans (0 i-1 i) , line
//strips , leftover vertices are dropped . a triangle's first vertex is the anchor of its planes (setup/) , so the order
//matters
//view volume : a triangle w/ all 3 vertices beyond one side (x > w , x < -w , y alike , z >= 0 , z < -w) is dropped ,
//tested again after the near plane and at the end
//XF_CLIP_DISABLE (measured r4 , every w > 0 , finite) : bit 1 (no trivial reject) : what the view volume test would
//drop (a triangle beyond one side , a line w/ both ends outside one plane , a point outside any) is drawn completely
//unclipped (every vertex divided and windowed , the su clamp) ; what it keeps is clipped as usual . bit 0 (no
//clipping) : what the test keeps is drawn unclipped , the test still runs . bit 2 changes the colors / z of some guard
//band clipped triangles , not modelled . w <= 0 w/ either bit isn't measured : windowed all the same (*)
//clipping (homogeneous , before the divide , xf_fp.h's arithmetic) : 6 passes , far (z < 0 is inside) , near (z >= -w) ,
//guard band x >= -2w , x <= 2w , y >= -2w , y <= 2w , whatever the viewport is .
//  before a pass : done if no vertex is outside of any plane . a pass that cuts starts its list at the crossing that
//  comes back in , one that doesn't moves the last vertex to the front . the polygon is drawn as a fan from its first
//  a new vertex goes from the outside vertex a to the inside one b : t = da rcp(da - db) , p = a (1 - t) + b t .
//  colors are perspective correct and go back to 8 bits after every plane :
//    c = floor(((ca wa) (1 - t) + (cb wb) t) rcp(w)) , 0-255 , then expanded again (c * 256 * (1 / 255))
//  texcoords of new vertices : s t q interpolated like x , a q of 1 stays (*)
//texcoords out : s rcp(q) , t rcp(q) (xf_st.tq : when q is 1 too) , setup multiplies 1/w by q
//window : ((x rcp(w)) scale) + offset , su = floor(12 window) clamped to 0 .. GX_SU_MAX , z floored by setup
//culling (BP_GENMODE bits 14-15 : 1 back , 2 front , 3 all triangles) on the su area : front facing = clockwise on
//screen (y down) as the gx api defines it . zero area triangles are dropped . lines and points aren't culled (*)
//lines (BP_LINE_PT bits 0-7 width , 1/6 px) : dropped when both ends are outside one plane , else clipped by them ,
//both ends snapped , then widened across the minor axis by +- width su : in y if |dx| > |dy| ; w/ the field aspect bit
//(22) if |dx| > 2|dy| , by width >> 1 . attributes are constant across . drawn as the quad 012 023 from the first end's
//- side (+ side when the line runs to lower major coordinates)
//points (bits 8-15 size) : a square +- size su around the vertex (the aspect bit does nothing) , dropped when the vertex
//is clipped
//texcoord offsets (1/16 .. 1 , in normalized coordinates) go to the + side across a line , to the right (s) / bottom (t) corners of a point , for coords w/ the enable bit in their BP_TC_SCALE reg (18
//lines , 19 points) (*) ; bits 16 (range bias) and 17 (cylindrical wrap) aren't implemented (sw_raster.cpp)
#ifndef XF_FAST_TU
#define XF_FAST_TU 0//xf_fast.cpp includes this file w/ 1
#endif
#include "xf.h"
#include "xf_int.h"
#include "xf_fp.h"
#include "gc/gx/gx_cp.h"
#ifdef __ARM_NEON
#include <arm_neon.h>
#endif

#define XF_CLIP_MAX 16//3 + one per plane

static INLINE u32 clip_dis()
{
	return gx_xf_reg(XF_CLIP_DISABLE) & 3;
}

//signed distance , inside >= 0 (far : > 0)
static f32 pdist(const f32* a, u32 p)
{
	f64 w2 = 2 * (f64)a[3];
	switch (p)
	{
	case CP_FAR:
		return -a[2];
	case CP_NEAR:
		return xf_add(a[3], a[2]);
	case CP_LEFT:
		return xf_addd(w2, a[0]);
	case CP_RIGHT:
		return xf_addd(w2, -a[0]);
	case CP_TOP:
		return xf_addd(w2, a[1]);
	default:
		return xf_addd(w2, -a[1]);
	}
}

static INLINE s32 su(f32 v)
{
	f64 t = 12 * (f64)v;
	return t >= GX_SU_MAX ? GX_SU_MAX : t > 0 ? (s32)t
	                                          : 0;
}

static void window(xf_vert* v)
{
	const f32* a = v->a;
	const f32* vp = xf_st.vp;
	f32 iw = xf_rcp(a[3]);
	v->x = su(xf_add(xf_mul(xf_mul(a[0], iw), vp[0]), vp[3]));
	v->y = su(xf_add(xf_mul(xf_mul(a[1], iw), vp[1]), vp[4]));
	v->z = xf_add(xf_mul(xf_mul(a[2], iw), vp[2]), vp[5]);
}

//the plane tests are plain compares : the distances' cuts can't change their signs (a sum that close to 0 has nothing
//cut) . a nan is outside of every plane , beyond no side
void xf_codes(xf_vert* v)
{
	//2 w is exact in f32 (or inf , which compares the same)
	f32 x = v->a[0], y = v->a[1], z = v->a[2], w = v->a[3];
	v->oc = (u8)(!(z < 0) << CP_FAR | !(z >= -w) << CP_NEAR | !(x >= -2 * w) << CP_LEFT | !(x <= 2 * w) << CP_RIGHT | !(y >= -2 * w) << CP_TOP | !(y <= 2 * w) << CP_BOTTOM);
	v->rj = (u8)((x > w) | (x < -w) << 1 | (y > w) << 2 | (y < -w) << 3 | (z >= 0) << 4 | (z < -w) << 5);
	if (!v->oc || clip_dis())
		window(v);
}

//the new vertex between a (outside of plane p) and b (inside)
static void cross(const xf_vert* a, const xf_vert* b, u32 p, xf_vert* o)
{
	f32 da = pdist(a->a, p), db = pdist(b->a, p);
	f32 t = xf_mul(da, xf_rcp(xf_add(da, -db))), u = xf_add(1.0f, -t);
	u32 n = XV_T + xf_st.ntex * 3;
#if XF_FAST_TU && defined(__ARM_NEON)
	//the same , 4 floats at a time (the texcoords too , whatever they are)
	const f32 *pa = a->a, *pb = b->a;
	vst1q_f32(o->a, vmlaq_n_f32(vmulq_n_f32(vld1q_f32(pa), u), vld1q_f32(pb), t));
	f32 va = pa[3], vb = pb[3], rw = 1.0f / o->a[3];
	for (u32 k = XV_C; k < XV_T; k += 4)
	{
		float32x4_t c = vmulq_n_f32(vmlaq_n_f32(vmulq_n_f32(vmulq_n_f32(vld1q_f32(pa + k), va), u), vmulq_n_f32(vld1q_f32(pb + k), vb), t), rw);
		int32x4_t i = vmaxq_s32(vminq_s32(vcvtq_s32_f32(c), vdupq_n_s32(255)), vdupq_n_s32(0));
		vst1q_f32(o->a + k, vmulq_n_f32(vcvtq_f32_s32(i), 1.0f / 255.0f * 256));
	}
	static const u32 qm[12] = { 0, 0, ~0u, 0, 0, ~0u, 0, 0, ~0u, 0, 0, ~0u };
	const float32x4_t one = vdupq_n_f32(1);
	for (u32 k = XV_T; k < XV_N; k += 4)
	{
		if (k >= n)
		{
			vst1q_f32(o->a + k, vdupq_n_f32(0));
			continue;
		}
		float32x4_t x = vld1q_f32(pa + k), y = vld1q_f32(pb + k);
		//(a q of 1 stays)
		uint32x4_t m = vandq_u32(vandq_u32(vceqq_f32(x, one), vceqq_f32(y, one)), vld1q_u32(qm + (k - XV_T) % 12));
		vst1q_f32(o->a + k, vbslq_f32(m, one, vmlaq_n_f32(vmulq_n_f32(x, u), y, t)));
	}
	o->src = 0;
	xf_codes(o);
	if (o->oc)
		window(o);
	return;
#endif
	for (u32 k = 0; k < n; k++)
		if (k < XV_C || k >= XV_T)
			o->a[k] = xf_add(xf_mul(a->a[k], u), xf_mul(b->a[k], t));
	f32 wa = a->a[3], wb = b->a[3], iw = xf_rcp(o->a[3]);
	for (u32 k = XV_C; k < XV_T; k++)
	{
		f32 c = xf_mul(xf_add(xf_mul(xf_mul(a->a[k], wa), u), xf_mul(xf_mul(b->a[k], wb), t)), iw);
		o->a[k] = xf_mul(c >= 255 ? 255.0f : c > 0 ? (f32)(s32)c
		                                           : 0.0f,
		                 1.0f / 255.0f) *
		          256;
	}
	for (u32 k = XV_T + 2; k < n; k += 3)
		if (a->a[k] == 1 && b->a[k] == 1)
			o->a[k] = 1;
	for (u32 k = n; k < XV_N; k++)
		o->a[k] = 0;
	o->src = 0;
	xf_codes(o);
	//it can sit a rounding step outside (or on z = 0)
	if (o->oc)
		window(o);
}

static INLINE void svtx(const xf_vert* v, gx_svtx* o)
{
	o->x = v->x;
	o->y = v->y;
	o->z = v->z;
	o->w = v->a[3];
#ifdef __ARM_NEON
	//the same : vcvt cuts toward 0 and saturates , a nan is 0
	for (u32 k = 0; k < 2; k++)
	{
		int32x4_t c = vcvtq_s32_f32(vld1q_f32(&v->a[XV_C + k * 4]));
		vst1q_f32(o->clr[k], vcvtq_f32_s32(vmaxq_s32(vminq_s32(c, vdupq_n_s32(255)), vdupq_n_s32(0))));
	}
#else
	for (u32 k = 0; k < 8; k++)
	{
		f32 c = v->a[XV_C + k];
		o->clr[k >> 2][k & 3] = c >= 255 ? 255.0f : c > 0 ? (f32)(s32)c
		                                                  : 0.0f;
	}
#endif
	const f32* t = &v->a[XV_T];
	for (u32 i = 0; i < xf_st.ntex; i++, t += 3)
	{
		o->tex[i][0] = t[0];
		o->tex[i][1] = t[1];
		o->tex[i][2] = t[2];
	}
	for (u32 i = 0; i < xf_st.ntex; i++)
	{
		f32 q = o->tex[i][2];
		if (q == 1 && !(xf_st.tq >> i & 1))
			continue;
		f32 r = xf_rcp(q);
		o->tex[i][0] = xf_mul(o->tex[i][0], r);
		o->tex[i][1] = xf_mul(o->tex[i][1], r);
	}
}

//false : culled
static bool tri_out(const xf_vert* a, const xf_vert* b, const xf_vert* c)
{
	s32 area = (b->x - a->x) * (c->y - a->y) - (c->x - a->x) * (b->y - a->y);
	if (!area || xf_st.cull == (area < 0 ? 1u : 2u))
		return false;
	xf_need(a);
	xf_need(b);
	xf_need(c);
	gx_tri* t = gx_tri_new(xf_st.ntex);
	svtx(a, &t->v[0]);
	svtx(b, &t->v[1]);
	svtx(c, &t->v[2]);
	t->flags = area < 0 ? GX_TRI_BACK : 0;
	return true;
}

//all of them beyond one side of the view volume
static bool beyond(const xf_vert** l, u32 n)
{
	u32 rj = 63;
	for (u32 i = 0; i < n; i++)
		rj &= l[i]->rj;
	return rj != 0;
}

//clips the polygon l[0 .. n) , returns the new count (0 : nothing left) , new vertices from pool
static u32 clip(const xf_vert** l, u32 n, xf_vert* pool)
{
	const xf_vert* o[XF_CLIP_MAX];
	u32 pn = 0;
	for (u32 p = 0; p < CP_N; p++)
	{
		u32 oc = 0;
		for (u32 i = 0; i < n; i++)
			oc |= l[i]->oc;
		if (!oc)
			break;
		u32 m = 0, k = 0;
		if (!(oc >> p & 1))
		{
			k = n - 1;
			m = n;
			memcpy(o, l, n * sizeof(l[0]));
		}
		else
			for (u32 i = 0; i < n; i++)
			{
				const xf_vert *a = l[i], *b = l[i + 1 == n ? 0 : i + 1];
				bool ia = !(a->oc >> p & 1), ib = !(b->oc >> p & 1);
				if (ia)
					o[m++] = a;
				if (ia == ib || pn == XF_CLIP_MAX || m == XF_CLIP_MAX)
					continue;
				if (ib)
					k = m;
				xf_vert* nv = &pool[pn++];
				if (ib)
					cross(a, b, p, nv);
				else
					cross(b, a, p, nv);
				o[m++] = nv;
			}
		if (m < 3)
			return 0;
		n = m;
		for (u32 i = 0; i < n; i++)
			l[i] = o[i + k < n ? i + k : i + k - n];
		if (p == CP_NEAR && beyond(l, n))
			return 0;
	}
	return beyond(l, n) ? 0 : n;
}

static void tri(const xf_vert* a, const xf_vert* b, const xf_vert* c)
{
	u32 cd = clip_dis();
	bool rj = (a->rj & b->rj & c->rj) != 0;
	if (xf_st.cull == 3 || (rj && !(cd & 2)))
	{
		gx_stats.tris_rej++;
		return;
	}
	if (!(a->oc | b->oc | c->oc) || rj || (cd & 1))
	{
		gx_stats.tris_cull += !tri_out(a, b, c);
		return;
	}
	gx_stats.tris_clip++;
	xf_need(a);
	xf_need(b);
	xf_need(c);
	xf_vert pool[XF_CLIP_MAX];
	const xf_vert* l[XF_CLIP_MAX] = { a, b, c };
	u32 n = clip(l, 3, pool);
	//culled : every piece of it (once a triangle in)
	bool out = n < 3;
	for (u32 i = 1; i + 1 < n; i++)
		out = tri_out(l[0], l[i], l[i + 1]) || out;
	gx_stats.tris_cull += !out;
}

//texcoord offset in 1/16 units : none , 1/16 , 1/8 , 1/4 , 1/2 , 1 , 1 , 1 (measured)
static f32 tc_off(u32 sel)
{
	static const u8 o[8] = { 0, 1, 2, 4, 8, 16, 16, 16 };
	return (f32)o[sel & 7] / 16.0f;
}

//adds off to component k (0 s , 1 t) of the coords enabled in en
static void tex_ofs(gx_svtx* v, u32 en, u32 k, f32 off)
{
	if (off == 0)
		return;
	for (u32 i = 0; i < xf_st.ntex; i++)
		if (en & (1 << i))
			v->tex[i][k] += off;
}

//the triangle a b c , none when it has no area
static void tri3(const gx_svtx* a, const gx_svtx* b, const gx_svtx* c, u32 flags)
{
	if ((b->x - a->x) * (c->y - a->y) == (c->x - a->x) * (b->y - a->y))
		return;
	gx_tri* t = gx_tri_new(8);
	t->v[0] = *a;
	t->v[1] = *b;
	t->v[2] = *c;
	t->flags = flags;
}

//the quad p[f] p[f + 1] .. (f wraps at 4) as 2 triangles
static void quad_out(const gx_svtx p[4], u32 f, u32 flags)
{
	for (u32 i = 1; i < 3; i++)
		tri3(&p[f], &p[(f + i) & 3], &p[(f + i + 1) & 3], flags);
}

static void line(const xf_vert* a, const xf_vert* b)
{
	xf_vert na[2];
	u32 cd = clip_dis();
	bool rj = (a->oc & b->oc) != 0;
	if (rj && !(cd & 2))
		return;
	xf_need(a);
	xf_need(b);
	for (u32 p = 0; p < CP_N && (a->oc | b->oc) && !rj && !(cd & 1); p++)
	{
		bool oa = a->oc >> p & 1, ob = b->oc >> p & 1;
		if (oa && ob)
			return;
		if (oa == ob)
			continue;
		xf_vert nv;
		cross(oa ? a : b, oa ? b : a, p, &nv);
		na[ob] = nv;
		(oa ? a : b) = &na[ob];
	}
	s32 dx = b->x - a->x, dy = b->y - a->y;
	s32 ax = dx < 0 ? -dx : dx, ay = dy < 0 ? -dy : dy;
	u32 lp = xf_st.line_pt;
	s32 w = lp & 0xFF;
	bool asp = lp >> 22 & 1, xmaj = ax > (asp ? 2 * ay : ay);
	if (xmaj && asp)
		w >>= 1;
	//p0 p1 : the - side , p3 p2 : the + side
	gx_svtx p[4];
	svtx(a, &p[0]);
	svtx(b, &p[1]);
	p[2] = p[1];
	p[3] = p[0];
	for (u32 i = 0; i < 4; i++)
		(xmaj ? p[i].y : p[i].x) += i < 2 ? -w : w;
	//the offset : s only , on the + side (p2 p3) when x major w/ dx >= 0 or y major w/ dy < 0 (measured)
	f32 off = tc_off(lp >> 16);
	bool neg = (xmaj ? dx : dy) < 0;
	u32 os = xmaj != neg ? 2 : 0;
	tex_ofs(&p[os], xf_st.tc_ofs & 0xFF, 0, off);
	tex_ofs(&p[os + 1], xf_st.tc_ofs & 0xFF, 0, off);
	quad_out(p, neg ? 3 : 0, GX_TRI_LINE);
}

static void point(const xf_vert* a)
{
	if (a->oc && !(clip_dis() & 2))
		return;
	xf_need(a);
	gx_svtx c[4];
	svtx(a, &c[0]);
	c[1] = c[2] = c[3] = c[0];
	u32 lp = xf_st.line_pt;
	s32 h = (lp >> 8) & 0xFF;
	f32 off = tc_off(lp >> 19);
	u32 en = xf_st.tc_ofs >> 8;
	//top left , top right , bottom right , bottom left
	for (u32 i = 0; i < 4; i++)
	{
		c[i].x += i == 1 || i == 2 ? h : -h;
		c[i].y += i & 2 ? h : -h;
	}
	tex_ofs(&c[1], en, 0, off);
	tex_ofs(&c[2], en, 0, off);
	tex_ofs(&c[2], en, 1, off);
	tex_ofs(&c[3], en, 1, off);
	//as (top left , top right , bottom left) (top right , bottom left , bottom right) (measured)
	tri3(&c[0], &c[1], &c[3], GX_TRI_POINT);
	tri3(&c[1], &c[3], &c[2], GX_TRI_POINT);
}

void xf_assemble(u32 prim, const xf_vert* v, u32 n)
{
	switch (prim)
	{
	case GX_PRIM_QUADS:
	case GX_PRIM_QUADS2:
		for (u32 i = 0; i + 3 < n; i += 4)
		{
			tri(&v[i], &v[i + 1], &v[i + 2]);
			tri(&v[i], &v[i + 2], &v[i + 3]);
		}
		//a trailing 3 still draws its first triangle , 1 or 2 nothing (measured)
		if (n % 4 == 3)
			tri(&v[n - 3], &v[n - 2], &v[n - 1]);
		break;
	case GX_PRIM_TRIS:
		for (u32 i = 0; i + 2 < n; i += 3)
			tri(&v[i], &v[i + 1], &v[i + 2]);
		break;
	case GX_PRIM_STRIP:
		for (u32 i = 2; i < n; i++)
		{
			if (i & 1)
				tri(&v[i - 1], &v[i - 2], &v[i]);
			else
				tri(&v[i - 2], &v[i - 1], &v[i]);
		}
		break;
	case GX_PRIM_FAN:
		for (u32 i = 2; i < n; i++)
			tri(&v[0], &v[i - 1], &v[i]);
		break;
	case GX_PRIM_LINES:
		for (u32 i = 0; i + 1 < n; i += 2)
			line(&v[i], &v[i + 1]);
		break;
	case GX_PRIM_LINESTRIP:
		for (u32 i = 1; i < n; i++)
			line(&v[i - 1], &v[i]);
		break;
	case GX_PRIM_POINTS:
		for (u32 i = 0; i < n; i++)
			point(&v[i]);
		break;
	}
}
