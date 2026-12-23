//--xf-fast on neon : 4 vertices at once , the same math as the scalar code (xf.cpp , xf_prim.cpp) but for the last bits
//of the divides and square roots (estimates + 2 newton steps , only worth it 4 at a time on an a9) . what isn't here
//(emboss , the attributes of vertices w/ matrix indices) takes the scalar way . included by xf.cpp
typedef float32x4_t vf4;
typedef int32x4_t vs4;
typedef uint32x4_t vu4;
struct v43
{
	vf4 x, y, z;
};

static INLINE void tr4(vf4& a, vf4& b, vf4& c, vf4& d)
{
	float32x4x2_t p = vtrnq_f32(a, b), q = vtrnq_f32(c, d);
	a = vcombine_f32(vget_low_f32(p.val[0]), vget_low_f32(q.val[0]));
	b = vcombine_f32(vget_low_f32(p.val[1]), vget_low_f32(q.val[1]));
	c = vcombine_f32(vget_high_f32(p.val[0]), vget_high_f32(q.val[0]));
	d = vcombine_f32(vget_high_f32(p.val[1]), vget_high_f32(q.val[1]));
}

//where vertices come from : the loader's gx_vtx , or right from the stream (vtx_plan raw : all f32 and rgba8) , a pointer at
//the end of the vertex's first word (le : the stream goes down , word i is at -4 i - 4)
struct rvtx
{
	u8 b;
};
static struct
{
	u32 sz;//bytes a vertex
	u32 nrm, clr, tex;//words from its start
	u32 ntex;
} rv;
static INLINE const gx_vtx* v_at(const gx_vtx* v, u32 i)
{
	return &v[i];
}
static INLINE const rvtx* v_at(const rvtx* v, u32 i)
{
	return v - i * rv.sz;
}

//3 floats at byte ofs of 4 vertices (the 4th one read is the next field)
static INLINE v43 get3(const gx_vtx* const* s, u32 ofs)
{
	vf4 a = vld1q_f32((const f32*)((const u8*)s[0] + ofs)), b = vld1q_f32((const f32*)((const u8*)s[1] + ofs));
	vf4 c = vld1q_f32((const f32*)((const u8*)s[2] + ofs)), e = vld1q_f32((const f32*)((const u8*)s[3] + ofs));
	tr4(a, b, c, e);
	return { a, b, c };
}
//words w .. w + 2 (they're there z y x , then what was before them in the stream)
static INLINE v43 get3w(const rvtx* const* s, u32 w)
{
	w = w * 4 + 12;
	vf4 a = vld1q_f32((const f32*)(s[0] - w)), b = vld1q_f32((const f32*)(s[1] - w));
	vf4 c = vld1q_f32((const f32*)(s[2] - w)), e = vld1q_f32((const f32*)(s[3] - w));
	tr4(a, b, c, e);
	return { c, b, a };
}
static INLINE v43 get_pos(const gx_vtx* const* s)
{
	return get3(s, offsetof(gx_vtx, pos));
}
static INLINE v43 get_pos(const rvtx* const* s)
{
	return get3w(s, 0);
}
static INLINE v43 get_nrm(const gx_vtx* const* s)
{
	return get3(s, offsetof(gx_vtx, nrm));
}
static INLINE v43 get_nrm(const rvtx* const* s)
{
	return get3w(s, rv.nrm);
}
//binormal (3) , tangent (4) , not in the stream's
static INLINE v43 get_bt(const gx_vtx* const* s, u32 row)
{
	return get3(s, row == 3 ? offsetof(gx_vtx, bin) : offsetof(gx_vtx, tan));
}
static INLINE v43 get_bt(const rvtx* const*, u32)
{
	vf4 z = vdupq_n_f32(0);
	return { z, z, z };
}
static INLINE float32x4x2_t get_tex(const gx_vtx* const* s, u32 k)
{
	return vuzpq_f32(vcombine_f32(vld1_f32(s[0]->tex[k]), vld1_f32(s[1]->tex[k])), vcombine_f32(vld1_f32(s[2]->tex[k]), vld1_f32(s[3]->tex[k])));
}
static INLINE float32x4x2_t get_tex(const rvtx* const* s, u32 k)
{
	u32 w = (rv.tex + k * 2) * 4 + 8;
	float32x4x2_t q = vuzpq_f32(vcombine_f32(vld1_f32((const f32*)(s[0] - w)), vld1_f32((const f32*)(s[1] - w))), vcombine_f32(vld1_f32((const f32*)(s[2] - w)), vld1_f32((const f32*)(s[3] - w))));
	return { { q.val[1], q.val[0] } };
}

static INLINE vf4 v_rcp(vf4 x)
{
	vf4 r = vrecpeq_f32(x);
	r = vmulq_f32(r, vrecpsq_f32(x, r));
	return vmulq_f32(r, vrecpsq_f32(x, r));
}
//of |x| , 0 and inf : near xl_rsq's
static INLINE vf4 v_rsq(vf4 x)
{
	x = vminq_f32(vmaxq_f32(vabsq_f32(x), vdupq_n_f32(0x1p-126f)), vdupq_n_f32(0x1.fffffep127f));
	vf4 r = vrsqrteq_f32(x);
	r = vmulq_f32(r, vrsqrtsq_f32(vmulq_f32(x, r), r));
	return vmulq_f32(r, vrsqrtsq_f32(vmulq_f32(x, r), r));
}
//a nan (0 inf) is 0 , as xl_mul
static INLINE vf4 v_mulz(vf4 a, vf4 b)
{
	vf4 p = vmulq_f32(a, b);
	return vreinterpretq_f32_u32(vandq_u32(vreinterpretq_u32_f32(p), vceqq_f32(p, p)));
}
static INLINE vf4 v_dot(const v43& a, const v43& b)
{
	return vmlaq_f32(vmlaq_f32(vmulq_f32(a.x, b.x), a.y, b.y), a.z, b.z);
}
static INLINE vf4 v_dotn(const v43& a, const f32* b)
{
	return vmlaq_n_f32(vmlaq_n_f32(vmulq_n_f32(a.x, b[0]), a.y, b[1]), a.z, b[2]);
}

//row4
static INLINE vf4 v_row4(u32 a, const v43& v)
{
	vf4 m = vld1q_f32((const f32*)&gx_xf.mem[a & (XF_MEM_SIZE - 1)]);
	float32x2_t l = vget_low_f32(m), h = vget_high_f32(m);
	return vaddq_f32(vmlaq_lane_f32(vmulq_lane_f32(v.x, l, 0), v.y, l, 1), vmlaq_lane_f32(vdupq_lane_f32(h, 1), v.z, h, 0));
}

//row k of 4 matrices , transposed
static INLINE void pm_row(const f32* const m[4], u32 k, vf4 o[4])
{
	o[0] = vld1q_f32(m[0] + k * 4);
	o[1] = vld1q_f32(m[1] + k * 4);
	o[2] = vld1q_f32(m[2] + k * 4);
	o[3] = vld1q_f32(m[3] + k * 4);
	tr4(o[0], o[1], o[2], o[3]);
}
static INLINE vf4 pm_mul(const vf4 m[4], const v43& v)
{
	return vaddq_f32(vmlaq_f32(vmulq_f32(v.x, m[0]), v.y, m[1]), vmlaq_f32(m[3], v.z, m[2]));
}
//the pos matrices of 4 vertices by their own index
static INLINE void pm_of(const gx_vtx* const* s, const f32* m[4])
{
	for (u32 k = 0; k < 4; k++)
		m[k] = (const f32*)&gx_xf.mem[XF_POS_MTX + (s[k]->pnmtx & 63) * 4];
}
static INLINE void pm_of(const rvtx* const*, const f32**)
{
}

static INLINE vu4 v_bit(vu4 m, u32 b)
{
	return vandq_u32(m, vdupq_n_u32(1u << b));
}

//a vertex of xf_vertex4
static INLINE void v4_put(xf_vert* q, vf4 cp, vf4 wn, const gx_vtx* s)
{
	static_assert(offsetof(xf_vert, x) == offsetof(xf_vert, oc) + 4 && offsetof(xf_vert, z) == offsetof(xf_vert, oc) + 12, "oc rj x y z are stored at once");
	vst1q_f32(q->a, cp);
	vst1q_f32((f32*)&q->oc, wn);
	q->src = s;
}
static INLINE void v4_put(su_fv* q, vf4 cp, vf4 wn, const void*)
{
	vst1q_f32(q->p, cp);
	vst1q_f32((f32*)&q->code, wn);
}

//xf_vertex , ORTHO : the projection's kind , PM : a matrix index in each vertex (gx_vtx) . V : xf_vert , or su_fv (xf_dir.h) : the codes , su x | y , z in integers
//and 1 / w in its second half
template<bool ORTHO, bool PM, class S, class V>
static void xf_vertex4(const S* v, u32 n, V* o)
{
	const bool DIR = sizeof(V) == sizeof(su_fv);
	u32 pm = XF_POS_MTX + (d.midx_a & 63) * 4;
	const f32 *pj = d.proj, *vp = xf_st.vp;
	vf4 k12 = vdupq_n_f32(12);
	vs4 lim = vdupq_n_s32(GX_SU_MAX), zero = vdupq_n_s32(0);
	for (u32 i = 0; i < n; i += 4)
	{
		//past the end : the last one again
		u32 ix[4];
		const S* s[4];
		for (u32 k = 0; k < 4; k++)
		{
			ix[k] = i + k < n ? i + k : n - 1;
			s[k] = v_at(v, ix[k]);
		}
		//the stream comes from the other core
		__builtin_prefetch((const u8*)v_at(v, i + 8));
		__builtin_prefetch((const u8*)v_at(v, i + 9));
		v43 p = get_pos(s);
		vf4 ex, ey, ez;
		if (PM)
		{
			const f32* m[4] = {};
			vf4 r[4];
			pm_of(s, m);
			pm_row(m, 0, r);
			ex = pm_mul(r, p);
			pm_row(m, 1, r);
			ey = pm_mul(r, p);
			pm_row(m, 2, r);
			ez = pm_mul(r, p);
		}
		else
		{
			ex = v_row4(pm, p);
			ey = v_row4(pm + 4, p);
			ez = v_row4(pm + 8, p);
		}
		vf4 x, y, w, z = vaddq_f32(vmulq_n_f32(ez, pj[4]), vdupq_n_f32(pj[5]));
		if (ORTHO)
		{
			x = vaddq_f32(vmulq_n_f32(ex, pj[0]), vdupq_n_f32(pj[1]));
			y = vaddq_f32(vmulq_n_f32(ey, pj[2]), vdupq_n_f32(pj[3]));
			w = vdupq_n_f32(1);
		}
		else
		{
			x = vmlaq_n_f32(vmulq_n_f32(ex, pj[0]), ez, pj[1]);
			y = vmlaq_n_f32(vmulq_n_f32(ey, pj[2]), ez, pj[3]);
			w = vnegq_f32(ez);
		}
		//xf_codes : the planes it's inside of , a nan is in none
		vf4 nw = vnegq_f32(w), w2 = vaddq_f32(w, w), nw2 = vnegq_f32(w2), f0 = vdupq_n_f32(0);
		vu4 in = v_bit(vcltq_f32(z, f0), CP_FAR);
		in = vorrq_u32(in, v_bit(vcgeq_f32(z, nw), CP_NEAR));
		in = vorrq_u32(in, v_bit(vcgeq_f32(x, nw2), CP_LEFT));
		in = vorrq_u32(in, v_bit(vcleq_f32(x, w2), CP_RIGHT));
		in = vorrq_u32(in, v_bit(vcgeq_f32(y, nw2), CP_TOP));
		in = vorrq_u32(in, v_bit(vcleq_f32(y, w2), CP_BOTTOM));
		vu4 rj = v_bit(vcgtq_f32(x, w), 0);
		rj = vorrq_u32(rj, v_bit(vcltq_f32(x, nw), 1));
		rj = vorrq_u32(rj, v_bit(vcgtq_f32(y, w), 2));
		rj = vorrq_u32(rj, v_bit(vcltq_f32(y, nw), 3));
		rj = vorrq_u32(rj, v_bit(vcgeq_f32(z, f0), 4));
		rj = vorrq_u32(rj, v_bit(vcltq_f32(z, nw), 5));
		vu4 code = vorrq_u32(veorq_u32(in, vdupq_n_u32(63)), vshlq_n_u32(rj, 8));
		//window
		vf4 wx = x, wy = y, wz = z, iw = vdupq_n_f32(1);
		if (!ORTHO)
		{
			iw = v_rcp(w);
			wx = vmulq_f32(x, iw);
			wy = vmulq_f32(y, iw);
			wz = vmulq_f32(z, iw);
		}
		wx = vaddq_f32(vmulq_n_f32(wx, vp[0]), vdupq_n_f32(vp[3]));
		wy = vaddq_f32(vmulq_n_f32(wy, vp[1]), vdupq_n_f32(vp[4]));
		wz = vaddq_f32(vmulq_n_f32(wz, vp[2]), vdupq_n_f32(vp[5]));
		vs4 sx = vmaxq_s32(vminq_s32(vcvtq_s32_f32(vmulq_f32(wx, k12)), lim), zero);
		vs4 sy = vmaxq_s32(vminq_s32(vcvtq_s32_f32(vmulq_f32(wy, k12)), lim), zero);
		vf4 a, b, c;
		if (DIR)
		{
			vs4 zi = vmaxq_s32(vminq_s32(vcvtq_s32_f32(wz), vdupq_n_s32(0xFFFFFF)), zero);
			a = vreinterpretq_f32_u32(vorrq_u32(code, vdupq_n_u32(SU_PEND)));
			b = vreinterpretq_f32_s32(vorrq_s32(sx, vshlq_n_s32(sy, 16)));
			c = vreinterpretq_f32_s32(zi);
			wz = iw;
		}
		else
		{
			a = vreinterpretq_f32_u32(code);
			b = vreinterpretq_f32_s32(sx);
			c = vreinterpretq_f32_s32(sy);
		}
		tr4(x, y, z, w);
		tr4(a, b, c, wz);
		const vf4 cp[4] = { x, y, z, w }, wn[4] = { a, b, c, wz };
		for (u32 k = 0; k < 4; k++)
			v4_put(&o[ix[k]], cp[k], wn[k], s[k]);
	}
}

template<class V>
static void xf_vertices(const gx_vtx* v, u32 n, V* o)
{
	if (VCD_PNMTXIDX(d.vcd_lo))
	{
		if (d.ortho)
			xf_vertex4<true, true>(v, n, o);
		else
			xf_vertex4<false, true>(v, n, o);
	}
	else if (d.ortho)
		xf_vertex4<true, false>(v, n, o);
	else
		xf_vertex4<false, false>(v, n, o);
}

struct xf_eye4
{
	v43 pos, n;
	vf4 n2, rn;
	u32 fk[8];
	vf4 f[8];
};

//lfactor . c^2 is c c here (p p / v.v there)
static vf4 lfactor4(u32 ctl, const xf_light* lt, const xf_eye4* e)
{
	v43 l = { vsubq_f32(vdupq_n_f32(lt->pos[0]), e->pos.x), vsubq_f32(vdupq_n_f32(lt->pos[1]), e->pos.y), vsubq_f32(vdupq_n_f32(lt->pos[2]), e->pos.z) };
	vf4 f0 = vdupq_n_f32(0), f = vdupq_n_f32(1), nl = f0, l2 = f0, rl = f0;
	u32 df = CC_DIFF(ctl);
	bool spot = ctl & CC_SPOT, attn = ctl & CC_ATTN;
	if (df || !spot)
		nl = v_dot(e->n, l);
	if (spot)
	{
		l2 = v_dot(l, l);
		rl = v_rsq(l2);
	}
	if (df)
	{
		f = v_mulz(v_mulz(nl, e->rn), spot ? rl : v_rsq(nl));
		if (df == 2)
			f = vmaxq_f32(f, f0);
	}
	if (!attn)
		return f;
	vf4 p = spot ? v_dotn(l, lt->dir) : v_dotn(e->n, lt->dir);
	//a nan is 0 too
	vu4 on = vcgtq_f32(p, f0);
	if (!spot)
		on = vbicq_u32(on, vcltq_f32(nl, f0));
	p = vreinterpretq_f32_u32(vandq_u32(vreinterpretq_u32_f32(p), on));
	vf4 c = v_mulz(p, spot ? rl : e->rn), c2 = v_mulz(c, c);
	const f32 *a = lt->a, *k = lt->k;
	vf4 num = vaddq_f32(vaddq_f32(vdupq_n_f32(a[0]), v_mulz(vdupq_n_f32(a[1]), c)), v_mulz(vdupq_n_f32(a[2]), c2)), den;
	if (spot)
		den = vaddq_f32(vaddq_f32(vdupq_n_f32(k[0]), v_mulz(vdupq_n_f32(k[2]), l2)), v_mulz(vdupq_n_f32(k[1]), v_mulz(l2, rl)));
	else
		den = vaddq_f32(vaddq_f32(vdupq_n_f32(k[0]), v_mulz(vdupq_n_f32(k[1]), c)), v_mulz(vdupq_n_f32(k[2]), c2));
	num = vmaxq_f32(num, f0);
	return v_mulz(v_mulz(f, num), v_rcp(den));
}

//the components of 4 vertices' color ch
static INLINE vu4 get_u32(const u32* a, const u32* b, const u32* c, const u32* e)
{
	vu4 v = vld1q_dup_u32(a);
	v = vld1q_lane_u32(b, v, 1);
	v = vld1q_lane_u32(c, v, 2);
	return vld1q_lane_u32(e, v, 3);
}
static INLINE void get_clr(const gx_vtx* const* s, u32 ch, vs4* o)
{
	vu4 v = get_u32((const u32*)s[0]->clr[ch], (const u32*)s[1]->clr[ch], (const u32*)s[2]->clr[ch], (const u32*)s[3]->clr[ch]), m = vdupq_n_u32(255);
	o[0] = vreinterpretq_s32_u32(vandq_u32(v, m));
	o[1] = vreinterpretq_s32_u32(vandq_u32(vshrq_n_u32(v, 8), m));
	o[2] = vreinterpretq_s32_u32(vandq_u32(vshrq_n_u32(v, 16), m));
	o[3] = vreinterpretq_s32_u32(vshrq_n_u32(v, 24));
}
static INLINE void get_clr(const rvtx* const* s, u32, vs4* o)
{
	u32 w = rv.clr * 4 + 4;
	vu4 v = get_u32((const u32*)(s[0] - w), (const u32*)(s[1] - w), (const u32*)(s[2] - w), (const u32*)(s[3] - w)), m = vdupq_n_u32(255);
	o[3] = vreinterpretq_s32_u32(vandq_u32(v, m));
	o[2] = vreinterpretq_s32_u32(vandq_u32(vshrq_n_u32(v, 8), m));
	o[1] = vreinterpretq_s32_u32(vandq_u32(vshrq_n_u32(v, 16), m));
	o[0] = vreinterpretq_s32_u32(vshrq_n_u32(v, 24));
}

//light()
static void light4(u32 ctl, u32 ch, const vs4* vc, xf_eye4* e, u32 c0, u32 c1, vs4* out)
{
	vs4 mat[4], s[4];
	for (u32 c = c0; c < c1; c++)
	{
		mat[c] = ctl & CC_MATSRC ? vc[c] : vdupq_n_s32(d.mat[ch][c]);
		s[c] = ctl & CC_AMBSRC ? vc[c] : vdupq_n_s32(d.amb[ch][c]);
	}
	if (!(ctl & CC_LIGHT))
	{
		for (u32 c = c0; c < c1; c++)
			out[c] = mat[c];
		return;
	}
	vs4 hi = vdupq_n_s32(255), lo = vdupq_n_s32(-255), l1 = vdupq_n_s32(-256), zero = vdupq_n_s32(0);
	u32 key = CC_FMODE(ctl) | 16;
	for (u32 m = CC_LMASK(ctl), i = 0; m; m >>= 1, i++)
	{
		if (!(m & 1))
			continue;
		if (e->fk[i] != key)
		{
			e->fk[i] = key;
			e->f[i] = lfactor4(ctl, &d.lt[i], e);
		}
		for (u32 c = c0; c < c1; c++)
		{
			vs4 t = vmaxq_s32(vminq_s32(vcvtq_s32_f32(vmulq_n_f32(e->f[i], d.lt[i].c[c])), hi), lo);
			s[c] = vmaxq_s32(vminq_s32(vaddq_s32(s[c], t), hi), l1);
		}
	}
	for (u32 c = c0; c < c1; c++)
	{
		vs4 v = vmaxq_s32(s[c], zero);
		out[c] = vshrq_n_s32(vmulq_s32(vsraq_n_s32(v, v, 7), mat[c]), 8);
	}
}

//texgen() of coord i , no emboss , matrix indices from the regs
template<class S>
static INLINE v43 texgen4(const S* const* s, const vs4 clr[2][4], u32 i)
{
	vf4 one = vdupq_n_f32(1);
	u32 tg = d.tg[i], ty = TG_TYPE(tg), row = TG_ROW(tg);
	v43 t;
	if (ty == 2 || ty == 3)
	{
		t.x = t.y = vdupq_n_f32(0);
		if (ty - 2 < xf_st.ncol)
		{
			t.x = vmulq_n_f32(vcvtq_f32_s32(clr[ty - 2][0]), 1.0f / 255.0f);
			t.y = vmulq_n_f32(vcvtq_f32_s32(clr[ty - 2][1]), 1.0f / 255.0f);
		}
		t.z = one;
	}
	else
	{
		v43 in;
		if (row >= 5)
		{
			float32x4x2_t q = get_tex(s, row - 5);
			in = { q.val[0], q.val[1], one };
		}
		else if (row == 2)
		{
			vs4 c[4];
			get_clr(s, 0, c);
			in = { vmulq_n_f32(vcvtq_f32_s32(c[0]), 1.0f / 255.0f), vmulq_n_f32(vcvtq_f32_s32(c[1]), 1.0f / 255.0f), vmulq_n_f32(vcvtq_f32_s32(c[2]), 1.0f / 255.0f) };
		}
		else
			in = row == 0 ? get_pos(s) : row == 1 ? get_nrm(s)
			                                      : get_bt(s, row);
		if (!(tg & TG_ABC1))
			in.z = one;
		u32 m = (i < 4 ? (d.midx_a >> (6 + i * 6)) & 63 : (d.midx_b >> ((i - 4) * 6)) & 63) * 4;
		t.x = v_row4(m, in);
		t.y = v_row4(m + 4, in);
		t.z = tg & TG_STQ ? v_row4(m + 8, in) : one;
		if (d.dual && !(d.post_id >> i & 1))
		{
			u32 p = d.post[i], pm = XF_POST_MTX + PT_MTX(p) * 4;
			v43 q = t;
			if (p & PT_NORM)
			{
				vf4 r = v_rsq(v_dot(q, q));
				q = { vmulq_f32(q.x, r), vmulq_f32(q.y, r), vmulq_f32(q.z, r) };
			}
			t = { v_row4(pm, q), v_row4(pm + 4, q), v_row4(pm + 8, q) };
		}
	}
	return t;
}

//the colors of 4 vertices
template<class S>
static void colors4(const S* const* s, vs4 lc[2][4])
{
	xf_eye4 y;
	if (d.lit)
	{
		u32 pn = d.midx_a & 63;
		v43 p = get_pos(s), nr = get_nrm(s);
		u32 pm = XF_POS_MTX + pn * 4;
		y.pos = { v_row4(pm, p), v_row4(pm + 4, p), v_row4(pm + 8, p) };
		const f32* m = (const f32*)&gx_xf.mem[XF_NRM_MTX + (pn & 31) * 3];
		y.n = { v_dotn(nr, m), v_dotn(nr, m + 3), v_dotn(nr, m + 6) };
		y.n2 = v_dot(y.n, y.n);
		y.rn = v_rsq(y.n2);
		memset(y.fk, 0, sizeof(y.fk));
	}
	for (u32 ch = 0; ch < xf_st.ncol; ch++)
	{
		vs4 vc[4];
		if (d.vclr >> ch & 1)
			get_clr(s, ch, vc);
		light4(d.cctl[ch][0], ch, vc, &y, 0, 3, lc[ch]);
		light4(d.cctl[ch][1], ch, vc, &y, 3, 4, lc[ch]);
	}
}

//xf_attr of v and up to 3 of the next ones that may be needed too
static void xf_attr4(xf_vert* v)
{
	xf_vert* o[4] = { v, v, v, v };
	xf_vert* e = v + 9 < xbuf + xn ? v + 9 : xbuf + xn;
	u32 n = 1;
	for (xf_vert* q = v + 1; q < e && n < 4; q++)
		if (q->src && !q->rj)
			o[n++] = q;
	const gx_vtx* s[4];
	for (u32 k = 0; k < 4; k++)
		s[k] = o[k]->src;
	for (u32 k = 0; k < 4; k++)
		o[k]->src = 0;
	vs4 lc[2][4];
	colors4(s, lc);
	for (u32 ch = 0; ch < 2; ch++)
	{
		if (ch >= xf_st.ncol)
		{
			for (u32 k = 0; k < 4; k++)
			{
				lc[ch][k] = vdupq_n_s32(0);
				vst1q_f32(&o[k]->a[XV_C + ch * 4], vdupq_n_f32(0));
			}
			continue;
		}
		vf4 c[4];
		for (u32 k = 0; k < 4; k++)
			c[k] = vmulq_n_f32(vcvtq_f32_s32(lc[ch][k]), 1.0f / 255.0f * 256);
		tr4(c[0], c[1], c[2], c[3]);
		for (u32 k = 0; k < 4; k++)
			vst1q_f32(&o[k]->a[XV_C + ch * 4], c[k]);
	}
	for (u32 i = 0; i < xf_st.ntex; i++)
	{
		v43 t = texgen4(s, lc, i);
		float32x4x2_t st = vzipq_f32(t.x, t.y);
		f32 *o0 = &o[0]->a[XV_T + i * 3], *o1 = &o[1]->a[XV_T + i * 3], *o2 = &o[2]->a[XV_T + i * 3], *o3 = &o[3]->a[XV_T + i * 3];
		vst1_f32(o0, vget_low_f32(st.val[0]));
		vst1_f32(o1, vget_high_f32(st.val[0]));
		vst1_f32(o2, vget_low_f32(st.val[1]));
		vst1_f32(o3, vget_high_f32(st.val[1]));
		vst1q_lane_f32(o0 + 2, t.z, 0);
		vst1q_lane_f32(o1 + 2, t.z, 1);
		vst1q_lane_f32(o2 + 2, t.z, 2);
		vst1q_lane_f32(o3 + 2, t.z, 3);
	}
}
