#pragma once
//lighting (xc.h) , light4's math (xf_neon.h) in loops of one kind each : the eye space of the vertices , the ambient , each
//light (its factor , times its color on top of the sum , held to -256 .. 255) , times the material
//color and alpha of a channel are done together : a light that is on for one of them has 0 for the other's color , an
//unlit one has 255 for its sum

//v through 3 rows of a position matrix
template<bool PM>
XC_FN xl_pos(const xc_st* q, const u8* const* s, u32 n, u8*)
{
	const xc_v3* p = (const xc_v3*)q->in;
	xc_v3* o = (xc_v3*)q->out;
	const vf4 m0 = vld1q_f32(q->tm), m1 = vld1q_f32(q->tm + 4), m2 = vld1q_f32(q->tm + 8);
	for (u32 i = 0; i < n; i += 4, s += 4, p++, o++)
	{
		v43 v = xc_ld3(p);
		if (PM)
		{
			const f32* m[4];
			vf4 r[4];
			v43 e;
			pm_get(s, m);
			pm_row(m, 0, r);
			e.x = pm_mul(r, v);
			pm_row(m, 1, r);
			e.y = pm_mul(r, v);
			pm_row(m, 2, r);
			e.z = pm_mul(r, v);
			xc_sv3(o, e);
		}
		else
			xc_sv3(o, { xc_row(m0, v), xc_row(m1, v), xc_row(m2, v) });
	}
}

//a normal , binormal , tangent through the normal matrix . LEN : 1 / its length to xb_rn
template<bool PM, bool LEN>
XC_FN xl_nrm(const xc_st* q, const u8* const* s, u32 n, u8*)
{
	const xc_v3* p = (const xc_v3*)q->in;
	xc_v3* o = (xc_v3*)q->out;
	const f32* m = q->tm;
	vf4 a[9];
	for (u32 k = 0; k < 9; k++)
		a[k] = vdupq_n_f32(m[k]);
	for (u32 i = 0; i < n; i += 4, s += 4, p++, o++)
	{
		v43 v = xc_ld3(p), e;
		if (PM)
		{
			const f32* r[4];
			for (u32 k = 0; k < 4; k++)
				r[k] = (const f32*)&gx_xf.mem[XF_NRM_MTX + (s[k][-1] & 31) * 3];
			vf4 b[9];
			for (u32 k = 0; k < 8; k += 4)
			{
				b[k] = vld1q_f32(r[0] + k);
				b[k + 1] = vld1q_f32(r[1] + k);
				b[k + 2] = vld1q_f32(r[2] + k);
				b[k + 3] = vld1q_f32(r[3] + k);
				tr4(b[k], b[k + 1], b[k + 2], b[k + 3]);
			}
			b[8] = vreinterpretq_f32_s32(rd_4w((const u8*)(r[0] + 8), (const u8*)(r[1] + 8), (const u8*)(r[2] + 8), (const u8*)(r[3] + 8)));
			e.x = v_dot(v, { b[0], b[1], b[2] });
			e.y = v_dot(v, { b[3], b[4], b[5] });
			e.z = v_dot(v, { b[6], b[7], b[8] });
		}
		else
		{
			e.x = v_dot(v, { a[0], a[1], a[2] });
			e.y = v_dot(v, { a[3], a[4], a[5] });
			e.z = v_dot(v, { a[6], a[7], a[8] });
		}
		xc_sv3(o, e);
		if (LEN)
			vst1q_f32(xb_rn[i / 4], v_rsq(v_dot(e, e)));
	}
}

//the sums start : (color & m) | c , r g | b a
XC_FN xl_amb(const xc_st* q, const u8* const*, u32 n, u8*)
{
	const u8* p = (const u8*)q->in;
	const uint8x16_t m = vreinterpretq_u8_u32(vdupq_n_u32(q->m)), c = vreinterpretq_u8_u32(vdupq_n_u32(q->c));
	for (u32 i = 0; i < n; i += 4)
	{
		uint8x16_t v = vorrq_u8(vandq_u8(vld1q_u8(p + i * 4), m), c);
		//r0 g0 b0 a0 .. -> r r r r g g g g , b b b b a a a a
		uint8x8x2_t t = vuzp_u8(vget_low_u8(v), vget_high_u8(v));
		t = vuzp_u8(t.val[0], t.val[1]);
		vst1q_s16(xb_sum[i / 4], vreinterpretq_s16_u16(vmovl_u8(t.val[0])));
		vst1q_s16(xb_sum[i / 4] + 8, vreinterpretq_s16_u16(vmovl_u8(t.val[1])));
	}
}

//xl_light<2, 2> of a light whose color is k k k (a : k or 0) , as most are : one factor , one product , 8 vertices at once (an a9
//waits for the root's steps otherwise) . the same math in the same order
static __attribute__((noinline)) void xl_grey(const xc_st* q, u32 n)
{
	const xf_light* lt = q->lt;
	const xc_v3 *ep = xb_eye, *en = xb_n;
	const vf4 lx = vdupq_n_f32(lt->pos[0]), ly = vdupq_n_f32(lt->pos[1]), lz = vdupq_n_f32(lt->pos[2]);
	const vf4 k = vdupq_n_f32(q->lc[0]), f0 = vdupq_n_f32(0), mn = vdupq_n_f32(0x1p-126f), mx = vdupq_n_f32(0x1.fffffep127f);
	const int16x4_t am = vdup_n_s16(q->lc[3] != 0 ? -1 : 0);
	const int16x8_t hi = vdupq_n_s16(255);
	for (u32 i = 0; i < n; i += 8, ep += 2, en += 2)
	{
		const f32 *e = ep[0][0], *m = en[0][0], *rn = xb_rn[i / 4];
		vf4 a = vsubq_f32(lx, vld1q_f32(e)), b = vsubq_f32(lx, vld1q_f32(e + 12));
		vf4 la = vmulq_f32(a, a), lb = vmulq_f32(b, b), na = vmulq_f32(vld1q_f32(m), a), nb = vmulq_f32(vld1q_f32(m + 12), b);
		a = vsubq_f32(ly, vld1q_f32(e + 4));
		b = vsubq_f32(ly, vld1q_f32(e + 16));
		la = vmlaq_f32(la, a, a);
		lb = vmlaq_f32(lb, b, b);
		na = vmlaq_f32(na, vld1q_f32(m + 4), a);
		nb = vmlaq_f32(nb, vld1q_f32(m + 16), b);
		a = vsubq_f32(lz, vld1q_f32(e + 8));
		b = vsubq_f32(lz, vld1q_f32(e + 20));
		la = vmlaq_f32(la, a, a);
		lb = vmlaq_f32(lb, b, b);
		na = vmlaq_f32(na, vld1q_f32(m + 8), a);
		nb = vmlaq_f32(nb, vld1q_f32(m + 20), b);
		//v_rsq
		la = vminq_f32(vmaxq_f32(vabsq_f32(la), mn), mx);
		lb = vminq_f32(vmaxq_f32(vabsq_f32(lb), mn), mx);
		na = vmulq_f32(na, vld1q_f32(rn));
		nb = vmulq_f32(nb, vld1q_f32(rn + 4));
		vf4 ra = vrsqrteq_f32(la), rb = vrsqrteq_f32(lb);
		for (u32 j = 0; j < 2; j++)
		{
			vf4 ha = vmulq_f32(la, ra), hb = vmulq_f32(lb, rb);
			ha = vrsqrtsq_f32(ha, ra);
			hb = vrsqrtsq_f32(hb, rb);
			ra = vmulq_f32(ra, ha);
			rb = vmulq_f32(rb, hb);
		}
		ra = vmulq_f32(vmaxq_f32(vmulq_f32(na, ra), f0), k);
		rb = vmulq_f32(vmaxq_f32(vmulq_f32(nb, rb), f0), k);
		//(not below 0 , a nan is 0)
		int16x8_t c = vminq_s16(vcombine_s16(vqmovn_s32(vcvtq_s32_f32(ra)), vqmovn_s32(vcvtq_s32_f32(rb))), hi);
		int16x4_t ca = vget_low_s16(c), cb = vget_high_s16(c);
		s16* o = xb_sum[i / 4];
		vst1q_s16(o, vminq_s16(vaddq_s16(vld1q_s16(o), vcombine_s16(ca, ca)), hi));
		vst1q_s16(o + 8, vminq_s16(vaddq_s16(vld1q_s16(o + 8), vcombine_s16(ca, vand_s16(ca, am))), hi));
		vst1q_s16(o + 16, vminq_s16(vaddq_s16(vld1q_s16(o + 16), vcombine_s16(cb, cb)), hi));
		vst1q_s16(o + 24, vminq_s16(vaddq_s16(vld1q_s16(o + 24), vcombine_s16(cb, vand_s16(cb, am))), hi));
	}
}

//a light . DF : CC_DIFF (3 is 1) , AT : CC_ATTN , CC_SPOT as bits 0 , 1
template<u32 DF, u32 AT>
XC_FN xl_light(const xc_st* q, const u8* const*, u32 n, u8*)
{
	const f32* const co = q->lc;
	if (DF == 2 && AT == 2 && co[0] == co[1] && co[0] == co[2] && (co[3] == 0 || co[3] == co[0]) && !xf_no_reuse)
	{
		xl_grey(q, n);
		return;
	}
	const xf_light* lt = q->lt;
	const bool spot = AT & 2, attn = AT & 1;
	const xc_v3 *ep = xb_eye, *en = xb_n;
	const vf4 lx = vdupq_n_f32(lt->pos[0]), ly = vdupq_n_f32(lt->pos[1]), lz = vdupq_n_f32(lt->pos[2]);
	const vf4 dv = vld1q_f32(lt->dir - 1);//- x y z
	const vf4 lc = vld1q_f32(q->lc);
	const f32 av[4] = { lt->a[0], lt->a[1], lt->a[2], 0 }, kv[4] = { lt->k[0], lt->k[1], lt->k[2], 0 };
	const float32x2_t al = vld1_f32(av), ah = vld1_f32(av + 2), kl = vld1_f32(kv), kh = vld1_f32(kv + 2);
	const int16x8_t hi = vdupq_n_s16(255), lo = vdupq_n_s16(-255), l1 = vdupq_n_s16(-256);
	for (u32 i = 0; i < n; i += 4, ep++, en++)
	{
		vf4 f0 = vdupq_n_f32(0), f = vdupq_n_f32(1), nl = f0, l2 = f0, rl = f0, rn = f0;
		v43 l = {}, nr = {};
		if (DF || attn)
		{
			v43 e = xc_ld3(ep);
			l = { vsubq_f32(lx, e.x), vsubq_f32(ly, e.y), vsubq_f32(lz, e.z) };
			if (DF || !spot)
			{
				nr = xc_ld3(en);
				nl = v_dot(nr, l);
				rn = vld1q_f32(xb_rn[i / 4]);
			}
			if (spot)
			{
				l2 = v_dot(l, l);
				rl = v_rsq(l2);
			}
		}
		if (DF)
		{
			f = vmulq_f32(vmulq_f32(nl, rn), spot ? rl : v_rsq(nl));
			if (DF == 2)
				f = vmaxq_f32(f, f0);
		}
		if (attn)
		{
			const v43& u = spot ? l : nr;
			vf4 p = vmlaq_lane_f32(vmlaq_lane_f32(vmulq_lane_f32(u.x, vget_low_f32(dv), 1), u.y, vget_high_f32(dv), 0), u.z, vget_high_f32(dv), 1);
			//a nan is 0 too
			vu4 on = vcgtq_f32(p, f0);
			if (!spot)
				on = vbicq_u32(on, vcltq_f32(nl, f0));
			p = vreinterpretq_f32_u32(vandq_u32(vreinterpretq_u32_f32(p), on));
			vf4 c = vmulq_f32(p, spot ? rl : rn), c2 = vmulq_f32(c, c);
			vf4 num = vmlaq_lane_f32(vmlaq_lane_f32(vdupq_lane_f32(al, 0), c, al, 1), c2, ah, 0), den;
			if (spot)
				den = vmlaq_lane_f32(vmlaq_lane_f32(vdupq_lane_f32(kl, 0), l2, kh, 0), vmulq_f32(l2, rl), kl, 1);
			else
				den = vmlaq_lane_f32(vmlaq_lane_f32(vdupq_lane_f32(kl, 0), c, kl, 1), c2, kh, 0);
			f = vmulq_f32(vmulq_f32(f, vmaxq_f32(num, f0)), v_rcp(den));
		}
		//a nan adds nothing (vcvt : 0)
		vs4 r = vcvtq_s32_f32(vmulq_lane_f32(f, vget_low_f32(lc), 0)), g = vcvtq_s32_f32(vmulq_lane_f32(f, vget_low_f32(lc), 1));
		vs4 b = vcvtq_s32_f32(vmulq_lane_f32(f, vget_high_f32(lc), 0)), a = vcvtq_s32_f32(vmulq_lane_f32(f, vget_high_f32(lc), 1));
		s16* o = xb_sum[i / 4];
		int16x8_t rg = vcombine_s16(vqmovn_s32(r), vqmovn_s32(g)), ba = vcombine_s16(vqmovn_s32(b), vqmovn_s32(a));
		rg = vaddq_s16(vld1q_s16(o), vmaxq_s16(vminq_s16(rg, hi), lo));
		ba = vaddq_s16(vld1q_s16(o + 8), vmaxq_s16(vminq_s16(ba, hi), lo));
		vst1q_s16(o, vmaxq_s16(vminq_s16(rg, hi), l1));
		vst1q_s16(o + 8, vmaxq_s16(vminq_s16(ba, hi), l1));
	}
}

//the sums times the material , (color & m) | c , to 8 bits each
XC_FN xl_mat(const xc_st* q, const u8* const*, u32 n, u8*)
{
	const u8* p = (const u8*)q->in;
	u32* o = (u32*)q->out;
	const uint8x16_t m = vreinterpretq_u8_u32(vdupq_n_u32(q->m)), c = vreinterpretq_u8_u32(vdupq_n_u32(q->c));
	const int16x8_t zero = vdupq_n_s16(0);
	for (u32 i = 0; i < n; i += 4)
	{
		uint8x16_t v = vorrq_u8(vandq_u8(vld1q_u8(p + i * 4), m), c);
		uint8x8x2_t t = vuzp_u8(vget_low_u8(v), vget_high_u8(v));
		t = vuzp_u8(t.val[0], t.val[1]);
		uint16x8_t rg = vreinterpretq_u16_s16(vmaxq_s16(vld1q_s16(xb_sum[i / 4]), zero)), ba = vreinterpretq_u16_s16(vmaxq_s16(vld1q_s16(xb_sum[i / 4] + 8), zero));
		rg = vmulq_u16(vsraq_n_u16(rg, rg, 7), vmovl_u8(t.val[0]));
		ba = vmulq_u16(vsraq_n_u16(ba, ba, 7), vmovl_u8(t.val[1]));
		//r r r r g g g g , b b b b a a a a -> r g b a ..
		uint8x8x2_t z = vzip_u8(vshrn_n_u16(rg, 8), vshrn_n_u16(ba, 8));//r b r b .. , g a g a ..
		z = vzip_u8(z.val[0], z.val[1]);
		vst1q_u32(o + i, vreinterpretq_u32_u8(vcombine_u8(z.val[0], z.val[1])));
	}
}

//[CC_DIFF][ATTN , SPOT]
#define XL_A(D) { xl_light<D, 0>, xl_light<D, 1>, xl_light<D, 2>, xl_light<D, 3> }
static xc_fn* const xt_light[3][4] = { XL_A(0), XL_A(1), XL_A(2) };
static xc_fn* const xt_lpos[2] = { xl_pos<0>, xl_pos<1> };
static xc_fn* const xt_lnrm[2][2] = { { xl_nrm<0, 0>, xl_nrm<0, 1> }, { xl_nrm<1, 0>, xl_nrm<1, 1> } };
