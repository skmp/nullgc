//x64 legalize + select (x64.h) . owner : x64 module
//M -> H , one M node at a time in program order (a streaming rewrite) . native rows for the integer , cr and branch
//ops , the eval as a helper call (x64_evcall) for the rest (memory , time , rare ones) . compares , cr bits , cmpeq
//and i1 selects are deferred : they become flags at their consumer (cbr -> cmp + jcc , a cr field store -> setcc
//into the context bytes) and are materialized in a register only where a consumer needs the value (sec. 10.4)
#include "x64.h"
#include "x64_enc.h"
#include "gc/gc_context.h"
#include "gc/gekko/spr.h"

x64_stats x64_st;

//---- legalize ----
//nothing to rewrite at the M level on x86-64 : select takes every op as is (the divide guards , 6 bit shift counts
//and wide constants are its rows' business , sec. 10.2)
static void legal_run(nfn& f, const jit_profile& p)
{
}
const jit_pass P_x64_legal = { "x64_legal", legal_run, P_MIR, 0, 0 };

//---- select ----
//map turns an M value into the H operand that holds it (0 : a deferred node not materialized yet) . uses : M uses of
//each result (dead pure nodes are skipped , a dead sum w/ a live carry keeps its def used) . flags : what the last
//flags writer selected in this block compared (cmp / test of two H operands) , so a cr store and its branch share
//one compare
struct sctx
{
	nfn* f;
	opnd map[NIR_MAXN][2];
	u16 uses[NIR_MAXN][2];
	u8 dfr[NIR_MAXN];
	u16 gi, fop;
	u8 fok, fty;
	opnd fa, fb;
};
static_assert(sizeof(sctx) <= NIR_SCRATCH, "select state fits the scratch");

static INLINE u64 ty_mask(u32 ty)
{
	switch (ty)
	{
	case T_I1:
		return 1;
	case T_I8:
		return 0xFF;
	case T_I16:
		return 0xFFFF;
	case T_CR4:
		return 0xF;
	case T_I64:
	case T_PTR:
		return ~0ull;
	}
	return 0xFFFFFFFF;
}
static INLINE bool ty64(u32 ty)
{
	return ty == T_I64 || ty == T_PTR;
}
static INLINE bool is_k(opnd o)
{
	return okind(o) == K_IMM || okind(o) == K_POOL;
}
//an immediate's value masked to ty
static u64 k_val(const nfn& f, opnd o, u32 ty)
{
	u64 v = okind(o) == K_POOL ? f.pool[pool_idx(o)] : (u64)(s64)imm_val(o);
	return v & ty_mask(ty);
}

static u16 s_add(sctx& S, u16 op, u8 ty, opnd a0, opnd a1, opnd a2, u32 aux)
{
	u32 hf = is_hop(op) ? hopi(op).hf : 0;
	if (hf & (HF_WF | HF_CALL))
		S.fok = 0;
	return nb_add(*S.f, op, ty, a0, a1, a2, aux, S.gi);
}
static INLINE opnd vo(u16 h)
{
	return mk_val(h, 0);
}
//the H operand of an immediate v (ty) : K_IMM if it fits , else a pool word
static opnd s_kop(sctx& S, u64 v, u32 ty)
{
	v &= ty_mask(ty);
	if (ty64(ty))
		return imm_fits((s64)v) ? mk_imm((s32)(s64)v) : mk_pool(nir_pool(*S.f, v));
	s32 s = (s32)(u32)v;
	return imm_fits(s) ? mk_imm(s) : mk_pool(nir_pool(*S.f, (u32)v));
}
//a register value holding v
static opnd s_const(sctx& S, u64 v, u32 ty)
{
	v &= ty_mask(ty);
	opnd a0 = (v >> 32) ? mk_pool(nir_pool(*S.f, v)) : 0;
	return vo(s_add(S, OP_h_const, (u8)ty, a0, 0, 0, (v >> 32) ? 0 : (u32)v));
}

static void s_mat(sctx& S, u32 id);
//the H operand of M operand o (a deferred value gets materialized here)
static opnd s_op(sctx& S, opnd o)
{
	if (okind(o) != K_VAL)
		return o;
	u32 id = val_id(o), r = val_res(o);
	if (!S.map[id][r] && S.dfr[id])
		s_mat(S, id);
	return o_bare(S.map[id][r]);
}
//an operand that may be an imm (a 64 bit one that doesn't sign extend from 32 goes into a register)
static opnd s_in(sctx& S, opnd o, u32 ty)
{
	if (!is_k(o))
		return s_op(S, o);
	u64 v = k_val(*S.f, o, ty);
	if (ty64(ty) && (s64)v != (s64)(s32)v)
		return s_const(S, v, ty);
	return s_kop(S, v, ty);
}
//an operand in a register
static opnd s_reg(sctx& S, opnd o, u32 ty)
{
	if (is_k(o))
		return s_const(S, k_val(*S.f, o, ty), ty);
	return s_op(S, o);
}
static INLINE void s_def(sctx& S, u32 id, u32 r, opnd v)
{
	S.map[id][r] = v;
}
//the M node that defines o , 0 if o isn't a value
static const irn* m_def(sctx& S, opnd o)
{
	if (okind(o) != K_VAL)
		return 0;
	return &S.f->n[val_id(o)];
}

//---- small builders ----
static opnd s_op2(sctx& S, u16 op, u32 ty, opnd a, opnd b)
{
	return vo(s_add(S, op, (u8)ty, a, b, 0, 0));
}
//~v in ty (not for the full widths , xor mask for the narrow ones : values stay zero extended)
static opnd s_not(sctx& S, opnd v, u32 ty)
{
	if (ty == T_I32 || ty64(ty))
		return vo(s_add(S, OP_x64_not, (u8)ty, v, 0, 0, 0));
	return s_op2(S, OP_x64_xor, ty, v, s_kop(S, ty_mask(ty), ty));
}
//flags of cmp a , b (ty) , reused when the last flags writer compared the same
static void s_cmp(sctx& S, u32 ty, opnd a, opnd b, u16 op = OP_x64_cmp)
{
	if (S.fok && S.fop == op && S.fty == ty && S.fa == a && S.fb == b)
		return;
	s_add(S, op, (u8)ty, a, b, 0, 0);
	S.fok = 1;
	S.fop = op;
	S.fty = (u8)ty;
	S.fa = a;
	S.fb = b;
}
static opnd s_setcc(sctx& S, u32 cc, u32 ty, opnd keep = 0)
{
	return vo(s_add(S, OP_x64_setcc, (u8)ty, mk_imm((s32)cc), keep, 0, 0));
}
static opnd s_lea(sctx& S, u32 ty, opnd b, opnd i, u32 sc, s32 disp)
{
	return vo(s_add(S, OP_x64_lea, (u8)ty, b, i, 0, ((u32)disp << 2) | (sc & 3)));
}

//condition codes : the signed / unsigned compare of a field (lt gt eq) , swapped operands
static const u8 cc_s[3] = { XC_L, XC_G, XC_E };
static const u8 cc_u[3] = { XC_B, XC_A, XC_E };
static u32 cc_swap(u32 cc)
{
	switch (cc)
	{
	case XC_L:
		return XC_G;
	case XC_G:
		return XC_L;
	case XC_LE:
		return XC_GE;
	case XC_GE:
		return XC_LE;
	case XC_B:
		return XC_A;
	case XC_A:
		return XC_B;
	case XC_BE:
		return XC_AE;
	case XC_AE:
		return XC_BE;
	}
	return cc;
}
//compile time value of cc for a cmp of constants
static bool cc_eval(u32 cc, u32 a, u32 b)
{
	switch (cc)
	{
	case XC_E:
		return a == b;
	case XC_NE:
		return a != b;
	case XC_L:
		return (s32)a < (s32)b;
	case XC_G:
		return (s32)a > (s32)b;
	case XC_B:
		return a < b;
	case XC_A:
		return a > b;
	}
	verify(false);
	return false;
}

//flags for "cc holds iff a <op> b" (a , b i32 M operands) , returns cc , or 0x10 | the constant result
#define CC_K 0x10
static u32 s_cmpcc(sctx& S, opnd a, opnd b, u32 cc, u32 ty)
{
	if (is_k(a) && is_k(b))
		return CC_K | (cc_eval(cc, (u32)k_val(*S.f, a, ty), (u32)k_val(*S.f, b, ty)) ? 1 : 0);
	if (is_k(a))
	{
		opnd t = a;
		a = b;
		b = t;
		cc = cc_swap(cc);
	}
	opnd ha = s_op(S, a), hb = s_in(S, b, ty);
	//against 0 : test (the same flags as cmp a , 0 : of = cf = 0)
	if (is_k(b) && k_val(*S.f, b, ty) == 0)
		s_cmp(S, ty, ha, ha, OP_x64_test);
	else
		s_cmp(S, ty, ha, hb);
	return cc;
}

//the condition (flags + cc) under which i1 M operand c is 1 , CC_K | value for constants
static u32 s_cond(sctx& S, opnd c);
static u32 s_cond_val(sctx& S, opnd c)
{
	if (is_k(c))
		return CC_K | (u32)k_val(*S.f, c, T_I1);
	opnd h = s_op(S, c);
	s_cmp(S, T_I1, h, h, OP_x64_test);
	return XC_NE;
}
static u32 s_cond(sctx& S, opnd c)
{
	const irn* d = m_def(S, c);
	if (!d || !S.dfr[val_id(c)] || S.map[val_id(c)][0])
		return s_cond_val(S, c);
	nfn& f = *S.f;
	switch (d->op)
	{
	case OP_cmpeq:
		return s_cmpcc(S, d->a[0], d->a[1], XC_E, T_I32);
	case OP_crbit: {
		u32 k = (u32)k_val(f, d->a[1], T_I8) & 3;
		const irn* x = m_def(S, d->a[0]);
		if (x && (x->op == OP_cmp4s || x->op == OP_cmp4u))
		{
			if (k == 3)
				return s_cond(S, x->a[2]);
			return s_cmpcc(S, x->a[0], x->a[1], (x->op == OP_cmp4s ? cc_s : cc_u)[k], T_I32);
		}
		if (is_k(d->a[0]))
			return CC_K | ((k_val(f, d->a[0], T_CR4) >> (3 - k)) & 1);
		opnd h = s_op(S, d->a[0]);
		s_cmp(S, T_CR4, h, mk_imm(8 >> k), OP_x64_test);
		return XC_NE;
	}
	case OP_select:
		//!x
		if (is_k(d->a[1]) && is_k(d->a[2]) && k_val(f, d->a[1], T_I1) == 0 && k_val(f, d->a[2], T_I1) == 1)
		{
			return s_cond(S, d->a[0]) ^ 1;
		}
		break;
	}
	return s_cond_val(S, c);
}
//an i1 register value from a condition
static opnd s_cond_reg(sctx& S, u32 cc)
{
	if (cc & CC_K)
		return s_const(S, cc & 1, T_I1);
	return s_setcc(S, cc, T_I1);
}

//---- rows ----
//a row : true when it lowered node id (false : the next row for the op is tried , none left -> the evcall fallback ,
//then nir_fail)
typedef bool sel_fn(sctx& S, u32 id, const irn& n);

static bool sel_nop(sctx& S, u32 id, const irn& n)
{
	return true;
}
static bool sel_const(sctx& S, u32 id, const irn& n)
{
	s_def(S, id, 0, vo(s_add(S, OP_h_const, n.ty, n.a[0], 0, 0, S.f->aux[id])));
	return true;
}
static bool sel_copy(sctx& S, u32 id, const irn& n)
{
	s_def(S, id, 0, s_reg(S, n.a[0], n.ty));
	return true;
}
static INLINE bool cr_slot(u32 s)
{
	return s >= S_CR && s < S_CR + 8;
}
static bool sel_ld_slot(sctx& S, u32 id, const irn& n)
{
	u32 s = slot_of(n.a[0]);
	if (cr_slot(s))
	{
		//the field's word , packed
		opnd w = vo(s_add(S, OP_h_ldctx, T_I32, n.a[0], 0, 0, 0));
		s_def(S, id, 0, vo(s_add(S, OP_x64_crpack, T_CR4, w, 0, 0, 0)));
		return true;
	}
	s_def(S, id, 0, vo(s_add(S, OP_h_ldctx, n.ty, n.a[0], 0, 0, 0)));
	return true;
}
static bool sel_st_slot(sctx& S, u32 id, const irn& n)
{
	u32 s = slot_of(n.a[0]);
	if (!cr_slot(s))
	{
		s_add(S, OP_h_stctx, n.ty, n.a[0], s_in(S, n.a[1], n.ty), 0, 0);
		return true;
	}
	if (is_k(n.a[1]))
	{
		u32 v = (u32)k_val(*S.f, n.a[1], T_CR4);
		u32 w = (((v & 0xF) * 0x08040201u) >> 3) & 0x01010101u;
		s_add(S, OP_h_stctx, T_I32, n.a[0], s_kop(S, w, T_I32), 0, 0);
		return true;
	}
	//a compare's field : setcc into its bytes (lt gt eq , then so) , no register
	const irn* d = m_def(S, n.a[1]);
	if (d && (d->op == OP_cmp4s || d->op == OP_cmp4u))
	{
		opnd so = s_in(S, d->a[2], T_I1);
		u32 c0 = s_cmpcc(S, d->a[0], d->a[1], XC_E, T_I32);
		s32 ofs = slot_inf(s).ofs;
		if (c0 & CC_K)
		{
			u32 a = (u32)k_val(*S.f, d->a[0], T_I32), b = (u32)k_val(*S.f, d->a[1], T_I32);
			const u8* cc = d->op == OP_cmp4s ? cc_s : cc_u;
			for (u32 k = 0; k < 3; k++)
				s_add(S, OP_x64_stb, T_I1, s_kop(S, cc_eval(cc[k], a, b), T_I1), 0, 0, (u32)(ofs + k));
		}
		else
		{
			//s_cmpcc may have swapped the operands : the conditions from the same swap
			bool sw = is_k(d->a[0]);
			const u8* cc = d->op == OP_cmp4s ? cc_s : cc_u;
			for (u32 k = 0; k < 3; k++)
				s_add(S, OP_x64_setm, T_NONE, mk_imm(sw ? cc_swap(cc[k]) : cc[k]), 0, 0, (u32)(ofs + k));
		}
		s_add(S, OP_x64_stb, T_I1, so, 0, 0, (u32)(ofs + 3));
		x64_st.fused++;
		return true;
	}
	opnd v = s_op(S, n.a[1]);
	opnd w = vo(s_add(S, OP_x64_crunpk, T_I32, v, 0, 0, 0));
	s_add(S, OP_h_stctx, T_I32, n.a[0], w, 0, 0);
	return true;
}
static bool sel_gblk(sctx& S, u32 id, const irn& n)
{
	s_add(S, OP_h_gblk, T_NONE, 0, 0, 0, S.f->aux[id]);
	return true;
}
static bool sel_interp(sctx& S, u32 id, const irn& n)
{
	s_add(S, OP_h_interp, T_NONE, 0, 0, 0, S.f->aux[id]);
	return true;
}
static bool sel_br(sctx& S, u32 id, const irn& n)
{
	s_add(S, OP_h_br, T_NONE, n.a[0], 0, 0, 0);
	return true;
}
static bool sel_cbr(sctx& S, u32 id, const irn& n)
{
	u32 cc = s_cond(S, n.a[0]);
	if (cc & CC_K)
	{
		s_add(S, OP_h_br, T_NONE, (cc & 1) ? n.a[1] : n.a[2], 0, 0, 0);
		return true;
	}
	if (okind(n.a[0]) == K_VAL && S.dfr[val_id(n.a[0])])
		x64_st.fused++;
	s_add(S, OP_x64_jcc, T_NONE, mk_imm((s32)cc), n.a[1], n.a[2], 0);
	return true;
}
static bool sel_exit(sctx& S, u32 id, const irn& n)
{
	s_add(S, OP_h_exit, T_NONE, n.a[0], 0, 0, S.f->aux[id]);
	return true;
}
static bool sel_exit_npc(sctx& S, u32 id, const irn& n)
{
	s_add(S, OP_h_exit_npc, T_NONE, n.a[0], 0, 0, S.f->aux[id]);
	return true;
}
static bool sel_exit_ind(sctx& S, u32 id, const irn& n)
{
	s_add(S, OP_h_exit_ind, T_NONE, s_reg(S, n.a[0], T_I32), n.a[1], 0, S.f->aux[id]);
	return true;
}

//---- integer ----
//two address alu op , the imm on the right (commutative ops swap it there)
static opnd s_bin(sctx& S, u16 op, u32 ty, opnd a, opnd b, bool comm)
{
	if (comm && is_k(a) && !is_k(b))
	{
		opnd t = a;
		a = b;
		b = t;
	}
	opnd ha = s_reg(S, a, ty);
	opnd hb = s_in(S, b, ty);
	return s_op2(S, op, ty, ha, hb);
}
static bool sel_add(sctx& S, u32 id, const irn& n)
{
	opnd a = n.a[0], b = n.a[1];
	if (is_k(a))
	{
		a = n.a[1];
		b = n.a[0];
	}
	if (is_k(b) && (k_val(*S.f, b, n.ty) & ty_mask(n.ty)) == 0)
		s_def(S, id, 0, s_reg(S, a, n.ty));
	else
		s_def(S, id, 0, s_bin(S, OP_x64_add, n.ty, a, b, false));
	return true;
}
static bool sel_sub(sctx& S, u32 id, const irn& n)
{
	if (is_k(n.a[0]))
	{
		//k - b = -b + k
		opnd t = vo(s_add(S, OP_x64_neg, n.ty, s_reg(S, n.a[1], n.ty), 0, 0, 0));
		u64 k = k_val(*S.f, n.a[0], n.ty);
		if (k)
			t = s_op2(S, OP_x64_add, n.ty, t, s_kop(S, k, n.ty));
		s_def(S, id, 0, t);
		return true;
	}
	s_def(S, id, 0, s_bin(S, OP_x64_sub, n.ty, n.a[0], n.a[1], false));
	return true;
}
static bool sel_neg(sctx& S, u32 id, const irn& n)
{
	s_def(S, id, 0, vo(s_add(S, OP_x64_neg, n.ty, s_reg(S, n.a[0], n.ty), 0, 0, 0)));
	return true;
}
static bool sel_and(sctx& S, u32 id, const irn& n)
{
	s_def(S, id, 0, s_bin(S, OP_x64_and, n.ty, n.a[0], n.a[1], true));
	return true;
}
static bool sel_or(sctx& S, u32 id, const irn& n)
{
	s_def(S, id, 0, s_bin(S, OP_x64_or, n.ty, n.a[0], n.a[1], true));
	return true;
}
static bool sel_xor(sctx& S, u32 id, const irn& n)
{
	s_def(S, id, 0, s_bin(S, OP_x64_xor, n.ty, n.a[0], n.a[1], true));
	return true;
}
static bool sel_not(sctx& S, u32 id, const irn& n)
{
	s_def(S, id, 0, s_not(S, s_reg(S, n.a[0], n.ty), n.ty));
	return true;
}
//a op ~b
static opnd s_opc(sctx& S, u16 op, u32 ty, opnd a, opnd b)
{
	if (is_k(b))
		return s_bin(S, op, ty, a, s_kop(S, ~k_val(*S.f, b, ty), ty), true);
	opnd ha = s_in(S, a, ty);
	opnd t = s_not(S, s_reg(S, b, ty), ty);
	return s_op2(S, op, ty, t, ha);
}
static bool sel_andc(sctx& S, u32 id, const irn& n)
{
	s_def(S, id, 0, s_opc(S, OP_x64_and, n.ty, n.a[0], n.a[1]));
	return true;
}
static bool sel_orc(sctx& S, u32 id, const irn& n)
{
	s_def(S, id, 0, s_opc(S, OP_x64_or, n.ty, n.a[0], n.a[1]));
	return true;
}
static bool sel_nand(sctx& S, u32 id, const irn& n)
{
	s_def(S, id, 0, s_not(S, s_bin(S, OP_x64_and, n.ty, n.a[0], n.a[1], true), n.ty));
	return true;
}
static bool sel_nor(sctx& S, u32 id, const irn& n)
{
	s_def(S, id, 0, s_not(S, s_bin(S, OP_x64_or, n.ty, n.a[0], n.a[1], true), n.ty));
	return true;
}
static bool sel_eqv(sctx& S, u32 id, const irn& n)
{
	s_def(S, id, 0, s_not(S, s_bin(S, OP_x64_xor, n.ty, n.a[0], n.a[1], true), n.ty));
	return true;
}
static bool sel_mul(sctx& S, u32 id, const irn& n)
{
	s_def(S, id, 0, s_bin(S, OP_x64_imul, T_I32, n.a[0], n.a[1], true));
	return true;
}
static bool sel_mulh(sctx& S, u32 id, const irn& n)
{
	opnd a = s_reg(S, n.a[0], T_I32), b = s_reg(S, n.a[1], T_I32);
	s_def(S, id, 0, s_op2(S, n.op == OP_mulhs ? OP_x64_mulhs : OP_x64_mulhu, T_I32, a, b));
	return true;
}
static bool sel_mulov(sctx& S, u32 id, const irn& n)
{
	opnd a = n.a[0], b = n.a[1];
	if (is_k(a))
	{
		a = n.a[1];
		b = n.a[0];
	}
	opnd ha = s_reg(S, a, T_I32), hb = s_in(S, b, T_I32);
	s_def(S, id, 0, s_op2(S, OP_x64_imulo, T_I1, ha, hb));
	return true;
}
static bool sel_div(sctx& S, u32 id, const irn& n)
{
	opnd a = s_reg(S, n.a[0], T_I32), b = s_reg(S, n.a[1], T_I32);
	s_def(S, id, 0, s_op2(S, n.op == OP_divs ? OP_x64_divs : OP_x64_divu, T_I32, a, b));
	return true;
}
//b == 0 || (a == INT_MIN && b == -1)
static bool sel_divsov(sctx& S, u32 id, const irn& n)
{
	opnd z = s_cond_reg(S, s_cmpcc(S, n.a[1], mk_imm(0), XC_E, T_I32));
	opnd m = s_cond_reg(S, s_cmpcc(S, n.a[1], mk_imm(-1), XC_E, T_I32));
	opnd x = s_cond_reg(S, s_cmpcc(S, n.a[0], mk_pool(nir_pool(*S.f, 0x80000000u)), XC_E, T_I32));
	opnd t = s_op2(S, OP_x64_and, T_I1, m, x);
	s_def(S, id, 0, s_op2(S, OP_x64_or, T_I1, t, z));
	return true;
}
static bool sel_clz(sctx& S, u32 id, const irn& n)
{
	s_def(S, id, 0, vo(s_add(S, OP_x64_clz, T_I32, s_reg(S, n.a[0], T_I32), 0, 0, 0)));
	return true;
}
static bool sel_sext(sctx& S, u32 id, const irn& n)
{
	opnd a = s_reg(S, n.a[0], T_I32);
	s_def(S, id, 0, vo(s_add(S, n.op == OP_sext8 ? OP_x64_sx8 : OP_x64_sx16, T_I32, a, 0, 0, 0)));
	return true;
}
//rotl(a , n) & m (m all ones : no and) ; shl / shr when the mask drops exactly the rotated in bits
static opnd s_rotm(sctx& S, opnd a, opnd n, u32 m)
{
	if (m == 0)
		return s_const(S, 0, T_I32);
	if (!is_k(n))
	{
		opnd ha = s_reg(S, a, T_I32), hn = s_op(S, n);
		opnd t = s_op2(S, OP_x64_rol, T_I32, ha, hn);
		return m == 0xFFFFFFFF ? t : s_op2(S, OP_x64_and, T_I32, t, s_kop(S, m, T_I32));
	}
	u32 k = (u32)k_val(*S.f, n, T_I32) & 31;
	opnd ha = s_reg(S, a, T_I32);
	if (k == 0)
		return m == 0xFFFFFFFF ? ha : s_op2(S, OP_x64_and, T_I32, ha, s_kop(S, m, T_I32));
	opnd t;
	u32 left = 0xFFFFFFFFu << k, right = 0xFFFFFFFFu >> (32 - k);
	if ((m & ~left) == 0)
	{
		t = s_op2(S, OP_x64_shl, T_I32, ha, mk_imm((s32)k));
		m = m == left ? 0xFFFFFFFF : m;
	}
	else if ((m & ~right) == 0)
	{
		t = s_op2(S, OP_x64_shr, T_I32, ha, mk_imm((s32)(32 - k)));
		m = m == right ? 0xFFFFFFFF : m;
	}
	else
		t = s_op2(S, OP_x64_rol, T_I32, ha, mk_imm((s32)k));
	return m == 0xFFFFFFFF ? t : s_op2(S, OP_x64_and, T_I32, t, s_kop(S, m, T_I32));
}
static bool sel_rotl(sctx& S, u32 id, const irn& n)
{
	u32 m = n.op == OP_rotl ? 0xFFFFFFFF : S.f->aux[id];
	s_def(S, id, 0, s_rotm(S, n.a[0], n.a[1], m));
	return true;
}
static bool sel_rotlmi(sctx& S, u32 id, const irn& n)
{
	u32 m = S.f->aux[id];
	if (m == 0)
	{
		s_def(S, id, 0, s_reg(S, n.a[2], T_I32));
		return true;
	}
	opnd c = is_k(n.a[2]) ? 0 : s_op(S, n.a[2]);
	opnd t = s_rotm(S, n.a[0], n.a[1], m);
	if (m == 0xFFFFFFFF)
	{
		s_def(S, id, 0, t);
		return true;
	}
	opnd u = c ? s_op2(S, OP_x64_and, T_I32, c, s_kop(S, ~m, T_I32)) : s_kop(S, k_val(*S.f, n.a[2], T_I32) & ~m, T_I32);
	s_def(S, id, 0, s_op2(S, OP_x64_or, T_I32, t, u));
	return true;
}
static bool sel_shift(sctx& S, u32 id, const irn& n)
{
	u16 hop = n.op == OP_slw ? OP_x64_slw : n.op == OP_srw ? OP_x64_srw
	                                                       : OP_x64_sraw;
	if (!is_k(n.a[1]))
	{
		opnd a = s_reg(S, n.a[0], T_I32), c = s_op(S, n.a[1]);
		s_def(S, id, 0, s_op2(S, hop, T_I32, a, c));
		return true;
	}
	u32 k = (u32)k_val(*S.f, n.a[1], T_I32) & 63;
	if (k >= 32 && n.op != OP_sraw)
	{
		s_def(S, id, 0, s_const(S, 0, T_I32));
		return true;
	}
	if (k >= 32)
		k = 31;
	opnd a = s_reg(S, n.a[0], T_I32);
	if (k == 0)
	{
		s_def(S, id, 0, a);
		return true;
	}
	hop = n.op == OP_slw ? OP_x64_shl : n.op == OP_srw ? OP_x64_shr
	                                                   : OP_x64_sar;
	s_def(S, id, 0, s_op2(S, hop, T_I32, a, mk_imm((s32)k)));
	return true;
}
//ca of sraw : negative and a 1 shifted out (an imm count ; the variable one is an evcall)
static bool sel_sar_ca(sctx& S, u32 id, const irn& n)
{
	if (!is_k(n.a[1]))
		return false;
	u32 k = (u32)k_val(*S.f, n.a[1], T_I32) & 63;
	if (k == 0)
	{
		s_def(S, id, 0, s_const(S, 0, T_I1));
		return true;
	}
	opnd a = s_reg(S, n.a[0], T_I32);
	if (k >= 32)
	{
		s_cmp(S, T_I32, a, a, OP_x64_test);
		s_def(S, id, 0, s_setcc(S, XC_S, T_I1));
		return true;
	}
	s_cmp(S, T_I32, a, s_kop(S, (1u << k) - 1, T_I32), OP_x64_test);
	opnd o = s_setcc(S, XC_NE, T_I1);
	opnd sg = s_op2(S, OP_x64_shr, T_I1, a, mk_imm(31));
	s_def(S, id, 0, s_op2(S, OP_x64_and, T_I1, o, sg));
	return true;
}
//carry chains . r0 the sum , r1 the carry : cf after the add (adc for the carry in , bt sets cf) , ppc ca = x86 cf
//for adds , subfc's ca is "no borrow" (setae) . a sum nobody reads still gets a used def (setcc keeps it)
static bool sel_carry(sctx& S, u32 id, const irn& n)
{
	nfn& f = *S.f;
	bool r0 = S.uses[id][0] != 0, r1 = S.uses[id][1] != 0;
	opnd a = n.a[0], b = n.a[1];
	opnd sum;
	u32 cc = XC_B;
	switch (n.op)
	{
	case OP_addc:
		if (is_k(a))
		{
			a = n.a[1];
			b = n.a[0];
		}
		sum = s_bin(S, OP_x64_add, T_I32, a, b, false);
		break;
	case OP_subfc:
		//b - a
		if (is_k(b))
		{
			//k - a : ca = a <= k , before the neg
			u32 c0 = s_cmpcc(S, a, b, XC_BE, T_I32);
			if (r1)
				s_def(S, id, 1, s_cond_reg(S, c0));
			if (r0)
			{
				opnd t = vo(s_add(S, OP_x64_neg, T_I32, s_reg(S, a, T_I32), 0, 0, 0));
				u64 k = k_val(f, b, T_I32);
				if (k)
					t = s_op2(S, OP_x64_add, T_I32, t, s_kop(S, k, T_I32));
				s_def(S, id, 0, t);
			}
			return true;
		}
		sum = s_bin(S, OP_x64_sub, T_I32, b, a, false);
		cc = XC_AE;
		break;
	case OP_adde:
	case OP_subfe: {
		//subfe : ~a + b + c . a constant carry in : bt of a 1 (stc) , or a plain add ; subfe w/ c = 1 is b - a
		opnd c = n.a[2];
		u32 cv = is_k(c) ? (u32)k_val(f, c, T_I1) : 2;
		if (n.op == OP_subfe && cv == 1)
		{
			sum = s_bin(S, OP_x64_sub, T_I32, b, a, false);
			cc = XC_AE;
			break;
		}
		if (n.op == OP_adde && is_k(a) && !is_k(b))
		{
			a = n.a[1];
			b = n.a[0];
		}
		opnd ha = s_reg(S, a, T_I32);
		opnd hb = s_in(S, b, T_I32);
		opnd hc = cv == 2 ? s_op(S, c) : cv ? s_const(S, 1, T_I1)
		                                    : 0;
		if (n.op == OP_subfe)
			ha = s_not(S, ha, T_I32);
		if (hc)
		{
			s_add(S, OP_x64_bt, T_I1, hc, mk_imm(0), 0, 0);
			sum = s_op2(S, OP_x64_adc, T_I32, ha, hb);
		}
		else
			sum = s_op2(S, OP_x64_add, T_I32, ha, hb);
		break;
	}
	default:
		return false;
	}
	s_def(S, id, 0, sum);
	if (r1)
		s_def(S, id, 1, s_setcc(S, cc, T_I1, r0 ? 0 : sum));
	return true;
}
//((a ^ s) & (b ^ s)) >> 31
static bool sel_ovadd(sctx& S, u32 id, const irn& n)
{
	opnd t1 = s_bin(S, OP_x64_xor, T_I32, n.a[0], n.a[2], true);
	opnd t2 = s_bin(S, OP_x64_xor, T_I32, n.a[1], n.a[2], true);
	opnd t = s_op2(S, OP_x64_and, T_I32, t1, t2);
	s_def(S, id, 0, s_op2(S, OP_x64_shr, T_I1, t, mk_imm(31)));
	return true;
}

//---- deferred : cmp4s / cmp4u , cmpeq , crbit , i1 select ----
//cr4 of a compare : 8 lt | 4 gt | 2 eq | so = 6 lt + 2 gt + 2 + so (lt , gt exclusive) , three leas
static opnd s_cr4(sctx& S, const irn& d)
{
	const u8* cc = d.op == OP_cmp4s ? cc_s : cc_u;
	opnd so = s_in(S, d.a[2], T_I1);
	u32 c0 = s_cmpcc(S, d.a[0], d.a[1], cc[0], T_I32);
	if (c0 & CC_K)
	{
		u32 a = (u32)k_val(*S.f, d.a[0], T_I32), b = (u32)k_val(*S.f, d.a[1], T_I32);
		u32 v = cc_eval(cc[0], a, b) ? 8 : cc_eval(cc[1], a, b) ? 4
		                                                        : 2;
		if (is_k(so))
			return s_const(S, v | (u32)k_val(*S.f, so, T_I1), T_CR4);
		return s_lea(S, T_CR4, so, 0, 0, (s32)v);
	}
	bool sw = is_k(d.a[0]);
	opnd lt = s_setcc(S, sw ? cc_swap(cc[0]) : cc[0], T_I32);
	opnd gt = s_setcc(S, sw ? cc_swap(cc[1]) : cc[1], T_I32);
	opnd t = s_lea(S, T_I32, lt, lt, 1, 0);//3 lt
	t = s_lea(S, T_I32, gt, t, 0, 1);//3 lt + gt + 1 , doubled below
	if (is_k(so))
		return s_lea(S, T_CR4, t, t, 0, (s32)k_val(*S.f, so, T_I1));
	return s_lea(S, T_CR4, so, t, 1, 0);
}
static void s_mat(sctx& S, u32 id)
{
	nfn& f = *S.f;
	const irn& d = f.n[id];
	S.dfr[id] = 0;
	switch (d.op)
	{
	case OP_cmp4s:
	case OP_cmp4u:
		s_def(S, id, 0, s_cr4(S, d));
		return;
	case OP_select: {
		//i1 selects w/ constants are logic ops
		opnd c = d.a[0], x = d.a[1], y = d.a[2];
		bool kx = is_k(x), ky = is_k(y);
		u32 vx = kx ? (u32)k_val(f, x, T_I1) : 2, vy = ky ? (u32)k_val(f, y, T_I1) : 2;
		if (vx == 0 && vy == 1)
		{
			S.dfr[id] = 1;
			s_def(S, id, 0, s_cond_reg(S, s_cond(S, mk_val(id, 0)) ^ 0));
			S.dfr[id] = 0;
			return;
		}
		if (vx == 1 && vy == 0)
		{
			s_def(S, id, 0, s_cond_reg(S, s_cond(S, c)));
			return;
		}
		opnd hc = s_cond_reg(S, s_cond(S, c));
		if (vy == 0 || vx == 1)
		{
			opnd o = s_op(S, vy == 0 ? x : y);
			s_def(S, id, 0, s_op2(S, vy == 0 ? OP_x64_and : OP_x64_or, T_I1, hc, o));
		}
		else if (vx == 0 || vy == 1)
		{
			opnd o = s_op(S, vx == 0 ? y : x);
			opnd nc = s_not(S, hc, T_I1);
			s_def(S, id, 0, s_op2(S, vx == 0 ? OP_x64_and : OP_x64_or, T_I1, nc, o));
		}
		else
		{
			opnd hx = s_op(S, x), hy = s_op(S, y);
			s_cmp(S, T_I1, hc, hc, OP_x64_test);
			s_def(S, id, 0, vo(s_add(S, OP_x64_cmov, T_I1, mk_imm(XC_NE), hx, hy, 0)));
		}
		return;
	}
	default:
		//cmpeq , crbit : the condition as 0 / 1 (a compare's so bit is its so operand)
		if (d.op == OP_crbit && ((u32)k_val(f, d.a[1], T_I8) & 3) == 3)
		{
			const irn* x = m_def(S, d.a[0]);
			if (x && (x->op == OP_cmp4s || x->op == OP_cmp4u))
			{
				s_def(S, id, 0, s_reg(S, x->a[2], T_I1));
				return;
			}
		}
		S.dfr[id] = 1;
		s_def(S, id, 0, s_cond_reg(S, s_cond(S, mk_val(id, 0))));
		S.dfr[id] = 0;
		return;
	}
}
static bool sel_defer(sctx& S, u32 id, const irn& n)
{
	if (n.op == OP_select && n.ty != T_I1)
		return false;
	S.dfr[id] = 1;
	return true;
}
//non i1 selects : test + cmov
static bool sel_select(sctx& S, u32 id, const irn& n)
{
	opnd x = s_reg(S, n.a[1], n.ty), y = s_reg(S, n.a[2], n.ty);
	u32 cc = s_cond(S, n.a[0]);
	if (cc & CC_K)
	{
		s_def(S, id, 0, (cc & 1) ? x : y);
		return true;
	}
	s_def(S, id, 0, vo(s_add(S, OP_x64_cmov, n.ty, mk_imm((s32)cc), x, y, 0)));
	return true;
}
static bool sel_crins(sctx& S, u32 id, const irn& n)
{
	u32 sh = 3 - ((u32)k_val(*S.f, n.a[2], T_I8) & 3);
	opnd cr = s_reg(S, n.a[0], T_CR4);
	opnd t = s_op2(S, OP_x64_and, T_CR4, cr, mk_imm((s32)(~(1u << sh) & 0xF)));
	if (is_k(n.a[1]))
	{
		if (k_val(*S.f, n.a[1], T_I1))
			t = s_op2(S, OP_x64_or, T_CR4, t, mk_imm((s32)(1u << sh)));
		s_def(S, id, 0, t);
		return true;
	}
	opnd b = s_op(S, n.a[1]);
	if (sh)
		b = s_op2(S, OP_x64_shl, T_CR4, b, mk_imm((s32)sh));
	s_def(S, id, 0, s_op2(S, OP_x64_or, T_CR4, t, b));
	return true;
}
//a0 == k0 && a1 == k1 (i1s)
static bool sel_bcond(sctx& S, u32 id, const irn& n)
{
	u32 k = (u32)k_val(*S.f, n.a[2], T_I8);
	opnd x = s_reg(S, n.a[0], T_I1), y = s_reg(S, n.a[1], T_I1);
	if (!(k & 1))
		x = s_not(S, x, T_I1);
	if (!(k & 2))
		y = s_not(S, y, T_I1);
	s_def(S, id, 0, s_op2(S, OP_x64_and, T_I1, x, y));
	return true;
}
static bool sel_brtgt(sctx& S, u32 id, const irn& n)
{
	s_def(S, id, 0, s_op2(S, OP_x64_and, T_I32, s_reg(S, n.a[0], T_I32), mk_imm(-4)));
	return true;
}
//cr logic , k the truth table bit (a0 << 1 | a1)
static bool sel_crlog(sctx& S, u32 id, const irn& n)
{
	u32 k = (u32)k_val(*S.f, n.a[2], T_I8) & 15;
	opnd a = n.a[0], b = n.a[1];
	opnd r;
	switch (k)
	{
	case 0:
	case 15:
		r = s_const(S, k & 1, T_I1);
		break;
	case 12:
		r = s_reg(S, a, T_I1);
		break;
	case 10:
		r = s_reg(S, b, T_I1);
		break;
	case 3:
		r = s_not(S, s_reg(S, a, T_I1), T_I1);
		break;
	case 5:
		r = s_not(S, s_reg(S, b, T_I1), T_I1);
		break;
	case 8:
		r = s_bin(S, OP_x64_and, T_I1, a, b, true);
		break;
	case 14:
		r = s_bin(S, OP_x64_or, T_I1, a, b, true);
		break;
	case 6:
		r = s_bin(S, OP_x64_xor, T_I1, a, b, true);
		break;
	case 7:
		r = s_not(S, s_bin(S, OP_x64_and, T_I1, a, b, true), T_I1);
		break;
	case 1:
		r = s_not(S, s_bin(S, OP_x64_or, T_I1, a, b, true), T_I1);
		break;
	case 9:
		r = s_not(S, s_bin(S, OP_x64_xor, T_I1, a, b, true), T_I1);
		break;
	case 4:
		r = s_opc(S, OP_x64_and, T_I1, a, b);
		break;
	case 2:
		r = s_opc(S, OP_x64_and, T_I1, b, a);
		break;
	case 13:
		r = s_opc(S, OP_x64_or, T_I1, a, b);
		break;
	case 11:
		r = s_opc(S, OP_x64_or, T_I1, b, a);
		break;
	default:
		return false;
	}
	s_def(S, id, 0, r);
	return true;
}
//a << 4 | cr
static bool sel_crcat(sctx& S, u32 id, const irn& n)
{
	opnd a = s_reg(S, n.a[0], T_I32);
	opnd c = s_in(S, n.a[1], T_CR4);
	opnd t = s_op2(S, OP_x64_shl, T_I32, a, mk_imm(4));
	s_def(S, id, 0, s_op2(S, OP_x64_or, T_I32, t, c));
	return true;
}
//(a >> k) & m in ty
static opnd s_field(sctx& S, opnd a, u32 k, u32 m, u32 ty)
{
	opnd h = s_reg(S, a, T_I32);
	if (k & 31)
		h = s_op2(S, OP_x64_shr, T_I32, h, mk_imm((s32)(k & 31)));
	return s_op2(S, OP_x64_and, ty, h, s_kop(S, m, T_I32));
}
static bool sel_crfld(sctx& S, u32 id, const irn& n)
{
	s_def(S, id, 0, s_field(S, n.a[0], (u32)k_val(*S.f, n.a[1], T_I8), 0xF, T_CR4));
	return true;
}
static bool sel_xbit(sctx& S, u32 id, const irn& n)
{
	s_def(S, id, 0, s_field(S, n.a[0], (u32)k_val(*S.f, n.a[1], T_I8), 1, T_I1));
	return true;
}
static bool sel_str_ext(sctx& S, u32 id, const irn& n)
{
	s_def(S, id, 0, s_field(S, n.a[0], (u32)k_val(*S.f, n.a[1], T_I8), 0xFF, T_I32));
	return true;
}
static bool sel_str_ins(sctx& S, u32 id, const irn& n)
{
	u32 k = (u32)k_val(*S.f, n.a[2], T_I8) & 31;
	opnd a = s_in(S, n.a[0], T_I32);
	opnd t = s_op2(S, OP_x64_and, T_I32, s_reg(S, n.a[1], T_I32), mk_imm(0xFF));
	if (k)
		t = s_op2(S, OP_x64_shl, T_I32, t, mk_imm((s32)k));
	s_def(S, id, 0, s_op2(S, OP_x64_or, T_I32, t, a));
	return true;
}
//so << 31 | ov << 30 | ca << 29
static bool sel_xer_get(sctx& S, u32 id, const irn& n)
{
	opnd so = s_reg(S, n.a[0], T_I1), ov = s_reg(S, n.a[1], T_I1), ca = s_reg(S, n.a[2], T_I1);
	opnd t = s_lea(S, T_I32, ov, so, 1, 0);
	t = s_lea(S, T_I32, ca, t, 1, 0);
	s_def(S, id, 0, s_op2(S, OP_x64_shl, T_I32, t, mk_imm(29)));
	return true;
}
static bool sel_xer_bc(sctx& S, u32 id, const irn& n)
{
	opnd a = s_in(S, n.a[0], T_I32);
	opnd b = s_op2(S, OP_x64_and, T_I32, s_reg(S, n.a[1], T_I8), mk_imm(0x7F));
	s_def(S, id, 0, s_op2(S, OP_x64_or, T_I32, b, a));
	return true;
}
static bool sel_xer_bcw(sctx& S, u32 id, const irn& n)
{
	s_def(S, id, 0, s_op2(S, OP_x64_and, T_I8, s_reg(S, n.a[0], T_I32), mk_imm(0x7F)));
	return true;
}
//sprs w/ storage in the context : a plain load / store (else the evcall)
static bool spr_ofs(u32 n, s32* ofs)
{
	s64 d = (s64)((u8*)spr_ref(n) - mem_base);
	if (d < GC_CTX_OFS || d + 4 > GC_CTX_OFS + (s64)sizeof(gc_context))
		return false;
	*ofs = (s32)d;
	return true;
}
static bool sel_ldspr(sctx& S, u32 id, const irn& n)
{
	s32 o;
	if (!spr_ofs(S.f->aux[id], &o))
		return false;
	s_def(S, id, 0, vo(s_add(S, OP_x64_ldm, T_I32, 0, 0, 0, (u32)o)));
	return true;
}
static bool sel_stspr(sctx& S, u32 id, const irn& n)
{
	s32 o;
	if (!spr_ofs(S.f->aux[id], &o))
		return false;
	s_add(S, OP_x64_stm, T_I32, s_in(S, n.a[0], T_I32), 0, 0, (u32)o);
	return true;
}

//any op w/ an eval and at most one result : its eval as a helper call (x64.h)
static bool sel_evcall(sctx& S, u32 id, const irn& n)
{
	const op_info& o = kOps[n.op];
	if (!o.eval || o.nr > 1 || (o.fl & (OF_TERM | OF_PHI)))
		return false;
	nfn& f = *S.f;
	opnd a[3] = { 0, 0, 0 };
	for (u32 k = 0; k < o.na; k++)
	{
		u32 ak = o.ak[k] & ~AK_OPT;
		if (ak != AK_VAL && ak != AK_IMM)
			return false;
		if (okind(n.a[k]) == K_SLOT)
			return false;
		u32 at = o.at[k] == T_ANY ? n.ty : o.at[k];
		a[k] = n.a[k] ? s_in(S, n.a[k], at) : 0;
	}
	u16 pi = nir_pool(f, ((u64)n.op << 32) | f.aux[id]);
	u16 h = s_add(S, o.nr ? OP_x64_evcall : OP_x64_evcallv, o.nr ? n.ty : (u8)T_NONE, a[0], a[1], a[2], pi);
	if (o.nr)
		s_def(S, id, 0, vo(h));
	x64_st.evcalls++;
	return true;
}

//rows per M op , first match wins , then the evcall fallback
#define SEL_MAX 4
struct sel_tab
{
	sel_fn* f[OP_COUNT][SEL_MAX];
};
static sel_tab st;
static bool st_done;

static void sel_reg(u32 op, sel_fn* fn)
{
	for (u32 i = 0; i < SEL_MAX; i++)
		if (!st.f[op][i])
		{
			st.f[op][i] = fn;
			return;
		}
	verify(false);
}

static void sel_init()
{
	if (st_done)
		return;
	sel_reg(OP_nop, sel_nop);
	sel_reg(OP_const, sel_const);
	sel_reg(OP_copy, sel_copy);
	sel_reg(OP_ld_slot, sel_ld_slot);
	sel_reg(OP_st_slot, sel_st_slot);
	sel_reg(OP_gblk, sel_gblk);
	sel_reg(OP_interp, sel_interp);
	sel_reg(OP_br, sel_br);
	sel_reg(OP_cbr, sel_cbr);
	sel_reg(OP_exit, sel_exit);
	sel_reg(OP_exit_npc, sel_exit_npc);
	sel_reg(OP_exit_ind, sel_exit_ind);
	sel_reg(OP_add, sel_add);
	sel_reg(OP_sub, sel_sub);
	sel_reg(OP_neg, sel_neg);
	sel_reg(OP_and, sel_and);
	sel_reg(OP_or, sel_or);
	sel_reg(OP_xor, sel_xor);
	sel_reg(OP_not, sel_not);
	sel_reg(OP_andc, sel_andc);
	sel_reg(OP_orc, sel_orc);
	sel_reg(OP_nand, sel_nand);
	sel_reg(OP_nor, sel_nor);
	sel_reg(OP_eqv, sel_eqv);
	sel_reg(OP_mul, sel_mul);
	sel_reg(OP_mulhs, sel_mulh);
	sel_reg(OP_mulhu, sel_mulh);
	sel_reg(OP_mulov, sel_mulov);
	sel_reg(OP_divs, sel_div);
	sel_reg(OP_divu, sel_div);
	sel_reg(OP_divsov, sel_divsov);
	sel_reg(OP_clz, sel_clz);
	sel_reg(OP_sext8, sel_sext);
	sel_reg(OP_sext16, sel_sext);
	sel_reg(OP_rotl, sel_rotl);
	sel_reg(OP_rotlmask, sel_rotl);
	sel_reg(OP_rotlmi, sel_rotlmi);
	sel_reg(OP_slw, sel_shift);
	sel_reg(OP_srw, sel_shift);
	sel_reg(OP_sraw, sel_shift);
	sel_reg(OP_sar_ca, sel_sar_ca);
	sel_reg(OP_addc, sel_carry);
	sel_reg(OP_adde, sel_carry);
	sel_reg(OP_subfc, sel_carry);
	sel_reg(OP_subfe, sel_carry);
	sel_reg(OP_ovadd, sel_ovadd);
	sel_reg(OP_cmp4s, sel_defer);
	sel_reg(OP_cmp4u, sel_defer);
	sel_reg(OP_cmpeq, sel_defer);
	sel_reg(OP_crbit, sel_defer);
	sel_reg(OP_select, sel_defer);
	sel_reg(OP_select, sel_select);
	sel_reg(OP_crins, sel_crins);
	sel_reg(OP_bcond, sel_bcond);
	sel_reg(OP_brtgt, sel_brtgt);
	sel_reg(OP_crlog, sel_crlog);
	sel_reg(OP_crcat, sel_crcat);
	sel_reg(OP_crfld, sel_crfld);
	sel_reg(OP_xbit, sel_xbit);
	sel_reg(OP_str_ext, sel_str_ext);
	sel_reg(OP_str_ins, sel_str_ins);
	sel_reg(OP_xer_get, sel_xer_get);
	sel_reg(OP_xer_bc, sel_xer_bc);
	sel_reg(OP_xer_bcw, sel_xer_bcw);
	sel_reg(OP_ldspr, sel_ldspr);
	sel_reg(OP_stspr, sel_stspr);
	st_done = true;
}

static void sel_run(nfn& f, const jit_profile& p)
{
	sel_init();
	sctx& S = *(sctx*)nir_scratch(f);
	S.f = &f;
	//only M ids index these (the H nodes select adds come after f.nn)
	memset(S.map, 0, f.nn * sizeof(S.map[0]));
	memset(S.uses, 0, f.nn * sizeof(S.uses[0]));
	memset(S.dfr, 0, f.nn * sizeof(S.dfr[0]));
	for (u32 i = 0; i < f.nseq; i++)
	{
		const irn& n = f.n[f.seq[i]];
		const op_info& o = kOps[n.op];
		for (u32 k = 0; k < o.na; k++)
			if (okind(n.a[k]) == K_VAL && S.uses[val_id(n.a[k])][val_res(n.a[k])] < 0xFFFF)
				S.uses[val_id(n.a[k])][val_res(n.a[k])]++;
	}
	nb_begin(f);
	for (u32 b = 0; b < f.nb && !f.fail && !f.oflow; b++)
	{
		nb_at(f, (u16)b);
		S.fok = 0;
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b) && !f.fail && !f.oflow; i++)
		{
			u32 id = f.seq[i];
			const irn n = f.n[id];
			const op_info& o = kOps[n.op];
			S.gi = f.gidx[id];
			x64_st.sel_nodes++;
			//dead pure nodes (dce leaves none , a pass may)
			if ((o.fl & OF_PURE) && o.nr && !S.uses[id][0] && (o.nr < 2 || !S.uses[id][1]))
				continue;
			bool done = false;
			for (u32 k = 0; k < SEL_MAX && st.f[n.op][k] && !done; k++)
				done = st.f[n.op][k](S, id, n);
			if (!done)
				done = sel_evcall(S, id, n);
			if (!done)
				nir_fail(f, "no row for %s", op_name(n.op));
		}
	}
	nb_end(f);
}
const jit_pass P_x64_sel = { "x64_sel", sel_run, P_MIR, P_HIR, P_MIR | P_USES | P_CFG };
