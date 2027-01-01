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

//xf_codes of the 4 vertices at clip , a compare's bits shifted in over the ones before : the last is bit 0
static INLINE vu4 xc_code4(vf4 x, vf4 y, vf4 z, vf4 w)
{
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
	return vbicq_u32(oc, vdupq_n_u32(0xFFFFF000));
}

static u32 xc_pofs;//the position's place in a vertex , bytes
static bool xc_coded;//a vertex has a code , or could have
#ifdef __arm__
//the most common one (a perspective , one matrix) by hand , gcc has half of it on the stack . q0 - q6 : the constants , all else
//is of one round but the next one's places (r4 - r7) . the codes of 4 vertices are 0 when all are inside (|x| |y| <= w ,
//-w <= z < 0) , mostly : the others' come after the loop , from the clip coordinates . a float to an unsigned int : below 0 and
//a nan are 0 . the same bits as xc_pos's . the insns' order is what an a9 took the least time for (of the ones that do the
//same , tried on it) , 11 % less than grouped by what they do
alignas(8) static u16 xc_ins[XC_BLK][4];//all ones : inside
#define XP_RAW \
	"vdup.32 q7, d5[1]\n vdup.32 q15, d3[1]\n vld1.32 {q11}, [r7]\n vld1.32 {q8}, [r4]\n" \
	"vdup.32 q14, d1[1]\n vld1.32 {q10}, [r6]\n add r12, %[p], #32\n vtrn.32 q10, q11\n" \
	"vld1.32 {q9}, [r5]\n vtrn.32 q8, q9\n vmov d19, d22\n vswp d17, d20\n"
//(the next round's places)
#define XP_NEXT "ldmia %[s]!, {r4, r5, r6, r7}\n"
#define XP_ADD(r) "add " #r ", " #r ", %[po]\n"
//(x y z in rows)
#define XP_IN \
	"vdup.32 q7, d5[1]\n vdup.32 q15, d3[1]\n vdup.32 q14, d1[1]\n add r12, %[p], #32\n" \
	"vld1.32 {q10}, [%[s] :128]!\n vld1.32 {q9}, [%[s] :128]!\n vld1.32 {q8}, [%[s] :128]!\n"
#define XP_NONE(r)
#define XP_LOOP(LOAD, NEXT, ADD) \
	"ldmia %[in], {r4, r5, r6, r7, r12}\n mov %[in], r12\n vld1.32 {d0-d3}, [r4]!\n vld1.32 {d4-d5}, [r4]\n" \
	"vld1.32 {d6-d8}, [r5]\n vld1.32 {d9-d11}, [r6]\n vld1.32 {d12}, [r7]\n" \
	NEXT ADD(r4) ADD(r5) ADD(r6) ADD(r7) \
	"1:\n" LOAD \
	"vmul.f32 q12, q10, d2[0]\n vmul.f32 q11, q10, d0[0]\n vmul.f32 q13, q10, d4[0]\n" \
	"vmla.f32 q15, q8, d3[0]\n vmla.f32 q14, q8, d1[0]\n vmla.f32 q12, q9, d2[1]\n" \
	"vmla.f32 q7, q8, d5[0]\n vmla.f32 q13, q9, d4[1]\n vmla.f32 q11, q9, d0[1]\n" \
	NEXT \
	"vadd.f32 q12, q12, q15\n vdup.32 q15, d8[1]\n vadd.f32 q11, q11, q14\n vadd.f32 q13, q13, q7\n" \
	"vmul.f32 q9, q12, d7[0]\n vmul.f32 q10, q13, d8[0]\n vneg.f32 q14, q13\n" \
	"vadd.f32 q10, q10, q15\n" \
	ADD(r6) \
	"vrecpe.f32 q12, q14\n vmul.f32 q8, q11, d6[0]\n vmla.f32 q9, q13, d7[1]\n" \
	"vmla.f32 q8, q13, d6[1]\n vrecps.f32 q11, q14, q12\n vcge.f32 q7, q10, q13\n" \
	"vclt.f32 q15, q10, #0\n vst1.32 {q10}, [r12 :128]!\n vacge.f32 q13, q14, q8\n" \
	"vmul.f32 q12, q12, q11\n vacge.f32 q11, q14, q9\n vand q15, q15, q7\n" \
	"vst1.32 {q14}, [r12 :128]\n" \
	ADD(r7) \
	"vrecps.f32 q7, q14, q12\n vst1.32 {q8}, [%[p] :128]!\n vand q13, q13, q11\n" \
	ADD(r4) \
	ADD(r5) \
	"vmul.f32 q12, q12, q7\n vst1.32 {q9}, [%[p] :128]!\n vmul.f32 q9, q9, q12\n" \
	"vmul.f32 q8, q8, q12\n vand q13, q13, q15\n vmul.f32 q10, q10, q12\n vdup.32 q15, d11[1]\n" \
	"vdup.32 q14, d11[0]\n vmov.i32 q7, #0\n vmul.f32 q9, q9, d9[1]\n vmovn.i32 d26, q13\n" \
	"vmul.f32 q8, q8, d9[0]\n vst1.16 {d26}, [%[in] :64]!\n vdup.32 q13, d10[1]\n" \
	"vadd.f32 q8, q8, q13\n vmul.f32 q10, q10, d10[0]\n vadd.f32 q9, q9, q14\n" \
	"vmul.f32 q8, q8, d12[0]\n vadd.f32 q10, q10, q15\n vmul.f32 q9, q9, d12[0]\n" \
	"vcvt.u32.f32 q8, q8\n vcvt.u32.f32 q9, q9\n vmov.i32 q14, #0x3fff\n vcvt.u32.f32 q10, q10\n" \
	"vmul.f32 q11, q12, d12[1]\n vst1.32 {q7}, [%[c] :128]!\n vmvn.i32 q15, #0xff000000\n" \
	"vmin.u32 q9, q9, q14\n vmin.u32 q8, q8, q14\n add %[p], %[p], #32\n vmin.u32 q10, q10, q15\n" \
	"vceq.f32 q12, q11, q11\n vsli.32 q8, q9, #16\n vshl.i32 q9, q10, #1\n vmov.i32 q10, #0\n" \
	"vst1.32 {q8}, [%[xy] :128]!\n vand q11, q11, q12\n" \
	"vst4.32 {d16, d18, d20, d22}, [%[v] :128]!\n vst4.32 {d17, d19, d21, d23}, [%[v] :128]!\n" \
	"subs %[n], %[n], #4\n" \
	"bgt 1b\n"
template<bool RAW>
static INLINE void xc_pos_a32(const u8* const* s, u32 n, const xc_v3* in, u32 i0)
{
	static_assert(GX_SU_MAX == 0x3FFF, "");
	static const f32 c12[2] = { 12, XC_RCP1 };
	const void* const k[5] = { &gx_xf.mem[XF_POS_MTX + (d.midx_a & 63) * 4], d.proj, xf_st.vp, c12, xc_ins };
	f32* p = xw.p[i0 / 4][0];
	u32 *c = &xw.code[i0], *xy = &xw.xy[i0], *v = xw.v[i0];
	const void* ins = k;//(then its last one : no more registers w/ a frame pointer)
	const void* q = RAW ? (const void*)s : (const void*)in;
	s32 m = (s32)n;
	const s32 po = -(s32)xc_pofs - 12;
#define XP_ASM(...) asm volatile(XP_LOOP(__VA_ARGS__) : [s] "+r"(q), [n] "+r"(m), [p] "+r"(p), [c] "+r"(c), [xy] "+r"(xy), [v] "+r"(v), [in] "+r"(ins) : [po] "r"(po) : "r4", "r5", "r6", "r7", "r12", "cc", "memory", "q0", "q1", "q2", "q3", "q4", "q5", "q6", "q7", "q8", "q9", "q10", "q11", "q12", "q13", "q14", "q15")
	if (RAW)
		XP_ASM(XP_RAW, XP_NEXT, XP_ADD);
	else
		XP_ASM(XP_IN, , XP_NONE);
#undef XP_ASM
	for (u32 i = 0; i < n; i += 4)
	{
		u32 t[2];
		memcpy(t, xc_ins[i / 4], 8);
		if (__builtin_expect((t[0] & t[1]) == ~0u, 1))
			continue;
		xc_coded = true;
		const f32* a = xw.p[(i0 + i) / 4][0];
		vst1q_u32(&xw.code[i0 + i], xc_code4(vld1q_f32(a), vld1q_f32(a + 4), vld1q_f32(a + 8), vld1q_f32(a + 12)));
	}
}
#endif

//n vertices (rounded up to 4 , s has them) to the window from i0 on (a multiple of 4)
//ORTHO : the projection's kind , PM : the vertices have matrix indices , RAW : f32 x y z right from the stream (in : its place ,
//bytes) , else from in
template<bool ORTHO, bool PM, bool RAW>
XC_FN xc_pos(const u8* const* s, u32 n, const xc_v3* in, u32 i0)
{
#ifdef __arm__
	if (!ORTHO && !PM && !xf_no_reuse)
	{
		xc_pos_a32<RAW>(s, n, in, i0);
		return;
	}
#endif
	xc_coded = true;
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
		vst1q_u32(&xw.code[i0 + i], xc_code4(x, y, z, w));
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
