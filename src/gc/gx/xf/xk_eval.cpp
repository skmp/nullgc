//a kernel's nir row by row in c++ (xk_gen.h) : what each insn does by the arm's manual , element by element , nothing shared w/ the
//encoder or the kernels . neon's floats : denormals are 0 going in and coming out , any nan comes out as 0x7FC00000 , rounded to
//nearest , vmla and the steps round twice (the a9 has no fused ones)
#include "xk_gen.h"
#include "gc/jit/nir_vec.h"
#include <math.h>
#include <stdarg.h>

#define E_NAN 0x7FC00000u
union e_v
{
	u8 b[16];
	u16 h[8];
	u32 w[4];
	u64 d[2];
};
//a core register : an address , or a place in s
struct e_r
{
	u64 v;
	bool s;
};

//---- one float
static f64 e_get(u32 x)
{
	if (!(x & 0x7F800000))
		x &= 0x80000000;
	f32 f;
	memcpy(&f, &x, 4);
	return (f64)f;
}
//the f64 is exact , or good enough for one more rounding (sums of f32s)
static u32 e_put(f64 v)
{
	if (v != v)
		return E_NAN;
	const u32 s = signbit(v) ? 0x80000000 : 0;
	if (fabs(v) < 0x1p-126)
		return s;
	const f32 f = (f32)v;
	u32 x;
	memcpy(&x, &f, 4);
	return x;
}
static u32 e_add(u32 a, u32 b)
{
	return e_put(e_get(a) + e_get(b));
}
static u32 e_mul(u32 a, u32 b)
{
	return e_put(e_get(a) * e_get(b));
}
static bool e_inf0(f64 a, f64 b)
{
	return (isinf(a) && b == 0) || (isinf(b) && a == 0);
}
//2 - a b , (3 - a b) / 2
static u32 e_step(u32 a, u32 b, bool root)
{
	const f64 k = root ? 3 : 2, h = root ? 0.5 : 1;
	if (e_inf0(e_get(a), e_get(b)))
		return e_put(k * h);
	return e_put(e_get(e_put(k - e_get(e_mul(a, b)))) * h);
}
//the estimates , 8 bits
static u32 e_rcpe(u32 x)
{
	const f64 v = e_get(x);
	if (v != v)
		return E_NAN;
	const u32 s = x & 0x80000000;
	if (v == 0)
		return s | 0x7F800000;
	if (fabs(v) >= 0x1p126)
		return s;
	int e;
	const f64 a = frexp(fabs(v), &e);//.5 .. 1
	const f64 q = floor(a * 512), r = floor(256 * (512 / (q + 0.5)) + 0.5) / 256;
	return s | e_put(ldexp(r, -e));
}
static u32 e_rsqe(u32 x)
{
	const f64 v = e_get(x);
	if (v == 0)
		return (x & 0x80000000) | 0x7F800000;
	if (!(v > 0))
		return E_NAN;
	if (isinf(v))
		return 0;
	int e;
	f64 a = frexp(v, &e);
	//.25 .. 1 , an even exponent
	if (e & 1)
	{
		a /= 2;
		e++;
	}
	const f64 g = a < 0.5 ? 512 : 256, r = floor(256 / sqrt((floor(a * g) + 0.5) / g) + 0.5) / 256;
	return e_put(ldexp(r, -e / 2));
}
static u32 e_minmax(u32 a, u32 b, bool mx)
{
	const f64 x = e_get(a), y = e_get(b);
	if (x != x || y != y)
		return E_NAN;
	if (x == 0 && y == 0)
		return mx ? e_put(x) & e_put(y) : e_put(x) | e_put(y);
	return e_put((x > y) == mx ? x : y);
}
static bool e_cmp(f64 x, f64 y, u32 c)
{
	switch (c)
	{
	case XVC_EQ:
		return x == y;
	case XVC_GE:
		return x >= y;
	case XVC_GT:
		return x > y;
	case XVC_LE:
		return x <= y;
	}
	return x < y;
}
static u32 e_toi(u32 x, u32 fb, bool u)
{
	const f64 v = trunc(ldexp(e_get(x), (int)fb)), lo = u ? 0 : -0x1p31, hi = u ? 0x1p32 - 1 : 0x1p31 - 1;
	if (v != v)
		return 0;
	return u ? (u32)(v < lo ? lo : v > hi ? hi
	                                      : v)
	         : (u32)(s32)(v < lo ? lo : v > hi ? hi
	                                           : v);
}

//---- one element , of n bits
static u64 e_el(const e_v& v, u32 n, u32 i)
{
	return n == 8 ? v.b[i] : n == 16   ? v.h[i]
	                         : n == 32 ? v.w[i]
	                                   : v.d[i];
}
static void e_set(e_v& v, u32 n, u32 i, u64 x)
{
	if (n == 8)
		v.b[i] = (u8)x;
	else if (n == 16)
		v.h[i] = (u16)x;
	else if (n == 32)
		v.w[i] = (u32)x;
	else
		v.d[i] = x;
}
static s64 e_sx(u64 x, u32 n)
{
	return (s64)(x << (64 - n)) >> (64 - n);
}
static s64 e_ext(u64 x, u32 n, bool u)
{
	return u ? (s64)x : e_sx(x, n);
}
//held to n bits
static u64 e_sat(s64 x, u32 n, bool u)
{
	const s64 hi = u ? (1ll << n) - 1 : (1ll << (n - 1)) - 1, lo = u ? 0 : -(1ll << (n - 1));
	return (u64)(x < lo ? lo : x > hi ? hi
	                                  : x);
}
//x by k to the left , or to the right
static u64 e_shift(u64 x, s32 k, u32 n, bool u)
{
	if (k >= (s32)n)
		return 0;
	if (k >= 0)
		return x << k;
	k = -k > 63 ? 63 : -k;
	return u ? (k >= (s32)n ? 0 : x >> k) : (u64)(e_sx(x, n) >> k);
}

struct e_st
{
	const nfn* f;
	const u8* const* s;
	const u8* k;
	const xk_out* o;
	u64 base;
	u32 rnd;//the round
	e_v (*v)[2];
	e_r* r;
	e_v slot[XV_SLOTS];
	u32 junk;
	char* err;
	u32 cap;
};
//registers' halves and lanes nobody wrote : never the same
static u32 e_junk(e_st& t)
{
	t.junk = t.junk * 1664525 + 1013904223;
	return t.junk ^ t.junk >> 15;
}
static bool e_err(e_st& t, u32 id, const char* w)
{
	snprintf(t.err, t.cap, "%%%u %s : %s", id, op_name(t.f->n[id].op), w);
	return false;
}
//operand o , a half of it in the low one ; a lane : all of them it
static e_v e_arg(const e_st& t, opnd o, u32 el)
{
	if (!o)
		return {};
	e_v x = t.v[val_id(o)][val_res(o)];
	const u32 s = val_sel(o);
	if (s == XS_HI)
		x.d[0] = x.d[1];
	else if (s >= XS_LANE)
	{
		const u64 l = e_el(x, el, s - XS_LANE);
		for (u32 i = 0; i < 128 / el; i++)
			e_set(x, el, i, l);
	}
	return x;
}

static u32 e_flt(u32 op, u32 a, u32 b, u32 c)
{
	switch (op)
	{
	case OP_a32_vadd:
		return e_add(a, b);
	case OP_a32_vsub:
		return e_put(e_get(a) - e_get(b));
	case OP_a32_vmul:
		return e_mul(a, b);
	case OP_a32_vmla:
		return e_add(a, e_mul(b, c));
	case OP_a32_vneg:
		return a ^ 0x80000000;
	case OP_a32_vabs:
		return a & 0x7FFFFFFF;
	case OP_a32_vmin:
		return e_minmax(a, b, false);
	case OP_a32_vmax:
		return e_minmax(a, b, true);
	case OP_a32_vrecpe:
		return e_rcpe(a);
	case OP_a32_vrecps:
		return e_step(a, b, false);
	case OP_a32_vrsqrte:
		return e_rsqe(a);
	}
	return e_step(a, b, true);
}
//an element of rows that do each on its own , n bits
static u64 e_int(u32 op, u64 a, u64 b, u64 c, u32 n, u32 x)
{
	const bool u = x & XVA_U;
	const u32 k = x & 0xFF;
	switch (op)
	{
	case OP_a32_vadd:
		return a + b;
	case OP_a32_vsub:
		return a - b;
	case OP_a32_vmul:
		return a * b;
	case OP_a32_vmla:
		return a + b * c;
	case OP_a32_vneg:
		return 0 - a;
	case OP_a32_vabs:
		return e_sx(a, n) < 0 ? 0 - a : a;
	case OP_a32_vmin:
		return e_ext(a, n, u) < e_ext(b, n, u) ? a : b;
	case OP_a32_vmax:
		return e_ext(a, n, u) > e_ext(b, n, u) ? a : b;
	case OP_a32_vshl:
		return a << k;
	case OP_a32_vshr:
		return e_shift(a, -(s32)k, n, u);
	case OP_a32_vsra:
		return a + e_shift(b, -(s32)k, n, u);
	case OP_a32_vsli:
		return (a & ((1ull << k) - 1)) | b << k;
	case OP_a32_vshlv:
		return e_shift(a, (s8)b, n, u);
	}
	//vqadd
	return e_sat(e_ext(a, n, u) + e_ext(b, n, u), n, u);
}

//one node , false : what it is isn't known
static bool e_vec(e_st& t, u32 id, const irn& n, u32 x)
{
	const u32 el = xv_el(n.ty), sz = xv_size(n.ty), ne = el ? sz * 8 / el : 0, op = n.op;
	const e_v a = okind(n.a[0]) == K_VAL && op != OP_a32_vstl ? e_arg(t, n.a[0], el ? el : 8) : e_v{};
	const e_v b = okind(n.a[1]) == K_VAL ? e_arg(t, n.a[1], el ? el : 8) : e_v{}, c = okind(n.a[2]) == K_VAL ? e_arg(t, n.a[2], el ? el : 8) : e_v{};
	e_v o = {}, o2 = {};
	switch (op)
	{
	case OP_a32_vadd:
	case OP_a32_vsub:
	case OP_a32_vmul:
	case OP_a32_vmla:
	case OP_a32_vneg:
	case OP_a32_vabs:
	case OP_a32_vmin:
	case OP_a32_vmax:
	case OP_a32_vrecpe:
	case OP_a32_vrecps:
	case OP_a32_vrsqrte:
	case OP_a32_vrsqrts:
		if (xv_flt(n.ty))
		{
			for (u32 i = 0; i < ne; i++)
				o.w[i] = e_flt(op, a.w[i], b.w[i], c.w[i]);
			break;
		}
		__attribute__((fallthrough));
	case OP_a32_vshl:
	case OP_a32_vshr:
	case OP_a32_vsra:
	case OP_a32_vsli:
	case OP_a32_vshlv:
	case OP_a32_vqadd:
		for (u32 i = 0; i < ne; i++)
			e_set(o, el, i, e_int(op, e_el(a, el, i), e_el(b, el, i), e_el(c, el, i), el, x));
		break;
	case OP_a32_vcvtf:
		for (u32 i = 0; i < ne; i++)
			o.w[i] = e_put(ldexp((f64)(f32)(x & XVA_U ? (f64)a.w[i] : (f64)(s32)a.w[i]), -(int)(x & 0xFF)));
		break;
	case OP_a32_vcvti:
		for (u32 i = 0; i < ne; i++)
			o.w[i] = e_toi(a.w[i], x & 0xFF, x & XVA_U);
		break;
	case OP_a32_vcmp:
	case OP_a32_vcmpz:
	case OP_a32_vcabs:
		for (u32 i = 0; i < ne; i++)
		{
			f64 p = e_get(a.w[i]), q = op == OP_a32_vcmpz ? 0 : e_get(b.w[i]);
			if (op == OP_a32_vcabs)
				p = fabs(p), q = fabs(q);
			o.w[i] = e_cmp(p, q, x) ? ~0u : 0;
		}
		break;
	case OP_a32_vand:
	case OP_a32_vorr:
	case OP_a32_veor:
	case OP_a32_vbic:
	case OP_a32_vmvn:
	case OP_a32_vbsl:
	case OP_a32_vorri:
	case OP_a32_vbici:
	case OP_a32_vimm:
	case OP_a32_vmov:
		for (u32 i = 0; i < 4; i++)
		{
			const u32 p = a.w[i], q = b.w[i];
			o.w[i] = op == OP_a32_vand ? p & q : op == OP_a32_vorr               ? p | q
			                                     : op == OP_a32_veor             ? p ^ q
			                                       : op == OP_a32_vbic           ? p & ~q
			                                         : op == OP_a32_vmvn         ? ~p
			                                           : op == OP_a32_vbsl       ? (p & q) | (~p & c.w[i])
			                                             : op == OP_a32_vorri    ? p | x
			                                               : op == OP_a32_vbici  ? p & ~x
			                                                 : op == OP_a32_vimm ? x
			                                                                     : p;
		}
		break;
	case OP_a32_vdup:
		o = a;
		break;
	case OP_a32_vdupr:
		for (u32 i = 0; i < ne; i++)
			e_set(o, el, i, t.r[val_id(n.a[0])].v);
		break;
	case OP_a32_vins:
		o = a;
		if (!n.a[0])
			o.d[!x] = (u64)e_junk(t) << 32 | e_junk(t);
		o.d[x & 1] = b.d[0];
		break;
	case OP_a32_vmovn:
	case OP_a32_vshrn:
	case OP_a32_vqmovn:
		for (u32 i = 0; i < ne; i++)
		{
			const u64 p = e_el(a, el * 2, i);
			e_set(o, el, i, op != OP_a32_vqmovn ? p >> (op == OP_a32_vshrn ? x : 0) : e_sat(e_ext(p, el * 2, x == XVA_U), el, x != 0));
		}
		break;
	case OP_a32_vmovl:
	case OP_a32_vmull:
	case OP_a32_vaddw:
		for (u32 i = 0; i < ne; i++)
		{
			const u32 h = el / 2;
			const s64 p = e_ext(e_el(a, h, i), h, x), q = e_ext(e_el(b, h, i), h, x);
			e_set(o, el, i, op == OP_a32_vmovl ? (u64)p : op == OP_a32_vmull ? (u64)(p * q)
			                                                                 : e_el(a, el, i) + (u64)q);
		}
		break;
	case OP_a32_vtrn:
		for (u32 i = 0; i < ne; i += 2)
		{
			e_set(o, el, i, e_el(a, el, i));
			e_set(o, el, i + 1, e_el(b, el, i));
			e_set(o2, el, i, e_el(a, el, i + 1));
			e_set(o2, el, i + 1, e_el(b, el, i + 1));
		}
		break;
	case OP_a32_vzip:
		for (u32 i = 0; i < ne * 2; i++)
			e_set(i < ne ? o : o2, el, i % ne, e_el(i & 1 ? b : a, el, i / 2));
		break;
	case OP_a32_vuzp:
		for (u32 i = 0; i < ne * 2; i++)
			e_set(i & 1 ? o2 : o, el, i / 2, e_el(i < ne ? a : b, el, i % ne));
		break;
	case OP_a32_vswp:
		o = a;
		o2 = b;
		o.d[1] = b.d[0];
		o2.d[0] = a.d[1];
		break;
	case OP_a32_vrev: {
		const u32 g = x / el;
		for (u32 i = 0; i < ne; i++)
			e_set(o, el, i, e_el(a, el, i / g * g + g - 1 - i % g));
		break;
	}
	case OP_a32_vspl:
		//(a half : the whole slot isn't its)
		t.slot[x] = a;
		return true;
	case OP_a32_vfil:
		o = t.slot[x];
		break;
	default:
		return false;
	}
	if (sz == 8)
	{
		//(a d's other half is another register)
		o.d[1] = (u64)e_junk(t) << 32 | e_junk(t);
		o2.d[1] = ~o.d[1];
	}
	t.v[id][0] = o;
	t.v[id][1] = o2;
	return true;
}

//loads , stores , core registers . 0 : not one , -1 : an error was said
static s32 e_mem(e_st& t, u32 id, const irn& n, u32 x)
{
	const u32 el = xv_el(n.ty), sz = xv_size(n.ty), op = n.op;
	auto ptr = [&](u32 k) { return t.r[val_id(n.a[k])]; };
	auto at = [&](u32 k) { return (u8*)(uintptr_t)(ptr(k).v + (u64)(s64)xvm_ofs(x)); };
	e_v& o = t.v[id][0];
	e_r& r = t.r[id];
	//(nothing but xld reads s)
	for (u32 k = 0; k < 2; k++)
		if (op != OP_a32_xld && okind(n.a[k]) == K_VAL && t.f->n[val_id(n.a[k])].ty == T_PTR && ptr(k).s)
			return e_err(t, id, "s isn't bytes"), -1;
	switch (op)
	{
	case OP_a32_xarg: {
		const u64 g = (u64)((s64)xvm_ofs(x) * t.rnd);
		const xk_out* q = t.o;
		r = { 0, false };
		switch (xvm_x(x))
		{
		case XK_AS:
			r = { g, true };
			break;
		case XK_AO:
			r.v = (uintptr_t)q->o + g;
			break;
		case XK_AP:
			r.v = (uintptr_t)q->p + g;
			break;
		case XK_AXY:
			r.v = (uintptr_t)q->xy + g;
			break;
		case XK_AINS:
			r.v = (uintptr_t)q->ins + g;
			break;
		default:
			return e_err(t, id, "no such argument"), -1;
		}
		return 1;
	}
	case OP_a32_xld:
		if (ptr(0).s)
		{
			if (n.ty != T_PTR)
				return e_err(t, id, "a pointer isn't an int"), -1;
			r = { (uintptr_t)t.s[(s64)(ptr(0).v + (u64)(s64)xvm_ofs(x)) / 4], false };
			return 1;
		}
		__attribute__((fallthrough));
	case OP_a32_xldc: {
		u32 w;
		memcpy(&w, op == OP_a32_xld ? at(0) : t.k + x, 4);
		r = { n.ty == T_PTR ? w + t.base : w, false };
		return 1;
	}
	case OP_a32_xldb:
		r = { *at(0), false };
		return 1;
	case OP_a32_xldh: {
		u16 w;
		memcpy(&w, at(0), 2);
		r = { w, false };
		return 1;
	}
	case OP_a32_xst: {
		const u32 w = (u32)ptr(0).v;
		memcpy(at(1), &w, 4);
		return 1;
	}
	case OP_a32_xrev:
		r = { __builtin_bswap32((u32)ptr(0).v), false };
		return 1;
	case OP_a32_xand:
		r = { ptr(0).v & x, false };
		return 1;
	case OP_a32_xadd:
		r = { ptr(0).v + (u64)(s64)(s32)((u32)ptr(1).v << x), false };
		return 1;
	case OP_a32_xmla:
		r = { ptr(0).v + (u64)(s64)(s32)((u32)ptr(1).v * (u32)ptr(2).v), false };
		return 1;
	case OP_a32_xpld:
		return 1;
	case OP_a32_vldc:
		o.d[1] = (u64)e_junk(t) << 32 | e_junk(t);
		memcpy(&o, t.k + xvm_ofs(x), sz);
		return 1;
	case OP_a32_vld1:
		o.d[1] = (u64)e_junk(t) << 32 | e_junk(t);
		memcpy(&o, at(0), sz);
		return 1;
	case OP_a32_vldh:
	case OP_a32_vldl: {
		for (u32 i = 0; i < 4; i++)
			o.w[i] = e_junk(t);
		if (n.a[0])
			o = e_arg(t, n.a[0], el);
		const u32 b = op == OP_a32_vldh ? 8 : el / 8;
		memcpy(o.b + xvm_x(x) * b, at(1), b);
		return 1;
	}
	case OP_a32_vlda:
		for (u32 i = 0; i < 128 / el; i++)
			memcpy(o.b + i * el / 8, at(0), el / 8);
		return 1;
	case OP_a32_vst1: {
		const e_v v = e_arg(t, n.a[0], 8);
		const u32 w = val_sel(n.a[0]) ? 8 : xv_size(res_ty(t.f->n[val_id(n.a[0])], val_res(n.a[0])));
		memcpy(at(1), &v, w);
		return 1;
	}
	case OP_a32_vstl: {
		const u32 l = pool_idx(n.a[0]), b = el / 8;
		for (u32 i = 0; i < list_len(*t.f, l); i++)
			memcpy(at(1) + i * b, e_arg(t, list_at(*t.f, l, i), el).b + xvm_x(x) * b, b);
		return 1;
	}
	}
	return 0;
}

bool xk_eval(const nfn& f, const u8* const* s, s32 n, const void* k, const xk_out* o, u64 base, char* err, u32 errcap)
{
	static __thread e_v v[4096][2];
	static __thread e_r r[4096];
	if (f.nn > 4096)
	{
		snprintf(err, errcap, "%u nodes", f.nn);
		return false;
	}
	e_st t = { &f, s, (const u8*)k, o, base, 0, v, r, {}, 0x1234567, err, errcap };
	for (; (s32)(t.rnd * 4) < n; t.rnd++)
		for (u32 i = 0; i < f.nseq; i++)
		{
			const u32 id = f.seq[i];
			const s32 m = is_xv(f.n[id].op) ? e_mem(t, id, f.n[id], f.aux[id]) : 0;
			if (m < 0)
				return false;
			if (!m && !(is_xv(f.n[id].op) && e_vec(t, id, f.n[id], f.aux[id])))
				return e_err(t, id, "isn't known here");
		}
	return true;
}
