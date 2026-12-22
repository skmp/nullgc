#pragma once
#include "types.h"
#include "xf_fp.h"
#include <math.h>

//the xf's second float unit , 12 bit mantissas (docs/hw/GX_RASTER.md , measured on a wii) : normal matrix , light
//direction , lighting , the dot product of emboss . the rules of xf_fp.h :
//  inputs are cut toward 0 to 12 bits (xl_cut)
//  mul : the product cut toward 0 ; 0 times anything is 0 , a nan counts as 0 . a product w/ an exponent field of 254 or
//    more (>= 2^127) is inf
//  add : both operands cut toward 0 to 2 bits below the larger one's ulp , added , cut toward 0 . a sum in [2^127 , 2^128)
//    stays a number
//  1/x , 1/sqrt(x) : plain tables by the top 11 mantissa bits (1/sqrt : + the exponent's low bit) , 12 bit results , no
//    newton step , never above the true value : 1 -> 4095/4096
//  1/x's exponent field is (253 - e) mod 256 , e x's field : x in [2^126 , 2^127) gives 0 , [2^127 , 2^128) m 2^128 past
//    the f32 range (a number , not inf) , inf gives 2^128 . so 1/x is an f64 , what it multiplies is cut back to f32
//the f32 ops below are exact (24 bit products , 15 bit sums) , the cuts are integer ops
//an exponent field of 0 (+-0 , what's left of a denormal after the cut) has no special case (measured r4 , a light's
//denominator and a light at the eye) : 1/+-0 = +-0x1.ffep126 (field 253 , the table at mantissa 0) , 1/sqrt(0) =
//0x1.6ap63 (field 190 , the odd exponent half) . a sum under 2^-126 is +0 (r4) . not measured , our choice : products
//under 2^-126 are 0 , their sign kept
extern const u32 xl_rcp_tab[256], xl_rsq_tab[256];//pieces of 8 / 16 entries , base << 6 | slope

static INLINE f32 xl_cut(f32 v)
{
	if (XF_FAST_TU)
		return v;
	u32 b = xf_bits(v);
	return xf_f32(b & 0x7F800000 ? b & 0xFFFFF000 : b & 0x80000000);
}
static INLINE f32 xl_mul(f32 a, f32 b)
{
	//0 * inf is the only nan that gets here (+ 0 : no -0)
	f32 p = a * b + 0.0f;
	if (XF_FAST_TU)
		return p == p ? p : 0;
	u32 x = xf_bits(p);
	if (p != p)
		return 0;
	if ((x >> 23 & 0xFF) >= 254)
		return xf_f32((x & 0x80000000) | 0x7F800000);
	return xl_cut(p);
}
static INLINE f32 xl_add(f32 a, f32 b)
{
	if (XF_FAST_TU)
		return a + b;
	u32 x = xf_bits(a), y = xf_bits(b);
	s32 d = (s32)(x >> 23 & 0xFF) - (s32)(y >> 23 & 0xFF);
	u32 h = d >= 0 ? x : y, l = d >= 0 ? y : x;
	d = d >= 0 ? d : -d;
	f32 r = xf_f32(h) + xf_f32(d > 13 ? 0 : l & ~0u << (10 + d));
	//a sum under 2^-126 is +0 , its sign dropped (measured r4 : a light denominator cancelling to a denormal)
	return xf_bits(r) & 0x7F800000 ? xl_cut(r) : 0;
}
//f64 : the 2^128 ones
static INLINE f64 xl_rcp(f32 x)
{
	if (XF_FAST_TU)
		return x != 0 ? 1.0 / x : (x < 0 || 1 / x < 0 ? -0x1.ffep126 : 0x1.ffep126);
	u32 b = xf_bits(x), e = b >> 23 & 0xFF, t = xl_rcp_tab[b >> 15 & 0xFF];
	u64 s = (u64)(b >> 31) << 63;
	if (e == 253)
		return xf_f64(s);
	//inf : 2^128 , not the table's (fitted , see GX_PIXEL)
	if (e == 255)
		return xf_f64(s | (u64)(1023 + 128) << 52);
	u64 m = ((t >> 6) - (t & 63) * (b >> 12 & 7)) >> 5 & 0x7FF;
	return xf_f64(s | (u64)(1023 - 127 + ((253 - e) & 0xFF)) << 52 | m << 41);
}
//a (12 bits) times b (an xl_rcp) , as xl_mul
static INLINE f32 xl_mulw(f32 a, f64 b)
{
	if (a == 0 || b == 0)
		return 0;
	f64 p = a * b;
	if (p != p)
		return 0;
	if (XF_FAST_TU)
		return (f32)p;
	if (p >= 0x1p127 || p <= -0x1p127)
		return xf_f32((p < 0 ? 0x80000000 : 0) | 0x7F800000);
	if (p < 0x1p-126 && p > -0x1p-126)
		return 0;
	return xl_cut((f32)p);
}
//of |x|
static INLINE f32 xl_rsq(f32 x)
{
	if (XF_FAST_TU)
		return x == 0 ? 0x1.6ap63f : x == (f32)INFINITY ? 0x1p-64f
		                                                : 1.0f / sqrtf(fabsf(x));
	u32 b = xf_bits(x) & 0x7FFFFFFF, e = b >> 23, o = ~e & 1, t = xl_rsq_tab[o << 7 | (b >> 16 & 0x7F)];
	if (e == 255)
		return 0x1p-64f;
	return xf_f32((u32)(189 - ((s32)(e - o) >> 1)) << 23 | (((t >> 6) - (t & 63) * (b >> 12 & 15)) >> 6 & 0x7FF) << 12);
}
//x x' + y y' first
static INLINE f32 xl_dot(const f32* a, const f32* b)
{
	return xl_add(xl_add(xl_mul(a[0], b[0]), xl_mul(a[1], b[1])), xl_mul(a[2], b[2]));
}
