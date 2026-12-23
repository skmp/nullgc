#pragma once
//colors and texcoords into the packed vertices (xc.h , setup/compact.h) , each step its own words of all the vertices
//OUT 0 : packed , 1 : s t q as they are , for the clipper (xb_out)

//s or t (over q) of 4 vertices , v : times n texels -> the vertex's word : floor(s n 2^(16 - max(g , 1))) , 27 bits , g in 28-30 , 0 under
//2^-21 (and for a nan) ; suc_vtx's but for the product (f32 here)
static INLINE vu4 xc_tcv(vf4 s, vf4 v)
{
	vu4 nz = vcageq_f32(s, vdupq_n_f32(1.0f / 2097152));
	vs4 b = vreinterpretq_s32_f32(v), sg = vshrq_n_s32(b, 31), e = vreinterpretq_s32_u32(vshrq_n_u32(vreinterpretq_u32_f32(vabsq_f32(v)), 23));
	vs4 g = vminq_s32(vmaxq_s32(vsubq_s32(e, vdupq_n_s32(136)), vdupq_n_s32(0)), vdupq_n_s32(7));
	//the mantissa , ones' complement for a negative one
	vs4 m = vbslq_s32(vdupq_n_u32(0x7FFFFF), b, vdupq_n_s32(0x800000));
	m = veorq_s32(m, sg);
	//(a shift count is a signed byte : -31 .. 114 where nz is on)
	vs4 sh = vsubq_s32(vsubq_s32(e, vdupq_n_s32(134)), vmaxq_s32(g, vdupq_n_s32(1)));
	vu4 r = vbicq_u32(vreinterpretq_u32_s32(vshlq_s32(m, sh)), vdupq_n_u32(0xF8000000));
	return vandq_u32(vsliq_n_u32(r, vreinterpretq_u32_s32(g), 28), nz);
}

static INLINE vu4 xc_tc(vf4 s, float32x2_t n, const u32 lane)
{
	return xc_tcv(s, lane ? vmulq_lane_f32(s, n, 1) : vmulq_lane_f32(s, n, 0));
}

static INLINE void tg_out(const xc_st* q, u8*& o, vf4 s, vf4 t, float32x2_t n)
{
	xc_st2(o, q->vb, xc_tc(s, n, 0), xc_tc(t, n, 1));
}

//---- colors
//what isn't in the vertices at all : c to every one
XC_FN xc_word(const xc_st* q, const u8* const*, u32 n, u8* o)
{
	o += q->wo;
	const vu4 v = vdupq_n_u32(q->c);
	for (u32 i = 0; i < n; i += 4)
		xc_st1(o, q->vb, v);
}
//(color & m) | c from a reader's or the lights' words
XC_FN xc_clr(const xc_st* q, const u8* const*, u32 n, u8* o)
{
	const u32* p = (const u32*)q->in;
	o += q->wo;
	const vu4 m = vdupq_n_u32(q->m), c = vdupq_n_u32(q->c);
	for (u32 i = 0; i < n; i += 4)
		xc_st1(o, q->vb, vorrq_u32(vandq_u32(vld1q_u32(p + i), m), c));
}
//the same to words again , for the color texgens
XC_FN xc_mix(const xc_st* q, const u8* const*, u32 n, u8*)
{
	const u32* p = (const u32*)q->in;
	u32* o = (u32*)q->out;
	const vu4 m = vdupq_n_u32(q->m), c = vdupq_n_u32(q->c);
	for (u32 i = 0; i < n; i += 4)
		vst1q_u32(o + i, vorrq_u32(vandq_u32(vld1q_u32(p + i), m), c));
}
//r g b / 255 , a texgen's input
XC_FN xc_cfl(const xc_st* q, const u8* const*, u32 n, u8*)
{
	const u32* p = (const u32*)q->in;
	xc_v3* o = (xc_v3*)q->out;
	const vu4 m = vdupq_n_u32(255);
	for (u32 i = 0; i < n; i += 4, o++)
	{
		vu4 v = vld1q_u32(p + i);
		xc_sv3(o, { vmulq_n_f32(vcvtq_f32_u32(vandq_u32(v, m)), 1.0f / 255.0f), vmulq_n_f32(vcvtq_f32_u32(vandq_u32(vshrq_n_u32(v, 8), m)), 1.0f / 255.0f), vmulq_n_f32(vcvtq_f32_u32(vandq_u32(vshrq_n_u32(v, 16), m)), 1.0f / 255.0f) });
	}
}

//---- texcoords
//one the xf doesn't make : 0 0 1
template<u32 OUT>
XC_FN xc_tzero(const xc_st* q, const u8* const*, u32 n, u8* o)
{
	const vf4 z = vdupq_n_f32(0);
	if (OUT)
	{
		xc_sv3((xc_v3*)q->out, { z, z, vdupq_n_f32(1) });
		return;
	}
	o += q->wo;
	const vu4 v = vdupq_n_u32(0);
	for (u32 i = 0; i < n; i += 4)
		xc_st2(o, q->vb, v, v);
}
//the words of W of a texcoord : 1/w itself (q is 1 , another one's isn't)
XC_FN xc_w1(const xc_st* q, const u8* const*, u32 n, u8* o)
{
	const u32 vb = q->vb, wq = q->wq;
	for (u32 i = 0; i < n; i++, o += vb)
		*(u32*)(o + wq) = *(const u32*)(o + 12);
}

//s t as they come , q is 1
template<u32 OUT>
XC_FN xc_tid(const xc_st* q, const u8* const*, u32 n, u8* o)
{
	const xc_v3* p = (const xc_v3*)q->in;
	if (OUT)
	{
		xc_sv3((xc_v3*)q->out, { vld1q_f32((*p)[0]), vld1q_f32((*p)[1]), vdupq_n_f32(1) });
		return;
	}
	o += q->wo;
	const float32x2_t ts = vld1_f32(q->n);
	for (u32 i = 0; i < n; i += 4, p++)
		tg_out(q, o, vld1q_f32((*p)[0]), vld1q_f32((*p)[1]), ts);
}

//through a matrix . IN 0 : (a b 1 1) , 1 : (a b c 1) , 2 : a matrix for each vertex , zm : which of these
//R3 : a q row , else q is 1 (it's 1 for a row of 0 0 0 1 : xc_sel.h) ; P : the post matrix , P_*
enum
{
	P_NONE,
	P_Q,//its q too
	P_Q1,//q comes out as 1
	P_NQ,//s t q normalized first
	P_NQ1
};
template<u32 IN, bool R3, u32 P>
static INLINE v43 tg_mul(const xc_st* q, const u8* const* s, const v43& in, const vf4 m[3], const vf4 pm[3])
{
	v43 t;
	const vf4 one = vdupq_n_f32(1);
	t.z = one;
	if (IN == 2)
	{
		const f32* mm[4];
		vf4 r[4];
		v43 v = in;
		v.z = vbslq_f32(vdupq_n_u32(q->zm), in.z, one);
		for (u32 k = 0; k < 4; k++)
			mm[k] = (const f32*)&gx_xf.mem[(s[k][-(s32)q->mofs - 1] & 63) * 4];
		pm_row(mm, 0, r);
		t.x = pm_mul(r, v);
		pm_row(mm, 1, r);
		t.y = pm_mul(r, v);
		if (R3)
		{
			pm_row(mm, 2, r);
			t.z = pm_mul(r, v);
		}
	}
	else
	{
		v43 v = in;
		if (!IN)
			v.z = one;
		t.x = xc_row(m[0], v);
		t.y = xc_row(m[1], v);
		if (R3)
			t.z = xc_row(m[2], v);
	}
	if (P)
	{
		v43 v = t;
		if (P >= P_NQ)
		{
			vf4 r = v_rsq(v_dot(v, v));
			v = { vmulq_f32(v.x, r), vmulq_f32(v.y, r), vmulq_f32(v.z, r) };
		}
		t.x = xc_row(pm[0], v);
		t.y = xc_row(pm[1], v);
		t.z = P == P_Q || P == P_NQ ? xc_row(pm[2], v) : one;
	}
	return t;
}
template<u32 IN, bool R3, u32 P, u32 OUT>
XC_FN xc_tgen(const xc_st* q, const u8* const* s, u32 n, u8* o)
{
	const bool Q = P == P_Q || P == P_NQ || (P == P_NONE && R3);
	const xc_v3* p = (const xc_v3*)q->in;
	const vf4 m[3] = { vld1q_f32(q->tm), vld1q_f32(q->tm + 4), vld1q_f32(q->tm + 8) };
	const vf4 pm[3] = { vld1q_f32(q->pm), vld1q_f32(q->pm + 4), vld1q_f32(q->pm + 8) };
	if (OUT)
	{
		xc_sv3((xc_v3*)q->out, tg_mul<IN, R3, P>(q, s, xc_ld3(p), m, pm));
		return;
	}
	const float32x2_t ts = vld1_f32(q->n);
	const u32 vb = q->vb;
	const u8* wi = o + 12;
	u8* w = o + q->wq;
	o += q->wo;
	for (u32 i = 0; i < n; i += 4, p++, s += 4)
	{
		v43 t = tg_mul<IN, R3, P>(q, s, xc_ld3(p), m, pm);
		if (Q)
		{
			vf4 r = v_rcp(t.z);
			t.x = vmulq_f32(t.x, r);
			t.y = vmulq_f32(t.y, r);
			vf4 iw = vreinterpretq_f32_s32(rd_4w(wi, wi + vb, wi + vb * 2, wi + vb * 3));
			wi += vb * 4;
			xc_st1(w, vb, vreinterpretq_u32_f32(xc_nnan(vmulq_f32(iw, t.z))));
		}
		tg_out(q, o, t.x, t.y, ts);
	}
}

//emboss : a slot's regular path before the post matrix (2 rows : in , tm) + the light's direction along the binormal and the
//tangent . (xf.cpp : texgen)
template<u32 IN, u32 OUT>
XC_FN xc_temb(const xc_st* q, const u8* const* s, u32 n, u8* o)
{
	const xc_v3 *p = (const xc_v3*)q->in, *ep = xb_eye, *bp = xb_bt, *tp = xb_tt;
	const xf_light* lt = q->lt;
	const vf4 m[3] = { vld1q_f32(q->tm), vld1q_f32(q->tm + 4), vdupq_n_f32(0) };
	const float32x2_t ts = vld1_f32(q->n);
	o += q->wo;
	for (u32 i = 0; i < n; i += 4, p++, ep++, bp++, tp++, s += 4)
	{
		v43 t = tg_mul<IN, false, P_NONE>(q, s, xc_ld3(p), m, m), e = xc_ld3(ep);
		v43 l = { vsubq_f32(vdupq_n_f32(lt->pos[0]), e.x), vsubq_f32(vdupq_n_f32(lt->pos[1]), e.y), vsubq_f32(vdupq_n_f32(lt->pos[2]), e.z) };
		vf4 r = v_rsq(v_dot(l, l));
		t.x = vaddq_f32(t.x, v_mulz(v_dot(l, xc_ld3(bp)), r));
		t.y = vaddq_f32(t.y, v_mulz(v_dot(l, xc_ld3(tp)), r));
		if (OUT)
		{
			xc_sv3((xc_v3*)q->out, t);
			return;
		}
		tg_out(q, o, t.x, t.y, ts);
	}
}

#define XT_P(I, R, O) { xc_tgen<I, R, 0, O>, xc_tgen<I, R, 1, O>, xc_tgen<I, R, 2, O>, xc_tgen<I, R, 3, O>, xc_tgen<I, R, 4, O> }
#define XT_R(I) { { XT_P(I, 0, 0), XT_P(I, 0, 1) }, { XT_P(I, 1, 0), XT_P(I, 1, 1) } }
//[IN][R3][OUT][P]
static xc_fn* const xt_tgen[3][2][2][5] = { XT_R(0), XT_R(1), XT_R(2) };
static xc_fn* const xt_temb[3][2] = { { xc_temb<0, 0>, xc_temb<0, 1> }, { xc_temb<1, 0>, xc_temb<1, 1> }, { xc_temb<2, 0>, xc_temb<2, 1> } };
static xc_fn* const xt_tid[2] = { xc_tid<0>, xc_tid<1> };
static xc_fn* const xt_tzero[2] = { xc_tzero<0>, xc_tzero<1> };

//---- all of it in one , for what most draws are : the color 0 in the stream (rgba8) or in words (a reader's , the lights') ,
//then NT texcoords , f32 s t in the stream or read , as they are or through 2 rows . (one kernel a small draw) . texcoord k's
//arguments are in step k from this one on
template<bool RC, u32 NT, bool RT, bool ID>
XC_FN xc_fuse(const xc_st* q, const u8* const* s, u32 n, u8* o)
{
	const u32 vb = q->vb;
	const s32 co = -(s32)q->sub - 4;
	const u32* ci = (const u32*)q->in;
	const vu4 m = vdupq_n_u32(q->m), c = vdupq_n_u32(q->c);
	const vf4 one = vdupq_n_f32(1);
	//(copies , as rd_q)
	s32 w[NT];
	const xc_v3* p[NT];
	vf4 m0[NT], m1[NT];
	float32x2_t ts[NT];
	for (u32 k = 0; k < NT; k++)
	{
		w[k] = -(s32)q[k].ofs - 8;
		p[k] = (const xc_v3*)q[k].a;
		m0[k] = vld1q_f32(q[k].tm);
		m1[k] = vld1q_f32(q[k].tm + 4);
		ts[k] = vld1_f32(q[k].n);
	}
	u8 *oc = o + 8, *ot = o + 16;
	for (u32 i = 0; i < n; i += 4, s += 4)
	{
		vu4 v = RC ? vreinterpretq_u32_u8(vrev32q_u8(vreinterpretq_u8_s32(rd_4w(s[0] + co, s[1] + co, s[2] + co, s[3] + co)))) : vld1q_u32(ci + i);
		xc_st1(oc, vb, vorrq_u32(vandq_u32(v, m), c));
		for (u32 k = 0; k < NT; k++)
		{
			vf4 x, y;
			if (RT)
			{
				float32x4x2_t u = vuzpq_f32(vcombine_f32(vld1_f32((const f32*)(s[0] + w[k])), vld1_f32((const f32*)(s[1] + w[k]))), vcombine_f32(vld1_f32((const f32*)(s[2] + w[k])), vld1_f32((const f32*)(s[3] + w[k]))));
				x = u.val[1];
				y = u.val[0];
			}
			else
			{
				x = vld1q_f32((*p[k])[0]);
				y = vld1q_f32((*p[k])[1]);
				p[k]++;
			}
			if (!ID)
			{
				const v43 in = { x, y, one };
				x = xc_row(m0[k], in);
				y = xc_row(m1[k], in);
			}
			u8* t = ot + k * 8;
			xc_st2(t, vb, xc_tc(x, ts[k], 0), xc_tc(y, ts[k], 1));
		}
		ot += vb * 4;
	}
}
#define XF_I(C, N) { { xc_fuse<C, N, 0, 0>, xc_fuse<C, N, 0, 1> }, { xc_fuse<C, N, 1, 0>, xc_fuse<C, N, 1, 1> } }
//[the color raw][texcoords - 1][raw][as they are]
static xc_fn* const xt_fuse[2][2][2][2] = { { XF_I(0, 1), XF_I(0, 2) }, { XF_I(1, 1), XF_I(1, 2) } };
