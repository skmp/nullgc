#pragma once
//vertex readers (xc.h) : vectors of 1 - 3 components and colors , where they come from (the vertex , an array by an 8 or 16
//bit index , or places found before : xr_res) x the format . 4 vertices at a time into blocks of x y z . le only : an
//element's bytes go down from its place p , the last component is the lowest , up to 4 bytes of what's before it are read too
//(ram's start : gc_context is there)
enum
{
	XM_DIR,
	XM_I8,
	XM_I16,
	XM_PTR,
	XM_N
};
static const u8* xc_ptr[XC_WIN + 4];//XM_PTR

//where a step's elements are , a copy : its loop's stores could be to the step for all the compiler knows (no strict aliasing)
struct rd_q
{
	const u8* a;
	u32 stride, ofs, sub;
	rd_q(const xc_st* q)
	    : a(q->a), stride(q->stride), ofs(q->ofs), sub(q->sub)
	{
	}
};
template<u32 M>
static INLINE const u8* rd_at(const rd_q& q, const u8* const* s, u32 i)
{
	if (M == XM_PTR)
		return xc_ptr[i] - q.sub;
	const u8* p = s[i] - q.ofs;
	if (M == XM_DIR)
		return p;
	//(q.a has the sub in it)
	return q.a - (M == XM_I8 ? p[-1] : xc_u16(p - 2)) * q.stride;
}

static INLINE v43 rd_cvt(vs4 x, vs4 y, vs4 z, f32 k)
{
	return { vmulq_n_f32(vcvtq_f32_s32(x), k), vmulq_n_f32(vcvtq_f32_s32(y), k), vmulq_n_f32(vcvtq_f32_s32(z), k) };
}
//the byte or halfword of each lane that ends at bit e , to an int
#define RD_SH(v, e, w, sg) ((sg) ? vshrq_n_s32(vshlq_n_s32(v, 32 - (e)), 32 - (w)) : vreinterpretq_s32_u32(vshrq_n_u32(vreinterpretq_u32_s32(vshlq_n_s32(v, 32 - (e))), 32 - (w))))
//e 32 : no shift left
#define RD_TOP(v, w, sg) ((sg) ? vshrq_n_s32(v, 32 - (w)) : vreinterpretq_s32_u32(vshrq_n_u32(vreinterpretq_u32_s32(v), 32 - (w))))

static INLINE vs4 rd_4w(const u8* a, const u8* b, const u8* c, const u8* e)
{
	return vreinterpretq_s32_u32(get_u32((const u32*)a, (const u32*)b, (const u32*)c, (const u32*)e));
}
static INLINE vu4 rd_4h(const u8* a, const u8* b, const u8* c, const u8* e)
{
	uint16x4_t v = vld1_dup_u16((const u16*)a);
	v = vld1_lane_u16((const u16*)b, v, 1);
	v = vld1_lane_u16((const u16*)c, v, 2);
	return vmovl_u16(vld1_lane_u16((const u16*)e, v, 3));
}

//F : GX_F_* , N components
template<u32 F, u32 N>
static INLINE v43 rd_vec(const u8* a, const u8* b, const u8* c, const u8* e, f32 k, f32 z)
{
	const bool sg = F == GX_F_S8 || F == GX_F_S16;
	const vf4 zz = vdupq_n_f32(z);
	v43 r;
	if (F == GX_F_F32)
	{
		if (N == 3)
		{
			vf4 p = vld1q_f32((const f32*)(a - 12)), q = vld1q_f32((const f32*)(b - 12)), t = vld1q_f32((const f32*)(c - 12)), u = vld1q_f32((const f32*)(e - 12));
			float32x4x2_t m = vtrnq_f32(p, q), n = vtrnq_f32(t, u);
			r.z = vcombine_f32(vget_low_f32(m.val[0]), vget_low_f32(n.val[0]));
			r.y = vcombine_f32(vget_low_f32(m.val[1]), vget_low_f32(n.val[1]));
			r.x = vcombine_f32(vget_high_f32(m.val[0]), vget_high_f32(n.val[0]));
			return r;
		}
		if (N == 2)
		{
			float32x4x2_t m = vuzpq_f32(vcombine_f32(vld1_f32((const f32*)(a - 8)), vld1_f32((const f32*)(b - 8))), vcombine_f32(vld1_f32((const f32*)(c - 8)), vld1_f32((const f32*)(e - 8))));
			return { m.val[1], m.val[0], zz };
		}
		return { vreinterpretq_f32_s32(rd_4w(a - 4, b - 4, c - 4, e - 4)), vdupq_n_f32(0), zz };
	}
	if (F == GX_F_U16 || F == GX_F_S16)
	{
		if (N == 3)
		{
			//z y x - , halfwords
			uint16x4x2_t m = vtrn_u16(vld1_u16((const u16*)(a - 6)), vld1_u16((const u16*)(b - 6))), n = vtrn_u16(vld1_u16((const u16*)(c - 6)), vld1_u16((const u16*)(e - 6)));
			uint32x2x2_t zx = vtrn_u32(vreinterpret_u32_u16(m.val[0]), vreinterpret_u32_u16(n.val[0]));
			uint32x2_t y = vtrn_u32(vreinterpret_u32_u16(m.val[1]), vreinterpret_u32_u16(n.val[1])).val[0];
			if (sg)
				return rd_cvt(vmovl_s16(vreinterpret_s16_u32(zx.val[1])), vmovl_s16(vreinterpret_s16_u32(y)), vmovl_s16(vreinterpret_s16_u32(zx.val[0])), k);
			return rd_cvt(vreinterpretq_s32_u32(vmovl_u16(vreinterpret_u16_u32(zx.val[1]))), vreinterpretq_s32_u32(vmovl_u16(vreinterpret_u16_u32(y))), vreinterpretq_s32_u32(vmovl_u16(vreinterpret_u16_u32(zx.val[0]))), k);
		}
		vs4 v = N == 2 ? rd_4w(a - 4, b - 4, c - 4, e - 4) : vreinterpretq_s32_u32(rd_4h(a - 2, b - 2, c - 2, e - 2));
		if (N == 2)
			return { vmulq_n_f32(vcvtq_f32_s32(RD_TOP(v, 16, sg)), k), vmulq_n_f32(vcvtq_f32_s32(RD_SH(v, 16, 16, sg)), k), zz };
		return { vmulq_n_f32(vcvtq_f32_s32(RD_SH(v, 16, 16, sg)), k), vdupq_n_f32(0), zz };
	}
	if (N == 3)
	{
		vs4 v = rd_4w(a - 3, b - 3, c - 3, e - 3);
		return rd_cvt(RD_SH(v, 24, 8, sg), RD_SH(v, 16, 8, sg), RD_SH(v, 8, 8, sg), k);
	}
	vs4 v = vreinterpretq_s32_u32(rd_4h(a - N, b - N, c - N, e - N));
	if (N == 2)
		return { vmulq_n_f32(vcvtq_f32_s32(RD_SH(v, 16, 8, sg)), k), vmulq_n_f32(vcvtq_f32_s32(RD_SH(v, 8, 8, sg)), k), zz };
	return { vmulq_n_f32(vcvtq_f32_s32(RD_SH(v, 8, 8, sg)), k), vdupq_n_f32(0), zz };
}

template<u32 M, u32 F, u32 N>
XC_FN xr_vec(const xc_st* q, const u8* const* s, u32 n, u8*)
{
	xc_v3* o = (xc_v3*)q->out;
	const f32 k = q->k, z = q->z;
	const rd_q c(q);
	for (u32 i = 0; i < n; i += 4, o++)
		xc_sv3(o, rd_vec<F, N>(rd_at<M>(c, s, i), rd_at<M>(c, s, i + 1), rd_at<M>(c, s, i + 2), rd_at<M>(c, s, i + 3), k, z));
}

//4 colors of format F (GX_C_*)
template<u32 F>
static INLINE vu4 rd_clr4(const u8* a, const u8* b, const u8* c, const u8* e)
{
	const vu4 al = vdupq_n_u32(0xFF000000);
	if (F == GX_C_RGB565)
	{
		vu4 v = rd_4h(a - 2, b - 2, c - 2, e - 2), m5 = vdupq_n_u32(0xF8), m3 = vdupq_n_u32(7);
		vu4 r = vorrq_u32(vandq_u32(vshrq_n_u32(v, 8), m5), vshrq_n_u32(v, 13));
		vu4 g = vorrq_u32(vandq_u32(vshrq_n_u32(v, 3), vdupq_n_u32(0xFC)), vandq_u32(vshrq_n_u32(v, 9), vdupq_n_u32(3)));
		vu4 l = vorrq_u32(vandq_u32(vshlq_n_u32(v, 3), m5), vandq_u32(vshrq_n_u32(v, 2), m3));
		return vorrq_u32(vorrq_u32(r, vshlq_n_u32(g, 8)), vorrq_u32(vshlq_n_u32(l, 16), al));
	}
	if (F == GX_C_RGBA4444)
	{
		vu4 v = rd_4h(a - 2, b - 2, c - 2, e - 2), m = vdupq_n_u32(15);
		vu4 r = vorrq_u32(vshrq_n_u32(v, 12), vshlq_n_u32(vandq_u32(vshrq_n_u32(v, 8), m), 8));
		r = vorrq_u32(r, vorrq_u32(vshlq_n_u32(vandq_u32(vshrq_n_u32(v, 4), m), 16), vandq_u32(vshlq_n_u32(v, 24), vdupq_n_u32(0x0F000000))));
		return vorrq_u32(r, vshlq_n_u32(r, 4));
	}
	const u32 nb = F == GX_C_RGB888 || F == GX_C_RGBA6666 ? 3 : 4;
	vu4 v = vreinterpretq_u32_s32(rd_4w(a - nb, b - nb, c - nb, e - nb));
	if (F == GX_C_RGBA6666)
	{
		vu4 m = vdupq_n_u32(63);
		vu4 r = vorrq_u32(vandq_u32(vshrq_n_u32(v, 18), m), vshlq_n_u32(vandq_u32(vshrq_n_u32(v, 12), m), 8));
		r = vorrq_u32(r, vorrq_u32(vshlq_n_u32(vandq_u32(vshrq_n_u32(v, 6), m), 16), vshlq_n_u32(vandq_u32(v, m), 24)));
		uint8x16_t t = vreinterpretq_u8_u32(r);
		return vreinterpretq_u32_u8(vorrq_u8(vshlq_n_u8(t, 2), vshrq_n_u8(t, 4)));
	}
	v = vreinterpretq_u32_u8(vrev32q_u8(vreinterpretq_u8_u32(v)));
	if (F == GX_C_RGB888)
		v = vshrq_n_u32(v, 8);
	return F == GX_C_RGBA8888 ? v : vorrq_u32(v, al);
}

template<u32 M, u32 F>
XC_FN xr_clr(const xc_st* q, const u8* const* s, u32 n, u8*)
{
	u32* o = (u32*)q->out;
	const rd_q c(q);
	for (u32 i = 0; i < n; i += 4)
		vst1q_u32(o + i, rd_clr4<F>(rd_at<M>(c, s, i), rd_at<M>(c, s, i + 1), rd_at<M>(c, s, i + 2), rd_at<M>(c, s, i + 3)));
}

//what isn't in the vertex : the same for all of a draw (xf.cpp : stale)
XC_FN xr_fill3(const xc_st* q, const u8* const*, u32 n, u8*)
{
	xc_v3* o = (xc_v3*)q->out;
	const f32* c = (const f32*)q->in;
	const v43 v = { vld1q_dup_f32(c), vld1q_dup_f32(c + 1), vld1q_dup_f32(c + 2) };
	for (u32 i = 0; i < n; i += 4, o++)
		xc_sv3(o, v);
}
XC_FN xr_fillc(const xc_st* q, const u8* const*, u32 n, u8*)
{
	u32* o = (u32*)q->out;
	const vu4 v = vld1q_dup_u32((const u32*)q->in);
	for (u32 i = 0; i < n; i += 4)
		vst1q_u32(o + i, v);
}

//an array that can reach past ram : every vertex's element , or zeros . ofs , stride , c : index bytes , m : the array's
//address , wq : bytes of the whole attribute
static u8 xc_zero[128];
XC_FN xr_res(const xc_st* q, const u8* const* s, u32 n, u8*)
{
	for (u32 i = 0; i < n; i++)
	{
		const u8* p = s[i] - q->ofs;
		u32 pa = (q->m + (q->c == 1 ? p[-1] : xc_u16(p - 2)) * q->stride) & GX_PA_MASK;
		xc_ptr[i] = gx_ram_ok(pa, q->wq) ? gptr(pa, 0) : xc_zero + 64;
	}
}

#define XR_N(M, F) { xr_vec<M, F, 1>, xr_vec<M, F, 2>, xr_vec<M, F, 3> }
#define XR_F(M) { XR_N(M, 0), XR_N(M, 1), XR_N(M, 2), XR_N(M, 3), XR_N(M, 4) }
static xc_fn* const xt_vec[XM_N][5][3] = { XR_F(0), XR_F(1), XR_F(2), XR_F(3) };
#define XR_C(M) { xr_clr<M, 0>, xr_clr<M, 1>, xr_clr<M, 2>, xr_clr<M, 3>, xr_clr<M, 4>, xr_clr<M, 5> }
static xc_fn* const xt_clr[XM_N][6] = { XR_C(0), XR_C(1), XR_C(2), XR_C(3) };
