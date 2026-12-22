//evals of the fp / ps M ops (ops_fp.def) : the interpreter's inline helpers (cpu_ops_fp.h , cpu_ops_ps.h ,
//cpu_ops_common.h , fpu_hw.h) , so irint is the interpreter's fast path to the bit . compiled only where fpscr[rn] = 0
//(MT_FPX0) , the host rounds to nearest then (fpscr_sync_host)
//(the interpreter's register macros come in w/ the headers : no locals named d ra rb rd rs pc lr ctr .. here)
#include "nir.h"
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
