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
#include "gc/gekko/bits.h"
#include "pass.h"

bool jit_fp_fast, jit_fp_loose;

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
//what an operand emits goes in a statement of its own , the last operand's first : in a call's arguments the order is the compiler's , and an
//aot file made on the board would be another one than a pc's
static void ps0s(lctx& L, bool ua, bool ub, bool uc, u32 A, u32 B, u32 C, opnd* o)
{
	o[2] = uc ? ps0(L, C) : 0;
	o[1] = ub ? ps0(L, B) : 0;
	o[0] = ua ? ps0(L, A) : 0;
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
	return jit_fp_fast || !hint_has(L.gpc, HINT_FPX, FPX_MAXFAIL);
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

//---- fast ---- one lane of k , single
static opnd ff(lctx& L, u16 k, bool n, opnd a, opnd b, opnd c, u32 dbl = 0)
{
	switch (k)
	{
	case OP_fl_madd:
	case OP_fl_dmadd:
	case OP_fl_msub:
	case OP_fl_dmsub:
		return l_emit(L, OP_ff3, T_F64, a, c, b, (k == OP_fl_msub || k == OP_fl_dmsub ? 1 : 0) | (n ? 2 : 0) | dbl);
	case OP_fl_mul:
	case OP_fl_dmul:
		return l_emit(L, OP_ff2, T_F64, a, c, 0, 2 | dbl);
	case OP_fl_rsp:
		return l_emit(L, OP_ff1, T_F64, b, 0, 0, 0);
	case OP_fl_div:
		return l_emit(L, OP_ff2, T_F64, a, b, 0, 3 | dbl);
	}
	return l_emit(L, OP_ff2, T_F64, a, b, 0, (k == OP_fl_sub || k == OP_fl_dsub ? 1 : 0) | dbl);
}
static void wr2(lctx& L, u32 D, opnd v0, opnd v1)
{
	l_wr(L, s_ps0(D), v0);
	l_wr(L, s_ps1(D), v1);
}

//---- fast , f32 values ----
//a slot written by a single op is fcvt_sd of its f32 , a read of the slot in the same region is that node , so sg takes
//the f32 back and nothing is converted twice . a value from elsewhere (the context , lfd , a double op) may be a real
//double : fadds / fsubs / frsp round it after the op (the int to float idiom takes 2^52 off w/ fsubs) , the others round
//it first (sg)
//a pure node , the block's last one of the same if there is one
static opnd fe(lctx& L, u16 op, u8 ty, opnd a0, opnd a1 = 0, opnd a2 = 0, u32 aux = 0)
{
	if (okind(a0) == K_SLOT || okind(a1) == K_SLOT || okind(a2) == K_SLOT)
		return l_emit(L, op, ty, a0, a1, a2, aux);
	const u32 ds = op == OP_fcvt_ds, c0 = ds ? 32 : 0, nc = ds ? 16 : 32;
	u16 b = l_cur(L);
	if (L.fpb != b)
	{
		L.fpb = b;
		L.fpn[0] = L.fpn[1] = 0;
		memset(L.fpc, 0xFF, sizeof(L.fpc));
	}
	for (u32 i = c0; i < c0 + nc; i++)
	{
		if (L.fpc[i] == 0xFFFF)
			continue;
		const irn& n = L.f.n[L.fpc[i]];
		if (n.op == op && n.a[0] == a0 && n.a[1] == a1 && n.a[2] == a2 && L.f.aux[L.fpc[i]] == aux)
			return mk_val(L.fpc[i], 0);
	}
	opnd v = l_emit(L, op, ty, a0, a1, a2, aux);
	L.fpc[c0 + L.fpn[ds]] = (u16)val_id(v);
	L.fpn[ds] = (u8)((L.fpn[ds] + 1) % nc);
	return v;
}
static const irn* vdef(lctx& L, opnd v)
{
	return okind(v) == K_VAL && !val_res(v) ? &L.f.n[val_id(v)] : 0;
}
//v is an f32's value (psq's 1.0 is the only constant)
static bool is_sg(lctx& L, opnd v)
{
	const irn* n = vdef(L, v);
	return n && (n->op == OP_fcvt_sd || n->op == OP_const);
}
static opnd sg(lctx& L, opnd v)
{
	const irn* n = vdef(L, v);
	if (n && n->op == OP_fcvt_sd)
		return n->a[0];
	return fe(L, OP_fcvt_ds, T_F32, v);
}
static opnd sd(lctx& L, opnd x)
{
	return fe(L, OP_fcvt_sd, T_F64, x);
}
static void wrs(lctx& L, u32 D, opnd x)
{
	opnd v = sd(L, x);
	wr2(L, D, v, v);
}
//the pair of two lanes , and back
static opnd pair(lctx& L, opnd v0, opnd v1)
{
	opnd x0 = sg(L, v0), x1 = sg(L, v1);
	const irn* a = vdef(L, x0);
	const irn* b = vdef(L, x1);
	if (a && b && a->op == OP_fplane && b->op == OP_fplane && a->a[0] == b->a[0] && !L.f.aux[val_id(x0)] && L.f.aux[val_id(x1)] == 1)
		return a->a[0];
	return fe(L, OP_fppk, T_V2F32, x0, x1);
}
static opnd rdp(lctx& L, u32 r)
{
	const opnd v1 = ps1(L, r), v0 = ps0(L, r);
	return pair(L, v0, v1);
}
static opnd lane_of(lctx& L, opnd p, u32 k)
{
	return fe(L, OP_fplane, T_F32, p, 0, 0, k);
}
static void wrp(lctx& L, u32 D, opnd p)
{
	const opnd v1 = sd(L, lane_of(L, p, 1)), v0 = sd(L, lane_of(L, p, 0));
	wr2(L, D, v0, v1);
}
//a scalar single op
static opnd fs(lctx& L, u16 k, bool n, opnd a, opnd b, opnd c)
{
	u32 ns = (a && is_sg(L, a)) + (b && is_sg(L, b)) + (c && is_sg(L, c));
	switch (k)
	{
	case OP_fl_rsp:
		return sg(L, b);
	case OP_fl_add:
	case OP_fl_sub:
		if (ns < 2)
			break;
		b = sg(L, b);
		return fe(L, OP_fs2, T_F32, sg(L, a), b, 0, k == OP_fl_sub);
	case OP_fl_mul:
		if (!ns)
			break;
		c = sg(L, c);
		return fe(L, OP_fs2, T_F32, sg(L, a), c, 0, 2);
	case OP_fl_div:
		b = sg(L, b);
		return fe(L, OP_fs2, T_F32, sg(L, a), b, 0, 3);
	default:
		if (!ns)
			break;
		b = sg(L, b);
		c = sg(L, c);
		return fe(L, OP_fs3, T_F32, sg(L, a), c, b, (k == OP_fl_msub ? 1 : 0) | (n ? 2 : 0));
	}
	return fe(L, OP_fcvt_ds, T_F32, ff(L, k, n, a, b, c, 4));
}
static u32 sgn_aux(u16 k)
{
	return k == OP_fneg_b ? 0 : k == OP_fabs_b ? 1
	                                           : 2;
}
static opnd fsgn(lctx& L, u16 k, opnd v)
{
	return is_sg(L, v) ? sd(L, fe(L, OP_fs1, T_F32, sg(L, v), 0, 0, sgn_aux(k))) : l_emit(L, k, T_F64, v);
}

//scalar singles : one lane , both lanes of frD get it (single valued operands) , n : negated
static bool l_fs(lctx& L, u16 k, bool n)
{
	if (!fp_okrc(L, false))
		return false;
	bool ua, ub, uc;
	fields(k, &ua, &ub, &uc);
	u32 A = I_A(L.op), B = I_B(L.op), C = I_C(L.op), D = I_D(L.op);
	opnd o[3];
	ps0s(L, ua, ub, uc, A, B, C, o);
	if (jit_fp_fast)
	{
		wrs(L, D, fs(L, k, n, o[0], o[1], o[2]));
		return true;
	}
	opnd st;
	opnd v = lane(L, k, o[0], o[1], o[2], &st);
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
	if (jit_fp_fast)
	{
		opnd a = rdp(L, A), b = ub ? rdp(L, B) : 0;
		//muls / madds : one f32 for both lanes
		opnd c = !uc ? 0 : cs ? sg(L, cs == 2 ? ps1(L, C) : ps0(L, C))
		                      : rdp(L, C);
		opnd r;
		if (k == OP_fl_mul)
			r = fe(L, cs ? OP_fp2x : OP_fp2, T_V2F32, a, c, 0, 2);
		else if (uc)
			r = fe(L, cs ? OP_fp3x : OP_fp3, T_V2F32, a, c, b, (k == OP_fl_msub ? 1 : 0) | (n ? 2 : 0));
		else
			r = fe(L, OP_fp2, T_V2F32, a, b, 0, k == OP_fl_add ? 0 : k == OP_fl_sub ? 1
			                                                                        : 3);
		wrp(L, D, r);
		return true;
	}
	opnd c0 = 0, c1 = 0;
	if (uc)
	{
		c0 = cs == 2 ? ps1(L, C) : ps0(L, C);
		c1 = cs == 1 ? ps0(L, C) : ps1(L, C);
	}
	opnd s0, s1;
	const opnd b0 = ub ? ps0(L, B) : 0, a0 = ua ? ps0(L, A) : 0;
	opnd v0 = lane(L, k, a0, b0, c0, &s0);
	const opnd b1 = ub ? ps1(L, B) : 0, a1 = ua ? ps1(L, A) : 0;
	opnd v1 = lane(L, k, a1, b1, c1, &s1);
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
	if (jit_fp_fast)
	{
		//(a + b swapped , as pairs : ps0 is it . no lane written alone)
		//the same pair twice (a dot product's end) : fp2's across
		opnd a = rdp(L, A), p;
		if (A == B || rdp(L, B) == a)
			p = fe(L, OP_fp2, T_V2F32, a, a, 0, 4);
		else
		{
			const opnd b0 = ps0(L, B), b1 = ps1(L, B);
			p = fe(L, OP_fp2, T_V2F32, a, pair(L, b1, b0), 0, 0);
		}
		opnd x = sd(L, lane_of(L, p, 0));
		if (one)
			wr2(L, D, ps0(L, C), x);
		else
			wr2(L, D, x, ps1(L, C));
		return true;
	}
	opnd s;
	const opnd b1 = ps1(L, B), a0 = ps0(L, A);
	opnd v = lane(L, OP_fl_add, a0, b1, 0, &s);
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
	const bool ub = k != OP_fl_dmul, uc = k != OP_fl_dadd && k != OP_fl_dsub;
	opnd v, o[3];
	if (jit_fp_fast)
	{
		ps0s(L, true, ub, uc, A, B, C, o);
		l_wr(L, s_ps0(D), ff(L, k, n, o[0], o[1], o[2], 4));
		return true;
	}
	//(a , c , b)
	ps0s(L, true, uc, ub, A, C, B, o);
	if (k == OP_fl_dmul)
		v = l_emit(L, k, T_F64, o[0], o[1]);
	else if (uc)
		v = l_emit(L, k, T_F64, o[0], o[1], o[2]);
	else
		v = l_emit(L, k, T_F64, o[0], o[2]);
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
	if (jit_fp_fast)
	{
		l_wr(L, s_ps0(D), k ? fsgn(L, k, b) : b);
		return true;
	}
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
		if (k && jit_fp_fast)
		{
			wrp(L, D, fe(L, OP_fp1, T_V2F32, pair(L, v0, v1), 0, 0, sgn_aux(k)));
			return true;
		}
		if (k)
		{
			v0 = l_emit(L, k, T_F64, v0);
			v1 = l_emit(L, k, T_F64, v1);
		}
	}
	if (jit_fp_fast)
	{
		wr2(L, D, v0, v1);
		return true;
	}
	const opnd p1 = l_emit(L, OP_fl_plain, T_I32, v1), p0 = l_emit(L, OP_fl_plain, T_I32, v0);
	opnd st = or32(L, p0, p1);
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
	if (jit_fp_fast)
	{
		if (is_sg(L, a) && is_sg(L, b))
		{
			b = sg(L, b);
			l_wr(L, s_cr(F), l_emit(L, OP_fscmp, T_CR4, sg(L, a), b));
		}
		else
			l_wr(L, s_cr(F), l_emit(L, OP_ffcmp, T_CR4, a, b));
		return true;
	}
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
	if (jit_fp_fast)
	{
		opnd b = ps0(L, B);
		l_wr(L, s_ps0(D), is_sg(L, b) ? l_emit(L, OP_fsctiw, T_F64, sg(L, b), 0, 0, z) : l_emit(L, OP_ffctiw, T_F64, b, 0, 0, z));
		return true;
	}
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
	//on top of another constant : one add
	const irn* n = vdef(L, a);
	if (n && n->op == OP_add && okind(n->a[1]) == K_IMM)
	{
		k += (u32)imm_val(n->a[1]);
		a = n->a[0];
		if (!k)
			return a;
	}
	return l_emit(L, OP_add, T_I32, a, imm_fits((s32)k) ? mk_imm((s32)k) : l_k32(L, k));
}
//a known address outside ram , not the gather pipe's : interp does the insn . not in a function that is part of another (BF_PART) : there
//it goes as if nobody knew , by the slow way
static bool no_ram(lctx& L)
{
#if NGC_AOT
	if (L.f.b[L.gb].fl & BF_PART)
	{
		hint_bump(L.gpc, HINT_SLOWMEM);
		return true;
	}
#endif
	return false;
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
	ea = pin(L, l_ea(L, ea));
	*kn = kv(L, ea, k);
	return ea;
}
//word aligned or an alignment exception (the state synced first) . --fp fast : none , every access takes any address
static void al4(lctx& L, opnd ea, bool kn, u32 k)
{
	if (jit_fp_fast || (kn && !(k & 3)))
		return;
	l_sync(L);
	l_emit(L, OP_al4, T_NONE, ea, 0, 0, L.op);
}
//an address as a value + a constant
static opnd ea_base(lctx& L, opnd ea, u32* d)
{
	*d = 0;
	if (kv(L, ea, d))
		return 0;
	const irn* n = vdef(L, ea);
	if (!n || n->op != OP_add || okind(n->a[1]) != K_IMM)
		return ea;
	*d = (u32)imm_val(n->a[1]);
	return n->a[0];
}
//lfd of two words this block just stored (stw stw lfd , how an int gets into an fpr) : the words , no load (a wide load
//can't be fed from two narrow stores in flight) . looks back over stores to the same base only
static bool fwd2(lctx& L, opnd ea, opnd* hi, opnd* lo)
{
	const nfn& f = L.f;
	u32 d, g0 = f.b[L.gb].g0;
	opnd b = ea_base(L, ea, &d);
	if (L.p.slotmode)
		return false;
	*hi = *lo = 0;
	for (u32 id = f.nn, i = 0; id-- > 0 && i < 96; i++)
	{
		const irn& n = f.n[id];
		const op_info& o = kOps[n.op];
		if (is_gop(n.op) || n.op == OP_gblk || (f.gidx[id] != NIR_NOGI && f.gidx[id] < g0) || (o.fl & (OF_CALL | OF_SYNC | OF_TRAP)))
			return false;
		if (!(o.fl & OF_MEMW))
			continue;
		u32 sz = n.op == OP_st8 ? 1 : n.op == OP_st16                          ? 2
		                              : n.op == OP_st32 || n.op == OP_fmst     ? 4
		                                : n.op == OP_fmstp || n.op == OP_fmstd ? 8
		                                                                       : 0;
		u32 sd;
		if (!sz || ea_base(L, n.a[0], &sd) != b)
			return false;
		if (sz == 8)
			sd -= 4;
		s32 x = (s32)(sd - d);
		if (x >= 8 || x + (s32)sz <= 0)
			continue;
		if (n.op != OP_st32 || (x != 0 && x != 4))
			return false;
		opnd* w = x ? lo : hi;
		if (!*w)
			*w = n.a[1];
		if (*hi && *lo)
			return true;
	}
	return false;
}
//lfs lfd stfs stfd , d / x / update
static bool l_fls(lctx& L)
{
	if (!fp_ok(L, false))
		return false;
	const gisa::op_desc& o = gisa::desc(L.gop);
	u32 m = o.mem;
	bool upd = (m & gisa::MF_UPD) != 0, fiw = (m & gisa::MF_FIW) != 0, sgl = fiw || (m & gisa::MF_FS) != 0;
	if ((m & gisa::MF_PSQ) || (fiw && !jit_fp_fast))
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
		if (!ram && !no_ram(L))
			return false;
		al4(L, ea, kn, k);
		if (jit_fp_fast)
		{
			opnd hi, lo;
			if (sgl)
				wrs(L, D, l_emit(L, OP_fmld, T_F32, ea));
			else if (fwd2(L, ea, &hi, &lo))
				l_wr(L, s_ps0(D), l_emit(L, OP_ffldd, T_F64, hi, lo));
			else
				l_wr(L, s_ps0(D), l_emit(L, OP_fmldd, T_F64, add_k(L, ea, 4)));
		}
		else if (sgl)
		{
			opnd w = l_emit(L, OP_ld32, T_I32, ea);
			opnd v = l_emit(L, OP_ld_s, T_F64, w, 0, 0, D | (3 << 5));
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
		if (!ram && !gp && !no_ram(L))
			return false;
		al4(L, ea, kn, k);
		opnd s = ps0(L, D);
		if (jit_fp_fast && !gp && !fiw)
			sgl ? l_emit(L, OP_fmst, T_NONE, ea, sg(L, s)) : l_emit(L, OP_fmstd, T_NONE, add_k(L, ea, 4), s);
		else if (sgl)
		{
			opnd w = fiw ? l_emit(L, OP_f64lo, T_I32, s) : jit_fp_fast ? l_emit(L, OP_fsbits, T_I32, sg(L, s))
			                                                           : l_emit(L, OP_st_s, T_I32, s);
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

//---- fast only ---- fdiv , the estimates (a real 1 / x , 1 / sqrt x : closer than the hw's) , fsel , psq_l / psq_st
static bool l_fdiv(lctx& L)
{
	if (!jit_fp_fast || !fp_okrc(L, false))
		return false;
	const opnd b = ps0(L, I_B(L.op)), a = ps0(L, I_A(L.op));
	l_wr(L, s_ps0(I_D(L.op)), ff(L, OP_fl_div, false, a, b, 0, 4));
	return true;
}
//k : ff1's aux . fres : both lanes , frsqrte : ps0 (double)
static bool l_fest(lctx& L, u32 k, bool ps)
{
	if (!jit_fp_fast || !fp_okrc(L, ps))
		return false;
	u32 B = I_B(L.op), D = I_D(L.op);
	opnd b = ps0(L, B);
	//(frsqrte of a real double : its range)
	if (k == 2 && !is_sg(L, b))
	{
		l_wr(L, s_ps0(D), l_emit(L, OP_ff1, T_F64, b, 0, 0, k));
		return true;
	}
	u32 op = k == 1 ? 3 : 4;
	opnd v = sd(L, fe(L, OP_fs1, T_F32, sg(L, b), 0, 0, op));
	if (k == 2)
		l_wr(L, s_ps0(D), v);
	else
		wr2(L, D, v, ps ? sd(L, fe(L, OP_fs1, T_F32, sg(L, ps1(L, B)), 0, 0, op)) : v);
	return true;
}
static bool l_fres(lctx& L)
{
	return l_fest(L, 1, false);
}
static bool l_frsqrte(lctx& L)
{
	return l_fest(L, 2, false);
}
static bool l_ps_res(lctx& L)
{
	return l_fest(L, 1, true);
}
static bool l_ps_rsqrte(lctx& L)
{
	return l_fest(L, 3, true);
}
static bool l_fselx(lctx& L, bool ps)
{
	if (!jit_fp_fast || !fp_okrc(L, ps))
		return false;
	u32 A = I_A(L.op), B = I_B(L.op), C = I_C(L.op), D = I_D(L.op);
	if (ps)
	{
		const opnd b = rdp(L, B), c = rdp(L, C), a = rdp(L, A);
		wrp(L, D, fe(L, OP_fpsel, T_V2F32, a, c, b));
		return true;
	}
	opnd a = ps0(L, A), b = ps0(L, B), c = ps0(L, C);
	if (is_sg(L, a) && is_sg(L, b) && is_sg(L, c))
	{
		b = sg(L, b);
		c = sg(L, c);
		l_wr(L, s_ps0(D), sd(L, fe(L, OP_fssel, T_F32, sg(L, a), c, b)));
	}
	else
		l_wr(L, s_ps0(D), l_emit(L, OP_ffsel, T_F64, a, c, b));
	return true;
}
static bool l_fsel(lctx& L)
{
	return l_fselx(L, false);
}
static bool l_ps_sel(lctx& L)
{
	return l_fselx(L, true);
}
//gqr n here : the interned set of the mode , in a whole function what the analysis knows
static bool psq_gqr(lctx& L, u32 n, u32* g)
{
#if NGC_AOT
	if (L.f.props & P_FN)
		return lift_fenv && lift_fenv->gqr && lift_fenv->gqr(lift_fenv->u, L.gi, n, g);
#endif
	const u32* gq = mtag_qid_gqrs(L.f.mtag >> MT_QID_SHIFT);
	if (gq)
		*g = gq[n];
	return gq != 0;
}
static bool l_psq(lctx& L)
{
	u32 m = gisa::desc(L.gop).mem, op = L.op;
	bool x = (m & gisa::MF_X) != 0, upd = (m & gisa::MF_UPD) != 0, ld = (gisa::desc(L.gop).flags & gisa::F_LOAD) != 0;
	if (!jit_fp_fast || !fp_ok(L, true) || (!x && !(L.f.mtag & MT_LSQE)) || (upd && !I_A(op)))
		return false;
	u32 g;
	if (!psq_gqr(L, x ? (op >> 7) & 7 : (op >> 12) & 7, &g))
		return false;
	u32 w = x ? (op >> 10) & 1 : (op >> 15) & 1, D = I_D(op);
	u32 t = ld ? (g & GQR_LD_TYPE) >> GQR_LD_TYPE_SHIFT : g & GQR_ST_TYPE;
	u32 s = ld ? (g & GQR_LD_SCALE) >> GQR_LD_SCALE_SHIFT : (g & GQR_ST_SCALE) >> GQR_ST_SCALE_SHIFT;
	bool flt = !(t & 4), half = (t & 1) != 0;
	opnd b = upd || I_A(op) ? l_rd(L, s_gpr(I_A(op))) : mk_imm(0), ea;
	u32 k = 0, kb;
	if (x)
	{
		opnd i = l_rd(L, s_gpr(I_B(op)));
		ea = upd || I_A(op) ? l_emit(L, OP_add, T_I32, b, i) : i;
	}
	else
	{
		u32 dd = (u32)((s32)(op << 20) >> 20);
		ea = kv(L, b, &kb) ? l_k32(L, kb + dd) : add_k(L, b, dd);
	}
	ea = pin(L, l_ea(L, ea));
	bool kn = kv(L, ea, &k);
	u32 n = (flt ? 4 : half ? 2
	                        : 1)
	        << (w ? 0 : 1);
	bool gp = false;
	if (kn && mem_ram_pa(k, n) == 0xFFFFFFFF)
	{
		gp = !ld && flt && gp_hit(k);
		if (!gp && !no_ram(L))
			return false;
	}
	//w = 0 : both lanes in one access
	u32 a = t | (s << 3);
	if (ld)
	{
		if (!w)
			wrp(L, D, flt ? l_emit(L, OP_fmldp, T_V2F32, add_k(L, ea, 4)) : l_emit(L, OP_fpldq, T_V2F32, l_emit(L, half ? OP_ld32 : OP_ld16, T_I32, ea), 0, 0, a));
		else
		{
			opnd x = flt ? l_emit(L, OP_fmld, T_F32, ea) : l_emit(L, OP_fsldq, T_F32, l_emit(L, half ? OP_ld16 : OP_ld8, T_I32, ea), 0, 0, a);
			const opnd one = l_k64(L, T_F64, 0x3FF0000000000000ull);
			wr2(L, D, sd(L, x), one);
		}
	}
	else if (gp)
	{
		l_emit(L, OP_gp_w32, T_NONE, l_emit(L, OP_fsbits, T_I32, sg(L, ps0(L, D))), 0, 0, k);
		if (!w)
			l_emit(L, OP_gp_w32, T_NONE, l_emit(L, OP_fsbits, T_I32, sg(L, ps1(L, D))), 0, 0, k);
	}
	else if (flt)
	{
		if (w)
			l_emit(L, OP_fmst, T_NONE, ea, sg(L, ps0(L, D)));
		else
		{
			const opnd v = rdp(L, D);
			l_emit(L, OP_fmstp, T_NONE, add_k(L, ea, 4), v);
		}
	}
	else if (w)
		l_emit(L, half ? OP_st16 : OP_st8, T_NONE, ea, l_emit(L, OP_fsstq, T_I32, sg(L, ps0(L, D)), 0, 0, a));
	else
		l_emit(L, half ? OP_st32 : OP_st16, T_NONE, ea, l_emit(L, OP_fpstq, T_I32, rdp(L, D), 0, 0, a));
	if (upd)
		l_wr(L, s_gpr(I_A(op)), ea);
	return true;
}

void lift_fp_reg(lift_tab& t)
{
	using namespace gisa;
	t.f[GOP_fdivx] = l_fdiv;
	t.f[GOP_fresx] = l_fres;
	t.f[GOP_frsqrtex] = l_frsqrte;
	t.f[GOP_ps_res] = l_ps_res;
	t.f[GOP_ps_rsqrte] = l_ps_rsqrte;
	t.f[GOP_fselx] = l_fsel;
	t.f[GOP_ps_sel] = l_ps_sel;
	t.f[GOP_stfiwx] = l_fls;
	t.f[GOP_psq_l] = t.f[GOP_psq_lu] = t.f[GOP_psq_lx] = t.f[GOP_psq_lux] = l_psq;
	t.f[GOP_psq_st] = t.f[GOP_psq_stu] = t.f[GOP_psq_stx] = t.f[GOP_psq_stux] = l_psq;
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
