#pragma once
//positions (xc.h) of a window's new vertices : codes , window coordinates , 1/w . xf_vertex4's math , op by op (a draw
//gives the same x y whichever way it goes) , but what's kept is as the triangles' tests (xy , code : 4 in a row) and the
//packed vertices (v) want it

//the pos matrices of 4 vertices by their index (the first byte of each)
static INLINE void pm_get(const u8* const* s, const f32* m[4])
{
	for (u32 k = 0; k < 4; k++)
		m[k] = (const f32*)&gx_xf.mem[XF_POS_MTX + (s[k][-1] & 63) * 4];
}
static INLINE vf4 xc_row(vf4 m, const v43& v)
{
	float32x2_t l = vget_low_f32(m), h = vget_high_f32(m);
	return vaddq_f32(vmlaq_lane_f32(vmulq_lane_f32(v.x, l, 0), v.y, l, 1), vmlaq_lane_f32(vdupq_lane_f32(h, 1), v.z, h, 0));
}
//a nan is 0
static INLINE vf4 xc_nnan(vf4 v)
{
	return vreinterpretq_f32_u32(vandq_u32(vreinterpretq_u32_f32(v), vceqq_f32(v, v)));
}
//1 / w as the hw's : never over the true value , 1 / 1 = 1 - 2^-24
#define XC_RCP1 (1 - 1 / 16777216.0f)

typedef void xc_pos_fn(const u8* const* s, u32 n, const xc_v3* in, u32 i0);

//n vertices (rounded up to 4 , s has them) to the window from i0 on (a multiple of 4)
//ORTHO : the projection's kind , PM : the vertices have matrix indices , RAW : f32 x y z right from the stream (in : its place ,
//bytes) , else from in
static u32 xc_pofs;
template<bool ORTHO, bool PM, bool RAW>
XC_FN xc_pos(const u8* const* s, u32 n, const xc_v3* in, u32 i0)
{
	const f32* mm = (const f32*)&gx_xf.mem[XF_POS_MTX + (d.midx_a & 63) * 4];
	const vf4 m0 = vld1q_f32(mm), m1 = vld1q_f32(mm + 4), m2 = vld1q_f32(mm + 8);
	const f32 *pj = d.proj, *vp = xf_st.vp;
	const float32x2_t vp0 = vld1_f32(vp), vp2 = vld1_f32(vp + 2), vp4 = vld1_f32(vp + 4);
	const float32x4_t pj0 = vld1q_f32(pj);
	const float32x2_t pj1 = vld1_f32(pj + 4);
	const vs4 lim = vdupq_n_s32(GX_SU_MAX), zero = vdupq_n_s32(0);
	const s32 po = -(s32)xc_pofs;
	for (u32 i = 0; i < n; i += 4, s += 4)
	{
		v43 p;
		if (RAW)
			p = rd_vec<GX_F_F32, 3>(s[0] + po, s[1] + po, s[2] + po, s[3] + po, 1, 0);
		else
			p = xc_ld3(in + i / 4);
		vf4 ex, ey, ez;
		if (PM)
		{
			const f32* m[4];
			vf4 r[4];
			pm_get(s, m);
			pm_row(m, 0, r);
			ex = pm_mul(r, p);
			pm_row(m, 1, r);
			ey = pm_mul(r, p);
			pm_row(m, 2, r);
			ez = pm_mul(r, p);
		}
		else
		{
			ex = xc_row(m0, p);
			ey = xc_row(m1, p);
			ez = xc_row(m2, p);
		}
		vf4 x, y, w, z = vaddq_f32(vmulq_lane_f32(ez, pj1, 0), vdupq_lane_f32(pj1, 1));
		if (ORTHO)
		{
			x = vaddq_f32(vmulq_lane_f32(ex, vget_low_f32(pj0), 0), vdupq_lane_f32(vget_low_f32(pj0), 1));
			y = vaddq_f32(vmulq_lane_f32(ey, vget_high_f32(pj0), 0), vdupq_lane_f32(vget_high_f32(pj0), 1));
			w = vdupq_n_f32(1);
		}
		else
		{
			x = vmlaq_lane_f32(vmulq_lane_f32(ex, vget_low_f32(pj0), 0), ez, vget_low_f32(pj0), 1);
			y = vmlaq_lane_f32(vmulq_lane_f32(ey, vget_high_f32(pj0), 0), ez, vget_high_f32(pj0), 1);
			w = vnegq_f32(ez);
		}
		f32* cp = xw.p[(i0 + i) / 4][0];
		vst1q_f32(cp, x);
		vst1q_f32(cp + 4, y);
		vst1q_f32(cp + 8, z);
		vst1q_f32(cp + 12, w);
		//xf_codes , a compare's bits shifted in over the ones before : the last is bit 0
		vf4 nw = vnegq_f32(w), w2 = vaddq_f32(w, w), nw2 = vnegq_f32(w2), f0 = vdupq_n_f32(0);
		vu4 rj = vcgtq_f32(x, w), oc = vcltq_f32(z, f0);
		rj = vsliq_n_u32(rj, vcltq_f32(x, nw), 1);
		rj = vsliq_n_u32(rj, vcgtq_f32(y, w), 2);
		rj = vsliq_n_u32(rj, vcltq_f32(y, nw), 3);
		rj = vsliq_n_u32(rj, vcgeq_f32(z, f0), 4);
		rj = vsliq_n_u32(rj, vcltq_f32(z, nw), 5);
		oc = vsliq_n_u32(oc, vcgeq_f32(z, nw), 1);
		oc = vsliq_n_u32(oc, vcgeq_f32(x, nw2), 2);
		oc = vsliq_n_u32(oc, vcleq_f32(x, w2), 3);
		oc = vsliq_n_u32(oc, vcgeq_f32(y, nw2), 4);
		oc = vsliq_n_u32(oc, vcleq_f32(y, w2), 5);
		oc = vsliq_n_u32(vmvnq_u32(oc), rj, XC_RJ_SH);
		vst1q_u32(&xw.code[i0 + i], vbicq_u32(oc, vdupq_n_u32(0xFFFFF000)));
		//window
		vf4 iw = vdupq_n_f32(1);
		if (!ORTHO)
		{
			iw = v_rcp(w);
			x = vmulq_f32(x, iw);
			y = vmulq_f32(y, iw);
			z = vmulq_f32(z, iw);
		}
		x = vaddq_f32(vmulq_lane_f32(x, vp0, 0), vdupq_lane_f32(vp2, 1));
		y = vaddq_f32(vmulq_lane_f32(y, vp0, 1), vdupq_lane_f32(vp4, 0));
		z = vaddq_f32(vmulq_lane_f32(z, vp2, 0), vdupq_lane_f32(vp4, 1));
		vf4 k12 = vdupq_n_f32(12);
		vs4 sx = vmaxq_s32(vminq_s32(vcvtq_s32_f32(vmulq_f32(x, k12)), lim), zero);
		vs4 sy = vmaxq_s32(vminq_s32(vcvtq_s32_f32(vmulq_f32(y, k12)), lim), zero);
		vs4 zi = vmaxq_s32(vminq_s32(vcvtq_s32_f32(z), vdupq_n_s32(0xFFFFFF)), zero);
		uint32x4x4_t v;
		v.val[0] = vreinterpretq_u32_s32(vsliq_n_s32(sx, sy, 16));
		v.val[1] = vreinterpretq_u32_s32(vshlq_n_s32(zi, 1));
		v.val[2] = vdupq_n_u32(0);
		v.val[3] = vreinterpretq_u32_f32(ORTHO ? vdupq_n_f32(XC_RCP1) : xc_nnan(vmulq_n_f32(iw, XC_RCP1)));
		vst1q_u32(&xw.xy[i0 + i], v.val[0]);
		vst4q_u32(xw.v[i0 + i], v);
	}
}

//[persp , ortho][indices][raw]
static xc_pos_fn* const xt_pos[2][2][2] = { { { xc_pos<0, 0, 0>, xc_pos<0, 0, 1> }, { xc_pos<0, 1, 0>, xc_pos<0, 1, 1> } },
                                            { { xc_pos<1, 0, 0>, xc_pos<1, 0, 1> }, { xc_pos<1, 1, 0>, xc_pos<1, 1, 1> } } };
