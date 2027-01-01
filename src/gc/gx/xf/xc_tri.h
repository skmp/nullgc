#pragma once
//the triangles of a window (xc.h) in two passes : xc_test , 4 at a time , nothing but neon and stores : view volume , area ,
//cull , box , scissor -> the prims' words 0 , 1 and their tiles ; xc_emit , the arm's : for each one left its vertices (new
//ones get a place) , words 2 , 3 , the tile lists . (an a9 waits long for a neon register in an arm one : only through memory)

//triangle i of a window that starts at vertex 0 (o : 1 when the first one of a strip is an odd one)
enum
{
	XT_TRIS,
	XT_QUADS,
	XT_STRIP,
	XT_FAN,
	XT_JOIN,//strips one after the other , a slot for each vertex (xw.tr)
	XT_N
};
#define XT_LIST 8//| XT_TRIS , XT_QUADS : the vertices have places in the window (xc_list.h)
#define XC_TRI (XC_SLOTS / 2 + 2)//a window's , at most (quads)
static struct
{
	alignas(16) u32 w[XC_TRI][2];//the prim's words 0 , 1 (w/o its state header)
	alignas(16) u32 t[XC_TRI];//its first tile
	alignas(16) u32 d[XC_TRI];//tiles more in x , y (halfwords)
	alignas(16) u32 b[XC_TRI + 8];//(xc_test W 2) its tiles : x0 , x1 , y0 , y1 , a byte each
	u32 k[XC_TRI / 4 + 2];//4 triangles , a byte each : 1 drawn , 2 for the clipper
	u32 n, nd, nc;//triangles , drawn , for the clipper
	u32 rej, cull;
} xk;

//what the tests take from the state
static struct
{
	alignas(16) s16 lo_b[4], hi_b[4];//x y x y : less the offset and the bias
	s16 lo[4], hi[4];//scissor
	s16 sh[4];//tiles a row , 1
	u32 oc, rj;//codes that clip , that drop
	bool lim;//the scissor limit can drop triangles (gx_su_lost)
	gx_rs rs;
} xg;

static INLINE int16x8_t xg_v(const s16* p)
{
	int16x4_t v = vld1_s16(p);
	return vcombine_s16(v, v);
}

//T : XT_* , C : BP_GENMODE's cull (0 none , 1 : area < 0 goes , 2 : area > 0)
//cp , xp : codes and x | y << 16 from the first vertex on , nt triangles , odd : a strip's first one is an odd one
//W : 1 the prims' words , their tiles , 2 the tiles as bytes (xc_rec.h)
template<u32 T, u32 C, u32 W = 1>
XC_FN xc_test(const u32* cp, const u32* xp, u32 nt, u32 odd)
{
	const int16x8_t lo_b = xg_v(xg.lo_b), hi_b = xg_v(xg.hi_b), sc_l = xg_v(xg.lo), sc_h = xg_v(xg.hi), row = xg_v(xg.sh);
	const vu4 rjm = vdupq_n_u32(XC_RJ), ocm = vdupq_n_u32(xg.oc), drm = vdupq_n_u32(xg.rj);
	static const u32 idx[4] = { 0, 1, 2, 3 }, alt[5] = { 0, ~0u, 0, ~0u, 0 };
	const vu4 flip = vld1q_u32(alt + odd), ix = vld1q_u32(idx);
	vu4 nrej = vdupq_n_u32(0), ncull = nrej, ndr = nrej, ncl = nrej;
	vu4 ca = nrej, xa = nrej;
	if (T == XT_FAN)
	{
		ca = vld1q_dup_u32(xw.code);
		xa = vld1q_dup_u32(xw.xy);
	}
	u32 *w = xk.w[0], *tp = xk.t, *dp = xk.d, *kp = xk.k, *bp = xk.b;
	const u32* jp = xw.tr + XC_FIRST;
	for (s32 n = (s32)nt; n > 0; n -= 4)
	{
		vu4 cb, cc, xb, xc;
		if (T == XT_TRIS)
		{
			uint32x4x3_t c = vld3q_u32(cp), x = vld3q_u32(xp);
			cp += 12;
			xp += 12;
			ca = c.val[0], cb = c.val[1], cc = c.val[2];
			xa = x.val[0], xb = x.val[1], xc = x.val[2];
		}
		else if (T == XT_QUADS)
		{
			//2 quads
			uint32x2x4_t c = vld4_u32(cp), x = vld4_u32(xp);
			cp += 8;
			xp += 8;
			uint32x2x2_t t = vzip_u32(c.val[0], c.val[0]);
			ca = vcombine_u32(t.val[0], t.val[1]);
			t = vzip_u32(c.val[1], c.val[2]);
			cb = vcombine_u32(t.val[0], t.val[1]);
			t = vzip_u32(c.val[2], c.val[3]);
			cc = vcombine_u32(t.val[0], t.val[1]);
			t = vzip_u32(x.val[0], x.val[0]);
			xa = vcombine_u32(t.val[0], t.val[1]);
			t = vzip_u32(x.val[1], x.val[2]);
			xb = vcombine_u32(t.val[0], t.val[1]);
			t = vzip_u32(x.val[2], x.val[3]);
			xc = vcombine_u32(t.val[0], t.val[1]);
		}
		else
		{
			if (T == XT_STRIP || T == XT_JOIN)
			{
				ca = vld1q_u32(cp);
				xa = vld1q_u32(xp);
				cb = vld1q_u32(cp + 1);
				xb = vld1q_u32(xp + 1);
				cc = vld1q_u32(cp + 2);
				xc = vld1q_u32(xp + 2);
			}
			else
			{
				cb = vld1q_u32(cp);
				xb = vld1q_u32(xp);
				cc = vld1q_u32(cp + 1);
				xc = vld1q_u32(xp + 1);
			}
			cp += 4;
			xp += 4;
		}
		//codes
		vu4 rj = vtstq_u32(vandq_u32(vandq_u32(ca, cb), cc), rjm);
		vu4 cl = vbicq_u32(vtstq_u32(vorrq_u32(vorrq_u32(ca, cb), cc), ocm), rj);
		vu4 on = vcgtq_s32(vdupq_n_s32(n), vreinterpretq_s32_u32(ix));//past the last one : nothing
		vu4 tr = flip;
		if (T == XT_JOIN)
		{
			tr = vld1q_u32(jp);
			jp += 4;
			on = vandq_u32(on, vtstq_u32(tr, tr));
			tr = vreinterpretq_u32_s32(vshrq_n_s32(vreinterpretq_s32_u32(tr), 31));
		}
		vu4 dr = vandq_u32(rj, drm);
		nrej = vsubq_u32(nrej, vandq_u32(dr, on));
		on = vbicq_u32(on, dr);
		cl = vandq_u32(cl, on);
		ncl = vsubq_u32(ncl, cl);
		on = vbicq_u32(on, cl);
		//twice the area , x y in halfwords
		int16x8_t a = vreinterpretq_s16_u32(xa), b = vreinterpretq_s16_u32(xb), c = vreinterpretq_s16_u32(xc);
		int16x8_t e1 = vsubq_s16(b, a), e2 = vrev32q_s16(vsubq_s16(c, a));
		int32x4x2_t m = vuzpq_s32(vmull_s16(vget_low_s16(e1), vget_low_s16(e2)), vmull_s16(vget_high_s16(e1), vget_high_s16(e2)));
		vs4 ar = vsubq_s32(m.val[0], m.val[1]);
		vu4 ok;
		if (!C)
			ok = vtstq_s32(ar, ar);
		else
		{
			if (T == XT_STRIP || T == XT_JOIN)
				ar = vsubq_s32(veorq_s32(ar, vreinterpretq_s32_u32(tr)), vreinterpretq_s32_u32(tr));
			ok = C == 1 ? vcgtq_s32(ar, vdupq_n_s32(0)) : vcltq_s32(ar, vdupq_n_s32(0));
		}
		ncull = vsubq_u32(ncull, vbicq_u32(on, ok));
		on = vandq_u32(on, ok);
		//the box : floor((min + 5) / 12) , floor((max - 6) / 12) (a product's top bits , exact for -270 .. 32000)
		int16x8_t l = vminq_s16(vminq_s16(a, b), c), h = vmaxq_s16(vmaxq_s16(a, b), c);
		l = vshrq_n_s16(vqdmulhq_n_s16(vaddq_s16(l, vdupq_n_s16(5 + 264)), 10923), 2);
		h = vshrq_n_s16(vqdmulhq_n_s16(vaddq_s16(h, vdupq_n_s16(264 - 6)), 10923), 2);
		l = vmaxq_s16(vsubq_s16(l, lo_b), sc_l);
		h = vminq_s16(vsubq_s16(h, hi_b), sc_h);
		vu4 em = vreinterpretq_u32_u16(vcgtq_s16(l, h));
		on = vbicq_u32(on, vtstq_u32(em, em));
		ndr = vsubq_u32(ndr, on);
		//words 0 , 1 : x0 y0 x1 y1 , 10 bits each
		if (W == 1)
		{
			vu4 lu = vreinterpretq_u32_s16(l), hu = vreinterpretq_u32_s16(h);
			vu4 wl = vsliq_n_u32(lu, vshrq_n_u32(lu, 16), 10), wh = vsliq_n_u32(hu, vshrq_n_u32(hu, 16), 10);
			uint32x4x2_t o;
			o.val[0] = vsliq_n_u32(wl, wh, 20);
			o.val[1] = vshrq_n_u32(vshlq_n_u32(wh, 12), 24);
			vst2q_u32(w, o);
			w += 8;
		}
		//tiles
		if (W == 2)
		{
			vst1q_s16((s16*)bp, vorrq_s16(vshrq_n_s16(l, 5), vshlq_n_s16(vshrq_n_s16(h, 5), 8)));
			bp += 4;
		}
		else
		{
			int16x8_t tl = vshrq_n_s16(l, 5), td = vsubq_s16(vshrq_n_s16(h, 5), tl);
			vst1q_s32((s32*)tp, vpaddlq_s16(vmulq_s16(tl, row)));
			vst1q_s16((s16*)dp, td);
			tp += 4;
			dp += 4;
		}
		//1 or 2
		vu4 kk = vorrq_u32(vshrq_n_u32(on, 31), vshlq_n_u32(vshrq_n_u32(cl, 31), 1));
		uint8x8_t kb = vmovn_u16(vcombine_u16(vmovn_u32(kk), vmovn_u32(kk)));
		vst1_lane_u32(kp, vreinterpret_u32_u8(kb), 0);
		kp++;
	}
	//the counts , 4 pairs
	uint32x4x2_t z = vzipq_u32(nrej, ncull), y = vzipq_u32(ndr, ncl);
	uint32x4x2_t s = { { vaddq_u32(z.val[0], z.val[1]), vaddq_u32(y.val[0], y.val[1]) } };
	uint32x2_t rc = vadd_u32(vget_low_u32(s.val[0]), vget_high_u32(s.val[0])), dc = vadd_u32(vget_low_u32(s.val[1]), vget_high_u32(s.val[1]));
	xk.n = nt;
	vst1_u32(&xk.rej, rc);
	vst1_u32(&xk.nd, dc);
}

#define XT_C(T) { xc_test<T, 0>, xc_test<T, 1>, xc_test<T, 2> }
#define XT_CB(T) { xc_test<T, 0, 2>, xc_test<T, 1, 2>, xc_test<T, 2, 2> }
typedef void xc_test_fn(const u32* cp, const u32* xp, u32 nt, u32 odd);
static xc_test_fn* const xt_test[XT_N][3] = { XT_C(0), XT_C(1), XT_C(2), XT_C(3), XT_C(4) };
static xc_test_fn* const xt_testb[XT_N][3] = { XT_CB(0), XT_CB(1), XT_CB(2), XT_CB(3), XT_CB(4) };//x1_gbin's

//---- the arm's side
static gx_csink* xs;//the draw's , 0 : no triangle yet , or nothing is drawn
static bool xs_on;//cbegin was called (this piece)
static bool xs_put;//the draw has a prim already
static u32 xs_seg;//the segment at[] is about
//a prim's reference (gx_csink recs) : the word it's at << xs_rs | xs_r1
static u32 xs_rs, xs_r1;
//triangles in the arena , w/ recs : in records of 8 , alone and why
enum
{
	XR_REC,
	XR_TODAY,//lines , points , no kernel
	XR_CLIP,//their window has one for the clipper , or the lists are near their end
	XR_STATE,//multisampling , a scissor above line 32 (COMMANDS.md 5.4.2)
	XR_ONE,//one that isn't in a strip
	XR_FAN,//the first vertex is too far away
	XR_KEPT,//a strip's two kept vertices aren't behind each other
	XR_FEW,//their window has a position kernel , the one before was mostly rejected
	XR_N
};
static u64 xs_rn[XR_N];
static u32 xs_why = XR_TODAY;//xc_put's
static struct
{
	u32 vw, vb;//words , bytes a vertex
	u32 sz;//bytes of a vertex in the stream
	bool hash;//look for the same vertices (not in strips)
	u32 n;//vertices to do
	u32 at;//the next one's place
	u8* o;//and where it's written
	const u8* s[XC_SLOTS];
} xe;
//the vertices of the piece that are in the segment , by the position's bits (the last one in each place) . the same bytes
//in the stream are the same vertex , in any window of it
#define XC_VH 256
struct xc_vh
{
	u32 h;
	u32 ep;//xe_ep : not from an earlier piece or segment (s is gone)
	const u8* s;
	u32 at;
};
alignas(16) static xc_vh xe_h[XC_VH];
static u32 xe_ep;

static bool xc_begin();//xc_sel.h
//the backend's side of the draw , from its first triangle on , false : nothing is drawn
static INLINE bool xc_begun()
{
	return xs_on ? xs != 0 : xc_begin();
}
//(for the test : which kernels ran)
bool xc_cov;
static void xc_mark(const void* f);
#define XC_MARK(f)                       \
	if (__builtin_expect(xc_cov, 0)) \
		xc_mark((const void*)(f))
static INLINE void xc_run(const xc_st* st, const u8* const* s, u32 n, u8* o)
{
	for (; st->fn; st += st->skip)
	{
		XC_MARK(st->fn);
		st->fn(st, s, n, o);
	}
}

//the bytes of two vertices in the stream (they end at a and b)
static INLINE bool xc_same(const u8* a, const u8* b, u32 sz)
{
	if (sz < 4)
		return !sz || !((xc_u32(a - 4) ^ xc_u32(b - 4)) >> (32 - sz * 8));
	//what isn't whole words , w/ some of the last one
	if (sz & 3 && xc_u32(a - 4) != xc_u32(b - 4))
		return false;
	a -= sz;
	b -= sz;
	u32 n = sz / 4;
#define XC_W(k)                                       \
	case (k) + 1:                                 \
		if (xc_u32(a + (k) * 4) != xc_u32(b + (k) * 4)) \
			return false;                 \
		__attribute__((fallthrough));
	for (;; n -= 12, a += 48, b += 48)
		switch (n)
		{
		default:
			XC_W(11)
			XC_W(10)
			XC_W(9)
			XC_W(8)
			XC_W(7)
			XC_W(6)
			XC_W(5)
			XC_W(4)
			XC_W(3)
			XC_W(2)
			XC_W(1)
			XC_W(0)
		case 0:
			if (n <= 12)
				return true;
		}
#undef XC_W
}

//a place for vertex i
static INLINE u32 xc_place(u32 i)
{
	GXC(gxc_new(i, false));
	u32 a = xe.at;
	u8* o = xe.o;
	xe.at = a + xe.vw / 2;
	xe.o = o + xe.vb;
	vst1q_u32((u32*)o, vld1q_u32(xw.v[i]));
	xe.s[xe.n++] = xw.s[i];
	xw.at[i] = a;
	return a;
}
//vertex i isn't in the segment : a place for it , or another one w/ the same bytes
static __attribute__((noinline)) u32 xc_new(u32 i)
{
	const u8* s = xw.s[i];
	if (xe.hash)
	{
		//(xw.v isn't always there : x1_whole)
		const u32 h = xw.xy[i] * 0x9E3779B1u ^ ((const u32*)xw.p[i / 4][2])[i & 3] * 0x85EBCA77u;
		xc_vh* e = &xe_h[h / (0x80000000u / (XC_VH / 2))];
		if (e->h == h && e->ep == xe_ep && xc_same(e->s, s, xe.sz))
		{
			GXC(gxc_new(i, true));
			return xw.at[i] = e->at;
		}
		e->h = h;
		e->ep = xe_ep;
		e->s = s;
		e->at = xe.at;
	}
	return xc_place(i);
}
//(a strip has hardly a vertex twice : not looked for , a list's were already)
template<u32 T>
static INLINE u32 xc_at(u32 i)
{
	u32 a = xw.at[i];
	return __builtin_expect(a != XC_NONE, 1) ? a : T == XT_STRIP || T == XT_JOIN || T & XT_LIST ? xc_place(i)
	                                                                                            : xc_new(i);
}

//no vertex of the window is in the arena
static void xc_forget()
{
	memset(xw.at, 0xFF, sizeof(xw.at));
	xe_ep++;
	GXC(gxc_empty(true));
}

//room for np prims and nv vertices w/ nr references , then the prims go to the words from the returned place on (*o : its
//offset in the arena) , the vertices after them
static u32* xc_open_run(u32 np, u32 nv, u32 nr, u32* o)
{
	gx_csink* k = xs;
	gx_cs_room(k, np * 4 + nv * xe.vw + 2, nr);
	if (k->seg != xs_seg)
	{
		xs_seg = k->seg;
		xc_forget();
	}
	u32 at = k->at;
	u32* w = k->w;
	if (at & 3)
	{
		w[0] = w[1] = 0;
		w += 2;
		at += 2;
	}
	*o = at;
	xe.n = 0;
	xe.at = at / 2 + np * 2;
	xe.o = (u8*)(w + np * 4);
	return w;
}
//the attributes of the vertices so far , the first one at o
static const xc_st* xc_steps;//0 : not built yet
static const xc_st* xc_dsteps();//xc_sel.h : builds them
static bool x1_whole;//the rest of the draw has a vertex kernel (xc_one.h) : it does all of a vertex , xw.v isn't looked at
static void x1_attrs(const u8* const* s, u32 n, u8* o);
static void xc_attrs(u8* o)
{
	u32 n = xe.n;
	if (!n)
		return;
	for (u32 i = n; i & 3; i++)
		xe.s[i] = xe.s[n - 1];
	if (x1_whole)
		x1_attrs(xe.s, n, o);
	else
		xc_run(xc_dsteps(), xe.s, (n + 3) & ~3u, o);
}
//more than XC_WIN of them : as many at once as the steps' buffers hold
static __attribute__((noinline)) void xc_attrsl(u8* o)
{
	const u32 n = xe.n;
	for (u32 i = n; i & 3; i++)
		xe.s[i] = xe.s[n - 1];
	if (x1_whole)
	{
		x1_attrs(xe.s, n, o);
		return;
	}
	const xc_st* const l = xc_dsteps();
	for (u32 i = 0; i < n; i += XC_WIN, o += XC_WIN * xe.vb)
		xc_run(l, xe.s + i, n - i < XC_WIN ? (n - i + 3) & ~3u : XC_WIN, o);
}
//all of it to the arena
static INLINE void xc_put(u32 np, u32 nr)
{
	xs_put = true;
	xs_rn[xs_why] += np;
	GXC(gxc_put((u32)((u32*)xe.o - xs->w), np, nr));
	xs->put(xs, (u32)((u32*)xe.o - xs->w), np, nr);
}

//the reference of the prim at word o
static INLINE u32 xc_rf(u32 o)
{
	return o << xs_rs | xs_r1;
}
//the prim w/ the reference o in the lists of its tiles , how many
static INLINE u32 xc_bin(gx_csink* k, u32 t, u32 d, u32 o)
{
	if (__builtin_expect(!d, 1))
	{
		gx_cs_ref(k, t, o);
		return 1;
	}
	u32 nx = (d & 0xFFFF) + 1, ny = (d >> 16) + 1;
	for (u32 y = 0; y < ny; y++, t += GX_TILES_X)
		for (u32 x = 0; x < nx; x++)
			gx_cs_ref(k, t + x, o);
	return nx * ny;
}
static INLINE void xc_prim(u32* w, u32 w0, u32 w1, u32 a, u32 b, u32 c)
{
	w[0] = w0;
	w[1] = w1;
	w[2] = a | b << 21;
	w[3] = b >> 11 | c << 10;
}

//the references of the drawn ones in groups [g , e)
static __attribute__((noinline)) u32 xc_refs(u32 g, u32 e)
{
	u32 r = 0;
	for (; g < e; g++)
		for (u32 m = xk.k[g] & 0x01010101; m; m &= m - 1)
		{
			u32 d = xk.d[g * 4 + (__builtin_ctz(m) >> 3)];
			r += ((d & 0xFFFF) + 1) * ((d >> 16) + 1);
		}
	return r;
}

//triangle i's vertices (window indices)
template<u32 T>
static INLINE void xc_ix(u32 v, u32 i, u32 odd, u32* a, u32* b, u32* c)
{
	if (T == XT_TRIS)
	{
		*a = v + i * 3;
		*b = *a + 1;
		*c = *a + 2;
	}
	else if (T == XT_QUADS)
	{
		*a = v + (i & ~1u) * 2;
		*b = *a + 1 + (i & 1);
		*c = *a + 2 + (i & 1);
	}
	else if (T == XT_STRIP || T == XT_JOIN)
	{
		u32 o = T == XT_JOIN ? xw.tr[v + i] >> 31 : (i ^ odd) & 1;
		*a = v + i + o;
		*b = v + i + 1 - o;
		*c = v + i + 2;
	}
	else
	{
		*a = 0;
		*b = v + i;
		*c = v + i + 1;
	}
}

static void xc_clip3(u32 a, u32 b, u32 c);//xc_clip.h
static const u8* xq_ix;
static u32 xq_nv;//how many
template<u32 T>
static INLINE void xc_map(u32* a, u32* b, u32* c)
{
	if (!(T & XT_LIST))
		return;
	*a = xq_ix[*a];
	*b = xq_ix[*b];
	*c = xq_ix[*c];
}
//the triangles xc_test left (a clipped one ends a run)
template<u32 T>
XC_FN xc_emit(u32 v, u32 odd)
{
	const u32 nv = T & XT_LIST ? xq_nv : XC_WIN;
	u32 g = 0, ng = (xk.n + 3) / 4, np = xk.nd, m = ng ? xk.k[0] : 0;
	if (__builtin_expect(xk.nc != 0, 0))
	{
		//in order : the ones up to each that is clipped
		for (;;)
		{
			//np : drawn before the next one
			np = 0;
			u32 h = g, q = m;
			for (; h < ng; q = ++h < ng ? xk.k[h] : 0)
			{
				u32 cl = q & 0x02020202;
				if (cl)
				{
					np += (u32)__builtin_popcount(q & 0x01010101 & ((cl & (0 - cl)) - 1));
					break;
				}
				np += (u32)__builtin_popcount(q);
			}
			if (np && xc_begun())
			{
				u32 o, nr = 0, *w = xc_open_run(np, np * 3 < nv ? np * 3 : nv, xc_refs(g, h + 1 < ng ? h + 1 : ng), &o), *p = w;
				gx_csink* k = xs;
				u32 rf = xc_rf(o);
				const u32 rn = 4u << xs_rs;
				for (u32 left = np; left; left--, p += 4, rf += rn)
				{
					while (!m)
						m = xk.k[++g];
					u32 i = g * 4 + ((u32)__builtin_ctz(m) >> 3), a, b, c;
					m &= m - 1;
					xc_ix<(T & ~(u32)XT_LIST)>(v, i, odd, &a, &b, &c);
					xc_map<T>(&a, &b, &c);
					a = xc_at<T>(a);
					b = xc_at<T>(b);
					c = xc_at<T>(c);
					xc_prim(p, xk.w[i][0], xk.w[i][1] | k->st, a, b, c);
					nr += xc_bin(k, xk.t[i], xk.d[i], rf);
				}
				(T & XT_LIST ? xc_attrsl : xc_attrs)((u8*)(w + np * 4));
				xc_put(np, nr);
			}
			if (h >= ng)
				return;
			g = h;
			//(q : what's left of the group , from the clipped one on)
			q &= ~(((q & 0x02020202) & (0 - (q & 0x02020202))) - 1);
			u32 i = g * 4 + ((u32)__builtin_ctz(q) >> 3), a, b, c;
			m = q & (q - 1);
			xc_ix<(T & ~(u32)XT_LIST)>(v, i, odd, &a, &b, &c);
			xc_map<T>(&a, &b, &c);
			xc_clip3(a, b, c);
		}
	}
	if (!np || !xc_begun())
		return;
	//(the exact count only when the lists are near their end)
	u32 rm = np * GX_TILES;
	if (rm > xs->cl)
		rm = xc_refs(0, ng);
	u32 o, nr = 0, *w = xc_open_run(np, np * 3 < nv ? np * 3 : nv, rm, &o), *p = w;
	gx_csink* k = xs;
	const u32 st = k->st, rn = 4u << xs_rs;
	u32 rf = xc_rf(o);
	for (; g < ng; m = xk.k[++g])
	{
		for (; m; m &= m - 1, p += 4, rf += rn)
		{
			u32 i = g * 4 + ((u32)__builtin_ctz(m) >> 3), a, b, c;
			xc_ix<(T & ~(u32)XT_LIST)>(v, i, odd, &a, &b, &c);
			xc_map<T>(&a, &b, &c);
			a = xc_at<T>(a);
			b = xc_at<T>(b);
			c = xc_at<T>(c);
			xc_prim(p, xk.w[i][0], xk.w[i][1] | st, a, b, c);
			nr += xc_bin(k, xk.t[i], xk.d[i], rf);
		}
	}
	(T & XT_LIST ? xc_attrsl : xc_attrs)((u8*)(w + np * 4));
	xc_put(np, nr);
}
typedef void xc_emit_fn(u32 v, u32 odd);
static xc_emit_fn* const xt_emit[XT_N] = { xc_emit<0>, xc_emit<1>, xc_emit<2>, xc_emit<3>, xc_emit<4> };

//the scissor limit (gx_su_lost) : takes the lost ones out
template<u32 T>
XC_FN xc_limit(const u32* xy, u32 v, u32 odd)
{
	for (u32 g = 0; g * 4 < xk.n; g++)
		for (u32 m = xk.k[g] & 0x01010101; m; m &= m - 1)
		{
			u32 s = (u32)__builtin_ctz(m), i = g * 4 + (s >> 3), k[3];
			xc_ix<T>(v, i, odd, &k[0], &k[1], &k[2]);
			s32 x[3], y[3];
			for (u32 j = 0; j < 3; j++)
			{
				x[j] = (s16)xy[k[j]];
				y[j] = (s32)xy[k[j]] >> 16;
			}
			if (!gx_su_lost(&xg.rs, x, y))
				continue;
			xk.k[g] &= ~(1u << s);
			xk.nd--;
		}
}
typedef void xc_limit_fn(const u32* xy, u32 v, u32 odd);
static xc_limit_fn* const xt_limit[XT_N] = { xc_limit<0>, xc_limit<1>, xc_limit<2>, xc_limit<3>, xc_limit<4> };
