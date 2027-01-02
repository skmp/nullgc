//A32 emit of the fp rows (ops_a32_fp.def) and their cold tails , sel module (a32_emit.h)
#include "a32_emit.h"
#include "a32_sel.h"
#include "rt.h"
#include "gc/gekko/bits.h"
#include "gc/mem/gmem.h"
#include "jit.h"
#if NGC_AOT
#include "gc/aot/aot_nat.h"
#endif

static INLINE u32 hreg_at(const nfn& f, opnd o)
{
	return f.hreg[val_id(o)][val_res(o)];
}

//an M op's eval on the saved registers (rt_c_evall) , tests w/o a runtime : udf #0xA5F
static void e_fpev(ectx& E, u32 id, u32 mop, u32 aux)
{
	const nfn& f = *E.f;
	const irn& n = f.n[id];
	const op_info& o = kOps[mop];
	u8 ha[3] = { HR_NONE, HR_NONE, HR_NONE }, hr[2] = { HR_NONE, HR_NONE };
	for (u32 k = 0; k < 3; k++)
		if (k < o.na && n.a[k])
			ha[k] = (u8)hreg_at(f, n.a[k]);
	for (u32 k = 0; k < o.nr; k++)
		hr[k] = f.hreg[id][k];
#if NGC_AOT
	if (E.nat)
	{
		an_c_fp(E, id, mop, aux, ha, hr);
		return;
	}
#endif
	if (E.tmode)
	{
		a_udf(*E.c, 0xA5F);
		return;
	}
	bool fpx = mop >= OP_fpx2 && mop <= OP_fpxc;
	rt_a32_evall(*E.b, mop, aux, f.gidx[id], ha, hr, fpx);
}

//---- native rows ----
#define FL_FAIL 0x80000000u
#define IP A32_IP
#define LR A_LR
#define DX 31//the emitter's scratch
#define D6 6
#define D7 7//s14 its low half
#define S14 14
//fpscr's place
static s32 fpscr_ofs()
{
	return a32_cofs(slot_inf(S_FPSCR).ofs);
}
static INLINE u32 rres(const nfn& f, u32 id, u32 r)
{
	return f.hreg[id][r];
}
static INLINE u32 ro(const nfn& f, opnd o)
{
	return hreg_of(f, o);
}
//vmrs apsr_nzcv , fpscr
static void fl_flags(cbuf& c)
{
	a_vmrs(c, 15);
}
static void imm(ectx& E, bool ok, u32 id)
{
	e_chk(E, ok, "an fp row's constant", id);
}

//a lane : v (d) , st (r) . the operands by the M op : add sub div a b , mul a c , madd msub a c b , rsp b
static void e_fla(ectx& E, u32 id)
{
	const nfn& f = *E.f;
	const irn& n = f.n[id];
	cbuf& c = *E.c;
	u32 mop = (u32)(f.pool[f.aux[id]] >> 32);
	u32 A = 0, B = 0, C = 0;
	switch (mop)
	{
	case OP_fl_mul:
		A = ro(f, n.a[0]), C = ro(f, n.a[1]);
		break;
	case OP_fl_madd:
	case OP_fl_msub:
		A = ro(f, n.a[0]), C = ro(f, n.a[1]), B = ro(f, n.a[2]);
		break;
	case OP_fl_rsp:
		B = ro(f, n.a[0]);
		break;
	default:
		A = ro(f, n.a[0]), B = ro(f, n.a[1]);
		break;
	}
	u32 V = hr_reg(rres(f, id, 0)), ST = hr_reg(rres(f, id, 1));
	u32 ci = e_cold(E, 1, id);
	if (ci >= ECOLD_MAX)
		return;
	//single valued operands
	if (mop != OP_fl_rsp)
	{
		u32 ops[3] = { A, mop == OP_fl_mul ? C : B, C };
		u32 no = mop == OP_fl_madd || mop == OP_fl_msub ? 3 : 2;
		for (u32 i = 0; i < no; i++)
		{
			a_vmov_rd(c, IP, ops[i], 0);
			a_movs(c, IP, a_reg(IP, AS_LSL, 3));
			e_cold_br(E, ci, AC_NE);
		}
	}
	//r , the double
	switch (mop)
	{
	case OP_fl_add:
		a_vadd(c, DX, A, B);
		break;
	case OP_fl_sub:
		a_vsub(c, DX, A, B);
		break;
	case OP_fl_mul:
		a_vmul(c, DX, A, C);
		break;
	case OP_fl_div:
		a_vdiv(c, DX, A, B);
		break;
	case OP_fl_madd:
	case OP_fl_msub:
		//the product exact (no underflow) : its exponent 64 .. 1983
		a_vmul(c, DX, A, C);
		a_vmov_rd(c, IP, DX, 1);
		a_mov(c, IP, a_reg(IP, AS_LSL, 1));
		a_mov(c, IP, a_reg(IP, AS_LSR, 21));
		imm(E, a_dp_i(c, AD_SUB, 0, IP, IP, 64), id);
		imm(E, a_dp_i(c, AD_CMP, 1, 0, IP, 0x780), id);
		e_cold_br(E, ci, AC_HS);
		if (mop == OP_fl_madd)
			a_vadd(c, DX, DX, B);
		else
			a_vsub(c, DX, DX, B);
		break;
	default:
		a_vmov_dd(c, DX, B);
		break;
	}
	//s = single(r) , a normal single above the denormal range (exponent 2 .. 253)
	a_vcvt_sd(c, S14, DX);
	a_vmov_rd(c, IP, D7, 0);
	a_mov(c, IP, a_reg(IP, AS_LSL, 1));
	a_mov(c, IP, a_reg(IP, AS_LSR, 24));
	imm(E, a_dp_i(c, AD_SUB, 0, IP, IP, 2), id);
	imm(E, a_dp_i(c, AD_CMP, 1, 0, IP, 252), id);
	e_cold_br(E, ci, AC_HS);
	a_vcvt_ds(c, D6, S14);
	a_vcmp(c, D6, DX);
	fl_flags(c);
	u32 jin = a_b_fwd(c, AC_NE);
	//s == r : r exact (fp_dexact_s)
	switch (mop)
	{
	case OP_fl_add:
		a_vsub(c, D7, DX, A);
		a_vcmp(c, D7, B);
		fl_flags(c);
		e_cold_br(E, ci, AC_NE);
		a_vsub(c, D7, DX, B);
		a_vcmp(c, D7, A);
		fl_flags(c);
		e_cold_br(E, ci, AC_NE);
		break;
	case OP_fl_sub:
		//(r - a) + b == 0 , r + b == a
		a_vsub(c, D7, DX, A);
		a_vadd(c, D7, D7, B);
		a_vcmpz(c, D7);
		fl_flags(c);
		e_cold_br(E, ci, AC_NE);
		a_vadd(c, D7, DX, B);
		a_vcmp(c, D7, A);
		fl_flags(c);
		e_cold_br(E, ci, AC_NE);
		break;
	case OP_fl_div:
		a_vmul(c, D7, DX, B);
		a_vcmp(c, D7, A);
		fl_flags(c);
		e_cold_br(E, ci, AC_NE);
		break;
	case OP_fl_madd:
	case OP_fl_msub:
		//p = a * c (exact) , r - p == +-b , r -+ b == p
		a_vmul(c, D7, A, C);
		a_vsub(c, D6, DX, D7);
		if (mop == OP_fl_madd)
			a_vcmp(c, D6, B);
		else
		{
			a_vadd(c, D6, D6, B);
			a_vcmpz(c, D6);
		}
		fl_flags(c);
		e_cold_br(E, ci, AC_NE);
		if (mop == OP_fl_madd)
			a_vsub(c, D6, DX, B);
		else
			a_vadd(c, D6, DX, B);
		a_vcmp(c, D6, D7);
		fl_flags(c);
		e_cold_br(E, ci, AC_NE);
		break;
	}
	a_mov(c, ST, a_imm(0));
	a_vmov_dd(c, V, DX);
	u32 jd = a_b_fwd(c);
	//s != r : fi xx , fr when |s| > |r| ; a halfway tail of r rounds twice (the tail)
	a_bind(c, jin);
	a_vmov_rd(c, IP, DX, 0);
	a_mov(c, IP, a_reg(IP, AS_LSL, 3));
	imm(E, a_dp_i(c, AD_CMP, 1, 0, IP, 0x80000000), id);
	e_cold_br(E, ci, AC_EQ);
	a_mov(c, ST, a_imm(FPSCR_XX));
	imm(E, a_dp_i(c, AD_ORR, 0, ST, ST, FPSCR_FI), id);
	a_vabs(c, D7, D6);
	a_vabs(c, DX, DX);
	a_vcmp(c, D7, DX);
	fl_flags(c);
	imm(E, a_dp_i(c, AD_ORR, 0, ST, ST, FPSCR_FR, AC_GT), id);
	a_vmov_dd(c, V, D6);
	a_bind(c, jd);
	E.cold[ci].back = c.len;
}

//d0 <- x , d1 <- y as one parallel move (HR_NONE : none)
static void pmove(cbuf& c, u32 d0, u32 x, u32 d1, u32 y)
{
	if (d0 != HR_NONE && d1 != HR_NONE && d0 == y && d1 == x && x != y)
	{
		//a swap
		a_vmov_dd(c, DX, x);
		a_vmov_dd(c, d1, y);
		a_vmov_dd(c, d0, DX);
		return;
	}
	if (d0 != HR_NONE && d0 == y)
	{
		if (d1 != HR_NONE && d1 != y)
			a_vmov_dd(c, d1, y);
		if (d0 != x)
			a_vmov_dd(c, d0, x);
		return;
	}
	if (d0 != HR_NONE && d0 != x)
		a_vmov_dd(c, d0, x);
	if (d1 != HR_NONE && d1 != y)
		a_vmov_dd(c, d1, y);
}

//commits : tst st , #FAIL ; bne tail , the fpscr (fi fr , xx fx , fprf of fv) , the moves
static void e_fpx(ectx& E, u32 id)
{
	const nfn& f = *E.f;
	const irn& n = f.n[id];
	cbuf& c = *E.c;
	u32 mop = (u32)(f.pool[f.aux[id]] >> 32);
	u32 ST = ro(f, n.a[0]), V0 = ro(f, n.a[1]);
	u32 V1 = n.a[2] && mop != OP_fpx2s ? ro(f, n.a[2]) : V0;
	u32 ci = e_cold(E, 1, id);
	if (ci >= ECOLD_MAX)
		return;
	imm(E, a_dp_i(c, AD_TST, 1, 0, ST, FL_FAIL), id);
	e_cold_br(E, ci, AC_NE);
	if (mop != OP_fpx2n && mop != OP_fpx1n)
	{
		s32 fo = fpscr_ofs();
		u32 fv = mop == OP_fpx2r ? V1 : V0;
		e_chk(E, a_ldr(c, IP, A32_BASE, fo), "fpscr out of reach", id);
		a_vmov_rd(c, LR, fv, 1);
		imm(E, a_dp_i(c, AD_BIC, 0, IP, IP, FPSCR_FPRF | FPSCR_FI | FPSCR_FR), id);
		//fprf : + norm 4 , - norm 8 , + 0 2 , - 0 0x12
		a_movs(c, LR, a_reg(LR, AS_LSL, 1));
		imm(E, a_dp_i(c, AD_ORR, 0, IP, IP, 0x4000, AC_NE), id);
		imm(E, a_dp_i(c, AD_ORR, 0, IP, IP, 0x2000, AC_EQ), id);
		imm(E, a_dp_i(c, AD_ORR, 0, IP, IP, 0x10000, AC_CS), id);
		imm(E, a_dp_i(c, AD_EOR, 0, IP, IP, 0x1C000, AC_HI), id);
		imm(E, a_dp_i(c, AD_AND, 0, LR, ST, FPSCR_FI | FPSCR_FR), id);
		a_dp(c, AD_ORR, 0, IP, IP, a_reg(LR));
		//xx (= fi) , fx when it goes 0 -> 1
		imm(E, a_dp_i(c, AD_AND, 0, LR, ST, FPSCR_FI), id);
		a_mov(c, LR, a_reg(LR, AS_LSL, 8));
		a_dp(c, AD_BIC, 1, LR, LR, a_reg(IP));
		imm(E, a_dp_i(c, AD_ORR, 0, IP, IP, FPSCR_FX | FPSCR_XX, AC_NE), id);
		e_chk(E, a_str(c, IP, A32_BASE, fo), "fpscr out of reach", id);
	}
	u32 R0 = rres(f, id, 0), R1 = kOps[mop].nr == 2 ? rres(f, id, 1) : HR_NONE;
	pmove(c, R0 == HR_NONE ? HR_NONE : hr_reg(R0), V0, R1 == HR_NONE ? HR_NONE : hr_reg(R1), V1);
	E.cold[ci].back = c.len;
}

//fpxc : fpcc <- cc
static void e_fpxc(ectx& E, u32 id)
{
	const nfn& f = *E.f;
	const irn& n = f.n[id];
	cbuf& c = *E.c;
	u32 ST = ro(f, n.a[0]), CC = ro(f, n.a[1]);
	u32 ci = e_cold(E, 1, id);
	if (ci >= ECOLD_MAX)
		return;
	imm(E, a_dp_i(c, AD_TST, 1, 0, ST, FL_FAIL), id);
	e_cold_br(E, ci, AC_NE);
	s32 fo = fpscr_ofs();
	e_chk(E, a_ldr(c, IP, A32_BASE, fo), "fpscr out of reach", id);
	imm(E, a_dp_i(c, AD_BIC, 0, IP, IP, FPSCR_FPCC), id);
	a_dp(c, AD_ORR, 0, IP, IP, a_reg(CC, AS_LSL, 12));
	e_chk(E, a_str(c, IP, A32_BASE, fo), "fpscr out of reach", id);
	if (rres(f, id, 0) != HR_NONE && hr_reg(rres(f, id, 0)) != CC)
		a_mov(c, hr_reg(rres(f, id, 0)), a_reg(CC));
	E.cold[ci].back = c.len;
}

//fl_plain / fl_den
static void e_flchk(ectx& E, u32 id)
{
	const nfn& f = *E.f;
	const irn& n = f.n[id];
	cbuf& c = *E.c;
	u32 V = ro(f, n.a[0]), R = hr_reg(rres(f, id, 0));
	if (f.aux[id])
	{
		a_vmov_rd(c, IP, V, 0);
		a_movs(c, IP, a_reg(IP, AS_LSL, 3));
		a_mov(c, R, a_imm(0));
		imm(E, a_dp_i(c, AD_MOV, 0, R, 0, FL_FAIL, AC_NE), id);
	}
	else
		a_mov(c, R, a_imm(0));
	//exponent <= 896 and not a zero
	a_vmov_rd(c, IP, V, 1);
	a_mov(c, IP, a_reg(IP, AS_LSL, 1));
	a_mov(c, IP, a_reg(IP, AS_LSR, 21));
	imm(E, a_dp_i(c, AD_CMP, 1, 0, IP, 0x380), id);
	imm(E, a_dp_i(c, AD_ORR, 0, R, R, FL_FAIL, AC_LS), id);
	a_vcmpz(c, V);
	fl_flags(c);
	imm(E, a_dp_i(c, AD_BIC, 0, R, R, FL_FAIL, AC_EQ), id);
}

//st_s : the slice (f64_bits_to_f32) , exponent 874 .. 896 and double denormals : the tail
static void e_fsts(ectx& E, u32 id)
{
	const nfn& f = *E.f;
	const irn& n = f.n[id];
	cbuf& c = *E.c;
	u32 V = ro(f, n.a[0]), R = hr_reg(rres(f, id, 0));
	u32 ci = e_cold(E, 1, id);
	if (ci >= ECOLD_MAX)
		return;
	a_vmov_rd(c, IP, V, 1);
	a_mov(c, R, a_reg(IP, AS_LSL, 1));
	a_movs(c, R, a_reg(R, AS_LSR, 21));
	u32 j = a_b_fwd(c, AC_NE);
	a_vcmpz(c, V);
	fl_flags(c);
	e_cold_br(E, ci, AC_NE);
	a_bind(c, j);
	imm(E, a_dp_i(c, AD_SUB, 0, R, R, 0x300), id);
	imm(E, a_dp_i(c, AD_SUB, 0, R, R, 0x6A), id);
	imm(E, a_dp_i(c, AD_CMP, 1, 0, R, 23), id);
	e_cold_br(E, ci, AC_LO);
	a_vmov_rd(c, R, V, 0);
	a_mov(c, R, a_reg(R, AS_LSR, 29));
	a_dp(c, AD_ORR, 0, R, R, a_reg(IP, AS_LSL, 3));
	imm(E, a_dp_i(c, AD_BIC, 0, R, R, 0xC0000000), id);
	imm(E, a_dp_i(c, AD_AND, 0, IP, IP, 0xC0000000), id);
	a_dp(c, AD_ORR, 0, R, R, a_reg(IP));
	E.cold[ci].back = c.len;
}

//ld_s : a normal single or a zero , vcvt (exact) ; nan inf denormals (the marks) : the tail
static void e_flds(ectx& E, u32 id)
{
	const nfn& f = *E.f;
	const irn& n = f.n[id];
	cbuf& c = *E.c;
	u32 W = ro(f, n.a[0]), R = hr_reg(rres(f, id, 0));
	u32 ci = e_cold(E, 1, id);
	if (ci >= ECOLD_MAX)
		return;
	a_movs(c, IP, a_reg(W, AS_LSL, 1));
	u32 j = a_b_fwd(c, AC_EQ);
	a_mov(c, IP, a_reg(IP, AS_LSR, 24));
	imm(E, a_dp_i(c, AD_SUB, 0, IP, IP, 1), id);
	imm(E, a_dp_i(c, AD_CMP, 1, 0, IP, 254), id);
	e_cold_br(E, ci, AC_HS);
	a_bind(c, j);
	a_vmov_dr(c, D7, 0, W);
	a_vcvt_ds(c, R, S14);
	E.cold[ci].back = c.len;
}

//ld_d : hi lo , a double the marks don't care about (not a denormal of fpu_isden) ; else the tail (fpu_unmark)
static void e_fldd(ectx& E, u32 id)
{
	const nfn& f = *E.f;
	const irn& n = f.n[id];
	cbuf& c = *E.c;
	u32 H = ro(f, n.a[0]), L = ro(f, n.a[1]), R = hr_reg(rres(f, id, 0));
	u32 ci = e_cold(E, 1, id);
	if (ci >= ECOLD_MAX)
		return;
	a_mov(c, IP, a_reg(H, AS_LSL, 1));
	a_mov(c, IP, a_reg(IP, AS_LSR, 21));
	imm(E, a_dp_i(c, AD_CMP, 1, 0, IP, 0x380), id);
	u32 j = a_b_fwd(c, AC_HI);
	a_dp(c, AD_ORR, 1, IP, L, a_reg(H, AS_LSL, 1));
	e_cold_br(E, ci, AC_NE);
	a_bind(c, j);
	a_vmov_dr(c, R, 0, L);
	a_vmov_dr(c, R, 1, H);
	E.cold[ci].back = c.len;
}

//fl_cmp : cc (lt 8 gt 4 eq 2) , st 0 ; unordered , a ps class bit : the tail
static void e_fcmp(ectx& E, u32 id)
{
	const nfn& f = *E.f;
	const irn& n = f.n[id];
	cbuf& c = *E.c;
	u64 pw = f.pool[f.aux[id]];
	u32 A = ro(f, n.a[0]), B = ro(f, n.a[1]);
	u32 R0 = rres(f, id, 0), R1 = rres(f, id, 1);
	u32 ci = e_cold(E, 1, id);
	if (ci >= ECOLD_MAX)
		return;
	if ((u32)pw & 1)
	{
		a_vmov_rd(c, IP, A, 0);
		imm(E, a_dp_i(c, AD_TST, 1, 0, IP, 1), id);
		e_cold_br(E, ci, AC_NE);
		a_vmov_rd(c, IP, B, 0);
		imm(E, a_dp_i(c, AD_TST, 1, 0, IP, 1), id);
		e_cold_br(E, ci, AC_NE);
	}
	a_vcmp(c, A, B);
	fl_flags(c);
	e_cold_br(E, ci, AC_VS);
	if (R0 != HR_NONE)
	{
		a_mov(c, hr_reg(R0), a_imm(2));
		a_mov(c, hr_reg(R0), a_imm(8), AC_MI);
		a_mov(c, hr_reg(R0), a_imm(4), AC_GT);
	}
	if (R1 != HR_NONE)
		a_mov(c, hr_reg(R1), a_imm(0));
	E.cold[ci].back = c.len;
}

//fl_dadd / fl_dsub : r , a normal above the single range or a zero ; t by twosum , fi xx (fr : t's sign isn't r's)
static void e_fld(ectx& E, u32 id)
{
	const nfn& f = *E.f;
	const irn& n = f.n[id];
	cbuf& c = *E.c;
	u32 mop = (u32)(f.pool[f.aux[id]] >> 32);
	bool sub = mop == OP_fl_dsub;
	u32 A = ro(f, n.a[0]), B = ro(f, n.a[1]);
	u32 V = hr_reg(rres(f, id, 0)), ST = hr_reg(rres(f, id, 1));
	u32 ci = e_cold(E, 1, id);
	if (ci >= ECOLD_MAX)
		return;
	if (sub)
		a_vsub(c, DX, A, B);
	else
		a_vadd(c, DX, A, B);
	a_vmov_rd(c, IP, DX, 1);
	a_mov(c, IP, a_reg(IP, AS_LSL, 1));
	a_mov(c, IP, a_reg(IP, AS_LSR, 21));
	imm(E, a_dp_i(c, AD_CMP, 1, 0, IP, 0x380), id);
	u32 jl = a_b_fwd(c, AC_LS);
	imm(E, a_dp_i(c, AD_ADD, 0, IP, IP, 2), id);
	imm(E, a_dp_i(c, AD_CMP, 1, 0, IP, 0x800), id);
	e_cold_br(E, ci, AC_HS);
	u32 jo = a_b_fwd(c);
	//e <= 896 : a zero only
	a_bind(c, jl);
	a_vcmpz(c, DX);
	fl_flags(c);
	e_cold_br(E, ci, AC_NE);
	a_bind(c, jo);
	//twosum : bb = s - a , t = (a - (s - bb)) + (y - bb) , y = +-b
	a_vsub(c, D6, DX, A);
	a_vsub(c, D7, DX, D6);
	a_vsub(c, D7, A, D7);
	if (sub)
	{
		a_vadd(c, D6, B, D6);
		a_vsub(c, D6, D7, D6);
	}
	else
	{
		a_vsub(c, D6, B, D6);
		a_vadd(c, D6, D7, D6);
	}
	a_mov(c, ST, a_imm(0));
	a_vcmpz(c, D6);
	fl_flags(c);
	u32 jx = a_b_fwd(c, AC_EQ);
	a_vmov_rd(c, IP, D6, 1);
	a_vmov_rd(c, ST, DX, 1);
	a_dp(c, AD_EOR, 0, IP, IP, a_reg(ST));
	a_mov(c, ST, a_imm(FPSCR_XX));
	imm(E, a_dp_i(c, AD_ORR, 0, ST, ST, FPSCR_FI), id);
	imm(E, a_dp_i(c, AD_TST, 1, 0, IP, 0x80000000), id);
	imm(E, a_dp_i(c, AD_ORR, 0, ST, ST, FPSCR_FR, AC_NE), id);
	a_bind(c, jx);
	a_vmov_dd(c, V, DX);
	E.cold[ci].back = c.len;
}

//fl_ctiw : |b| < 2^30 (no saturation) , not a nan ; 0xFFF80000 (| 1 : a zero from a negative) : the s32
static void e_fctiw(ectx& E, u32 id)
{
	const nfn& f = *E.f;
	const irn& n = f.n[id];
	cbuf& c = *E.c;
	u64 pw = f.pool[f.aux[id]];
	bool z = (u32)pw & 1;
	u32 B = ro(f, n.a[0]);
	u32 V = hr_reg(rres(f, id, 0)), ST = hr_reg(rres(f, id, 1));
	u32 ci = e_cold(E, 1, id);
	if (ci >= ECOLD_MAX)
		return;
	a_vmov_rd(c, IP, B, 1);
	a_mov(c, IP, a_reg(IP, AS_LSL, 1));
	a_mov(c, IP, a_reg(IP, AS_LSR, 21));
	imm(E, a_dp_i(c, AD_CMP, 1, 0, IP, 0x400), id);
	u32 jk = a_b_fwd(c, AC_LS);
	imm(E, a_dp_i(c, AD_SUB, 0, IP, IP, 0x400), id);
	imm(E, a_dp_i(c, AD_CMP, 1, 0, IP, 28), id);
	e_cold_br(E, ci, AC_HI);
	a_bind(c, jk);
	a_vcvt_id(c, S14, B, true, z);
	a_vmov_rd(c, LR, D7, 0);
	a_vcvt_di(c, D6, S14, true);
	a_vcmp(c, D6, B);
	fl_flags(c);
	a_mov(c, ST, a_imm(0));
	a_mov(c, ST, a_imm(FPSCR_XX), AC_NE);
	imm(E, a_dp_i(c, AD_ORR, 0, ST, ST, FPSCR_FI, AC_NE), id);
	a_vabs(c, D7, D6);
	a_vabs(c, DX, B);
	a_vcmp(c, D7, DX);
	fl_flags(c);
	imm(E, a_dp_i(c, AD_ORR, 0, ST, ST, FPSCR_FR, AC_GT), id);
	//the high word
	a_vmov_rd(c, IP, B, 1);
	a_cmp(c, LR, a_imm(0));
	a_mov(c, IP, a_imm(0), AC_NE);
	a_mov(c, IP, a_reg(IP, AS_LSR, 31));
	imm(E, a_dp_i(c, AD_ORR, 0, IP, IP, 0xFF000000), id);
	imm(E, a_dp_i(c, AD_ORR, 0, IP, IP, 0x00F80000), id);
	a_vmov_dr(c, V, 0, LR);
	a_vmov_dr(c, V, 1, IP);
	E.cold[ci].back = c.len;
}

//fpx1i : fi fr from st , xx (= fi) w/ fx , vx / fex recomputed (fpscr_raise : fex 0 , the enables are) , fprf kept
static void e_fpx1i(ectx& E, u32 id)
{
	const nfn& f = *E.f;
	const irn& n = f.n[id];
	cbuf& c = *E.c;
	u32 ST = ro(f, n.a[0]), V = ro(f, n.a[1]);
	u32 ci = e_cold(E, 1, id);
	if (ci >= ECOLD_MAX)
		return;
	imm(E, a_dp_i(c, AD_TST, 1, 0, ST, FL_FAIL), id);
	e_cold_br(E, ci, AC_NE);
	s32 fo = fpscr_ofs();
	e_chk(E, a_ldr(c, IP, A32_BASE, fo), "fpscr out of reach", id);
	imm(E, a_dp_i(c, AD_BIC, 0, IP, IP, FPSCR_FI | FPSCR_FR), id);
	imm(E, a_dp_i(c, AD_AND, 0, LR, ST, FPSCR_FI | FPSCR_FR), id);
	a_dp(c, AD_ORR, 0, IP, IP, a_reg(LR));
	imm(E, a_dp_i(c, AD_AND, 0, LR, ST, FPSCR_FI), id);
	a_mov(c, LR, a_reg(LR, AS_LSL, 8));
	a_dp(c, AD_BIC, 1, LR, LR, a_reg(IP));
	imm(E, a_dp_i(c, AD_ORR, 0, IP, IP, FPSCR_FX, AC_NE), id);
	imm(E, a_dp_i(c, AD_AND, 0, LR, ST, FPSCR_FI), id);
	a_dp(c, AD_ORR, 0, IP, IP, a_reg(LR, AS_LSL, 8));
	//the summary : vx = any vx* , fex 0
	imm(E, a_dp_i(c, AD_BIC, 0, IP, IP, FPSCR_VX | FPSCR_FEX), id);
	imm(E, a_dp_i(c, AD_TST, 1, 0, IP, 0x01F80000), id);
	imm(E, a_dp_i(c, AD_ORR, 0, IP, IP, FPSCR_VX, AC_NE), id);
	imm(E, a_dp_i(c, AD_TST, 1, 0, IP, 0x700), id);
	imm(E, a_dp_i(c, AD_ORR, 0, IP, IP, FPSCR_VX, AC_NE), id);
	e_chk(E, a_str(c, IP, A32_BASE, fo), "fpscr out of reach", id);
	u32 R = rres(f, id, 0);
	if (R != HR_NONE && hr_reg(R) != V)
		a_vmov_dd(c, hr_reg(R), V);
	E.cold[ci].back = c.len;
}

//---- --fp fast ----
static void to_single(cbuf& c, u32 d, u32 m = DX)
{
	a_vcvt_sd(c, S14, m);
	a_vcvt_ds(c, d, S14);
}
static u64 pow2_bits(s32 e)
{
	return (u64)(u32)(1023 + e) << 52;
}
static void e_ff(ectx& E, u32 id)
{
	const nfn& f = *E.f;
	const irn& n = f.n[id];
	cbuf& c = *E.c;
	const u32 x = f.aux[id];
	const u32 A = ro(f, n.a[0]), B = n.a[1] ? ro(f, n.a[1]) : 0, C = n.a[2] ? ro(f, n.a[2]) : 0;
	const u32 R = hr_reg(rres(f, id, 0));
	switch (n.op)
	{
	case OP_a32_ff2: {
		static void (*const op[4])(cbuf&, u32, u32, u32, u32) = { a_vadd, a_vsub, a_vmul, a_vdiv };
		op[x & 3](c, (x & 4) ? R : DX, A, B, AC_AL);
		if (!(x & 4))
			to_single(c, R);
		return;
	}
	case OP_a32_ff3: {
		//(the product in d31 : on the a9 quicker than in the result's register , an op into one of its operands waits)
		const u32 V = (x & 4) ? R : DX, T = (x & 2) ? DX : V;
		a_vmul(c, DX, A, B);
		if (x & 1)
			a_vsub(c, T, DX, C);
		else
			a_vadd(c, T, DX, C);
		if (x & 2)
			a_vneg(c, V, DX);
		if (!(x & 4))
			to_single(c, R);
		return;
	}
	case OP_a32_ff1:
		if (!x)
		{
			to_single(c, R, A);
			return;
		}
		if (x != 1)
			a_vsqrt(c, D7, A);
		e_chk(E, ap_vldr(c, E.pool, DX, pow2_bits(0)), "an fp constant", id);
		a_vdiv(c, x == 2 ? R : DX, DX, x == 1 ? A : D7);
		if (x != 2)
			to_single(c, R);
		return;
	case OP_a32_ffsel:
		a_vcmpz(c, A);
		fl_flags(c);
		if (R == B)
			a_vmov_dd(c, R, C, AC_LT);
		else
		{
			if (R != C)
				a_vmov_dd(c, R, C);
			a_vmov_dd(c, R, B, AC_GE);
		}
		return;
	case OP_a32_ffcmp:
		a_vcmp(c, A, B);
		fl_flags(c);
		a_mov(c, R, a_imm(2));
		a_mov(c, R, a_imm(8), AC_MI);
		a_mov(c, R, a_imm(4), AC_GT);
		a_mov(c, R, a_imm(1), AC_VS);
		return;
	case OP_a32_ffctiw:
		if (x & 2)
		{
			a_vcvt_id(c, R < 16 ? 2 * R : S14, A, true, x & 1);
			if (R >= 16)
				a_vmov_dd(c, R, D7);
			return;
		}
		//(d16 .. have no s registers)
		a_vcvt_id(c, R < 16 ? 2 * R : S14, A, true, x & 1);
		a_movk(c, IP, 0xFFF80000);
		a_vmov_dr(c, R < 16 ? R : D7, 1, IP);
		if (R >= 16)
			a_vmov_dd(c, R, D7);
		return;
	case OP_a32_fflds:
		a_vmov_sr(c, S14, A);
		a_vcvt_ds(c, R, S14);
		return;
	case OP_a32_ffsts:
		a_vcvt_sd(c, S14, A);
		a_vmov_rs(c, R, S14);
		return;
	case OP_a32_ffldd:
		a_vmov_drr(c, R, B, A);
		return;
	case OP_a32_ffldq: {
		s32 s = (s32)((x >> 3) << 26) >> 26;
		a_vmov_sr(c, S14, A);
		a_vcvt_di(c, s ? DX : R, S14, true);
		if (s)
		{
			e_chk(E, ap_vldr(c, E.pool, D7, pow2_bits(-s)), "an fp constant", id);
			a_vmul(c, R, DX, D7);
		}
		return;
	}
	case OP_a32_ffstq: {
		s32 s = (s32)((x >> 3) << 26) >> 26;
		u32 v = A;
		if (s)
		{
			e_chk(E, ap_vldr(c, E.pool, DX, pow2_bits(s)), "an fp constant", id);
			a_vmul(c, DX, DX, A);
			v = DX;
		}
		a_vcvt_id(c, S14, v, true, true);
		a_vmov_rs(c, R, S14);
		u32 bits = (x & 1) ? 16 : 8;
		if ((x & 7) >= 6)
		{
			a_ssat(c, R, bits, R);
			if (x & 1)
				a_uxth(c, R, R);
			else
				a_uxtb(c, R, R);
		}
		else
			a_usat(c, R, bits, R);
		return;
	}
	}
}

//---- --fp fast , f32 ----
bool a32_p_low(const nfn& f, u32 id, u32 k)
{
	const irn& n = f.n[id];
	const u32 x = f.aux[id];
	switch (n.op)
	{
	case OP_a32_fp2:
		return (x & 0xFF) == 3;
	case OP_a32_fp2x:
	case OP_a32_fp3x:
		return k == 1;
	case OP_a32_fppn:
		return !(x & 1);
	case OP_a32_hst32:
		//(above d15 by vst1 , that has no distance)
		return k == 1 && hma_d(f.pool[x]) != 0;
	case OP_a32_fmst:
		return k == 1 && okind(n.a[0]) != K_VAL;
	case OP_a32_fppk:
	case OP_a32_fppkd:
	case OP_a32_fs1:
	case OP_a32_fs2:
	case OP_a32_fs3:
	case OP_a32_fsrc:
	case OP_a32_fssel:
	case OP_a32_fcc:
	case OP_a32_fsctiw:
	case OP_a32_fsci:
	case OP_a32_fsbits:
	case OP_a32_fsstq:
	case OP_a32_ffcvs:
		return true;
	}
	return false;
}
//operand k of a row as an s register : its own , or a half of its pair (ps0 the high one)
static u32 so(const nfn& f, u32 id, u32 k)
{
	opnd o = f.n[id].a[k];
	u32 r = hreg_of(f, o);
	if (hcls_of(f, o) == A32C_P)
		return 2 * r + (((f.aux[id] >> (8 + k)) & 1) ^ 1);
	return r;
}
#define S15 15
#define Q3 3
//f32 bits of 2^e
static u32 pow2_s(s32 e)
{
	return (u32)(127 + e) << 23;
}
static s32 q_scale(u32 s)
{
	return (s32)(s << 26) >> 26;
}
//psq ints of a pair . in : d7's low word the loaded ints , widened to d6 , * 2^-scale . out : d6 = the pair * 2^scale ,
//toward zero , narrowed w/ saturation
static void e_fpq(ectx& E, u32 id, bool ld)
{
	const nfn& f = *E.f;
	cbuf& c = *E.c;
	const u32 t = f.aux[id] & 7, A = ro(f, f.n[id].a[0]), R = hr_reg(rres(f, id, 0));
	const s32 s = q_scale(f.aux[id] >> 3);
	const bool half = t & 1, uns = t < 6;
	if (ld)
	{
		a_vmov_sr(c, S14, A);
		if (!half)
			a_vmovl(c, Q3, D7, uns, 8);
		a_vmovl(c, Q3, half ? D7 : D6, uns, 16);
		a_vncvt(c, s < 0 ? D6 : R, D6, false, s > 0 ? s : 0);
		if (s < 0)
		{
			e_chk(E, ap_vldr_s(c, E.pool, S15, pow2_s(-s)), "an fp constant", id);
			a_vn3x(c, VN_MUL, R, D6, S15);
		}
		return;
	}
	u32 v = A;
	if (s < 0)
	{
		e_chk(E, ap_vldr_s(c, E.pool, S15, pow2_s(s)), "an fp constant", id);
		a_vn3x(c, VN_MUL, D6, A, S15);
		v = D6;
	}
	a_vncvt(c, D6, v, true, s > 0 ? s : 0);
	a_vqmovn(c, D6, Q3, half && uns, 16);
	if (!half)
		a_vqmovn(c, D6, Q3, uns, 8);
	a_vmov_rs(c, R, 2 * D6);
	if (!half)
		a_uxth(c, R, R);
}
//r11 - pa's word aligned part in vldr's reach : its base , the offset left
static u32 e_kea(cbuf& c, u32 pa, s32* ofs)
{
	u32 b = A32_BASE;
	*ofs = -(s32)(pa & 0x3FC);
	if (pa & 0x3FC00)
	{
		a_sub(c, IP, b, a_imm(pa & 0x3FC00));
		b = IP;
	}
	if (pa & 0x1FC0000)
	{
		a_sub(c, IP, b, a_imm(pa & 0x1FC0000));
		b = IP;
	}
	return b;
}
#if NGC_AOT
//a word at rn into both halves of d , one : into the high one alone (1.0 is in there)
void e_ldd(cbuf& c, u32 d, u32 rn, bool one)
{
	one ? a_vld1x(c, 2 * d + 1, rn) : a_vld1d(c, d, rn);
}
#endif
static void e_fmem(ectx& E, u32 id)
{
	const nfn& f = *E.f;
	const irn& n = f.n[id];
	cbuf& c = *E.c;
	const bool ld = n.op == OP_a32_fmld || n.op == OP_a32_fmld2, two = n.op == OP_a32_fmld2 || n.op == OP_a32_fmst2;
	//the s / d register
	const u32 v = ld ? hr_reg(rres(f, id, 0)) : two ? hreg_of(f, n.a[1])
	                                                : so(f, id, 1);
	if (is_kop(n.a[0]))
	{
		s32 o;
		u32 b = e_kea(c, kv(f, n.a[0]) + (two ? 4 : 0), &o);
#if NGC_AOT
		if (ld && !two && E.nat && hr_cls(rres(f, id, 0)) == A32C_P)
		{
			if (f.aux[id] & FMA_ONE)
				a_vone(c, v);
			if (o)
				e_chk(E, a_sub(c, IP, b, a_imm((u32)-o)), "a constant address", id);
			e_ldd(c, v, o ? (u32)IP : b, f.aux[id] & FMA_ONE);
			return;
		}
#endif
		if (ld && !two && hr_cls(rres(f, id, 0)) == A32C_P)
		{
			e_chk(E, a_ldr(c, IP, b, o), "a constant address", id);
			a_vdup_r(c, v, IP);
			return;
		}
		bool ok = two ? (ld ? a_vldr(c, v, b, o) : a_vstr(c, v, b, o)) : (ld ? a_vldr_s(c, v, b, o) : a_vstr_s(c, v, b, o));
		e_chk(E, ok, "a constant address", id);
		return;
	}
	u32 ea = hreg_of(f, n.a[0]);
	u16 mop = two ? (ld ? OP_fmldp : OP_fmstp) : (ld ? OP_ld32 : OP_st32);
	u32 vh = two ? mk_hr(A32C_D, v) : ld ? (u32)IP
	                                     : mk_hr(A32C_S, v);
	bool dup = false;
#if NGC_AOT
	dup = E.nat && ld && !two && hr_cls(rres(f, id, 0)) == A32C_P;
	if (dup && (f.aux[id] & FMA_ONE))
		a_vone(c, v);
#endif
	a_bic(c, IP, ea, a_imm(E.tmode ? 0x80000000 : gmem_ea_mask()));
	if (two || !ld || dup)
		a_sub(c, IP, A32_BASE, a_reg(IP));
	if (!E.tmode)
		rt_a32_fmsite(*E.b, mop, 0, !ld ? T_NONE : two ? T_V2F32
		                                               : T_I32,
		              f.gidx[id], jit_rem_at(f, id), ea, vh, two ? 8 : 4, ld, e_gpos(f, id), 0, f.aux[id] >> FMA_GO_SHIFT);
#if NGC_AOT
	if (E.nat)
		e_fault(E, id, e_gpos(f, id), f.aux[id] >> FMA_GO_SHIFT);
#endif
#if NGC_AOT
	if (dup)
		e_ldd(c, v, IP, f.aux[id] & FMA_ONE);
	else
#endif
	if (two)
		ld ? a_vld1(c, v, IP) : a_vst1(c, v, IP);
	else if (ld)
	{
		//(the word past the site finds a slow load's value in ip too)
		a_ldr(c, IP, A32_BASE, a_ixn(IP));
		if (hr_cls(rres(f, id, 0)) == A32C_P)
			a_vdup_r(c, v, IP);
		else
			a_vmov_sr(c, v, IP);
	}
	else
		a_vst1x(c, v, IP);
}
//R = (ps0 h , ps1 l) , s registers . whole d registers only : a pair read right after its halves were written alone waits
//for them (a72) . d7 scratch
static void e_pair(cbuf& c, u32 R, u32 h, u32 l)
{
	const u32 H = h >> 1, L = l >> 1;
	if (h == l)
		a_vdup(c, R, h);
	else if ((l & 1) && !(h & 1))
	{
		if (H == L)
			a_vn2(c, VN_REV, R, H);
		else
			a_vext1(c, R, L, H);
	}
	else if (l & 1)
	{
		//both the high halves
		if (R == L)
		{
			a_vdup(c, D7, h);
			a_vext1(c, R, L, D7);
			return;
		}
		if (R != H)
			a_vmov_dd(c, R, H);
		a_vsri32(c, R, L);
	}
	else if (!(h & 1))
	{
		if (R == H)
		{
			a_vdup(c, D7, l);
			a_vext1(c, R, D7, H);
			return;
		}
		if (R != L)
			a_vmov_dd(c, R, L);
		a_vsli32(c, R, H);
	}
	else if (H == L)
	{
		if (R != H)
			a_vmov_dd(c, R, H);
	}
	else if (R == L)
	{
		a_vdup(c, D7, h);
		a_vsli32(c, R, D7);
	}
	else
	{
		if (R != H)
			a_vmov_dd(c, R, H);
		a_vdup(c, D7, l);
		a_vsri32(c, R, D7);
	}
}
#if NGC_AOT
//.. by neon alone , h and l lanes of any d registers , d31 scratch
static void e_pairn(cbuf& c, u32 R, u32 h, u32 l)
{
	const u32 H = h >> 1, L = l >> 1;
	if (h == l)
		a_vdup(c, R, h);
	else if (!(h & 1) && (l & 1))
		H == L ? a_vn2(c, VN_REV, R, H) : a_vext1(c, R, L, H);
	else if (h & l & 1)
	{
		if (R == H)
			a_vsri32(c, R, L);
		else
		{
			a_vdup(c, DX, h);
			a_vext1(c, R, L, DX);
		}
	}
	else if (!((h | l) & 1))
	{
		if (R == L)
			a_vsli32(c, R, H);
		else
		{
			a_vdup(c, DX, l);
			a_vext1(c, R, DX, H);
		}
	}
	else if (H == L)
	{
		if (R != H)
			a_vmov_dd(c, R, H);
	}
	else
	{
		a_vext1(c, DX, H, L);
		a_vn2(c, VN_REV, R, DX);
	}
}
//.. for the a9 , it has no such wait : each half by itself , one : ps1 is 1.0
static void e_pair9(cbuf& c, u32 R, u32 h, u32 l, bool one)
{
	const u32 lo = 2 * R, hi = lo + 1;
	if (!one && h == l && h >> 1 != R)
		a_vdup(c, R, h);
	else if (!one && h == lo && l == hi)
		a_vn2(c, VN_REV, R, R);
	else
	{
		const bool first = !one && l == hi;
		if (first)
			a_vmov_ss(c, lo, l);
		if (h != hi)
			a_vmov_ss(c, hi, h);
		if (one)
			a_vmov_si(c, lo, 0x70);
		else if (!first && l != lo)
			a_vmov_ss(c, lo, l);
	}
}
#endif
//f32 pin v into slot s , fl : if flag fl - 1 is set . r12 d7
void a32_emit_f32st(ectx& E, u32 id, u32 s, u32 v, u32 fl)
{
	cbuf& c = *E.c;
	u32 cc = fl ? AC_NE : AC_AL;
	if (fl)
	{
		a_ldr(c, IP, A_SP, PFLG_AT(E) + 4 * (fl - 1));
		a_cmp(c, IP, a_imm(0));
	}
	a_vcvt_ds(c, D7, v, cc);
	e_chk(E, a_vstr(c, D7, A32_BASE, a32_cofs(slot_inf(s).ofs), cc), "a slot out of reach", id);
}
static void e_fs(ectx& E, u32 id)
{
	const nfn& f = *E.f;
	const irn& n = f.n[id];
	cbuf& c = *E.c;
	for (u32 k = 0; k < 4; k++)
		if (const u32 h = k == 3 ? (kOps[n.op].nr ? f.hreg[id][0] : (u32)HR_NONE) : k < kOps[n.op].na && okind(n.a[k]) == K_VAL ? f.hreg[val_id(n.a[k])][val_res(n.a[k])]
		                                                                                                                        : (u32)HR_NONE;
		    h != HR_NONE && hr_cls(h) == A32C_P && hr_reg(h) >= 16 && a32_p_low(f, id, k))
			e_fail(E, "a half of a register that has none", id);
	const u32 x = f.aux[id] & 0xFF;
	const u32 R = kOps[n.op].nr ? hr_reg(rres(f, id, 0)) : 0;
	switch (n.op)
	{
	case OP_a32_ffcvs:
		a_vcvt_ds(c, R, so(f, id, 0));
		return;
	case OP_a32_ffcvd:
		a_vcvt_sd(c, R, ro(f, n.a[0]));
		return;
	case OP_a32_fclean:
		return;
	case OP_a32_pflg: {
		//(set : anything but 0 , sp)
		bool set = (f.aux[id] >> 16) & 1;
		if (!set)
			a_movk(c, IP, 0);
		for (u32 m = f.aux[id] & 0xFFFF; m; m &= m - 1)
			a_str(c, set ? (u32)A_SP : (u32)IP, A_SP, PFLG_AT(E) + 4 * __builtin_ctz(m));
		return;
	}
	case OP_a32_fpst:
		a32_emit_f32st(E, id, slot_of(n.a[0]), ro(f, n.a[1]), x + 1);
		return;
	case OP_a32_fs2:
		a_vs3(c, VS_ADD + (x & 3), R, so(f, id, 0), so(f, id, 1));
		return;
	case OP_a32_fs3: {
		//R = c : a * b + c , a * b - c , -(a * b + c) , c - a * b
		static const u8 op[4] = { VS_MLA, VS_NMLS, VS_NMLA, VS_MLS };
		a_vs3(c, op[x & 3], R, so(f, id, 0), so(f, id, 1));
		return;
	}
	case OP_a32_fd3: {
		static const u8 op[4] = { VS_MLA, VS_NMLS, VS_NMLA, VS_MLS };
		a_vmla(c, op[x & 3], R, ro(f, n.a[0]), ro(f, n.a[1]));
		return;
	}
	case OP_a32_fs1: {
		u32 A = so(f, id, 0);
		if (x == 3)
		{
			a_vmov_ss(c, R, A);
			return;
		}
		if (x)
			a_vs2(c, VS_ABS, R, A);
		if (x != 1)
			a_vs2(c, VS_NEG, R, x ? R : A);
		return;
	}
	case OP_a32_fsrc: {
		u32 A = so(f, id, 0);
		if (x == 5)
		{
			a_vs2(c, VS_SQRT, R, A);
			return;
		}
		a_vmov_si(c, S14, 0x70);
		if (x == 4)
		{
			a_vs2(c, VS_SQRT, S15, A);
			A = S15;
		}
		a_vs3(c, VS_DIV, R, S14, A);
		return;
	}
	case OP_a32_fssel:
		a_vcmpz_s(c, so(f, id, 0));
		fl_flags(c);
		a_vmov_ss(c, R, so(f, id, 1), AC_GE);
		return;
	case OP_a32_fcc:
		if (hcls_of(f, n.a[0]) == A32C_D)
			a_vcmp(c, ro(f, n.a[0]), ro(f, n.a[1]));
		else
			a_vs2(c, VS_CMP, so(f, id, 0), so(f, id, 1));
		fl_flags(c);
		return;
	case OP_a32_fcrw:
		//aux 1 : the nibble
		a_mov(c, R, a_imm(x ? 2 : 0x10000));
		a_mov(c, R, a_imm(x ? 8 : 1), AC_MI);
		a_mov(c, R, a_imm(x ? 4 : 0x100), AC_GT);
		a_mov(c, R, a_imm(x ? 1 : 0x1000000), AC_VS);
		return;
	case OP_a32_fsctiw:
		if (x & 2)
		{
			//(d16 .. have no s registers : neon's , of two)
			const u32 A = so(f, id, 0);
			if (R >= 16 && (x & 1) && !(A & 1))
			{
				a_vncvt(c, R, A >> 1, true, 0);
				return;
			}
			a_vcvt_is(c, R < 16 ? 2 * R : S14, A, x & 1);
			if (R >= 16)
				a_vmov_dd(c, R, D7);
			return;
		}
		if (x & 1)
		{
			//(whole d registers , the high word a nan's)
			u32 A = so(f, id, 0);
			if (A & 1)
			{
				a_vncvt(c, D7, A >> 1, true, 0);
				a_vones(c, R);
				a_vext1(c, R, D7, R);
			}
			else
			{
				a_vncvt(c, R, A >> 1, true, 0);
				a_vones(c, D7);
				a_vsli32(c, R, D7);
			}
			return;
		}
		a_vcvt_is(c, S14, so(f, id, 0), x & 1);
		a_movk(c, IP, 0xFFF80000);
		a_vmov_sr(c, S15, IP);
		a_vmov_dd(c, R, D7);
		return;
	case OP_a32_fsbits:
		a_vmov_rs(c, R, so(f, id, 0));
		return;
	case OP_a32_fsldq: {
		const u32 t = x & 7, A = ro(f, n.a[0]);
		const s32 s = q_scale(f.aux[id] >> 3);
		if (t < 4)
		{
			//the bits of an f32
			a_vmov_sr(c, R, A);
			return;
		}
		if (t == 6)
			a_sxtb(c, IP, A);
		else if (t == 7)
			a_sxth(c, IP, A);
		a_vmov_sr(c, R, t >= 6 ? (u32)IP : A);
		if (s > 0)
			a_vcvt_fx(c, R, false, s);
		else
			a_vcvt_si(c, R, R);
		if (s < 0)
		{
			e_chk(E, ap_vldr_s(c, E.pool, S14, pow2_s(-s)), "an fp constant", id);
			a_vs3(c, VS_MUL, R, R, S14);
		}
		return;
	}
	case OP_a32_fsstq: {
		const u32 t = x & 7, bits = (t & 1) ? 16 : 8;
		const s32 s = q_scale(f.aux[id] >> 16);
		u32 A = so(f, id, 0);
		if (s < 0)
		{
			e_chk(E, ap_vldr_s(c, E.pool, S14, pow2_s(s)), "an fp constant", id);
			a_vs3(c, VS_MUL, S14, S14, A);
			A = S14;
		}
		else if (s > 0)
		{
			a_vmov_ss(c, S14, A);
			a_vcvt_fx(c, S14, true, s);
		}
		if (s <= 0)
			a_vcvt_is(c, S14, A, true);
		a_vmov_rs(c, R, S14);
		if (t < 6)
			a_usat(c, R, bits, R);
		else
		{
			a_ssat(c, R, bits, R);
			(t & 1) ? a_uxth(c, R, R) : a_uxtb(c, R, R);
		}
		return;
	}
	case OP_a32_fp2: {
		u32 A = ro(f, n.a[0]), B = ro(f, n.a[1]);
		if (x == 3)
			for (u32 k = 0; k < 2; k++)
				a_vs3(c, VS_DIV, 2 * R + k, 2 * A + k, 2 * B + k);
		else
			a_vn3(c, x == 4 ? (u32)VN_PADD : VN_ADD + x, R, x == 4 ? B : A, x == 4 ? A : B);
		return;
	}
	case OP_a32_fp2x:
		a_vn3x(c, VN_MUL, R, ro(f, n.a[0]), so(f, id, 1));
		return;
	case OP_a32_fp3:
	case OP_a32_fp3x: {
		//R = c . aux 1 , 2 : what is left negated
		u32 op = (x == 0 || x == 2) ? VN_MLA : VN_MLS;
		if (n.op == OP_a32_fp3)
			a_vn3(c, op, R, ro(f, n.a[0]), ro(f, n.a[1]));
		else
			a_vn3x(c, op, R, ro(f, n.a[0]), so(f, id, 1));
		if (x == 1 || x == 2)
			a_vn2(c, VN_NEG, R, R);
		return;
	}
	case OP_a32_fp1: {
		u32 A = ro(f, n.a[0]);
		if (x)
			a_vn2(c, VN_ABS, R, A);
		if (x != 1)
			a_vn2(c, VN_NEG, R, x ? R : A);
		return;
	}
	case OP_a32_fpsel:
		a_vn2(c, VN_GE0, D7, ro(f, n.a[0]));
		a_vn3(c, VN_BSL, D7, ro(f, n.a[1]), ro(f, n.a[2]));
		a_vmov_dd(c, R, D7);
		return;
	case OP_a32_fppk:
#if NGC_AOT
		if (E.nat)
		{
			const bool one = is_kop(n.a[1]);
			e_pair9(c, R, so(f, id, 0), one ? 0 : so(f, id, 1), one);
			return;
		}
#endif
		if (is_kop(n.a[1]))
		{
			//(HF_SCR keeps it out of there)
			if (so(f, id, 0) >> 1 == D7)
				e_fail(E, "the lane is in the scratch", id);
			a_vone(c, D7);
			e_pair(c, R, so(f, id, 0), 2 * D7 + 1);
			return;
		}
		e_pair(c, R, so(f, id, 0), so(f, id, 1));
		return;
#if NGC_AOT
	case OP_a32_fppn: {
		const bool one = is_kop(n.a[1]);
		if (!(x & 1))
			e_pair9(c, R, so(f, id, 0), one ? 0 : so(f, id, 1), one);
		else if (one)
			e_fail(E, "a constant that is none", id);
		else
			e_pairn(c, R, so(f, id, 0), so(f, id, 1));
		return;
	}
	case OP_a32_fpin:
		(x & 1) ? a_vsli32(c, R, ro(f, n.a[1])) : a_vsri32(c, R, ro(f, n.a[1]));
		return;
#endif
	case OP_a32_fsci:
		a_vcvt_is(c, R, so(f, id, 0), x & 1);
		return;
	case OP_a32_ffci:
		a_vcvt_id(c, R, ro(f, n.a[0]), true, x & 1);
		return;
	case OP_a32_fppkd: {
		u32 h = ro(f, n.a[0]), l = ro(f, n.a[1]);
		if (h == l)
		{
			a_vcvt_sd(c, 2 * R, h);
			a_vdup(c, R, 2 * R);
		}
		else if (l == R)
		{
			a_vcvt_sd(c, 2 * R, l);
			a_vcvt_sd(c, 2 * R + 1, h);
		}
		else
		{
			a_vcvt_sd(c, 2 * R + 1, h);
			a_vcvt_sd(c, 2 * R, l);
		}
		return;
	}
	case OP_a32_fpldq:
	case OP_a32_fpstq:
		e_fpq(E, id, n.op == OP_a32_fpldq);
		return;
	}
	e_fmem(E, id);
}

bool a32_emit_fp(ectx& E, u32 id)
{
	const nfn& f = *E.f;
	const irn& n = f.n[id];
	cbuf& c = *E.c;
	if (n.op >= OP_a32_ffcvs && n.op <= OP_a32_ffci)
	{
		e_fs(E, id);
		return true;
	}
	if (n.op >= OP_a32_ff2 && n.op <= OP_a32_ffstq)
	{
		e_ff(E, id);
		return true;
	}
	switch (n.op)
	{
	case OP_h_const: {
		//an f64 : a pool word pair
		u64 v = f.aux[id] | (okind(n.a[0]) == K_POOL ? f.pool[pool_idx(n.a[0])] : 0);
		u32 cls = hr_cls(f.hreg[id][0]);
		if (cls == A32C_S)
		{
			u32 x = (u32)v, r = hr_reg(f.hreg[id][0]), e = (x >> 25) & 0x3F;
			//vmov's imm8 : abcdefgh = a ~b bbbbb cdefgh 0..
			if (!(x & 0x7FFFF) && (e == 0x1F || e == 0x20))
				a_vmov_si(c, r, ((x >> 24) & 0x80) | (e == 0x1F) << 6 | ((x >> 19) & 0x3F));
			else
				e_chk(E, ap_vldr_s(c, E.pool, r, x), "an fp constant", id);
			return true;
		}
		if (cls != A32C_D && cls != A32C_P)
			return false;
#if NGC_AOT
		if (const u32 x = (u32)v, e = (x >> 25) & 0x3F; E.nat && cls == A32C_P && x == v >> 32 && !(x & 0x7FFFF) && (e == 0x1F || e == 0x20))
		{
			a_vn_fimm(c, hr_reg(f.hreg[id][0]), ((x >> 24) & 0x80) | (e == 0x1F) << 6 | ((x >> 19) & 0x3F));
			return true;
		}
#endif
		e_chk(E, ap_vldr(c, E.pool, hr_reg(f.hreg[id][0]), v), "an fp constant", id);
		return true;
	}
	case OP_a32_fpev2:
	case OP_a32_fpevp:
	case OP_a32_fpev1: {
#if NGC_AOT
		//(more than the row may take)
		if (E.nat)
		{
			const u32 ci = e_cold(E, 0, id);
			if (ci >= ECOLD_MAX)
				return true;
			e_cold_br(E, ci, AC_AL);
			E.cold[ci].back = c.len;
			return true;
		}
#endif
		u64 pw = f.pool[f.aux[id]];
		e_fpev(E, id, (u32)(pw >> 32), (u32)pw);
		return true;
	}
	case OP_a32_fla:
	case OP_a32_fla3:
	case OP_a32_fla1:
		e_fla(E, id);
		return true;
	case OP_a32_fpx:
	case OP_a32_fpx1:
		e_fpx(E, id);
		return true;
	case OP_a32_fpxc:
		e_fpxc(E, id);
		return true;
	case OP_a32_flchk:
		e_flchk(E, id);
		return true;
	case OP_a32_fsign: {
		u32 R = hr_reg(rres(f, id, 0)), A = ro(f, n.a[0]);
		if (f.aux[id] == 0)
			a_vneg(c, R, A);
		else
		{
			a_vabs(c, R, A);
			if (f.aux[id] == 2)
				a_vneg(c, R, R);
		}
		return true;
	}
	case OP_a32_fcut: {
		u32 R = hr_reg(rres(f, id, 0)), A = ro(f, n.a[0]);
		a_vmov_rd(c, IP, A, 0);
		imm(E, a_dp_i(c, AD_AND, 0, IP, IP, 0xE0000000), id);
		if (R != A)
			a_vmov_dd(c, R, A);
		a_vmov_dr(c, R, 0, IP);
		return true;
	}
	case OP_a32_fword:
		a_vmov_rd(c, hr_reg(rres(f, id, 0)), ro(f, n.a[0]), f.aux[id] ? 1 : 0);
		return true;
	case OP_a32_fsts:
		e_fsts(E, id);
		return true;
	case OP_a32_flds:
		e_flds(E, id);
		return true;
	case OP_a32_fldd:
		e_fldd(E, id);
		return true;
	case OP_a32_fcmp:
		e_fcmp(E, id);
		return true;
	case OP_a32_fld:
		e_fld(E, id);
		return true;
	case OP_a32_fctiw:
		e_fctiw(E, id);
		return true;
	case OP_a32_fpx1i:
		e_fpx1i(E, id);
		return true;
	case OP_a32_al4: {
		u32 ci = e_cold(E, 2, id);
		if (ci >= ECOLD_MAX)
			return true;
		imm(E, a_dp_i(c, AD_TST, 1, 0, ro(f, n.a[0]), 3), id);
		e_cold_br(E, ci, AC_NE);
		E.cold[ci].back = c.len;
		return true;
	}
	}
	return false;
}
//a native row's tail : the M op's eval on the saved registers , back
void a32_emit_fp_tail(ectx& E, u32 i)
{
	const nfn& f = *E.f;
	cbuf& c = *E.c;
	u32 id = E.cold[i].id;
	if (E.cold[i].kind == 2)
	{
		//al4 : the evcall site (raises , leaves)
		u32 ea = ro(f, f.n[id].a[0]);
#if NGC_AOT
		if (E.nat)
		{
			an_c_al4(E, id, ea, f.aux[id], 0);
			return;
		}
#endif
		//(registers over blocks : r0 may be one of the map's)
		const bool gra = (f.props & P_GRA) != 0;
		if (gra)
			e_smap_st(E, id);
		if (ea != A_R0)
			a_mov(c, A_R0, a_reg(ea));
		if (!gra)
			e_smap_st(E, id);
		if (E.tmode)
			e_site(E, id, 5, 0, 0, OP_al4 | (u32)T_NONE << 16, f.aux[id]);
		else
			rt_a32_evcall(*E.b, OP_al4, f.aux[id], T_NONE, f.gidx[id], jit_rem_at(f, id));
		e_chk(E, a_b(c, c.at + E.cold[i].back), "a cold tail out of reach", id);
		return;
	}
	u64 pw = f.pool[f.aux[id]];
	e_fpev(E, id, (u32)(pw >> 32), (u32)pw);
	e_chk(E, a_b(*E.c, E.c->at + E.cold[i].back), "a cold tail out of reach", id);
}
