#pragma once
//neon's intrinsics on a pc , for one test only (gx_vgen_test.cpp : today's vertex kernels , src/gc/gx/xf/xc*.h , as the reference) .
//only the ones these files use . floats are the pc's own w/ denormals off (np_begin) , not xk_eval.cpp's way : one of the two being
//wrong shows . on an arm the test runs them for real
#include "types.h"
#include <math.h>
#include <string.h>
#include <xmmintrin.h>

//denormals are 0 , in and out ; back to what it was
static INLINE u32 np_begin()
{
	const u32 c = _mm_getcsr();
	_mm_setcsr(c | 0x8040);
	return c;
}
static INLINE void np_end(u32 c)
{
	_mm_setcsr(c);
}

template<class T, u32 K>
struct np_v
{
	typedef T E;
	static const u32 N = K;
	T v[K];
};
typedef np_v<f32, 2> float32x2_t;
typedef np_v<f32, 4> float32x4_t;
typedef np_v<s32, 2> int32x2_t;
typedef np_v<s32, 4> int32x4_t;
typedef np_v<u32, 2> uint32x2_t;
typedef np_v<u32, 4> uint32x4_t;
typedef np_v<s64, 1> int64x1_t;
typedef np_v<s64, 2> int64x2_t;
typedef np_v<s16, 4> int16x4_t;
typedef np_v<s16, 8> int16x8_t;
typedef np_v<u16, 4> uint16x4_t;
typedef np_v<u16, 8> uint16x8_t;
typedef np_v<s8, 8> int8x8_t;
typedef np_v<s8, 16> int8x16_t;
typedef np_v<u8, 8> uint8x8_t;
typedef np_v<u8, 16> uint8x16_t;
template<class V, u32 K>
struct np_x
{
	V val[K];
};
typedef np_x<float32x2_t, 2> float32x2x2_t;
typedef np_x<float32x4_t, 2> float32x4x2_t;
typedef np_x<int32x2_t, 2> int32x2x2_t;
typedef np_x<int32x4_t, 2> int32x4x2_t;
typedef np_x<int32x4_t, 3> int32x4x3_t;
typedef np_x<uint32x2_t, 2> uint32x2x2_t;
typedef np_x<uint32x4_t, 2> uint32x4x2_t;
typedef np_x<uint32x4_t, 3> uint32x4x3_t;
typedef np_x<uint32x4_t, 4> uint32x4x4_t;
typedef np_x<uint32x2_t, 4> uint32x2x4_t;
typedef np_x<uint16x4_t, 2> uint16x4x2_t;
typedef np_x<int16x8_t, 2> int16x8x2_t;
typedef np_x<uint16x8_t, 2> uint16x8x2_t;
typedef np_x<uint8x8_t, 2> uint8x8x2_t;
typedef np_x<uint8x8_t, 3> uint8x8x3_t;
typedef np_x<uint8x8_t, 4> uint8x8x4_t;

//---- one element
template<class T>
static INLINE T np_bits(f32 f)
{
	T x;
	memcpy(&x, &f, 4);
	return x;
}
static INLINE f32 np_f(u32 x)
{
	f32 f;
	memcpy(&f, &x, 4);
	return f;
}
//a denormal is 0
static INLINE u32 np_fl(f32 x)
{
	const u32 b = np_bits<u32>(x);
	return b & 0x7F800000 ? b : b & 0x80000000;
}
//neon's only nan
static INLINE f32 np_n(f32 x)
{
	return x == x ? x : np_f(0x7FC00000);
}
static INLINE f32 np_recpe(f32 x)
{
	const u32 b = np_bits<u32>(x), s = b & 0x80000000, e = b >> 23 & 255, m = b >> 15 & 255;
	if (e == 255)
		return b << 9 ? np_f(0x7FC00000) : np_f(s);
	if (!e)
		return np_f(s | 0x7F800000);
	if (e > 252)
		return np_f(s);
	//512 / (256 + m + 1/2) to 1/256s
	const u32 d = 2 * (256 + m) + 1, r = ((1u << 19) / d + 1) >> 1;
	return np_f(s | (253 - e) << 23 | (r & 255) << 15);
}
static INLINE f32 np_rsqrte(f32 x)
{
	const u32 b = np_bits<u32>(x), e = b >> 23 & 255;
	if (!e)
		return np_f((b & 0x80000000) | 0x7F800000);
	if (b >> 31 || (e == 255 && b << 9))
		return np_f(0x7FC00000);
	if (e == 255)
		return 0;
	//.25 .. 1 in 1/1024s , cut to 7 bits and a half of the last : the most 256ths whose lower half still fits
	const u32 q = (128 + (b >> 16 & 127)) * 2 + 1, a = e & 1 ? q : q * 2;
	u32 r = 256;
	while ((u64)a * (r * 2 + 1) * (r * 2 + 1) <= 1u << 28)
		r++;
	return np_f(((380 - e) / 2) << 23 | (r & 255) << 15);
}
template<class T>
static INLINE T np_sat(s64 x)
{
	const s64 lo = (T)-1 < (T)0 ? -(1ll << (sizeof(T) * 8 - 1)) : 0, hi = (T)-1 < (T)0 ? (1ll << (sizeof(T) * 8 - 1)) - 1 : (1ll << (sizeof(T) * 8)) - 1;
	return (T)(x < lo ? lo : x > hi ? hi
	                                : x);
}

//---- all of them
template<class V, class A, class F>
static INLINE V np_1(const A& a, F f)
{
	V r;
	for (u32 i = 0; i < V::N; i++)
		r.v[i] = (typename V::E)f(a.v[i]);
	return r;
}
template<class V, class A, class B, class F>
static INLINE V np_2(const A& a, const B& b, F f)
{
	V r;
	for (u32 i = 0; i < V::N; i++)
		r.v[i] = (typename V::E)f(a.v[i], b.v[i]);
	return r;
}
template<class V>
static INLINE V np_dup(typename V::E x)
{
	V r;
	for (u32 i = 0; i < V::N; i++)
		r.v[i] = x;
	return r;
}
template<class V>
static INLINE V np_ld(const void* p)
{
	V r;
	memcpy(&r, p, sizeof(r));
	return r;
}
template<class V, class A>
static INLINE V np_cast(const A& a)
{
	static_assert(sizeof(V) == sizeof(A), "");
	return np_ld<V>(&a);
}
template<class V, class H>
static INLINE V np_comb(const H& a, const H& b)
{
	V r;
	memcpy(&r, &a, 8);
	memcpy((u8*)&r + 8, &b, 8);
	return r;
}
template<class H, class V>
static INLINE H np_half(const V& a, u32 h)
{
	return np_ld<H>((const u8*)&a + h * 8);
}

#define NP2(n, V, R, x) \
	static INLINE R n(V a_, V b_) { return np_2<R>(a_, b_, [](V::E a, V::E b) { return x; }); }
#define NP1(n, V, R, x) \
	static INLINE R n(V a_) { return np_1<R>(a_, [](V::E a) { return x; }); }
#define NPN(nm, V, R, x) \
	static INLINE R nm(V a_, int n_) { return np_1<R>(a_, [n_](V::E a) { const int n = n_; return x; }); }
//f32s , 2 and 4
#define NPF2(n, x) NP2(n##_f32, float32x2_t, float32x2_t, x) NP2(n##q_f32, float32x4_t, float32x4_t, x)
#define NPFC(n, x) NP2(n##_f32, float32x2_t, uint32x2_t, x ? ~0u : 0) NP2(n##q_f32, float32x4_t, uint32x4_t, x ? ~0u : 0)
NPF2(vadd, np_n(a + b))
NPF2(vsub, np_n(a - b))
NPF2(vmul, np_n(a* b))
NPF2(vmax, a != a || b != b ? np_f(0x7FC00000) : np_f(a > b ? np_fl(a) : b > a ? np_fl(b)
                                                                               : np_fl(a) & np_fl(b)))
NPF2(vmin, a != a || b != b ? np_f(0x7FC00000) : np_f(a < b ? np_fl(a) : b < a ? np_fl(b)
                                                                               : np_fl(a) | np_fl(b)))
NPF2(vrecps, (fabsf(a) == INFINITY && b == 0) || (fabsf(b) == INFINITY && a == 0) ? 2.0f : np_n(2.0f - a * b))
NPF2(vrsqrts, (fabsf(a) == INFINITY && b == 0) || (fabsf(b) == INFINITY && a == 0) ? 1.5f : np_n((3.0f - a * b) / 2))
NPFC(vceq, (a == b))
NPFC(vcge, (a >= b))
NPFC(vcgt, (a > b))
NPFC(vcle, (a <= b))
NPFC(vclt, (a < b))
NPFC(vcage, (fabsf(a) >= fabsf(b)))
NP1(vabsq_f32, float32x4_t, float32x4_t, np_f(np_bits<u32>(a) & 0x7FFFFFFF))
NP1(vnegq_f32, float32x4_t, float32x4_t, np_f(np_bits<u32>(a) ^ 0x80000000))
NP1(vrecpeq_f32, float32x4_t, float32x4_t, np_recpe(a))
NP1(vrsqrteq_f32, float32x4_t, float32x4_t, np_rsqrte(a))
NP1(vcvtq_f32_s32, int32x4_t, float32x4_t, (f32)a)
NP1(vcvtq_f32_u32, uint32x4_t, float32x4_t, (f32)a)
NP1(vcvtq_s32_f32, float32x4_t, int32x4_t, a != a ? 0 : a >= 2147483648.0f   ? 0x7FFFFFFF
                                                        : a < -2147483648.0f ? (s32)0x80000000
                                                                             : (s32)a)
static INLINE float32x4_t vmlaq_f32(float32x4_t a, float32x4_t b, float32x4_t c)
{
	return vaddq_f32(a, vmulq_f32(b, c));
}
static INLINE float32x4_t vmulq_n_f32(float32x4_t a, f32 b)
{
	return vmulq_f32(a, np_dup<float32x4_t>(b));
}
static INLINE float32x4_t vmlaq_n_f32(float32x4_t a, float32x4_t b, f32 c)
{
	return vmlaq_f32(a, b, np_dup<float32x4_t>(c));
}
static INLINE float32x4_t vmulq_lane_f32(float32x4_t a, float32x2_t b, int l)
{
	return vmulq_n_f32(a, b.v[l]);
}
static INLINE float32x4_t vmlaq_lane_f32(float32x4_t a, float32x4_t b, float32x2_t c, int l)
{
	return vmlaq_n_f32(a, b, c.v[l]);
}

//ints
#define NPI(E, D, Q, nm)                                                                     \
	NP2(vadd_##nm, D, D, a + b)                                                          \
	NP2(vaddq_##nm, Q, Q, a + b)                                                         \
	NP2(vsub_##nm, D, D, a - b)                                                          \
	NP2(vsubq_##nm, Q, Q, a - b)                                                         \
	NP2(vmul_##nm, D, D, (u32)a* (u32)b)                                                 \
	NP2(vmulq_##nm, Q, Q, (u32)a* (u32)b)                                                \
	NP2(vand_##nm, D, D, a & b)                                                          \
	NP2(vandq_##nm, Q, Q, a & b)                                                         \
	NP2(vorr_##nm, D, D, a | b)                                                          \
	NP2(vorrq_##nm, Q, Q, a | b)                                                         \
	NP2(veor_##nm, D, D, a ^ b)                                                          \
	NP2(veorq_##nm, Q, Q, a ^ b)                                                         \
	NP2(vbic_##nm, D, D, a & ~b)                                                         \
	NP2(vbicq_##nm, Q, Q, a & ~b)                                                        \
	NP1(vmvnq_##nm, Q, Q, ~a)                                                            \
	NP2(vmin_##nm, D, D, a < b ? a : b)                                                  \
	NP2(vminq_##nm, Q, Q, a < b ? a : b)                                                 \
	NP2(vmax_##nm, D, D, a > b ? a : b)                                                  \
	NP2(vmaxq_##nm, Q, Q, a > b ? a : b)                                                 \
	NP2(vqadd_##nm, D, D, np_sat<E>((s64)a + (s64)b))                                    \
	NP2(vqaddq_##nm, Q, Q, np_sat<E>((s64)a + (s64)b))                                   \
	NPN(vshl_n_##nm, D, D, (u64)a << n)                                                  \
	NPN(vshlq_n_##nm, Q, Q, (u64)a << n)                                                 \
	NPN(vshr_n_##nm, D, D, (s64)a >> n)                                                  \
	NPN(vshrq_n_##nm, Q, Q, (s64)a >> n)                                                 \
	static INLINE D vsli_n_##nm(D a_, D b_, int n)                                       \
	{                                                                                   \
		return np_2<D>(a_, b_, [n](E a, E b) { return ((u64)a & ((1ull << n) - 1)) | (u64)b << n; }); \
	}                                                                                   \
	static INLINE Q vsliq_n_##nm(Q a_, Q b_, int n)                                      \
	{                                                                                   \
		return np_2<Q>(a_, b_, [n](E a, E b) { return ((u64)a & ((1ull << n) - 1)) | (u64)b << n; }); \
	}                                                                                   \
	static INLINE Q vsraq_n_##nm(Q a_, Q b_, int n)                                      \
	{                                                                                   \
		return np_2<Q>(a_, b_, [n](E a, E b) { return a + (E)((s64)b >> n); });     \
	}
NPI(s32, int32x2_t, int32x4_t, s32)
NPI(u32, uint32x2_t, uint32x4_t, u32)
NPI(s16, int16x4_t, int16x8_t, s16)
NPI(u16, uint16x4_t, uint16x8_t, u16)
NPI(s8, int8x8_t, int8x16_t, s8)
NPI(u8, uint8x8_t, uint8x16_t, u8)
#define NPC(D, Q, UD, UQ, n)                              \
	NP2(vceq_##n, D, UD, a == b ? -1 : 0)             \
	NP2(vceqq_##n, Q, UQ, a == b ? -1 : 0)            \
	NP2(vcgt_##n, D, UD, a > b ? -1 : 0)              \
	NP2(vcgtq_##n, Q, UQ, a > b ? -1 : 0)             \
	NP2(vclt_##n, D, UD, a < b ? -1 : 0)              \
	NP2(vcltq_##n, Q, UQ, a < b ? -1 : 0)             \
	NP2(vtstq_##n, Q, UQ, a & b ? -1 : 0)
NPC(int32x2_t, int32x4_t, uint32x2_t, uint32x4_t, s32)
NPC(uint32x2_t, uint32x4_t, uint32x2_t, uint32x4_t, u32)
NPC(int16x4_t, int16x8_t, uint16x4_t, uint16x8_t, s16)
NP2(vceq_u8, uint8x8_t, uint8x8_t, a == b ? -1 : 0)
NP2(vcge_u8, uint8x8_t, uint8x8_t, a >= b ? -1 : 0)
NP2(vtst_u8, uint8x8_t, uint8x8_t, a& b ? -1 : 0)
NP2(vorn_u8, uint8x8_t, uint8x8_t, a | ~b)
NP2(vornq_u8, uint8x16_t, uint8x16_t, a | ~b)
NP2(vceqq_u8, uint8x16_t, uint8x16_t, a == b ? -1 : 0)
NP2(vcgeq_u8, uint8x16_t, uint8x16_t, a >= b ? -1 : 0)
NP2(vtstq_u16, uint16x8_t, uint16x8_t, a& b ? -1 : 0)
NP1(vclz_s32, int32x2_t, int32x2_t, a ? __builtin_clz((u32)a) : 32)
static INLINE s32 np_shl(s32 a, s32 b)
{
	b = (s8)b;
	return b > 31 ? 0 : b >= 0 ? (s32)((u32)a << b)
	                           : a >> (b < -31 ? 31 : -b);
}
NP2(vshl_s32, int32x2_t, int32x2_t, np_shl(a, b))
NP2(vshlq_s32, int32x4_t, int32x4_t, np_shl(a, b))
template<class V, class M>
static INLINE V np_bsl(const M& m, const V& a, const V& b)
{
	u8 r[sizeof(V)];
	const u8 *x = (const u8*)&m, *p = (const u8*)&a, *q = (const u8*)&b;
	for (u32 i = 0; i < sizeof(V); i++)
		r[i] = (x[i] & p[i]) | (~x[i] & q[i]);
	return np_ld<V>(r);
}
#define vbslq_f32 np_bsl
#define vbslq_s32 np_bsl
#define vbslq_u32 np_bsl
#define vbslq_u16 np_bsl
#define vbsl_s32 np_bsl

//other sizes
NP1(vmovl_s16, int16x4_t, int32x4_t, a)
NP1(vmovl_u16, uint16x4_t, uint32x4_t, a)
NP1(vmovl_u8, uint8x8_t, uint16x8_t, a)
NP1(vmovn_u16, uint16x8_t, uint8x8_t, a)
NP1(vmovn_u32, uint32x4_t, uint16x4_t, a)
NP1(vqmovn_s32, int32x4_t, int16x4_t, np_sat<s16>(a))
NPN(vshrn_n_u16, uint16x8_t, uint8x8_t, a >> n)
NPN(vshrn_n_s16, int16x8_t, int8x8_t, a >> n)
NP2(vmull_u8, uint8x8_t, uint16x8_t, (u32)a* b)
NP2(vmull_s16, int16x4_t, int32x4_t, (s32)a* b)
static INLINE int32x4_t vmlsl_s16(int32x4_t a, int16x4_t b, int16x4_t c)
{
	return vsubq_s32(a, vmull_s16(b, c));
}
static INLINE int16x8_t vqdmulhq_lane_s16(int16x8_t a, int16x4_t b, int l)
{
	const s32 k = b.v[l];
	return np_1<int16x8_t>(a, [k](s16 x) { return np_sat<s16>((s64)x * k * 2 >> 16); });
}
static INLINE uint16x4_t vpaddl_u8(uint8x8_t a)
{
	uint16x4_t r;
	for (u32 i = 0; i < 4; i++)
		r.v[i] = (u16)(a.v[i * 2] + a.v[i * 2 + 1]);
	return r;
}
static INLINE uint16x4_t vpadd_u16(uint16x4_t a, uint16x4_t b)
{
	uint16x4_t r;
	for (u32 i = 0; i < 2; i++)
		r.v[i] = (u16)(a.v[i * 2] + a.v[i * 2 + 1]), r.v[2 + i] = (u16)(b.v[i * 2] + b.v[i * 2 + 1]);
	return r;
}
static INLINE uint32x4_t vmull_n_u16(uint16x4_t a, u16 b)
{
	return np_1<uint32x4_t>(a, [b](u16 x) { return (u32)x * b; });
}
static INLINE uint16x8_t vaddw_u8(uint16x8_t a, uint8x8_t b)
{
	return np_2<uint16x8_t>(a, b, [](u16 x, u8 y) { return x + y; });
}
static INLINE int16x4_t vqdmulh_n_s16(int16x4_t a, s16 b)
{
	return np_1<int16x4_t>(a, [b](s16 x) { return np_sat<s16>(((s64)x * b * 2) >> 16); });
}
static INLINE int16x8_t vqdmulhq_n_s16(int16x8_t a, s16 b)
{
	return np_1<int16x8_t>(a, [b](s16 x) { return np_sat<s16>(((s64)x * b * 2) >> 16); });
}
static INLINE int32x4_t vpaddlq_s16(int16x8_t a)
{
	int32x4_t r;
	for (u32 i = 0; i < 4; i++)
		r.v[i] = a.v[i * 2] + a.v[i * 2 + 1];
	return r;
}

//lanes , halves , the same bits
#define NPD(E, D, Q, n)                                                                      \
	static INLINE D vdup_n_##n(E x) { return np_dup<D>(x); }                             \
	static INLINE Q vdupq_n_##n(E x) { return np_dup<Q>(x); }                            \
	static INLINE D vdup_lane_##n(D a, int l) { return np_dup<D>(a.v[l]); }              \
	static INLINE Q vdupq_lane_##n(D a, int l) { return np_dup<Q>(a.v[l]); }             \
	static INLINE D vget_low_##n(Q a) { return np_half<D>(a, 0); }                       \
	static INLINE D vget_high_##n(Q a) { return np_half<D>(a, 1); }                      \
	static INLINE Q vcombine_##n(D a, D b) { return np_comb<Q>(a, b); }                  \
	static INLINE D vset_lane_##n(E x, D a, int l) { return a.v[l] = x, a; }             \
	static INLINE Q vsetq_lane_##n(E x, Q a, int l) { return a.v[l] = x, a; }            \
	static INLINE D vld1_##n(const E* p) { return np_ld<D>(p); }                         \
	static INLINE Q vld1q_##n(const E* p) { return np_ld<Q>(p); }                        \
	static INLINE D vld1_dup_##n(const E* p) { return np_dup<D>(np_get(p)); }            \
	static INLINE Q vld1q_dup_##n(const E* p) { return np_dup<Q>(np_get(p)); }           \
	static INLINE D vld1_lane_##n(const E* p, D a, int l) { return a.v[l] = np_get(p), a; } \
	static INLINE Q vld1q_lane_##n(const E* p, Q a, int l) { return a.v[l] = np_get(p), a; } \
	static INLINE void vst1_##n(E* p, D a) { memcpy((void*)p, &a, 8); }                  \
	static INLINE void vst1q_##n(E* p, Q a) { memcpy((void*)p, &a, 16); }                \
	static INLINE void vst1_lane_##n(E* p, D a, int l) { memcpy((void*)p, &a.v[l], sizeof(E)); } \
	static INLINE void vst1q_lane_##n(E* p, Q a, int l) { memcpy((void*)p, &a.v[l], sizeof(E)); }
template<class T>
static INLINE T np_get(const T* p)
{
	T x;
	memcpy(&x, (const void*)p, sizeof(T));
	return x;
}
NPD(f32, float32x2_t, float32x4_t, f32)
NPD(s32, int32x2_t, int32x4_t, s32)
NPD(u32, uint32x2_t, uint32x4_t, u32)
NPD(s16, int16x4_t, int16x8_t, s16)
NPD(u16, uint16x4_t, uint16x8_t, u16)
NPD(s8, int8x8_t, int8x16_t, s8)
NPD(u8, uint8x8_t, uint8x16_t, u8)
#define NPR(D, Q, n)                                                                 \
	template<class A>                                                            \
	static INLINE D vreinterpret_##n(const A& a) { return np_cast<D>(a); }       \
	template<class A>                                                            \
	static INLINE Q vreinterpretq_##n(const A& a) { return np_cast<Q>(a); }
NPR(float32x2_t, float32x4_t, f32)
NPR(int32x2_t, int32x4_t, s32)
NPR(uint32x2_t, uint32x4_t, u32)
NPR(int16x4_t, int16x8_t, s16)
NPR(uint16x4_t, uint16x8_t, u16)
NPR(int8x8_t, int8x16_t, s8)
NPR(uint8x8_t, uint8x16_t, u8)
#define vreinterpretq_f32_s32 vreinterpretq_f32
#define vreinterpretq_f32_u32 vreinterpretq_f32
#define vreinterpretq_s16_u16 vreinterpretq_s16
#define vreinterpretq_s16_u32 vreinterpretq_s16
#define vreinterpretq_s32_f32 vreinterpretq_s32
#define vreinterpretq_s32_u32 vreinterpretq_s32
#define vreinterpretq_s8_u8 vreinterpretq_s8
#define vreinterpretq_u16_s16 vreinterpretq_u16
#define vreinterpretq_u32_f32 vreinterpretq_u32
#define vreinterpretq_u32_s16 vreinterpretq_u32
#define vreinterpretq_u32_s32 vreinterpretq_u32
#define vreinterpretq_u32_u16 vreinterpretq_u32
#define vreinterpretq_u32_u8 vreinterpretq_u32
#define vreinterpretq_u8_s32 vreinterpretq_u8
#define vreinterpretq_u8_s8 vreinterpretq_u8
#define vreinterpretq_u8_u32 vreinterpretq_u8
#define vreinterpret_s16_u32 vreinterpret_s16
#define vreinterpret_s32_u32 vreinterpret_s32
#define vreinterpret_u16_u32 vreinterpret_u16
#define vreinterpret_u16_u8 vreinterpret_u16
#define vreinterpret_u32_f32 vreinterpret_u32
#define vreinterpret_u32_s32 vreinterpret_u32
#define vreinterpret_u32_u16 vreinterpret_u32
#define vreinterpret_u32_u8 vreinterpret_u32
#define vreinterpret_u8_u32 vreinterpret_u8

//in and out of order
template<class V>
static INLINE np_x<V, 2> np_trn(const V& a, const V& b)
{
	np_x<V, 2> r;
	for (u32 i = 0; i < V::N; i++)
		r.val[i & 1].v[i & ~1u] = a.v[i], r.val[i & 1].v[i | 1] = b.v[i];
	return r;
}
template<class V>
static INLINE np_x<V, 2> np_zip(const V& a, const V& b)
{
	np_x<V, 2> r;
	for (u32 i = 0; i < V::N; i++)
		r.val[i * 2 / V::N].v[i * 2 % V::N] = a.v[i], r.val[i * 2 / V::N].v[i * 2 % V::N + 1] = b.v[i];
	return r;
}
template<class V>
static INLINE np_x<V, 2> np_uzp(const V& a, const V& b)
{
	np_x<V, 2> r;
	for (u32 i = 0; i < V::N; i++)
		r.val[i & 1].v[i / 2] = a.v[i], r.val[i & 1].v[V::N / 2 + i / 2] = b.v[i];
	return r;
}
#define vtrnq_f32 np_trn
#define vtrn_u16 np_trn
#define vtrn_u32 np_trn
#define vzipq_f32 np_zip
#define vzipq_u32 np_zip
#define vzip_u32 np_zip
#define vzip_u8 np_zip
#define vuzpq_f32 np_uzp
#define vuzpq_s32 np_uzp
#define vuzp_u8 np_uzp
//the elements of each g the other way
template<class V>
static INLINE V np_rev(const V& a, u32 g)
{
	V r;
	for (u32 i = 0; i < V::N; i++)
		r.v[i] = a.v[i ^ (g - 1)];
	return r;
}
static INLINE uint8x16_t vrev32q_u8(uint8x16_t a)
{
	return np_rev(a, 4);
}
static INLINE int16x8_t vrev32q_s16(int16x8_t a)
{
	return np_rev(a, 2);
}
static INLINE uint8x8_t vtbl1_u8(uint8x8_t t, uint8x8_t i_)
{
	return np_1<uint8x8_t>(i_, [&t](u8 i) { return i < 8 ? t.v[i] : 0; });
}
static INLINE uint8x8_t vtbl2_u8(const uint8x8x2_t& t, uint8x8_t i_)
{
	return np_1<uint8x8_t>(i_, [&t](u8 i) { return i < 16 ? t.val[i / 8].v[i % 8] : 0; });
}
//neighbours , a's then b's
template<class F>
static INLINE uint8x8_t np_pair(uint8x8_t a, uint8x8_t b, F f)
{
	uint8x8_t r;
	for (u32 i = 0; i < 4; i++)
		r.v[i] = (u8)f(a.v[i * 2], a.v[i * 2 + 1]), r.v[4 + i] = (u8)f(b.v[i * 2], b.v[i * 2 + 1]);
	return r;
}
#define NPP(n, x) \
	static INLINE uint8x8_t n(uint8x8_t a_, uint8x8_t b_) { return np_pair(a_, b_, [](u8 a, u8 b) { return x; }); }
NPP(vpadd_u8, a + b)
NPP(vpmin_u8, a < b ? a : b)
NPP(vpmax_u8, a > b ? a : b)
template<class V, u32 K>
static INLINE np_x<V, K> np_ldk(const typename V::E* p)
{
	np_x<V, K> r;
	for (u32 i = 0; i < V::N * K; i++)
		r.val[i % K].v[i / K] = np_get(p + i);
	return r;
}
template<class V, u32 K>
static INLINE void np_stk(typename V::E* p, const np_x<V, K>& r)
{
	for (u32 i = 0; i < V::N * K; i++)
		memcpy((void*)(p + i), &r.val[i % K].v[i / K], sizeof(typename V::E));
}
#define vld2q_s16 np_ldk<int16x8_t, 2>
#define vld2q_u16 np_ldk<uint16x8_t, 2>
#define vld2q_u32 np_ldk<uint32x4_t, 2>
#define vld3q_u32 np_ldk<uint32x4_t, 3>
#define vld4_u32 np_ldk<uint32x2_t, 4>
#define vld3_u8 np_ldk<uint8x8_t, 3>
#define vld4_u8 np_ldk<uint8x8_t, 4>
#define vst3_u8 np_stk<uint8x8_t, 3>
#define vst2q_u32 np_stk<uint32x4_t, 2>
#define vst4q_u32 np_stk<uint32x4_t, 4>

//---- the planes' (setup_neon.h , xf_dir.h) : these files are compiled along , the test never runs them
NP1(vabs_f32, float32x2_t, float32x2_t, np_f(np_bits<u32>(a) & 0x7FFFFFFF))
NP1(vcvt_f32_s32, int32x2_t, float32x2_t, (f32)a)
NP1(vcvt_s32_f32, float32x2_t, int32x2_t, a != a ? 0 : np_sat<s32>((s64)(a > 1e10f ? 1e10f : a < -1e10f ? -1e10f
                                                                                                        : a)))
NP1(vmovl_s32, int32x2_t, int64x2_t, a)
NP1(vmovn_s64, int64x2_t, int32x2_t, a)
NP2(vaddq_s64, int64x2_t, int64x2_t, a + b)
NP2(vshlq_s64, int64x2_t, int64x2_t, b >= 0 ? (s64)((u64)a << b) : a >> -b)
NP2(vmull_s32, int32x2_t, int64x2_t, (s64)a* b)
NPN(vshll_n_s32, int32x2_t, int64x2_t, (s64)a << n)
NPN(vshrn_n_s64, int64x2_t, int32x2_t, a >> n)
static INLINE int32x4_t vcvtq_n_s32_f32(float32x4_t a, int n)
{
	return vcvtq_s32_f32(vmulq_n_f32(a, (f32)(1u << n)));
}
static INLINE int32x2_t vext_s32(int32x2_t a, int32x2_t b, int n)
{
	return { { n ? a.v[1] : a.v[0], n ? b.v[0] : a.v[1] } };
}
static INLINE int32x2_t vrev64_s32(int32x2_t a)
{
	return { { a.v[1], a.v[0] } };
}
static INLINE int64x1_t vget_low_s64(int64x2_t a)
{
	return { { a.v[0] } };
}
static INLINE int64x1_t vget_high_s64(int64x2_t a)
{
	return { { a.v[1] } };
}
static INLINE int64x2_t vmlal_s32(int64x2_t a, int32x2_t b, int32x2_t c)
{
	return vaddq_s64(a, vmull_s32(b, c));
}
static INLINE int64x2_t vmlsl_s32(int64x2_t a, int32x2_t b, int32x2_t c)
{
	const int64x2_t p = vmull_s32(b, c);
	return { { a.v[0] - p.v[0], a.v[1] - p.v[1] } };
}
static INLINE int64x2_t vmull_lane_s32(int32x2_t a, int32x2_t b, int l)
{
	return vmull_s32(a, np_dup<int32x2_t>(b.v[l]));
}
static INLINE int64x2_t vmlsl_lane_s32(int64x2_t a, int32x2_t b, int32x2_t c, int l)
{
	return vmlsl_s32(a, b, np_dup<int32x2_t>(c.v[l]));
}
static INLINE uint32x4_t vmlaq_n_u32(uint32x4_t a, uint32x4_t b, u32 c)
{
	for (u32 i = 0; i < 4; i++)
		a.v[i] += b.v[i] * c;
	return a;
}
static INLINE int32x4_t vmlaq_lane_s32(int32x4_t a, int32x4_t b, int32x2_t c, int l)
{
	return vaddq_s32(a, vmulq_s32(b, np_dup<int32x4_t>(c.v[l])));
}
static INLINE float32x4_t vmlsq_lane_f32(float32x4_t a, float32x4_t b, float32x2_t c, int l)
{
	return vsubq_f32(a, vmulq_n_f32(b, c.v[l]));
}
static INLINE float32x2_t vmul_n_f32(float32x2_t a, f32 b)
{
	return vmul_f32(a, np_dup<float32x2_t>(b));
}
static INLINE float32x2_t vmul_lane_f32(float32x2_t a, float32x2_t b, int l)
{
	return vmul_n_f32(a, b.v[l]);
}
static INLINE float32x2_t vpmax_f32(float32x2_t a, float32x2_t b)
{
	const float32x2_t x = { { a.v[0], b.v[0] } }, y = { { a.v[1], b.v[1] } };
	return vmax_f32(x, y);
}
static INLINE int32x2_t vsra_n_s32(int32x2_t a, int32x2_t b, int n)
{
	return { { a.v[0] + (b.v[0] >> n), a.v[1] + (b.v[1] >> n) } };
}
#define vreinterpret_f32_s32 vreinterpret_f32
#define vreinterpret_s32_f32 vreinterpret_s32
#define vreinterpret_s32_s64 vreinterpret_s32
#define vtrn_f32 np_trn
#define vtrn_s32 np_trn
#define vst3q_s32 np_stk<int32x4_t, 3>
