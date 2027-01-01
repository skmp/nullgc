//the vertex kernels' back end (gx/xf/xk_back.cpp) w/ the kernels of the trial it comes from : a vertex of f32 or s16 position , normal ,
//rgba8 , 1 or 2 texcoords , unlit or w/ 1 .. 8 grey or colored lights , 4 vertices or 2 at a time . as nir's text in , code out ; on an arm
//it runs , the same bits as c++
#include "unit.h"
#include "gc/gx/xf/xk.h"
#include "gc/jit/nir_vec.h"
#include <math.h>
#if defined(__arm__) && defined(__ARM_NEON)
#include <arm_neon.h>
#include <sys/mman.h>
#define VE_RUN 1
#endif

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d : %s\n",__FILE__,__LINE__,#c); } } while(0)

#define VE_SUM 0x7DC2AE41u
struct ktype
{
	const char* n;
	u32 nl, nt;
	bool s16, two, col;
	u32 vb;
};
static const ktype kK[] = {
	{ "u", 0, 1, 0, 0, 0, 24 },
	{ "l", 3, 1, 0, 0, 0, 24 },
	{ "e", 3, 1, 0, 1, 0, 24 },
	{ "u2", 0, 2, 0, 0, 0, 32 },
	{ "us", 0, 1, 1, 0, 0, 24 },
	{ "l1", 1, 1, 0, 0, 0, 24 },
	{ "e1", 1, 1, 0, 1, 0, 24 },
	{ "l8", 8, 1, 0, 0, 0, 24 },
	{ "e8", 8, 1, 0, 1, 0, 24 },
	{ "c1", 1, 1, 0, 0, 1, 24 },
	{ "c3", 3, 1, 0, 0, 1, 24 },
	{ "c8", 8, 1, 0, 0, 1, 24 },
	{ "l82", 8, 2, 0, 0, 0, 32 },
};
//the constants , one behind the other
enum
{
	KO_M = 0,
	KO_PJ = 48,
	KO_PZ = 64,
	KO_VS = 72,
	KO_VZ = 80,
	KO_VO = 88,
	KO_KR = 96,
	KO_N = 104,
	KO_NB = 112,
	KO_NM = 120,
	KO_MC = 160,//material and , or , ambient and , or
	KO_L = 176//position , k ; w/ colors r g b too
};

//---- nir
//(in braces : made from left to right by every compiler , the same region everywhere)
struct row
{
	u32 op, ty;
	opnd a = 0, b = 0, c = 0;
	u32 aux = 0;
};
struct kb
{
	nfn& f;
	u32 x;
	opnd add(const row& r)
	{
		return mk_val(nb_add(f, (u16)r.op, (u8)r.ty, r.a, r.b, r.c, r.aux, NIR_NOGI), 0);
	}
	opnd arg(u32 a, u32 step)
	{
		return add({ OP_a32_xarg, T_PTR, 0, 0, 0, XVM((s32)step, a) });
	}
	void ldm(u32 n, u32 ofs, opnd* d)
	{
		x++;
		for (u32 i = 0; i < n; i++)
			d[i] = add({ OP_a32_vldc, T_D2F32, 0, 0, 0, XVM((s32)(ofs + i * 8), x) });
	}
	opnd imm(u32 ty, u32 v)
	{
		return add({ OP_a32_vimm, ty, 0, 0, 0, v });
	}
	//a pair's other half
	static opnd r1(opnd o)
	{
		return o | OV_RES1;
	}
	void lanes(opnd o, u32 vb, u32 ofs, const opnd* l, u32 n)
	{
		const opnd q = mk_pool(nir_list(f, l, n));
		for (u32 i = 0; i < 4; i++)
			add({ OP_a32_vstl, res_ty(f.n[val_id(l[0])], 0), q, o, 0, XVM((s32)(vb * i + ofs), i) });
	}
};
#define L(o, i) mk_lane(o, i)
#define F4 T_V4F32
#define I4 T_V4I32
static opnd rsq(kb& b, u32 ty, opnd x, opnd mn, opnd mx)
{
	const opnd d = b.add({ OP_a32_vmin, ty, b.add({ OP_a32_vmax, ty, x, mn }), mx }), e = b.add({ OP_a32_vrsqrte, ty, d });
	const opnd r = b.add({ OP_a32_vmul, ty, e, b.add({ OP_a32_vrsqrts, ty, b.add({ OP_a32_vmul, ty, d, e }), e }) });
	return b.add({ OP_a32_vmul, ty, r, b.add({ OP_a32_vrsqrts, ty, b.add({ OP_a32_vmul, ty, d, r }), r }) });
}
static opnd tc(kb& b, opnd s, opnd size, const opnd* k)
{
	const opnd v = b.add({ OP_a32_vmul, F4, s, size }), nz = b.add({ OP_a32_vcabs, I4, s, k[6], 0, XVC_GE }), sg = b.add({ OP_a32_vshr, I4, v, 0, 0, 31 });
	opnd e = b.add({ OP_a32_vshr, I4, b.add({ OP_a32_vshl, I4, v, 0, 0, 1 }), 0, 0, 24 | XVA_U });
	const opnd m = b.add({ OP_a32_veor, I4, b.add({ OP_a32_vorr, I4, b.add({ OP_a32_vshr, I4, b.add({ OP_a32_vshl, I4, v, 0, 0, 9 }), 0, 0, 9 | XVA_U }), k[5] }), sg });
	const opnd g = b.add({ OP_a32_vmin, I4, b.add({ OP_a32_vmax, I4, b.add({ OP_a32_vsub, I4, e, k[0] }), k[4] }), k[2] });
	e = b.add({ OP_a32_vsub, I4, b.add({ OP_a32_vsub, I4, e, k[1] }), b.add({ OP_a32_vmax, I4, g, k[3] }) });
	opnd o = b.add({ OP_a32_vbici, I4, b.add({ OP_a32_vshlv, I4, m, e }), 0, 0, 0xF8000000 });
	o = b.add({ OP_a32_vsli, I4, o, g, 0, 28 });
	return b.add({ OP_a32_vand, I4, o, nz });
}
static void mk(nfn& f, nir_arena* ar, const ktype& t)
{
	xv_begin(f, ar);
	kb b = { f, 0 };
	const opnd s = b.arg(XK_AS, 16), o = b.arg(XK_AO, t.vb * 4), o2 = b.arg(XK_AO, t.vb * 4), pp = b.arg(XK_AP, 64), pxy = b.arg(XK_AXY, 16), pin = b.arg(XK_AINS, 8);
	opnd p[4], X, Y, Z;
	b.x++;
	for (u32 i = 0; i < 4; i++)
		p[i] = b.add({ OP_a32_xld, T_PTR, s, 0, 0, XVM((s32)i * 4, b.x) });
	if (!t.s16)
	{
		opnd a[4];
		for (u32 i = 0; i < 4; i++)
			a[i] = b.add({ OP_a32_vld1, F4, p[i], 0, 0, XVM(-12, 0) });
		const opnd q = b.add({ OP_a32_vtrn, F4, a[0], a[1] }), r = b.add({ OP_a32_vtrn, F4, a[2], a[3] });
		Z = b.add({ OP_a32_vswp, F4, q, r });
		X = b.r1(Z);
		Y = b.add({ OP_a32_vins, F4, b.r1(q), mk_sel(b.r1(r), XS_LO), 0, 1 });
	}
	else
	{
		//z y x s16 , .8
		opnd a = b.add({ OP_a32_vldh, F4, 0, p[0], 0, XVM(-8, 0) }), c = b.add({ OP_a32_vldh, F4, 0, p[1], 0, XVM(-8, 0) });
		a = b.add({ OP_a32_vldh, F4, a, p[2], 0, XVM(-8, 1) });
		c = b.add({ OP_a32_vldh, F4, c, p[3], 0, XVM(-8, 1) });
		const opnd q = b.add({ OP_a32_vtrn, F4, a, c });
		X = b.add({ OP_a32_vcvtf, F4, b.add({ OP_a32_vshr, I4, b.r1(q), 0, 0, 16 }), 0, 0, 8 });
		Z = b.add({ OP_a32_vcvtf, F4, b.add({ OP_a32_vshr, I4, q, 0, 0, 16 }), 0, 0, 8 });
		Y = b.add({ OP_a32_vcvtf, F4, b.add({ OP_a32_vshl, I4, b.r1(q), 0, 0, 16 }), 0, 0, 24 });
	}
	opnd m[6], pj[3], v[5], e[3];
	b.ldm(6, KO_M, m);
	b.ldm(3, KO_PJ, pj);
	b.ldm(5, KO_VS, v);
	for (u32 i = 0; i < 3; i++)
	{
		const opnd c = m[i * 2], d = m[i * 2 + 1];
		const opnd g = b.add({ OP_a32_vmla, F4, b.add({ OP_a32_vmul, F4, X, L(c, 0) }), Y, L(c, 1) });
		e[i] = b.add({ OP_a32_vadd, F4, g, b.add({ OP_a32_vmla, F4, b.add({ OP_a32_vdup, F4, L(d, 1) }), Z, L(d, 0) }) });
	}
	const opnd cz = b.add({ OP_a32_vadd, F4, b.add({ OP_a32_vmul, F4, e[2], L(pj[2], 0) }), b.add({ OP_a32_vdup, F4, L(pj[2], 1) }) }), w = b.add({ OP_a32_vneg, F4, e[2] });
	const opnd cx = b.add({ OP_a32_vmla, F4, b.add({ OP_a32_vmul, F4, e[0], L(pj[0], 0) }), e[2], L(pj[0], 1) });
	const opnd cy = b.add({ OP_a32_vmla, F4, b.add({ OP_a32_vmul, F4, e[1], L(pj[1], 0) }), e[2], L(pj[1], 1) });
	const opnd cl[4] = { cx, cy, cz, w };
	for (u32 i = 0; i < 4; i++)
		b.add({ OP_a32_vst1, T_NONE, cl[i], pp, 0, XVM((s32)i * 16, 0) });
	const opnd i0 = b.add({ OP_a32_vand, I4, b.add({ OP_a32_vcabs, I4, w, cx, 0, XVC_GE }), b.add({ OP_a32_vcabs, I4, w, cy, 0, XVC_GE }) });
	const opnd i1 = b.add({ OP_a32_vand, I4, b.add({ OP_a32_vcmpz, I4, cz, 0, 0, XVC_LT }), b.add({ OP_a32_vcmp, I4, cz, e[2], 0, XVC_GE }) });
	b.add({ OP_a32_vst1, T_NONE, b.add({ OP_a32_vmovn, T_D4I16, b.add({ OP_a32_vand, I4, i0, i1 }) }), pin });
	const opnd r0 = b.add({ OP_a32_vrecpe, F4, w }), r2 = b.add({ OP_a32_vmul, F4, r0, b.add({ OP_a32_vrecps, F4, w, r0 }) }), iw = b.add({ OP_a32_vmul, F4, r2, b.add({ OP_a32_vrecps, F4, w, r2 }) });
	const auto vp = [&](opnd c, opnd k, opnd a) { return b.add({ OP_a32_vadd, F4, b.add({ OP_a32_vmul, F4, b.add({ OP_a32_vmul, F4, c, iw }), k }), b.add({ OP_a32_vdup, F4, a }) }); };
	const opnd x3 = vp(cx, L(v[0], 0), L(v[2], 0)), y3 = vp(cy, L(v[0], 1), L(v[2], 1)), z3 = vp(cz, L(v[1], 0), L(v[1], 1));
	const opnd lim = b.imm(I4, 0x3FFF), zl = b.imm(I4, 0xFFFFFF);
	const auto cv = [&](opnd c, opnd l) { return b.add({ OP_a32_vmin, I4, b.add({ OP_a32_vcvti, I4, c, 0, 0, XVA_U }), l, 0, XVA_U }); };
	const opnd xy = b.add({ OP_a32_vsli, I4, cv(b.add({ OP_a32_vmul, F4, x3, L(v[3], 0) }), lim), cv(b.add({ OP_a32_vmul, F4, y3, L(v[3], 0) }), lim), 0, 16 });
	const opnd zi = b.add({ OP_a32_vshl, I4, cv(z3, zl), 0, 0, 1 });
	b.add({ OP_a32_vst1, T_NONE, xy, pxy });
	const opnd l2[2] = { xy, zi };
	b.lanes(o, t.vb, 0, l2, 2);
	const opnd IW0 = b.add({ OP_a32_vmul, F4, iw, L(v[3], 1) }), IW = b.add({ OP_a32_vand, I4, IW0, b.add({ OP_a32_vcmp, I4, IW0, IW0, 0, XVC_EQ }) });
	opnd mt = 0;
	if (!t.nl)
		for (u32 i = 0; i < 4; i++)
			b.add({ OP_a32_xst, T_NONE, b.add({ OP_a32_xrev, T_I32, b.add({ OP_a32_xld, T_I32, p[i], 0, 0, XVM(t.s16 ? -12 : -28, 0) & 0xFFFF }) }), o, 0, XVM((s32)(t.vb * i + 8), 0) });
	else
	{
		opnd a[4], n[5];
		for (u32 i = 0; i < 4; i++)
			a[i] = b.add({ OP_a32_vld1, F4, p[i], 0, 0, XVM(-28, 0) });
		//c nz ny nx
		const opnd q = b.add({ OP_a32_vtrn, F4, a[0], a[1] }), r = b.add({ OP_a32_vtrn, F4, a[2], a[3] }), C = b.add({ OP_a32_vswp, F4, q, r }), D = b.add({ OP_a32_vswp, F4, b.r1(q), b.r1(r) });
		const opnd N[3] = { b.r1(D), b.r1(C), D };
		b.ldm(5, KO_NM, n);
		//4 at a time , or 2
		const u32 ty = t.two ? T_D2F32 : F4, ti = t.two ? T_D2I32 : I4, nh = 1 + t.two;
		const opnd mn = b.imm(ty, 0x800000), mx = b.add({ OP_a32_vdup, ty, L(n[4], 1) }), z0 = b.imm(ty, 0);
		const opnd n9[9] = { L(n[0], 0), L(n[0], 1), L(n[1], 0), L(n[1], 1), L(n[2], 0), L(n[2], 1), L(n[3], 0), L(n[3], 1), L(n[4], 0) };
		opnd E[2][3], rn[2], sum[3][2] = {};
		const auto h = [&](opnd x, u32 j) { return t.two ? mk_sel(x, XS_LO + j) : x; };
		for (u32 j = 0; j < nh; j++)
		{
			for (u32 i = 0; i < 3; i++)
				E[j][i] = b.add({ OP_a32_vmla, ty, b.add({ OP_a32_vmla, ty, b.add({ OP_a32_vmul, ty, h(N[0], j), n9[i * 3] }), h(N[1], j), n9[i * 3 + 1] }), h(N[2], j), n9[i * 3 + 2] });
			rn[j] = rsq(b, ty, b.add({ OP_a32_vmla, ty, b.add({ OP_a32_vmla, ty, b.add({ OP_a32_vmul, ty, E[j][0], E[j][0] }), E[j][1], E[j][1] }), E[j][2], E[j][2] }), mn, mx);
		}
		const u32 lz = t.col ? 4 : 2;
		for (u32 i = 0; i < t.nl; i++)
		{
			opnd l[4], c[3];
			b.ldm(lz, KO_L + i * lz * 8, l);
			for (u32 k = 0; k < 3; k++)
				c[k] = b.add({ OP_a32_vdup, ty, L(l[k / 2], k & 1) });
			for (u32 j = 0; j < nh; j++)
			{
				opnd d[3];
				for (u32 k = 0; k < 3; k++)
					d[k] = b.add({ OP_a32_vsub, ty, c[k], h(e[k], j) });
				const opnd ll = b.add({ OP_a32_vmla, ty, b.add({ OP_a32_vmla, ty, b.add({ OP_a32_vmul, ty, d[0], d[0] }), d[1], d[1] }), d[2], d[2] });
				const opnd nl = b.add({ OP_a32_vmla, ty, b.add({ OP_a32_vmla, ty, b.add({ OP_a32_vmul, ty, E[j][0], d[0] }), E[j][1], d[1] }), E[j][2], d[2] });
				const opnd g = b.add({ OP_a32_vmax, ty, b.add({ OP_a32_vmul, ty, b.add({ OP_a32_vmul, ty, nl, rn[j] }), rsq(b, ty, ll, mn, mx) }), z0 });
				for (u32 k = 0; k < (t.col ? 3u : 1u); k++)
				{
					const opnd y = b.add({ OP_a32_vcvti, ti, b.add({ OP_a32_vmul, ty, g, t.col ? L(l[2 + k / 2], k & 1) : L(l[1], 1) }) });
					sum[k][j] = i ? b.add({ OP_a32_vqadd, ti, sum[k][j], y }) : y;
				}
			}
		}
		const opnd c255 = b.imm(I4, 255);
		opnd S = 0;
		for (u32 k = 0; k < (t.col ? 3u : 1u); k++)
		{
			opnd y = sum[k][0];
			if (t.two)
				y = b.add({ OP_a32_vins, I4, b.add({ OP_a32_vins, I4, 0, y, 0, 0 }), sum[k][1], 0, 1 });
			y = b.add({ OP_a32_vmin, I4, y, c255 });
			S = k ? b.add({ OP_a32_vorr, I4, S, b.add({ OP_a32_vshl, I4, y, 0, 0, k * 8 }) }) : y;
		}
		if (!t.col)
			S = b.add({ OP_a32_vorr, I4, b.add({ OP_a32_vorr, I4, S, b.add({ OP_a32_vshl, I4, S, 0, 0, 8 }) }), b.add({ OP_a32_vshl, I4, S, 0, 0, 16 }) });
		opnd mc[2];
		b.ldm(2, KO_MC, mc);
		const opnd cv_ = b.add({ OP_a32_vrev, T_V16I8, C, 0, 0, 32 });
		const opnd am = b.add({ OP_a32_vorr, I4, b.add({ OP_a32_vand, I4, cv_, b.add({ OP_a32_vdup, I4, L(mc[1], 0) }) }), b.add({ OP_a32_vdup, I4, L(mc[1], 1) }) });
		const opnd mb = b.add({ OP_a32_vorr, I4, b.add({ OP_a32_vand, I4, cv_, b.add({ OP_a32_vdup, I4, L(mc[0], 0) }) }), b.add({ OP_a32_vdup, I4, L(mc[0], 1) }) });
		const opnd su = b.add({ OP_a32_vqadd, T_V16I8, am, S, 0, XVA_U }), sg = b.add({ OP_a32_vand, I4, b.add({ OP_a32_vshr, T_V16I8, su, 0, 0, 7 }), mb });
		opnd k[2];
		for (u32 j = 0; j < 2; j++)
			k[j] = b.add({ OP_a32_vshrn, T_D8I8, b.add({ OP_a32_vaddw, T_V8I16, b.add({ OP_a32_vmull, T_V8I16, mk_sel(su, XS_LO + j), mk_sel(mb, XS_LO + j), 0, XVA_U }), mk_sel(sg, XS_LO + j), 0, XVA_U }), 0, 0, 8 });
		mt = b.add({ OP_a32_vins, I4, b.add({ OP_a32_vins, I4, 0, k[0], 0, 0 }), k[1], 0, 1 });
	}
	opnd K[7];
	static const u32 kv[7] = { 136, 134, 7, 1, 0, 0x800000, 0x35000000 };
	for (u32 i = 0; i < 7; i++)
		K[i] = b.imm(I4, kv[i]);
	for (u32 j = 0; j < t.nt; j++)
	{
		opnd S, T;
		if (t.s16)
		{
			opnd q = 0;
			for (u32 i = 0; i < 4; i++)
				q = b.add({ OP_a32_vldl, I4, q, p[i], 0, XVM(-16, i) });
			S = b.add({ OP_a32_vcvtf, F4, b.add({ OP_a32_vshr, I4, q, 0, 0, 16 }), 0, 0, 12 });
			T = b.add({ OP_a32_vcvtf, F4, b.add({ OP_a32_vshl, I4, q, 0, 0, 16 }), 0, 0, 28 });
		}
		else
		{
			const s32 D = -36 - (s32)j * 8;
			const opnd q = b.add({ OP_a32_vldh, F4, b.add({ OP_a32_vldh, F4, 0, p[0], 0, XVM(D, 0) }), p[1], 0, XVM(D, 1) });
			const opnd r = b.add({ OP_a32_vldh, F4, b.add({ OP_a32_vldh, F4, 0, p[2], 0, XVM(D, 0) }), p[3], 0, XVM(D, 1) });
			T = b.add({ OP_a32_vuzp, F4, q, r });
			S = b.r1(T);
		}
		opnd z = v[4];
		if (j)
			z = b.add({ OP_a32_vldc, T_D2F32, 0, 0, 0, KO_NB });
		const opnd so = tc(b, S, L(z, 0), K), to = tc(b, T, L(z, 1), K);
		const opnd l[4] = { mt, IW, so, to };
		if (j)
			b.lanes(o2, t.vb, 24, l + 2, 2);
		else if (t.nl)
			b.lanes(o2, t.vb, 8, l, 4);
		else
			b.lanes(o2, t.vb, 12, l + 1, 3);
	}
	nb_end(f);
}

#if VE_RUN
//---- the same in c++
typedef float32x4_t vf4;
typedef uint32x4_t vu4;
typedef int32x4_t vs4;
static vf4 rrow(const f32* m, vf4 x, vf4 y, vf4 z)
{
	return vaddq_f32(vmlaq_n_f32(vmulq_n_f32(x, m[0]), y, m[1]), vmlaq_n_f32(vdupq_n_f32(m[3]), z, m[2]));
}
static vf4 rrsq(vf4 x)
{
	x = vminq_f32(vmaxq_f32(x, vdupq_n_f32(0x1p-126f)), vdupq_n_f32(0x1.fffffep127f));
	vf4 r = vrsqrteq_f32(x);
	r = vmulq_f32(r, vrsqrtsq_f32(vmulq_f32(x, r), r));
	return vmulq_f32(r, vrsqrtsq_f32(vmulq_f32(x, r), r));
}
static u32 rtc(f32 s, f32 v)
{
	if (!(fabsf(s) >= 1.0f / 2097152))
		return 0;
	u32 b;
	memcpy(&b, &v, 4);
	const s32 e = b >> 23 & 255, g = e - 136 < 0 ? 0 : e - 136 > 7 ? 7
	                                                               : e - 136;
	const s32 m = (s32)((b & 0x7FFFFF) | 0x800000) ^ ((s32)b >> 31), n = e - 134 - (g > 1 ? g : 1);
	const u32 r = n >= 32 ? 0 : n >= 0 ? (u32)m << n
	                                   : (u32)(m >> (-n > 31 ? 31 : -n));
	return (r & 0x07FFFFFF) | (u32)g << 28;
}
static void ref(const ktype& t, const u8* const* s, s32 n, const u8* kb_, const xk_out* oo)
{
	f32 k[128];
	u32 ku[128];
	memcpy(k, kb_, sizeof(k));
	memcpy(ku, kb_, sizeof(ku));
	u8* o = oo->o;
	f32* cp = oo->p;
	u32* xyp = oo->xy;
	u16* in = oo->ins;
	const auto rf = [](const u8* p) { f32 v; memcpy(&v, p, 4); return v; };
	const auto r16 = [](const u8* p) { s16 v; memcpy(&v, p, 2); return (f32)v; };
	for (; n > 0; n -= 4, s += 4, o += t.vb * 4, cp += 16, xyp += 4, in += 4)
	{
		f32 ps[3][4], nr[3][4], ts[2][2][4];
		u8 c[4][4];//r g b a
		for (u32 i = 0; i < 4; i++)
		{
			const u8* e = s[i];
			for (u32 j = 0; j < 3; j++)
				ps[j][i] = t.s16 ? r16(e - 2 - j * 2) / 256 : rf(e - 4 - j * 4), nr[j][i] = t.s16 ? 0 : rf(e - 16 - j * 4);
			for (u32 j = 0; j < 4; j++)
				c[i][j] = e[(t.s16 ? -12 : -28) + 3 - (s32)j];
			for (u32 q = 0; q < t.nt; q++)
				for (u32 j = 0; j < 2; j++)
					ts[q][j][i] = t.s16 ? r16(e - 14 - (s32)j * 2) / 4096 : rf(e - 32 - (s32)q * 8 - (s32)j * 4);
		}
		const vf4 X = vld1q_f32(ps[0]), Y = vld1q_f32(ps[1]), Z = vld1q_f32(ps[2]);
		const vf4 ex = rrow(k, X, Y, Z), ey = rrow(k + 4, X, Y, Z), ez = rrow(k + 8, X, Y, Z);
		vf4 x = vmlaq_n_f32(vmulq_n_f32(ex, k[12]), ez, k[13]), y = vmlaq_n_f32(vmulq_n_f32(ey, k[14]), ez, k[15]), z = vaddq_f32(vmulq_n_f32(ez, k[16]), vdupq_n_f32(k[17]));
		const vf4 w = vnegq_f32(ez);
		vst1q_f32(cp, x);
		vst1q_f32(cp + 4, y);
		vst1q_f32(cp + 8, z);
		vst1q_f32(cp + 12, w);
		vst1_u16(in, vmovn_u32(vandq_u32(vandq_u32(vcageq_f32(w, x), vcageq_f32(w, y)), vandq_u32(vcltq_f32(z, vdupq_n_f32(0)), vcgeq_f32(z, ez)))));
		vf4 iw = vrecpeq_f32(w);
		iw = vmulq_f32(iw, vrecpsq_f32(w, iw));
		iw = vmulq_f32(iw, vrecpsq_f32(w, iw));
		x = vaddq_f32(vmulq_n_f32(vmulq_f32(x, iw), k[18]), vdupq_n_f32(k[22]));
		y = vaddq_f32(vmulq_n_f32(vmulq_f32(y, iw), k[19]), vdupq_n_f32(k[23]));
		z = vaddq_f32(vmulq_n_f32(vmulq_f32(z, iw), k[20]), vdupq_n_f32(k[21]));
		const vu4 lim = vdupq_n_u32(0x3FFF);
		u32 xy[4], zi[4], W[4], C[4];
		vst1q_u32(xy, vorrq_u32(vminq_u32(vcvtq_u32_f32(vmulq_n_f32(x, k[24])), lim), vshlq_n_u32(vminq_u32(vcvtq_u32_f32(vmulq_n_f32(y, k[24])), lim), 16)));
		vst1q_u32(zi, vshlq_n_u32(vminq_u32(vcvtq_u32_f32(z), vdupq_n_u32(0xFFFFFF)), 1));
		vst1q_u32(xyp, vld1q_u32(xy));
		const vf4 r1 = vmulq_n_f32(iw, k[25]);
		vst1q_u32(W, vandq_u32(vreinterpretq_u32_f32(r1), vceqq_f32(r1, r1)));
		for (u32 i = 0; i < 4; i++)
			memcpy(&C[i], c[i], 4);
		if (t.nl)
		{
			vf4 e[3];
			const f32* m = k + KO_NM / 4;
			for (u32 i = 0; i < 3; i++)
				e[i] = vmlaq_n_f32(vmlaq_n_f32(vmulq_n_f32(vld1q_f32(nr[0]), m[i * 3]), vld1q_f32(nr[1]), m[i * 3 + 1]), vld1q_f32(nr[2]), m[i * 3 + 2]);
			const vf4 rn = rrsq(vmlaq_f32(vmlaq_f32(vmulq_f32(e[0], e[0]), e[1], e[1]), e[2], e[2]));
			vs4 su[3] = { vdupq_n_s32(0), vdupq_n_s32(0), vdupq_n_s32(0) };
			for (u32 i = 0; i < t.nl; i++)
			{
				const f32* l = k + KO_L / 4 + i * (t.col ? 8 : 4);
				const vf4 lx = vsubq_f32(vdupq_n_f32(l[0]), ex), ly = vsubq_f32(vdupq_n_f32(l[1]), ey), lz = vsubq_f32(vdupq_n_f32(l[2]), ez);
				vf4 g = vmulq_f32(vmulq_f32(vmlaq_f32(vmlaq_f32(vmulq_f32(e[0], lx), e[1], ly), e[2], lz), rn), rrsq(vmlaq_f32(vmlaq_f32(vmulq_f32(lx, lx), ly, ly), lz, lz)));
				g = vmaxq_f32(g, vdupq_n_f32(0));
				for (u32 q = 0; q < 3; q++)
					su[q] = vqaddq_s32(su[q], vcvtq_s32_f32(vmulq_n_f32(g, l[t.col ? 4 + q : 3])));
			}
			s32 sm[3][4];
			for (u32 q = 0; q < 3; q++)
				vst1q_s32(sm[q], vminq_s32(su[q], vdupq_n_s32(255)));
			for (u32 i = 0; i < 4; i++)
			{
				const u32 am = (C[i] & ku[KO_MC / 4 + 2]) | ku[KO_MC / 4 + 3], mb = (C[i] & ku[KO_MC / 4]) | ku[KO_MC / 4 + 1];
				C[i] = 0;
				for (u32 q = 0; q < 4; q++)
				{
					u32 a = (am >> q * 8 & 255) + (q < 3 ? sm[q][i] : 0);
					const u32 b = mb >> q * 8 & 255;
					a = a > 255 ? 255 : a;
					C[i] |= (a * b + (a & 128 ? b : 0)) >> 8 << q * 8;
				}
			}
		}
		for (u32 i = 0; i < 4; i++)
		{
			u32 v[8] = { xy[i], zi[i], C[i], W[i] };
			for (u32 q = 0; q < t.nt; q++)
				for (u32 j = 0; j < 2; j++)
				{
					const f32 z = k[(q ? KO_NB : KO_N) / 4 + j];
					v[4 + q * 2 + j] = rtc(ts[q][j][i], vgetq_lane_f32(vmulq_n_f32(vdupq_n_f32(ts[q][j][i]), z), 0));
				}
			memcpy(o + i * t.vb, v, t.vb);
		}
	}
}
static u32 rs;
static f32 fr(f32 a, f32 b)
{
	rs = rs * 1664525 + 1013904223;
	return a + (b - a) * ((f32)(rs >> 8) / 16777216.0f);
}
#define NV 64
alignas(64) static u8 out[2][NV * 32 + 64], vtx[128 + 66 * 44], blk[1024];
alignas(64) static f32 cp[2][NV * 4 + 16];
alignas(64) static u32 xy[2][NV + 16];
alignas(8) static u16 ins[2][NV + 16];
static bool run(const ktype& t, xk_fn* fn, bool say)
{
	const u32 st = t.s16 ? 16 : t.nt == 1 ? 36
	                                      : 44;
	for (u32 v = 0; v < 65; v++)
	{
		//(not aligned : a stream's are where they are)
		u8* e = vtx + 65 + (v + 1) * st;
		const auto pf = [&](s32 o, f32 x) { memcpy(e + o, &x, 4); };
		if (t.s16)
		{
			for (s32 j = 0; j < 3; j++)
			{
				const s16 x = (s16)(v % 7 == 4 ? fr(-6000, 6000) : v == 20 ? (j == 2 ? 512 : 100)
				                                                           : fr(-160, 160));
				memcpy(e - 2 - j * 2, &x, 2);
			}
			fr(0, 1);
			memcpy(e - 12, &rs, 4);
			for (s32 j = 0; j < 2; j++)
			{
				const s16 x = v == 3 || v == 22 || (v == 13 && j) ? 0 : (s16)fr(-4096, 12000);
				memcpy(e - 14 - j * 2, &x, 2);
			}
			continue;
		}
		for (s32 j = 0; j < 3; j++)
			pf(-4 - j * 4, v % 7 == 4 ? fr(-25, 25) : v == 20 ? (j == 2 ? 2.0f : .25f)
			                                                  : fr(-.5f, .5f));
		for (s32 j = 0; j < 3; j++)
			pf(-16 - j * 4, fr(-1, 1));
		fr(0, 1);
		memcpy(e - 28, &rs, 4);
		for (u32 j = 0; j < t.nt * 2; j++)
			pf(-32 - (s32)j * 4, v == 5 || v == 22 || (v == 13 && j & 1) ? 0 : v == 15  ? 1e-7f
			                                                                   : v == 9 ? fr(-300, 300)
			                                                                            : fr(-1, 3));
	}
	static const f32 k0[30] = { 1, .1f, 0, .05f, 0, 1, .2f, -.05f, .1f, 0, 1, -2, 1.1f, .05f, 1.2f, -.03f, -.5f, -1.5f, 320, -240, 16777215, 16777215, 662, 582, 12, 1 - 1 / 16777216.0f, 64, 64, 128, 32 };
	static const f32 nm[10] = { .9f, .1f, -.05f, .03f, 1.1f, .1f, .2f, -.07f, .8f, 0x1.fffffep127f };
	static const u32 mc[4] = { 0xFF000000, 0x00FFF0E0, 0, 0xFF404040 };
	memcpy(blk, k0, sizeof(k0));
	memcpy(blk + KO_NM, nm, 40);
	memcpy(blk + KO_MC, mc, 16);
	for (u32 i = 0; i < t.nl; i++)
	{
		f32 l[8] = { fr(-5, 5), fr(-5, 5), fr(-1, 6), fr(20, 200), fr(20, 200), fr(0, 100), fr(0, 90), 0 };
		memcpy(blk + KO_L + i * (t.col ? 32 : 16), l, t.col ? 32 : 16);
	}
	bool ok = true;
	for (s32 n = 1; n <= NV; n += n < 9 ? 1 : 11)
	{
		const u8* s[NV + 4];
		for (s32 i = 0; i < NV + 4; i++)
			s[i] = vtx + 65 + ((i < n ? i : n - 1) + 1) * st;
		for (u32 q = 0; q < 2; q++)
		{
			memset(out[q], 0x5A, sizeof(out[q]));
			memset(cp[q], 0x5A, sizeof(cp[q]));
			memset(xy[q], 0x5A, sizeof(xy[q]));
			memset(ins[q], 0x5A, sizeof(ins[q]));
		}
		const xk_out a = { out[0], cp[0], xy[0], ins[0] }, b = { out[1], cp[1], xy[1], ins[1] };
		ref(t, s, n, blk, &a);
		//what the caller keeps has to be there behind it
		register f64 d8 __asm__("d8") = 1.5, d15 __asm__("d15") = -7;
		__asm__ volatile("" : "+w"(d8), "+w"(d15));
		fn(s, n, blk, &b);
		__asm__ volatile("" : "+w"(d8), "+w"(d15));
		const bool kept = d8 == 1.5 && d15 == -7;
		const bool same = !memcmp(out[0], out[1], sizeof(out[0])) && !memcmp(cp[0], cp[1], sizeof(cp[0])) && !memcmp(xy[0], xy[1], sizeof(xy[0])) && !memcmp(ins[0], ins[1], sizeof(ins[0]));
		if (say && ok && !(same && kept))
		{
			printf("  %s , %d vertices : other bits %s\n", t.n, n, kept ? "" : ", d8 / d15 lost");
			for (u32 i = 0, m = 0; i < NV * t.vb / 4 && m < 8; i++)
			{
				u32 x, y;
				memcpy(&x, out[0] + i * 4, 4);
				memcpy(&y, out[1] + i * 4, 4);
				if (x != y)
					m++, printf("    vertex %u word %u : %08X , %08X\n", i / (t.vb / 4), i % (t.vb / 4), x, y);
			}
		}
		ok &= same && kept;
	}
	return ok;
}
#endif

static int t_venc()
{
	fails = 0;
	nir_arena* ar = nir_arena_new();
	xk_bw* w = (xk_bw*)malloc(xk_bw_size);
	static char txt[1 << 16], txt2[1 << 16];
	const u32 cap = 16384;
#if VE_RUN
	u8* mem = (u8*)mmap(0, cap, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	CHECK(mem != MAP_FAILED);
	rs = 1;
#else
	static u8 mem[cap];
#endif
	u32 sum = 0;
	for (const auto& t : kK)
		for (u32 sd = 1; sd <= 3; sd++)
		{
			nfn f;
			char err[256];
			mk(f, ar, t);
			if (!nir_validate(f, err, sizeof(err)))
			{
				printf("  %s : %s\n", t.n, err);
				CHECK(!"a valid region");
				break;
			}
			nir_print(f, txt, sizeof(txt));
			nfn_init(f, ar);
			CHECK(nir_parse(f, txt, err, sizeof(err)));
			nir_print(f, txt2, sizeof(txt2));
			CHECK(!strcmp(txt, txt2));
			cbuf c;
			cb_init(c, mem, cap, 0);
			const qs_par p = { 8, sd == 1 ? 2000u : 0u, sd };
			xk_bres r;
			const u32 rows = f.nseq;
			const bool ok = xk_back(f, &p, c, &r, w);
			if (!ok)
				printf("  %s : %s\n", t.n, r.why);
			CHECK(ok);
			if (!ok)
				break;
			for (u32 i = 0; i < c.len; i++)
				sum = sum * 16777619 + mem[i];
			printf("  %-3s seed %u : %u rows , %u insns a round , %u bytes , %u copies , %u spills , the model's %d.%d cycles\n", t.n, sd, rows, r.ins, c.len, r.copies, r.spills, r.cyc / 10, r.cyc % 10);
#if VE_RUN
			__builtin___clear_cache((char*)mem, (char*)mem + c.len);
			CHECK(run(t, (xk_fn*)(void*)mem, true));
#endif
		}
	printf("  code's sum %08X\n", sum);
	//(the same everywhere , another one is only another order : look at the cycles and put it here)
	CHECK(sum == VE_SUM);
#if VE_RUN
	munmap(mem, cap);
#endif
	free(w);
	nir_arena_free(ar);
	return fails;
}
UNIT_TEST(xk_enc, t_venc);
