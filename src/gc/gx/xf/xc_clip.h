#pragma once
//what doesn't go through xc_emit (xc.h) : triangles for the clipper , lines and points

static const xc_st* xc_fsteps();//xc_sel.h : the steps w/ the texcoords in xb_out , the colors in xb_lit

//up to 4 of the window's vertices as the clipper takes them
static void xc_full(const u32* ix, u32 n, xf_vert* o)
{
	const u8* s[4];
	for (u32 k = 0; k < 4; k++)
		s[k] = xw.s[ix[k < n ? k : n - 1]];
	u32 t[4 * 4];
	xc_run(xc_fsteps(), s, 4, (u8*)t);
	for (u32 k = 0; k < n; k++, o++)
	{
		u32 i = ix[k], c = xw.code[i];
		for (u32 j = 0; j < 4; j++)
			o->a[j] = xw.p[i / 4][j][i & 3];
		o->oc = c & XC_OC;
		o->rj = c >> XC_RJ_SH & 63;
		o->x = (s16)xw.xy[i];
		o->y = (s32)xw.xy[i] >> 16;
		o->z = (f32)(xw.v[i][1] >> 1);//(nobody reads it of a vertex that isn't new , and it isn't there w/ x1_whole)
		o->src = 0;
		for (u32 j = 0; j < 2; j++)
		{
			uint16x8_t v = vmovl_u8(vreinterpret_u8_u32(vld1_dup_u32(&xb_lit[j][k])));
			vf4 f = vmulq_n_f32(vcvtq_f32_u32(vmovl_u16(vget_low_u16(v))), 1.0f / 255.0f * 256);
			vst1q_f32(&o->a[XV_C + j * 4], j < xf_st.ncol ? f : vdupq_n_f32(0));
		}
		for (u32 j = 0; j < 8; j++)
			for (u32 l = 0; l < 3; l++)
				o->a[XV_T + j * 3 + l] = xb_out[j][l][k];
	}
}

//the clipper's vertex packed
static struct
{
	alignas(16) f32 n[4][4];//texture sizes , 2 texcoords a row
	u32 nc, nt, qo;
} xp;
static void xc_pack(const xf_vert* v, u32* w)
{
	f32 iw = 1.0f / v->a[3] * XC_RCP1;
	iw = iw == iw ? iw : 0;
	w[0] = ((u32)v->x & 0xFFFF) | (u32)v->y << 16;
	w[1] = (v->z >= 16777215.0f ? 0xFFFFFF : v->z > 0 ? (u32)(s32)v->z
	                                                  : 0)
	       << 1;
	w[2] = 0;
	memcpy(&w[3], &iw, 4);
	u32* o = w + 4;
	for (u32 c = 0; c < xp.nc; c++)
	{
		int32x4_t t = vmaxq_s32(vminq_s32(vcvtq_s32_f32(vld1q_f32(&v->a[XV_C + c * 4])), vdupq_n_s32(255)), vdupq_n_s32(0));
		uint8x8_t b = vmovn_u16(vcombine_u16(vmovn_u32(vreinterpretq_u32_s32(t)), vdup_n_u16(0)));
		vst1_lane_u32(c ? w + 4 : w + 2, vreinterpret_u32_u8(b), 0);
		if (c)
		{
			w[5] = 0;
			o = w + 6;
		}
	}
	const f32* t = &v->a[XV_T];
	const float32x2_t vi = vdup_n_f32(iw);
	u32* q = o + xp.nt * 2;
	for (u32 i = 0; i < xp.nt; i += 2, t += 6, o += 4, q += 2)
	{
		//2 texcoords (the last one w/ whatever comes next , cut off)
		vf4 st = vcombine_f32(vld1_f32(t), vld1_f32(t + 3));
		float32x2_t qq = vld1_lane_f32(t + 5, vld1_dup_f32(t + 2), 1), r = vdup_n_f32(1);
		if (t[2] != 1 || t[5] != 1)
			r = vset_lane_f32(1.0f / t[2], vset_lane_f32(1.0f / t[5], r, 1), 0);
		st = vmulq_f32(st, vcombine_f32(vdup_lane_f32(r, 0), vdup_lane_f32(r, 1)));
		vu4 u = xc_tcv(st, vmulq_f32(st, vld1q_f32(xp.n[i / 2])));
		vst1_u32(o, vget_low_u32(u));
		if (i + 1 < xp.nt)
			vst1_u32(o + 2, vget_high_u32(u));
		if (!xp.qo)
			continue;
		float32x2_t W = vmul_f32(vi, qq);
		vst1_u32(q, vand_u32(vreinterpret_u32_f32(W), vceq_f32(W, W)));
		if (i + 1 >= xp.nt)
			q[1] = 0;
	}
	//the ones the xf doesn't make : 0 0 1
	for (u32 i = xf_st.ntex; i < xp.nt; i++)
	{
		o = w + (xp.nc == 2 ? 6 : 4);
		o[i * 2] = o[i * 2 + 1] = 0;
		if (xp.qo)
			memcpy(&o[xp.nt * 2 + i], &iw, 4);
	}
}

//the box of a triangle , w/ x y in any order of size ; false : none . (one at a time , xc_test's numbers)
static bool xc_box(const xf_vert* a, const xf_vert* b, const xf_vert* c, u32 w[2], u32* t, u32* d)
{
	const s32 x[3] = { a->x, b->x, c->x }, y[3] = { a->y, b->y, c->y };
	s32 ar = (x[1] - x[0]) * (y[2] - y[0]) - (x[2] - x[0]) * (y[1] - y[0]);
	if (!ar || xf_st.cull == (ar < 0 ? 1u : 2u))
		return false;
	gx_stats.tris++;
	if (xg.lim && gx_su_lost(&xg.rs, x, y))
		return false;
	int16x4_t p = vreinterpret_s16_u32(vdup_n_u32((u32)x[0] | (u32)y[0] << 16)), q = vreinterpret_s16_u32(vdup_n_u32((u32)x[1] | (u32)y[1] << 16)), r = vreinterpret_s16_u32(vdup_n_u32((u32)x[2] | (u32)y[2] << 16));
	int16x4_t l = vmin_s16(vmin_s16(p, q), r), h = vmax_s16(vmax_s16(p, q), r);
	l = vshr_n_s16(vqdmulh_n_s16(vadd_s16(l, vdup_n_s16(5 + 264)), 10923), 2);
	h = vshr_n_s16(vqdmulh_n_s16(vadd_s16(h, vdup_n_s16(264 - 6)), 10923), 2);
	l = vmax_s16(vsub_s16(l, vld1_s16(xg.lo_b)), vld1_s16(xg.lo));
	h = vmin_s16(vsub_s16(h, vld1_s16(xg.hi_b)), vld1_s16(xg.hi));
	s16 lo[4], hi[4];
	vst1_s16(lo, l);
	vst1_s16(hi, h);
	if (lo[0] > hi[0] || lo[1] > hi[1])
		return false;
	u32 x0 = (u32)lo[0], y0 = (u32)lo[1], x1 = (u32)hi[0], y1 = (u32)hi[1];
	w[0] = x0 | y0 << 10 | x1 << 20 | y1 << 30;
	w[1] = y1 >> 2;
	*t = y0 / 32 * GX_TILES_X + x0 / 32;
	*d = (x1 / 32 - x0 / 32) | (y1 / 32 - y0 / 32) << 16;
	return true;
}

//through the clipper (xf_prim.cpp's) : its own vertices are shared w/ the other triangles , the new ones come after them
static __attribute__((noinline)) void xc_clip3(u32 a, u32 b, u32 c)
{
	gx_stats.tris_clip++;
	const u32 ix[3] = { a, b, c };
	xf_vert in[3], pool[XF_CLIP_MAX];
	const xf_vert* l[XF_CLIP_MAX] = { &in[0], &in[1], &in[2] };
	xc_full(ix, 3, in);
	u32 n = clip(l, 3, pool), t0 = gx_stats.tris, np = 0, nr = 0;
	struct
	{
		u32 i, w[2], t, d;
	} q[XF_CLIP_MAX];
	for (u32 i = 1; i + 1 < n; i++)
	{
		if (!xc_box(l[0], l[i], l[i + 1], q[np].w, &q[np].t, &q[np].d))
			continue;
		q[np].i = i;
		nr += ((q[np].d & 0xFFFF) + 1) * ((q[np].d >> 16) + 1);
		np++;
	}
	gx_stats.tris_cull += n >= 3 && gx_stats.tris == t0;
	if (!np || !xc_begun())
		return;
	u32 o, *w = xc_open_run(np, n, nr, &o), at[XF_CLIP_MAX];
	for (u32 i = 0; i < n; i++)
		if (l[i] >= in && l[i] < in + 3)
			at[i] = xc_at<XT_N>(ix[l[i] - in]);
	xc_attrs((u8*)(w + np * 4));
	for (u32 i = 0; i < n; i++)
	{
		if (l[i] >= in && l[i] < in + 3)
			continue;
		at[i] = xe.at;
		xc_pack(l[i], (u32*)xe.o);
		xe.at += xe.vw / 2;
		xe.o += xe.vb;
	}
	gx_csink* k = xs;
	for (u32 j = 0; j < np; j++)
	{
		xc_prim(w + j * 4, q[j].w[0], q[j].w[1] | k->st, at[0], at[q[j].i], at[q[j].i + 1]);
		xc_bin(k, q[j].t, q[j].d, xc_rf(o + j * 4));
	}
	xc_put(np, nr);
}

//---- lines and points : each two triangles w/ 4 vertices of its own , the attributes of its one or two vertices , moved
//texcoords on some of them
#define XC_ITEMS 10
struct xc_item
{
	const u32* w[4];//packed , but for x y
	u32 xy[4];
	u8 ix[6];//the triangles
	u8 os[4];//bit 0 : the offset on s , 1 : on t
};
static xc_item xi[XC_ITEMS];
static u32 xi_n;
alignas(16) static u32 xi_w[XC_WIN + 4][XC_VW];//the window's vertices packed (xe.vb apart)
alignas(16) static u32 xi_c[XC_ITEMS][2][XC_VW];//the clipped ones

//the texcoord word w of 2 coordinates + of in 1/16 texels (2^20 at most) , at g's scale
static INLINE uint32x2_t xi_ofs(uint32x2_t w, int32x2_t of)
{
	const int32x2_t one = vdup_n_s32(1);
	int32x2_t g = vreinterpret_s32_u32(vshr_n_u32(w, 28)), sh = vmax_s32(g, one), v = vshr_n_s32(vshl_n_s32(vreinterpret_s32_u32(w), 5), 5);
	//half the sum fits (2^30 + 2^25) , its last bit apart
	int32x2_t h = vadd_s32(vshr_n_s32(v, 1), vshl_s32(of, vsub_s32(vdup_n_s32(11), sh)));
	int32x2_t b = vsub_s32(vdup_n_s32(33), vclz_s32(veor_s32(h, vshr_n_s32(h, 31))));//the sum's bits
	//past 26 : more g and less bits , up to 7 (it wraps there)
	int32x2_t up = vmin_s32(vmax_s32(vsub_s32(b, vdup_n_s32(26)), vdup_n_s32(0)), vsub_s32(vdup_n_s32(7), sh));
	v = vbsl_s32(vceq_s32(up, vdup_n_s32(0)), vsli_n_s32(v, h, 1), vshl_s32(h, vsub_s32(one, up)));
	//(g 0 and 1 have one scale , 1 is for 26 bits)
	int32x2_t g0 = vand_s32(vreinterpret_s32_u32(vclt_s32(b, vdup_n_s32(26))), vreinterpret_s32_u32(vceq_s32(sh, one)));
	int32x2_t g1 = vadd_s32(vadd_s32(sh, g0), up);
	return vsli_n_u32(vbic_u32(vreinterpret_u32_s32(v), vdup_n_u32(0xF8000000)), vreinterpret_u32_s32(g1), 28);
}

//en : the coordinates w/ an offset , of16 : it in 1/16
static __attribute__((noinline)) void xi_flush(u32 en, u32 of16)
{
	static const u32 zero[XC_ITEMS * 6 + 4] = {};
	alignas(16) u32 xy[XC_ITEMS * 6 + 4];
	u32 n = xi_n;
	xi_n = 0;
	for (u32 i = 0; i < n; i++)
		for (u32 k = 0; k < 6; k++)
			xy[i * 6 + k] = xi[i].xy[xi[i].ix[k]];
	//(past the end : read , not used)
	for (u32 i = n * 6; i & 3 || i < 12; i++)
		xy[i] = 0;
	xt_test[XT_TRIS][0](zero, xy, n * 2, 0);
	if (xg.lim)
		xt_limit[XT_TRIS](xy, 0, 0);
	gx_stats.tris += n * 2 - xk.cull;
	u32 np = xk.nd;
	if (!np || !xc_begun())
		return;
	u32 rm = xc_refs(0, (n * 2 + 3) / 4), o, *w = xc_open_run(np, n * 4, rm, &o), *p = w, nr = 0;
	gx_csink* k = xs;
	const u32 vw = xe.vw, tw = xp.nc == 2 ? 6 : 4;
	for (u32 i = 0; i < n; i++)
	{
		const xc_item* t = &xi[i];
		u32 at = xe.at, on = 0;
		for (u32 j = 0; j < 2; j++)
		{
			u32 q = i * 2 + j;
			if (!(xk.k[q / 4] >> (q & 3) * 8 & 1))
				continue;
			const u8* x = t->ix + j * 3;
			on |= 1;
			xc_prim(p, xk.w[q][0], xk.w[q][1] | k->st, at + x[0] * vw / 2, at + x[1] * vw / 2, at + x[2] * vw / 2);
			nr += xc_bin(k, xk.t[q], xk.d[q], xc_rf(o));
			p += 4;
			o += 4;
		}
		if (!on)
			continue;
		for (u32 j = 0; j < 4; j++, xe.o += xe.vb, xe.at += vw / 2)
		{
			u32* v = (u32*)xe.o;
			const u32* f = t->w[j];
			for (u32 l = 0; l < vw; l += 2)
				vst1_u32(v + l, vld1_u32(f + l));
			v[0] = t->xy[j];
			if (!t->os[j])
				continue;
			for (u32 e = en, c = 0; e; e >>= 1, c++)
			{
				if (!(e & 1))
					continue;
				const f32* ts = &xp.n[c / 2][(c & 1) * 2];
				const s32 ot[2] = { t->os[j] & 1 ? (s32)(of16 * (u32)ts[0]) : 0, t->os[j] & 2 ? (s32)(of16 * (u32)ts[1]) : 0 };
				vst1_u32(v + tw + c * 2, xi_ofs(vld1_u32(v + tw + c * 2), vld1_s32(ot)));
			}
		}
	}
	xc_put(np, nr);
}

//the window's vertices nd (bits by their index) packed into xi_w
static void xi_pack(const u32* nd, u32 v, u32 n)
{
	u32 m = 0;
	const u8* s[XC_WIN + 4];
	u8* o = (u8*)xi_w;
	for (u32 i = v; i < v + n; i++)
	{
		if (!nd[i])
			continue;
		s[m++] = xw.s[i];
		vst1q_u32((u32*)o, vld1q_u32(xw.v[i]));
		o += xe.vb;
	}
	if (!m)
		return;
	for (u32 i = m; i & 3; i++)
		s[i] = s[m - 1];
	xc_run(xc_dsteps(), s, (m + 3) & ~3u, (u8*)xi_w);
}

static const u8 xi_off[8] = { 0, 1, 2, 4, 8, 16, 16, 16 };//tc_off , in 1/16

//lines (xf_prim.cpp : line) , STRIP : a line strip . from vertex v on , n of them
template<bool STRIP>
XC_FN xc_lines(u32 v, u32 n)
{
	const u32 cd = clip_dis(), lp = xf_st.line_pt, st = STRIP ? 1 : 2, e = v + n;
	const u32 en = xf_st.tc_ofs & 0xFF & ((1u << (xf_st.ntex < xp.nt ? xf_st.ntex : xp.nt)) - 1), of16 = xi_off[lp >> 16 & 7];
	const bool asp = lp >> 22 & 1;
	u32 nd[XC_WIN + 1] = {}, any = 0;
	for (u32 i = v; i + 1 < e; i += st)
	{
		u32 on = !(xw.code[i] & xw.code[i + 1] & XC_OC) || (cd & 2);
		nd[i] |= on;
		nd[i + 1] |= on;
		any |= on;
	}
	if (!any)
		return;
	xi_pack(nd, v, n);
	//places
	const u32* w[XC_WIN];
	const u8* o = (const u8*)xi_w;
	for (u32 i = v; i < e; i++)
	{
		w[i] = (const u32*)o;
		o += nd[i] ? xe.vb : 0;
	}
	for (u32 i = v; i + 1 < e; i += st)
	{
		const u32 ca = xw.code[i], cb = xw.code[i + 1];
		bool rj = ca & cb & XC_OC;
		if (rj && !(cd & 2))
			continue;
		const u32 *wa = w[i], *wb = w[i + 1];
		if (((ca | cb) & XC_OC) && !rj && !(cd & 1))
		{
			const u32 ix[2] = { i, i + 1 };
			xf_vert in[2], na[2];
			const xf_vert *a = &in[0], *b = &in[1];
			xc_full(ix, 2, in);
			bool out = false;
			for (u32 p = 0; p < CP_N && (a->oc | b->oc) && !out; p++)
			{
				bool oa = a->oc >> p & 1, ob = b->oc >> p & 1;
				out = oa && ob;
				if (oa == ob)
					continue;
				xf_vert t;
				cross(oa ? a : b, oa ? b : a, p, &t);
				na[ob] = t;
				(oa ? a : b) = &na[ob];
			}
			if (out)
				continue;
			if (a != &in[0])
			{
				xc_pack(a, xi_c[xi_n][0]);
				wa = xi_c[xi_n][0];
			}
			if (b != &in[1])
			{
				xc_pack(b, xi_c[xi_n][1]);
				wb = xi_c[xi_n][1];
			}
		}
		s32 ax = (s16)wa[0], ay = (s32)wa[0] >> 16, bx = (s16)wb[0], by = (s32)wb[0] >> 16;
		s32 dx = bx - ax, dy = by - ay, mx = dx < 0 ? -dx : dx, my = dy < 0 ? -dy : dy, wd = lp & 0xFF;
		bool xmaj = mx > (asp ? 2 * my : my);
		if (xmaj && asp)
			wd >>= 1;
		bool neg = (xmaj ? dx : dy) < 0;
		s32 ox = xmaj ? 0 : wd, oy = xmaj ? wd : 0;
		xc_item* t = &xi[xi_n++];
		t->w[0] = t->w[3] = wa;
		t->w[1] = t->w[2] = wb;
		t->xy[0] = ((u32)(ax - ox) & 0xFFFF) | (u32)(ay - oy) << 16;
		t->xy[1] = ((u32)(bx - ox) & 0xFFFF) | (u32)(by - oy) << 16;
		t->xy[2] = ((u32)(bx + ox) & 0xFFFF) | (u32)(by + oy) << 16;
		t->xy[3] = ((u32)(ax + ox) & 0xFFFF) | (u32)(ay + oy) << 16;
		static const u8 tr[2][6] = { { 0, 1, 2, 0, 2, 3 }, { 3, 0, 1, 3, 1, 2 } };
		memcpy(t->ix, tr[neg], 6);
		u8 os = xmaj != neg;
		t->os[0] = t->os[1] = os ^ 1;
		t->os[2] = t->os[3] = os;
		if (xi_n == XC_ITEMS)
			xi_flush(of16 ? en : 0, of16);
	}
	if (xi_n)
		xi_flush(of16 ? en : 0, of16);
}

//points (xf_prim.cpp : point)
XC_FN xc_points(u32 v, u32 n)
{
	const u32 cd = clip_dis(), lp = xf_st.line_pt, of16 = xi_off[lp >> 19 & 7];
	const u32 en = xf_st.tc_ofs >> 8 & ((1u << (xf_st.ntex < xp.nt ? xf_st.ntex : xp.nt)) - 1);
	const s32 h = lp >> 8 & 0xFF;
	u32 nd[XC_WIN + 1] = {};
	for (u32 i = v; i < v + n; i++)
		nd[i] = !(xw.code[i] & XC_OC) || (cd & 2);
	xi_pack(nd, v, n);
	const u8* o = (const u8*)xi_w;
	for (u32 i = v; i < v + n; i++)
	{
		if (!nd[i])
			continue;
		const u32* w = (const u32*)o;
		o += xe.vb;
		s32 x = (s16)w[0], y = (s32)w[0] >> 16;
		xc_item* t = &xi[xi_n++];
		//top left , top right , bottom right , bottom left
		for (u32 k = 0; k < 4; k++)
		{
			t->w[k] = w;
			t->xy[k] = ((u32)(x + (k == 1 || k == 2 ? h : -h)) & 0xFFFF) | (u32)(y + (k & 2 ? h : -h)) << 16;
		}
		static const u8 tr[6] = { 0, 1, 3, 1, 3, 2 }, os[4] = { 0, 1, 3, 2 };
		memcpy(t->ix, tr, 6);
		memcpy(t->os, os, 4);
		if (xi_n == XC_ITEMS)
			xi_flush(of16 ? en : 0, of16);
	}
	if (xi_n)
		xi_flush(of16 ? en : 0, of16);
}
typedef void xc_lp_fn(u32 v, u32 n);
static xc_lp_fn* const xt_lp[3] = { xc_lines<false>, xc_lines<true>, xc_points };
