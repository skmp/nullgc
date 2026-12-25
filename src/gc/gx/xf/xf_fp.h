#pragma once
#include "types.h"
#include "gc/gx/setup/rcp.h"

//the xf's float unit as measured on a wii (docs/hw/GX_RASTER.md) : 24 bit mantissas , nothing rounds to nearest
//  mul : the product cut toward 0
//  add : both operands cut toward 0 to 2 bits below the larger one's ulp , added , cut toward 0
//  rcp : setup/rcp.h , so rcp(1) = 1 - 2^-24
//the f64 ops below are exact (48 bit products , 27 bit sums) , the cuts are integer ops on the bits : no dependence on
//the host's rounding mode , fma contraction or x87 precision
//not measured , our choice : results under 2^-126 are 0 , over the f32 range inf , nans are 0x7FC00000 , rcp(0) = inf
//--xf-fast : the xf's own files do plain f32 math instead , rounded to nearest , not the hw's bits (a speed option : the
//rest , setup/ and the tests , always the hw's) . they are compiled twice (XF_FAST_TU 0 , and 1 by xf_fast.cpp) , so
//the choice costs nothing per operation
#ifndef XF_FAST_TU
#define XF_FAST_TU 0
#endif

static INLINE u64 xf_bits64(f64 v)
{
	u64 b;
	memcpy(&b, &v, 8);
	return b;
}
static INLINE f64 xf_f64(u64 b)
{
	f64 v;
	memcpy(&v, &b, 8);
	return v;
}
static INLINE u32 xf_bits(f32 v)
{
	u32 b;
	memcpy(&b, &v, 4);
	return b;
}
static INLINE f32 xf_f32(u32 b)
{
	f32 v;
	memcpy(&v, &b, 4);
	return v;
}

//v cut toward 0 to an f32
static INLINE f32 xf_cut(f64 v)
{
	if (XF_FAST_TU)
		return (f32)v;
	u64 b = xf_bits64(v);
	u32 s = (u32)(b >> 63) << 31, e = (u32)(b >> 52) & 0x7FF;
	if (e - 897 < 254)
		return xf_f32(s | ((u32)(b >> 29) - (896u << 23)));
	if (e < 897)
		return xf_f32(s);
	return xf_f32(v != v ? 0x7FC00000 : s | 0x7F800000);
}

static INLINE f32 xf_mul(f32 a, f32 b)
{
	if (XF_FAST_TU)
		return a * b;
	return xf_cut((f64)a * (f64)b);
}

//b cut toward 0 to 2 bits below the ulp of a 24 bit float d powers of 2 above it
static INLINE f64 xf_align(f64 b, s32 d)
{
	if (d <= 2)
		return b;
	if (d > 25)
		return 0;
	return xf_f64(xf_bits64(b) & ~(((u64)1 << (27 + d)) - 1));
}

//a , b : 24 bit mantissas
static INLINE f32 xf_addd(f64 a, f64 b)
{
	if (XF_FAST_TU)
		return (f32)(a + b);
	s32 d = (s32)(xf_bits64(a) >> 52 & 0x7FF) - (s32)(xf_bits64(b) >> 52 & 0x7FF);
	return xf_cut(d >= 0 ? a + xf_align(b, d) : b + xf_align(a, -d));
}
static INLINE f32 xf_add(f32 a, f32 b)
{
	if (XF_FAST_TU)
		return a + b;
	return xf_addd(a, b);
}

static INLINE f32 xf_rcp(f32 w)
{
	if (XF_FAST_TU)
		return 1.0f / w;
	u32 b = xf_bits(w), s = b & 0x80000000, e = (b >> 23) & 0xFF, m = b & 0x7FFFFF;
	if (e == 0)
		return xf_f32(s | 0x7F800000);
	if (e == 255)
		return xf_f32(m ? 0x7FC00000 : s);
	if (e > 252)
		return xf_f32(s);
	return xf_f32(s | (253 - e) << 23 | (gx_rcp_xf((m | 0x800000) << 1) & 0x7FFFFF));
}
