//evals of the fp / ps M ops (ops_fp.def) : the interpreter's inline helpers (cpu_ops_fp.h , cpu_ops_ps.h ,
//cpu_ops_common.h , fpu_hw.h) , so irint is the interpreter's fast path to the bit . compiled only where fpscr[rn] = 0
//(MT_FPX0) , the host rounds to nearest then (fpscr_sync_host)
//(the interpreter's register macros come in w/ the headers : no locals named d ra rb rd rs pc lr ctr .. here)
#include "nir.h"
#include "pass.h"
#include "gc/gekko/cpu_ops_ps.h"
#include "gc/gekko/cpu_ops.h"

#define FL_FAIL 0x80000000u

//---- lanes ----
//one lane of single op k , every operand a single
static void lane(u64* r, u32 k, u64 a, u64 b, u64 c, bool any)
{
	f64 v = 0;
	u32 fi = 0;
	bool ok = (any || !((a | b | c) & FPU_S_LOW)) && fp_lane(k, bits_f64(a), bits_f64(b), bits_f64(c), 0, &v, &fi);
	r[0] = f64_bits(v);
	r[1] = ok ? fi : FL_FAIL;
}
void ev_fl_add(u64* r, const u64* a, u32 aux)
{
	lane(r, FK_ADD, a[0], a[1], 0, false);
}
void ev_fl_sub(u64* r, const u64* a, u32 aux)
{
	lane(r, FK_SUB, a[0], a[1], 0, false);
}
void ev_fl_mul(u64* r, const u64* a, u32 aux)
{
	lane(r, FK_MUL, a[0], 0, a[1], false);
}
void ev_fl_div(u64* r, const u64* a, u32 aux)
{
	lane(r, FK_DIV, a[0], a[1], 0, false);
}
void ev_fl_madd(u64* r, const u64* a, u32 aux)
{
	lane(r, FK_MADD, a[0], a[2], a[1], false);
}
void ev_fl_msub(u64* r, const u64* a, u32 aux)
{
	lane(r, FK_MSUB, a[0], a[2], a[1], false);
}
void ev_fl_rsp(u64* r, const u64* a, u32 aux)
{
	lane(r, FK_RSP, 0, a[0], 0, true);
}

//a double result rb w/ the exact error t (rn = nearest) : FAIL unless a normal double the marks don't care about
//(above the single range) or zero , fi xx (fr : rounded up in magnitude , the error's sign isn't the result's)
static void dres(u64* r, u64 rv, f64 t)
{
	u32 e = (u32)(rv >> 52) & 0x7FF;
	r[0] = rv;
	if ((rv << 1) && (e <= 896 || e >= 0x7FE))
	{
		r[1] = FL_FAIL;
		return;
	}
	r[1] = t != 0 ? FPSCR_FI | FPSCR_XX | (((f64_bits(t) ^ rv) >> 63) ? FPSCR_FR : 0) : 0;
}
//x + y , fast2sum (fp_arith_dadd)
static void dsum(u64* r, f64 x, f64 y)
{
	f64 s = x + y;
	bool xb = fp_abs(x) >= fp_abs(y);
	f64 big = xb ? x : y;
	f64 small = xb ? y : x;
	dres(r, f64_bits(s), small - (s - big));
}
void ev_fl_dadd(u64* r, const u64* a, u32 aux)
{
	dsum(r, bits_f64(a[0]), bits_f64(a[1]));
}
void ev_fl_dsub(u64* r, const u64* a, u32 aux)
{
	dsum(r, bits_f64(a[0]), fp_neg(bits_f64(a[1])));
}
//dekker's split (x = hi + lo , 26 bits each)
static void split(f64 x, f64* hi, f64* lo)
{
	f64 t = x * 134217729.0;
	*hi = t - (t - x);
	*lo = x - *hi;
}
//a * c , the error exact by dekker's product when nothing is near the ends of the range (the FP_FMA_ERR ranges ,
//and no overflow in the split)
void ev_fl_dmul(u64* r, const u64* a, u32 aux)
{
	f64 x = bits_f64(a[0]), y = bits_f64(a[1]);
	u32 ex = (u32)(a[0] >> 52) & 0x7FF, ey = (u32)(a[1] >> 52) & 0x7FF;
	f64 p = x * y;
	u32 e = (u32)(f64_bits(p) >> 52) & 0x7FF;
	if (!(e > 896 && e < 0x7FE && ex > 107 && ex < 2000 && ey > 107 && ey < 2000))
	{
		r[0] = f64_bits(p);
		r[1] = FL_FAIL;
		return;
	}
	f64 xh, xl, yh, yl;
	split(x, &xh, &xl);
	split(y, &yh, &yl);
	f64 t = ((xh * yh - p) + xh * yl + xl * yh) + xl * yl;
	dres(r, f64_bits(p), t);
}
//a * c +- b , only when the product is exact (fp_fmadd's test) : then one rounding , fast2sum
static void dmadd(u64* r, const u64* a, bool sub)
{
	u32 ex = ((u32)(a[0] >> 52) & 0x7FF) + ((u32)(a[1] >> 52) & 0x7FF);
	if (((a[0] | a[1]) & 0x07FFFFFF) || ex < 1077 || ex > 3068)
	{
		r[0] = 0;
		r[1] = FL_FAIL;
		return;
	}
	f64 p = bits_f64(a[0]) * bits_f64(a[1]);
	dsum(r, p, sub ? fp_neg(bits_f64(a[2])) : bits_f64(a[2]));
}
void ev_fl_dmadd(u64* r, const u64* a, u32 aux)
{
	dmadd(r, a, false);
}
void ev_fl_dmsub(u64* r, const u64* a, u32 aux)
{
	dmadd(r, a, true);
}
void ev_fl_plain(u64* r, const u64* a, u32 aux)
{
	r[0] = fpu_plain(a[0]) ? 0 : FL_FAIL;
}
void ev_fl_den(u64* r, const u64* a, u32 aux)
{
	r[0] = fpu_isden(a[0]) ? FL_FAIL : 0;
}
void ev_fl_cmp(u64* r, const u64* a, u32 aux)
{
	u32 cc = fp_cmp_cc(bits_f64(a[0]), bits_f64(a[1]));
	r[0] = cc;
	r[1] = cc == 1 || ((aux & 1) && ((a[0] | a[1]) & 1)) ? FL_FAIL : 0;
}
//fp_ctiw's in range cases
void ev_fl_ctiw(u64* r, const u64* a, u32 aux)
{
	u64 bb = a[0];
	r[0] = 0;
	r[1] = FL_FAIL;
	if (fp_isnan_b(bb))
		return;
	f64 b = bits_f64(bb);
	f64 i = (aux & 1) ? trunc(b) : nearbyint(b);
	if (i > 2147483647.0 || i < -2147483648.0)
		return;
	u32 res = (u32)(s32)i;
	u64 hi = 0xFFF80000ull | ((res == 0 && (bb >> 63)) ? 1 : 0);
	r[0] = (hi << 32) | res;
	r[1] = i != b ? FPSCR_FI | FPSCR_XX | (fp_abs(i) > fp_abs(b) ? FPSCR_FR : 0) : 0;
}
void ev_fneg_b(u64* r, const u64* a, u32 aux)
{
	r[0] = a[0] ^ FP_SIGN;
}
void ev_fabs_b(u64* r, const u64* a, u32 aux)
{
	r[0] = a[0] & ~FP_SIGN;
}
void ev_fnabs_b(u64* r, const u64* a, u32 aux)
{
	r[0] = a[0] | FP_SIGN;
}
void ev_fcut(u64* r, const u64* a, u32 aux)
{
	r[0] = a[0] & ~FPU_S_LOW;
}

void ev_f64hi(u64* r, const u64* a, u32 aux)
{
	r[0] = (u32)(a[0] >> 32);
}
void ev_f64lo(u64* r, const u64* a, u32 aux)
{
	r[0] = (u32)a[0];
}

//---- commits ----
//st FAIL : the insn (word) by the interpreter , frD's lanes after it
static bool fpx_fail(u64* r, u32 st, u32 word)
{
	if (!(st & FL_FAIL))
		return false;
	cpu_op_table[gisa::decode(word)](word);
	u32 fd = (word >> 21) & 31;
	r[0] = slot_ld(s_ps0(fd));
	r[1] = slot_ld(s_ps1(fd));
	return true;
}
//fp_lane_fpscr : fi fr xx from the lanes (fx when xx goes 0 -> 1) , fprf of v (a normal or zero)
static void fpx_fpscr(u32 st, u64 v)
{
	u32 f = fpscr;
	u32 fl = st & (FPSCR_FI | FPSCR_FR | FPSCR_XX);
	u32 nf = (f & ~(FPSCR_FI | FPSCR_FR | FPSCR_FPRF)) | fl;
	if (fl & ~f & FPSCR_XX)
		nf |= FPSCR_FX;
	fpscr = nf | (fp_fprf(bits_f64(v)) << 12);
}
void ev_fpx2(u64* r, const u64* a, u32 aux)
{
	if (fpx_fail(r, (u32)a[0], aux))
		return;
	fpx_fpscr((u32)a[0], a[1]);
	r[0] = a[1];
	r[1] = a[2];
}
void ev_fpx2r(u64* r, const u64* a, u32 aux)
{
	if (fpx_fail(r, (u32)a[0], aux))
		return;
	fpx_fpscr((u32)a[0], a[2]);
	r[0] = a[1];
	r[1] = a[2];
}
void ev_fpx2s(u64* r, const u64* a, u32 aux)
{
	if (fpx_fail(r, (u32)a[0], aux))
		return;
	fpx_fpscr((u32)a[0], a[1]);
	r[0] = r[1] = a[1];
}
void ev_fpx2n(u64* r, const u64* a, u32 aux)
{
	if (fpx_fail(r, (u32)a[0], aux))
		return;
	r[0] = a[1];
	r[1] = a[2];
}
void ev_fpx1(u64* r, const u64* a, u32 aux)
{
	if (fpx_fail(r, (u32)a[0], aux))
		return;
	fpx_fpscr((u32)a[0], a[1]);
	r[0] = a[1];
}
void ev_fpx1n(u64* r, const u64* a, u32 aux)
{
	if (fpx_fail(r, (u32)a[0], aux))
		return;
	r[0] = a[1];
}
//fp_ctiw : fi fr , xx raised (fx) , fprf kept
void ev_fpx1i(u64* r, const u64* a, u32 aux)
{
	if (fpx_fail(r, (u32)a[0], aux))
		return;
	u32 st = (u32)a[0];
	fpscr = (fpscr & ~(FPSCR_FI | FPSCR_FR)) | (st & (FPSCR_FI | FPSCR_FR));
	fpscr_raise(st & FPSCR_XX);
	r[0] = a[1];
}
void ev_fpxc(u64* r, const u64* a, u32 aux)
{
	u32 st = (u32)a[0];
	if (st & FL_FAIL)
	{
		cpu_op_table[gisa::decode(aux)](aux);
		r[0] = slot_ld(s_cr((aux >> 23) & 7));
		return;
	}
	fpscr = (fpscr & ~FPSCR_FPCC) | ((u32)a[1] << 12);
	r[0] = a[1];
}

//---- conversions ----
void ev_ld_s(u64* r, const u64* a, u32 aux)
{
	u32 w = (u32)a[0];
	r[0] = f32_to_f64_bits(w);
	if (f32_isden(w))
	{
		u32 fr = aux & 31;
		if (aux & 0x20)
			fpu_mark(fr, 0, 1);
		if (aux & 0x40)
			fpu_mark(fr, 1, 1);
	}
}
void ev_ld_d(u64* r, const u64* a, u32 aux)
{
	u64 v = (a[0] << 32) | (u32)a[1];
	r[0] = v;
	fpu_unmark(aux & 31, v);
}
void ev_st_s(u64* r, const u64* a, u32 aux)
{
	r[0] = f64_bits_to_f32(a[0]);
}
void ev_qst(u64* r, const u64* a, u32 aux)
{
	u32 s = (aux >> 9) & 31, lane = (aux >> 14) & 1;
	r[0] = psq_quant(a[0], aux & 7, (aux >> 3) & 0x3F, fpu_marked(s, lane));
}
void ev_ld_q(u64* r, const u64* a, u32 aux)
{
	r[0] = psq_dequant((u32)a[0], aux & 7, (aux >> 3) & 0x3F);
}

//---- fast ----
static INLINE void fret(u64* r, f64 v, bool dbl)
{
	r[0] = f64_bits(dbl ? v : (f64)(f32)v);
}
void ev_ff2(u64* r, const u64* a, u32 aux)
{
	f64 x = bits_f64(a[0]), y = bits_f64(a[1]);
	fret(r, (aux & 3) == 0 ? x + y : (aux & 3) == 1   ? x - y
	                                 : (aux & 3) == 2 ? x * y
	                                                  : x / y,
	     (aux & 4) != 0);
}
void ev_ff3(u64* r, const u64* a, u32 aux)
{
	f64 p = bits_f64(a[0]) * bits_f64(a[1]), y = bits_f64(a[2]);
	f64 v = (aux & 1) ? p - y : p + y;
	//(as vmls vnmla do it : 0 is +0)
	if ((aux & 2) && jit_fp_loose)
		v = (aux & 1) ? y - p : -y - p;
	else if (aux & 2)
		v = fp_neg(v);
	fret(r, v, (aux & 4) != 0);
}
void ev_ff1(u64* r, const u64* a, u32 aux)
{
	f64 x = bits_f64(a[0]);
	fret(r, aux == 0 ? x : aux == 1 ? 1.0 / x
	                                : 1.0 / sqrt(x),
	     aux == 2);
}
void ev_ffsel(u64* r, const u64* a, u32 aux)
{
	r[0] = bits_f64(a[0]) >= 0 ? a[1] : a[2];
}
void ev_ffcmp(u64* r, const u64* a, u32 aux)
{
	r[0] = fp_cmp_cc(bits_f64(a[0]), bits_f64(a[1]));
}
void ev_ffctiw(u64* r, const u64* a, u32 aux)
{
	f64 b = bits_f64(a[0]), i = (aux & 1) ? trunc(b) : nearbyint(b);
	s32 v = i >= 2147483647.0 ? 0x7FFFFFFF : i <= -2147483648.0 ? (s32)0x80000000
	                                         : i == i           ? (s32)i
	                                                            : 0;
	r[0] = 0xFFF8000000000000ull | (u32)v;
}
void ev_fflds(u64* r, const u64* a, u32 aux)
{
	r[0] = f32_to_f64_bits((u32)a[0]);
}
void ev_ffsts(u64* r, const u64* a, u32 aux)
{
	f32 v = (f32)bits_f64(a[0]);
	u32 w;
	memcpy(&w, &v, 4);
	r[0] = w;
}
void ev_ffldd(u64* r, const u64* a, u32 aux)
{
	r[0] = (a[0] << 32) | (u32)a[1];
}
void ev_ffldq(u64* r, const u64* a, u32 aux)
{
	r[0] = f64_bits((f64)(s32)a[0] * ps_pow2(-gqr_scale(aux >> 3)));
}
void ev_ffstq(u64* r, const u64* a, u32 aux)
{
	f64 v = trunc(bits_f64(a[0]) * ps_pow2(gqr_scale(aux >> 3)));
	u32 t = aux & 7;
	f64 lo = t == GQR_T_S8 ? -128 : t == GQR_T_S16 ? -32768
	                                               : 0;
	f64 hi = t == GQR_T_S8 ? 127 : t == GQR_T_S16  ? 32767
	                               : t == GQR_T_U8 ? 255
	                                               : 65535;
	s32 i = v != v ? 0 : (s32)(v < lo ? lo : v > hi ? hi
	                                                : v);
	r[0] = (u32)i & ((t & 1) ? 0xFFFF : 0xFF);
}

//---- fast , f32 values ----
static INLINE f32 fw(u64 w)
{
	u32 x = (u32)w;
	f32 v;
	memcpy(&v, &x, 4);
	return v;
}
static INLINE u64 wf(f32 v)
{
	u32 x;
	memcpy(&x, &v, 4);
	return x;
}
static u64 s2(u32 k, u64 a, u64 b)
{
	f32 x = fw(a), y = fw(b);
	return wf(k == 0 ? x + y : k == 1   ? x - y
	                           : k == 2 ? x * y
	                                    : x / y);
}
static u64 s3(u32 k, u64 a, u64 b, u64 c)
{
	f32 y = fw(c);
	f32 p = fw(s2(2, a, b));
	u64 v = wf((k & 1) ? p - y : p + y);
	return (k & 2) ? v ^ 0x80000000u : v;
}
static u64 s1(u32 k, u64 a)
{
	switch (k)
	{
	case 0:
		return a ^ 0x80000000u;
	case 1:
		return a & 0x7FFFFFFF;
	case 2:
		return a | 0x80000000u;
	case 3:
		return wf(1.0f / fw(a));
#if NGC_AOT
	case 5:
		return wf(sqrtf(fw(a)));
#endif
	}
	return wf(1.0f / sqrtf(fw(a)));
}
static u64 ldq(u32 v, u32 aux)
{
	u32 t = aux & 7;
	//(below 4 : an f32's bits , as a32_fsldq : P_cse makes it of a word stored and loaded as a single . irint runs that
	//pass's ir in the aot's tests only , the jit always has the row for it)
#if NGC_AOT
	if (t < 4)
		return v;
#endif
	s32 i = t == GQR_T_S8 ? (s32)(s8)v : t == GQR_T_S16 ? (s32)(s16)v
	                                                    : (s32)v;
	return wf((f32)((f64)i * ps_pow2(-gqr_scale(aux >> 3))));
}
static u32 stq(u64 v, u32 aux)
{
	u64 r[1], a[1] = { f64_bits((f64)fw(v)) };
	ev_ffstq(r, a, aux);
	return (u32)r[0];
}
#define P2(hi, lo) (((u64)(u32)(hi) << 32) | (u32)(lo))
#define HI(x) ((x) >> 32)
#define LO(x) ((x) & 0xFFFFFFFFu)
void ev_fcvt_sd(u64* r, const u64* a, u32 aux)
{
	r[0] = f32_to_f64_bits((u32)a[0]);
}
void ev_fcvt_ds(u64* r, const u64* a, u32 aux)
{
	ev_ffsts(r, a, aux);
}
void ev_fs2(u64* r, const u64* a, u32 aux)
{
	r[0] = s2(aux, a[0], a[1]);
}
void ev_fs3(u64* r, const u64* a, u32 aux)
{
	r[0] = s3(aux, a[0], a[1], a[2]);
}
void ev_fs1(u64* r, const u64* a, u32 aux)
{
	r[0] = s1(aux, a[0]);
}
void ev_fssel(u64* r, const u64* a, u32 aux)
{
	r[0] = fw(a[0]) >= 0 ? a[1] : a[2];
}
void ev_fscmp(u64* r, const u64* a, u32 aux)
{
	r[0] = fp_cmp_cc(fw(a[0]), fw(a[1]));
}
void ev_fsctiw(u64* r, const u64* a, u32 aux)
{
	u64 b[1] = { f64_bits((f64)fw(a[0])) };
	ev_ffctiw(r, b, aux);
}
void ev_fsbits(u64* r, const u64* a, u32 aux)
{
	r[0] = a[0];
}
void ev_fsldq(u64* r, const u64* a, u32 aux)
{
	r[0] = ldq((u32)a[0], aux);
}
void ev_fsstq(u64* r, const u64* a, u32 aux)
{
	r[0] = stq(a[0], aux);
}
void ev_fp2(u64* r, const u64* a, u32 aux)
{
	if (aux == 4)
	{
		r[0] = P2(s2(0, HI(a[0]), LO(a[0])), s2(0, HI(a[1]), LO(a[1])));
		return;
	}
	r[0] = P2(s2(aux, HI(a[0]), HI(a[1])), s2(aux, LO(a[0]), LO(a[1])));
}
void ev_fp2x(u64* r, const u64* a, u32 aux)
{
	r[0] = P2(s2(aux, HI(a[0]), a[1]), s2(aux, LO(a[0]), a[1]));
}
void ev_fp3(u64* r, const u64* a, u32 aux)
{
	r[0] = P2(s3(aux, HI(a[0]), HI(a[1]), HI(a[2])), s3(aux, LO(a[0]), LO(a[1]), LO(a[2])));
}
void ev_fp3x(u64* r, const u64* a, u32 aux)
{
	r[0] = P2(s3(aux, HI(a[0]), a[1], HI(a[2])), s3(aux, LO(a[0]), a[1], LO(a[2])));
}
void ev_fp1(u64* r, const u64* a, u32 aux)
{
	r[0] = P2(s1(aux, HI(a[0])), s1(aux, LO(a[0])));
}
void ev_fpsel(u64* r, const u64* a, u32 aux)
{
	r[0] = P2(HI(fw(HI(a[0])) >= 0 ? a[1] : a[2]), fw(LO(a[0])) >= 0 ? a[1] : a[2]);
}
void ev_fppk(u64* r, const u64* a, u32 aux)
{
	r[0] = P2(a[0], a[1]);
}
void ev_fplane(u64* r, const u64* a, u32 aux)
{
	r[0] = aux ? LO(a[0]) : HI(a[0]);
}
void ev_fpldq(u64* r, const u64* a, u32 aux)
{
	u32 p = (u32)a[0], n = (aux & 1) ? 16 : 8;
	r[0] = P2(ldq((p >> n) & ((1u << n) - 1), aux), ldq(p & ((1u << n) - 1), aux));
}
void ev_fpstq(u64* r, const u64* a, u32 aux)
{
	r[0] = (stq(HI(a[0]), aux) << ((aux & 1) ? 16 : 8)) | stq(LO(a[0]), aux);
}
void ev_fmld(u64* r, const u64* a, u32 aux)
{
	ev_ld32(r, a, 0);
}
void ev_fmst(u64* r, const u64* a, u32 aux)
{
	ev_st32(r, a, 0);
}
void ev_fmldp(u64* r, const u64* a, u32 aux)
{
	u64 e[1] = { (u32)a[0] - 4 }, h[1], l[1];
	ev_ld32(h, e, 0);
	ev_ld32(l, a, 0);
	r[0] = P2(h[0], l[0]);
}
void ev_fmstp(u64* r, const u64* a, u32 aux)
{
	u64 h[2] = { (u32)a[0] - 4, HI(a[1]) }, l[2] = { a[0], LO(a[1]) };
	ev_st32(r, h, 0);
	ev_st32(r, l, 0);
}
