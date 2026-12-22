//fp / ps lifters (owner : lift_fp module) , level B landing 1 ("B exact" , design 10.5) . the M ops are rows in
//ops_fp.def , evals in ops_fp.cpp , tests in tests/jit_fp_test.cpp . an insn is lanes (pure , each w/ its st) and one
//commit (fpx* : the fpscr , or the interpreter when a st says FAIL) ; the commit's cold path reads the lanes of frA ,
//frB , frC from the context , so they are flushed before it . compiled only w/ MT_FP and MT_FPX0 (no fp unavailable ,
//no enabled exception , rn = nearest) and acc >= 2 ; ps ops w/ MT_PSE . Rc = 1 , fres frsqrte ps_res ps_rsqrte fsel
//ps_sel mffs mtfs* mcrfs fdiv psq_* and an insn whose commit failed FPX_MAXFAIL times (HINT_FPX) : interp
#include "lift.h"
#include "jit_hint.h"
#include "gc/mem/gmem.h"
#include "gc/mem/gpipe.h"
#include "gc/gekko/mtag.h"

//insn fields
#define I_D(op) (((op) >> 21) & 31)
#define I_A(op) (((op) >> 16) & 31)
#define I_B(op) (((op) >> 11) & 31)
#define I_C(op) (((op) >> 6) & 31)
#define I_SI(op) ((s32)(s16)(op))

//---- values ----
static opnd ps0(lctx& L, u32 r)
{
	return l_rd(L, s_ps0(r));
}
static opnd ps1(lctx& L, u32 r)
{
	return l_rd(L, s_ps1(r));
}
static opnd or32(lctx& L, opnd a, opnd b)
{
	return l_emit(L, OP_or, T_I32, a, b);
}
//the M op can go native here
static bool fp_ok(lctx& L, bool ps)
{
	u32 m = L.f.mtag;
	if (L.p.acc < 2 || !(m & MT_FP) || !(m & MT_FPX0) || (ps && !(m & MT_PSE)))
		return false;
	return !hint_has(L.gpc, HINT_FPX, FPX_MAXFAIL);
}
//Rc = 1 : interp (cr1)
static bool fp_okrc(lctx& L, bool ps)
{
	return !(L.op & 1) && fp_ok(L, ps);
}
//the lanes the interpreter reads on a fail , into the context
static void flush3(lctx& L, u32 a, u32 b, u32 c, bool both)
{
	u32 r[3] = { a, b, c };
	for (u32 i = 0; i < 3; i++)
		if (r[i] < 32)
		{
			l_flush(L, s_ps0(r[i]));
			if (both)
				l_flush(L, s_ps1(r[i]));
		}
}
#define NOR 32

//---- arithmetic ----
//a lane of kind k (the a / b / c fields as the interpreter names them) , *st its status
static opnd lane(lctx& L, u16 k, opnd a, opnd b, opnd c, opnd* st)
{
	opnd v;
	switch (k)
	{
	case OP_fl_mul:
		v = l_emit(L, k, T_F64, a, c);
		break;
	case OP_fl_madd:
	case OP_fl_msub:
		v = l_emit(L, k, T_F64, a, c, b);
		break;
	case OP_fl_rsp:
		v = l_emit(L, k, T_F64, b);
		break;
	default:
		v = l_emit(L, k, T_F64, a, b);
		break;
	}
	*st = l_res1(v);
	return v;
}
//which fields an M lane op reads
static void fields(u16 k, bool* ua, bool* ub, bool* uc)
{
	*ua = k != OP_fl_rsp;
	*ub = k != OP_fl_mul;
	*uc = k == OP_fl_mul || k == OP_fl_madd || k == OP_fl_msub;
}

//scalar singles : one lane , both lanes of frD get it (single valued operands) , n : negated
static bool l_fs(lctx& L, u16 k, bool n)
{
	if (!fp_okrc(L, false))
		return false;
	bool ua, ub, uc;
	fields(k, &ua, &ub, &uc);
	u32 A = I_A(L.op), B = I_B(L.op), C = I_C(L.op), D = I_D(L.op);
	opnd st;
	opnd v = lane(L, k, ua ? ps0(L, A) : 0, ub ? ps0(L, B) : 0, uc ? ps0(L, C) : 0, &st);
	if (n)
		v = l_emit(L, OP_fneg_b, T_F64, v);
	flush3(L, ua ? A : NOR, ub ? B : NOR, uc ? C : NOR, false);
	if (k == OP_fl_rsp)
	{
		//ps1 : frB cut to 24 bits (the same value for a single)
		opnd v1 = l_emit(L, OP_fcut, T_F64, ps0(L, B));
		opnd r = l_emit(L, OP_fpx2, T_F64, st, v, v1, L.op);
		l_wr(L, s_ps0(D), r);
		l_wr(L, s_ps1(D), l_res1(r));
		return true;
	}
	opnd r = l_emit(L, OP_fpx2s, T_F64, st, v, 0, L.op);
	l_wr(L, s_ps0(D), r);
	l_wr(L, s_ps1(D), l_res1(r));
	return true;
}
static bool l_fadds(lctx& L)
{
	return l_fs(L, OP_fl_add, false);
}
static bool l_fsubs(lctx& L)
{
	return l_fs(L, OP_fl_sub, false);
}
static bool l_fmuls(lctx& L)
{
	return l_fs(L, OP_fl_mul, false);
}
static bool l_fdivs(lctx& L)
{
	return l_fs(L, OP_fl_div, false);
}
static bool l_fmadds(lctx& L)
{
	return l_fs(L, OP_fl_madd, false);
}
static bool l_fmsubs(lctx& L)
{
	return l_fs(L, OP_fl_msub, false);
}
static bool l_fnmadds(lctx& L)
{
	return l_fs(L, OP_fl_madd, true);
}
static bool l_fnmsubs(lctx& L)
{
	return l_fs(L, OP_fl_msub, true);
}
static bool l_frsp(lctx& L)
{
	return l_fs(L, OP_fl_rsp, false);
}

//ps : two lanes , cs : the c of both lanes from lane cs - 1 of frC (muls0/1 , madds0/1)
static bool l_ps(lctx& L, u16 k, bool n, u32 cs)
{
	if (!fp_okrc(L, true))
		return false;
	bool ua, ub, uc;
	fields(k, &ua, &ub, &uc);
	u32 A = I_A(L.op), B = I_B(L.op), C = I_C(L.op), D = I_D(L.op);
	opnd c0 = 0, c1 = 0;
	if (uc)
	{
		c0 = cs == 2 ? ps1(L, C) : ps0(L, C);
		c1 = cs == 1 ? ps0(L, C) : ps1(L, C);
	}
	opnd s0, s1;
	opnd v0 = lane(L, k, ua ? ps0(L, A) : 0, ub ? ps0(L, B) : 0, c0, &s0);
	opnd v1 = lane(L, k, ua ? ps1(L, A) : 0, ub ? ps1(L, B) : 0, c1, &s1);
	if (n)
	{
		v0 = l_emit(L, OP_fneg_b, T_F64, v0);
		v1 = l_emit(L, OP_fneg_b, T_F64, v1);
	}
	opnd st = or32(L, s0, s1);
	flush3(L, ua ? A : NOR, ub ? B : NOR, uc ? C : NOR, true);
	opnd r = l_emit(L, OP_fpx2, T_F64, st, v0, v1, L.op);
	l_wr(L, s_ps0(D), r);
	l_wr(L, s_ps1(D), l_res1(r));
	return true;
}
static bool l_ps_add(lctx& L)
{
	return l_ps(L, OP_fl_add, false, 0);
}
static bool l_ps_sub(lctx& L)
{
	return l_ps(L, OP_fl_sub, false, 0);
}
static bool l_ps_mul(lctx& L)
{
	return l_ps(L, OP_fl_mul, false, 0);
}
static bool l_ps_div(lctx& L)
{
	return l_ps(L, OP_fl_div, false, 0);
}
static bool l_ps_madd(lctx& L)
{
	return l_ps(L, OP_fl_madd, false, 0);
}
static bool l_ps_msub(lctx& L)
{
	return l_ps(L, OP_fl_msub, false, 0);
}
static bool l_ps_nmadd(lctx& L)
{
	return l_ps(L, OP_fl_madd, true, 0);
}
static bool l_ps_nmsub(lctx& L)
{
	return l_ps(L, OP_fl_msub, true, 0);
}
static bool l_ps_muls0(lctx& L)
{
	return l_ps(L, OP_fl_mul, false, 1);
}
static bool l_ps_muls1(lctx& L)
{
	return l_ps(L, OP_fl_mul, false, 2);
}
static bool l_ps_madds0(lctx& L)
{
	return l_ps(L, OP_fl_madd, false, 1);
}
static bool l_ps_madds1(lctx& L)
{
	return l_ps(L, OP_fl_madd, false, 2);
}

//ps_sum0 : d0 = a0 + b1 , d1 = c1 ; ps_sum1 : d0 = c0 , d1 = a0 + b1 (fprf of d1) . the c lane a plain move
static bool l_ps_sum(lctx& L, bool one)
{
	if (!fp_okrc(L, true))
		return false;
	u32 A = I_A(L.op), B = I_B(L.op), C = I_C(L.op), D = I_D(L.op);
	opnd s;
	opnd v = lane(L, OP_fl_add, ps0(L, A), ps1(L, B), 0, &s);
	opnd c = one ? ps0(L, C) : ps1(L, C);
	opnd st = or32(L, s, l_emit(L, OP_fl_plain, T_I32, c));
	flush3(L, A, B, C, true);
	opnd r = one ? l_emit(L, OP_fpx2r, T_F64, st, c, v, L.op) : l_emit(L, OP_fpx2, T_F64, st, v, c, L.op);
	l_wr(L, s_ps0(D), r);
	l_wr(L, s_ps1(D), l_res1(r));
	return true;
}
static bool l_ps_sum0(lctx& L)
{
	return l_ps_sum(L, false);
}
static bool l_ps_sum1(lctx& L)
{
	return l_ps_sum(L, true);
}

//doubles : fadd fsub (fast2sum) , fmul (dekker) , fmadd fmsub (an exact product) ; ps1 kept
static bool l_fd(lctx& L, u16 k, bool n)
{
	if (!fp_okrc(L, false))
		return false;
	u32 A = I_A(L.op), B = I_B(L.op), C = I_C(L.op), D = I_D(L.op);
	opnd v;
	bool ub = k != OP_fl_dmul, uc = k != OP_fl_dadd && k != OP_fl_dsub;
	if (k == OP_fl_dmul)
		v = l_emit(L, k, T_F64, ps0(L, A), ps0(L, C));
	else if (uc)
		v = l_emit(L, k, T_F64, ps0(L, A), ps0(L, C), ps0(L, B));
	else
		v = l_emit(L, k, T_F64, ps0(L, A), ps0(L, B));
	opnd st = l_res1(v);
	if (n)
		v = l_emit(L, OP_fneg_b, T_F64, v);
	flush3(L, A, ub ? B : NOR, uc ? C : NOR, false);
	l_wr(L, s_ps0(D), l_emit(L, OP_fpx1, T_F64, st, v, 0, L.op));
	return true;
}
static bool l_fadd(lctx& L)
{
	return l_fd(L, OP_fl_dadd, false);
}
static bool l_fsub(lctx& L)
{
	return l_fd(L, OP_fl_dsub, false);
}
static bool l_fmul(lctx& L)
{
	return l_fd(L, OP_fl_dmul, false);
}
static bool l_fmadd(lctx& L)
{
	return l_fd(L, OP_fl_dmadd, false);
}
static bool l_fmsub(lctx& L)
{
	return l_fd(L, OP_fl_dmsub, false);
}
static bool l_fnmadd(lctx& L)
{
	return l_fd(L, OP_fl_dmadd, true);
}
static bool l_fnmsub(lctx& L)
{
	return l_fd(L, OP_fl_dmsub, true);
}

//---- moves ----
//fmr fneg fabs fnabs : ps0 <- frB's bits (sign op k , 0 : none) , a denormal (its mark) fails
static bool l_fmove(lctx& L, u16 k)
{
	if (!fp_okrc(L, false))
		return false;
	u32 B = I_B(L.op), D = I_D(L.op);
	opnd b = ps0(L, B);
	opnd st = l_emit(L, OP_fl_den, T_I32, b);
	opnd v = k ? l_emit(L, k, T_F64, b) : b;
	flush3(L, B, NOR, NOR, false);
	l_wr(L, s_ps0(D), l_emit(L, OP_fpx1n, T_F64, st, v, 0, L.op));
	return true;
}
static bool l_fmr(lctx& L)
{
	return l_fmove(L, 0);
}
static bool l_fneg(lctx& L)
{
	return l_fmove(L, OP_fneg_b);
}
static bool l_fabs(lctx& L)
{
	return l_fmove(L, OP_fabs_b);
}
static bool l_fnabs(lctx& L)
{
	return l_fmove(L, OP_fnabs_b);
}

//ps moves (ps_move) : two lanes , both plain . x / y : the lanes (0 ps0 , 1 ps1) of frA / frB , sign op k on frB's
static bool l_psmove(lctx& L, bool merge, u32 x, u32 y, u16 k)
{
	if (!fp_okrc(L, true))
		return false;
	u32 A = I_A(L.op), B = I_B(L.op), D = I_D(L.op);
	opnd v0, v1;
	if (merge)
	{
		v0 = x ? ps1(L, A) : ps0(L, A);
		v1 = y ? ps1(L, B) : ps0(L, B);
	}
	else
	{
		v0 = ps0(L, B);
		v1 = ps1(L, B);
		if (k)
		{
			v0 = l_emit(L, k, T_F64, v0);
			v1 = l_emit(L, k, T_F64, v1);
		}
	}
	opnd st = or32(L, l_emit(L, OP_fl_plain, T_I32, v0), l_emit(L, OP_fl_plain, T_I32, v1));
	flush3(L, merge ? A : NOR, B, NOR, true);
	opnd r = l_emit(L, OP_fpx2n, T_F64, st, v0, v1, L.op);
	l_wr(L, s_ps0(D), r);
	l_wr(L, s_ps1(D), l_res1(r));
	return true;
}
static bool l_ps_mr(lctx& L)
{
	return l_psmove(L, false, 0, 0, 0);
}
static bool l_ps_neg(lctx& L)
{
	return l_psmove(L, false, 0, 0, OP_fneg_b);
}
static bool l_ps_abs(lctx& L)
{
	return l_psmove(L, false, 0, 0, OP_fabs_b);
}
static bool l_ps_nabs(lctx& L)
{
	return l_psmove(L, false, 0, 0, OP_fnabs_b);
}
static bool l_ps_merge00(lctx& L)
{
	return l_psmove(L, true, 0, 0, 0);
}
static bool l_ps_merge01(lctx& L)
{
	return l_psmove(L, true, 0, 1, 0);
}
static bool l_ps_merge10(lctx& L)
{
	return l_psmove(L, true, 1, 0, 0);
}
static bool l_ps_merge11(lctx& L)
{
	return l_psmove(L, true, 1, 1, 0);
}

//---- compares , conversions ----
//fcmpu (ps 0) , ps_cmp*0 (ps 1) , ps_cmp*1 (ps 2) : cr[crfD] and fpcc , unordered fails
static bool l_fcmp(lctx& L, u32 ps)
{
	if (!fp_ok(L, ps != 0))
		return false;
	u32 A = I_A(L.op), B = I_B(L.op), F = (L.op >> 23) & 7;
	opnd a = ps == 2 ? ps1(L, A) : ps0(L, A);
	opnd b = ps == 2 ? ps1(L, B) : ps0(L, B);
	opnd cc = l_emit(L, OP_fl_cmp, T_CR4, a, b, 0, ps ? 1 : 0);
	flush3(L, A, B, NOR, ps != 0);
	l_wr(L, s_cr(F), l_emit(L, OP_fpxc, T_CR4, l_res1(cc), cc, 0, L.op));
	return true;
}
static bool l_fcmpu(lctx& L)
{
	return l_fcmp(L, 0);
}
static bool l_ps_cmp0(lctx& L)
{
	return l_fcmp(L, 1);
}
static bool l_ps_cmp1(lctx& L)
{
	return l_fcmp(L, 2);
}
//fctiw (z 0 : rn) / fctiwz , in range
static bool l_fctiw(lctx& L, u32 z)
{
	if (!fp_okrc(L, false))
		return false;
	u32 B = I_B(L.op), D = I_D(L.op);
	opnd v = l_emit(L, OP_fl_ctiw, T_F64, ps0(L, B), 0, 0, z);
	flush3(L, B, NOR, NOR, false);
	l_wr(L, s_ps0(D), l_emit(L, OP_fpx1i, T_F64, l_res1(v), v, 0, L.op));
	return true;
}
static bool l_fctiw(lctx& L)
{
	return l_fctiw(L, 0);
}
static bool l_fctiwz(lctx& L)
{
	return l_fctiw(L, 1);
}

//---- loads / stores ----
//slot mode : a slot use reads the slot when its node runs
static opnd pin(lctx& L, opnd v)
{
	return okind(v) == K_SLOT ? l_emit(L, OP_copy, T_I32, v) : v;
}
static bool kv(lctx& L, opnd v, u32* out)
{
	if (okind(v) == K_IMM)
	{
		*out = (u32)imm_val(v);
		return true;
	}
	if (okind(v) != K_VAL || val_res(v))
		return false;
	const irn& n = L.f.n[val_id(v)];
	if (n.op != OP_const)
		return false;
	u64 x = L.f.aux[val_id(v)];
	if (okind(n.a[0]) == K_POOL)
		x |= L.f.pool[pool_idx(n.a[0])];
	*out = (u32)x;
	return true;
}
static opnd add_k(lctx& L, opnd a, u32 k)
{
	if (!k)
		return a;
	return l_emit(L, OP_add, T_I32, a, imm_fits((s32)k) ? mk_imm((s32)k) : l_k32(L, k));
}
//the ea of a d / x form (upd : rA , not rA0) . a known one : *k , *kn
static opnd ea_of(lctx& L, bool upd, bool x, u32* k, bool* kn)
{
	u32 a = I_A(L.op);
	opnd b = upd || a ? l_rd(L, s_gpr(a)) : mk_imm(0);
	opnd ea;
	if (x)
	{
		opnd i = l_rd(L, s_gpr(I_B(L.op)));
		ea = upd || a ? l_emit(L, OP_add, T_I32, b, i) : i;
	}
	else
	{
		u32 kb;
		if (kv(L, b, &kb))
			ea = l_k32(L, kb + (u32)I_SI(L.op));
		else
			ea = add_k(L, b, (u32)I_SI(L.op));
	}
	ea = pin(L, ea);
	*kn = kv(L, ea, k);
	return ea;
}
//word aligned or an alignment exception (the state synced first)
static void al4(lctx& L, opnd ea, bool kn, u32 k)
{
	if (kn && !(k & 3))
		return;
	l_sync(L);
	l_emit(L, OP_al4, T_NONE, ea, 0, 0, L.op);
}
//lfs lfd stfs stfd , d / x / update
static bool l_fls(lctx& L)
{
	if (!fp_ok(L, false))
		return false;
	const gisa::op_desc& o = gisa::desc(L.gop);
	u32 m = o.mem;
	bool upd = (m & gisa::MF_UPD) != 0, sgl = (m & gisa::MF_FS) != 0;
	if (m & (gisa::MF_FIW | gisa::MF_PSQ))
		return false;
	u32 k = 0;
	bool kn;
	u32 D = I_D(L.op);
	//rA = 0 in an update form : invalid , interp
	if (upd && !I_A(L.op))
		return false;
	opnd ea = ea_of(L, upd, (m & gisa::MF_X) != 0, &k, &kn);
	u32 n = sgl ? 4 : 8;
	bool ram = !kn || mem_ram_pa(k, n) != 0xFFFFFFFF;
	if (o.flags & gisa::F_LOAD)
	{
		if (!ram)
			return false;
		al4(L, ea, kn, k);
		if (sgl)
		{
			opnd v = l_emit(L, OP_ld_s, T_F64, l_emit(L, OP_ld32, T_I32, ea), 0, 0, D | (3 << 5));
			l_wr(L, s_ps0(D), v);
			l_wr(L, s_ps1(D), v);
		}
		else
		{
			opnd hi = l_emit(L, OP_ld32, T_I32, ea);
			opnd lo = l_emit(L, OP_ld32, T_I32, add_k(L, ea, 4));
			l_wr(L, s_ps0(D), l_emit(L, OP_ld_d, T_F64, hi, lo, 0, D));
		}
	}
	else
	{
		bool gp = kn && !ram && gp_hit(k);
		if (!ram && !gp)
			return false;
		al4(L, ea, kn, k);
		opnd s = ps0(L, D);
		if (sgl)
		{
			opnd w = l_emit(L, OP_st_s, T_I32, s);
			if (gp)
				l_emit(L, OP_gp_w32, T_NONE, w, 0, 0, k);
			else
				l_emit(L, OP_st32, T_NONE, ea, w);
		}
		else
		{
			opnd hi = l_emit(L, OP_f64hi, T_I32, s);
			opnd lo = l_emit(L, OP_f64lo, T_I32, s);
			if (gp)
			{
				l_emit(L, OP_gp_w32, T_NONE, hi, 0, 0, k);
				l_emit(L, OP_gp_w32, T_NONE, lo, 0, 0, k);
			}
			else
			{
				l_emit(L, OP_st32, T_NONE, ea, hi);
				l_emit(L, OP_st32, T_NONE, add_k(L, ea, 4), lo);
			}
		}
	}
	if (upd)
		l_wr(L, s_gpr(I_A(L.op)), ea);
	return true;
}

void lift_fp_reg(lift_tab& t)
{
	using namespace gisa;
	t.f[GOP_faddsx] = l_fadds;
	t.f[GOP_fsubsx] = l_fsubs;
	t.f[GOP_fmulsx] = l_fmuls;
	t.f[GOP_fdivsx] = l_fdivs;
	t.f[GOP_fmaddsx] = l_fmadds;
	t.f[GOP_fmsubsx] = l_fmsubs;
	t.f[GOP_fnmaddsx] = l_fnmadds;
	t.f[GOP_fnmsubsx] = l_fnmsubs;
	t.f[GOP_frspx] = l_frsp;
	t.f[GOP_ps_add] = l_ps_add;
	t.f[GOP_ps_sub] = l_ps_sub;
	t.f[GOP_ps_mul] = l_ps_mul;
	t.f[GOP_ps_div] = l_ps_div;
	t.f[GOP_ps_madd] = l_ps_madd;
	t.f[GOP_ps_msub] = l_ps_msub;
	t.f[GOP_ps_nmadd] = l_ps_nmadd;
	t.f[GOP_ps_nmsub] = l_ps_nmsub;
	t.f[GOP_ps_muls0] = l_ps_muls0;
	t.f[GOP_ps_muls1] = l_ps_muls1;
	t.f[GOP_ps_madds0] = l_ps_madds0;
	t.f[GOP_ps_madds1] = l_ps_madds1;
	t.f[GOP_ps_sum0] = l_ps_sum0;
	t.f[GOP_ps_sum1] = l_ps_sum1;
	t.f[GOP_faddx] = l_fadd;
	t.f[GOP_fsubx] = l_fsub;
	t.f[GOP_fmulx] = l_fmul;
	t.f[GOP_fmaddx] = l_fmadd;
	t.f[GOP_fmsubx] = l_fmsub;
	t.f[GOP_fnmaddx] = l_fnmadd;
	t.f[GOP_fnmsubx] = l_fnmsub;
	t.f[GOP_fmrx] = l_fmr;
	t.f[GOP_fnegx] = l_fneg;
	t.f[GOP_fabsx] = l_fabs;
	t.f[GOP_fnabsx] = l_fnabs;
	t.f[GOP_ps_mr] = l_ps_mr;
	t.f[GOP_ps_neg] = l_ps_neg;
	t.f[GOP_ps_abs] = l_ps_abs;
	t.f[GOP_ps_nabs] = l_ps_nabs;
	t.f[GOP_ps_merge00] = l_ps_merge00;
	t.f[GOP_ps_merge01] = l_ps_merge01;
	t.f[GOP_ps_merge10] = l_ps_merge10;
	t.f[GOP_ps_merge11] = l_ps_merge11;
	t.f[GOP_fcmpu] = l_fcmpu;
	t.f[GOP_fcmpo] = l_fcmpu;
	t.f[GOP_ps_cmpu0] = l_ps_cmp0;
	t.f[GOP_ps_cmpo0] = l_ps_cmp0;
	t.f[GOP_ps_cmpu1] = l_ps_cmp1;
	t.f[GOP_ps_cmpo1] = l_ps_cmp1;
	t.f[GOP_fctiwx] = l_fctiw;
	t.f[GOP_fctiwzx] = l_fctiwz;
	t.f[GOP_lfs] = l_fls;
	t.f[GOP_lfsu] = l_fls;
	t.f[GOP_lfsx] = l_fls;
	t.f[GOP_lfsux] = l_fls;
	t.f[GOP_lfd] = l_fls;
	t.f[GOP_lfdu] = l_fls;
	t.f[GOP_lfdx] = l_fls;
	t.f[GOP_lfdux] = l_fls;
	t.f[GOP_stfs] = l_fls;
	t.f[GOP_stfsu] = l_fls;
	t.f[GOP_stfsx] = l_fls;
	t.f[GOP_stfsux] = l_fls;
	t.f[GOP_stfd] = l_fls;
	t.f[GOP_stfdu] = l_fls;
	t.f[GOP_stfdx] = l_fls;
	t.f[GOP_stfdux] = l_fls;
}
