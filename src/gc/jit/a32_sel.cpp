//A32 legalize + select (a32.h) . owner : sel module
//M -> H , one M node at a time in program order (a streaming rewrite , x64_sel's shape) . three address rows , an
//imm operand only where the row encodes it (a32_imm_ok) , else an h_const . compares , cr bits , cmpeq and i1
//selects are deferred : they become flags at their consumer (cbr -> cmp + b<cc> , a cr field store -> the field
//word from the flags) and a register value only where a consumer needs one (sec. 10.4) . a compare against 0 is
//cmp r , #0 (the flags of adds / subs / ands would give a wrong signed condition : V) ; C after subs / sbcs / rsbs /
//cmp is ppc CA (no inversion , sec. 10.4) . every operand of a flags producer is materialized before it : nothing
//between a cmp c , #1 and its adcs writes the flags
#include "a32_sel.h"
#include "a32_enc.h"
#include "a32_sel.h"
#include "gc/gc_context.h"
#include "gc/gekko/spr.h"

a32_stats a32_st;

//---- legalize ----
//i64 has no class on A32 (A.5) : a region w/ an i64 value (a result , a value operand , a 64 bit pool word used as an
//integer) runs on irint . P2's lifters make none
static INLINE bool ty_wide(u32 ty)
{
	return ty == T_I64;
}
static void legal_run(nfn& f, const jit_profile& p)
{
	for (u32 i = 0; i < f.nseq && !f.fail; i++)
	{
		u32 id = f.seq[i];
		const irn& n = f.n[id];
		const op_info& o = kOps[n.op];
		bool bad = false;
		for (u32 r = 0; r < o.nr; r++)
			bad |= ty_wide(res_ty(n, r));
		for (u32 k = 0; k < o.na; k++)
		{
			u32 ak = o.ak[k] & ~AK_OPT;
			opnd a = n.a[k];
			if (ak != AK_VAL && ak != AK_IMM)
				continue;
			//a const's word is its value (the node's type)
			u32 at = n.op == OP_const || o.at[k] == T_ANY ? n.ty : o.at[k];
			if (okind(a) == K_VAL)
				bad |= ty_wide(res_ty(f.n[val_id(a)], val_res(a)));
			else if (okind(a) == K_POOL && at != T_F64 && at != T_V2F32 && (f.pool[pool_idx(a)] >> 32))
				bad = true;
			if (ak == AK_VAL && okind(a) != K_NONE)
				bad |= ty_wide(at);
		}
		if (bad)
			nir_fail(f, "a32_legal: i64 value");
	}
}
const jit_pass P_a32_legal = { "a32_legal", legal_run, P_MIR, 0, 0 };

//---- select ----
//sctx : a32_sel.h

static INLINE u32 ty_mask(u32 ty)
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
	}
	return 0xFFFFFFFF;
}
//a constant operand : an imm , a pool word , or the value of an M const (the lifters make one for a constant that
//isn't a K_IMM) , so the rows see its value (imm forms , folding)
static INLINE bool is_kop(opnd o)
{
	return okind(o) == K_IMM || okind(o) == K_POOL;
}
static INLINE bool kdef(const nfn& f, opnd o)
{
	return okind(o) == K_VAL && f.n[val_id(o)].op == OP_const && !f.n[val_id(o)].a[0] && !val_res(o);
}
bool isk(const sctx& S, opnd o)
{
	return is_kop(o) || kdef(*S.f, o);
}
//a constant operand's value masked to ty
u32 kval(const sctx& S, opnd o, u32 ty)
{
	const nfn& f = *S.f;
	u64 v = okind(o) == K_POOL ? f.pool[pool_idx(o)] : okind(o) == K_VAL ? f.aux[val_id(o)]
	                                                                     : (u64)(s64)imm_val(o);
	return (u32)v & ty_mask(ty);
}
//v as operand 1 of row op : the row's form or its alternative (a32_imm_ok ; rscs is sel's row , the modimm only)
static bool imm_ok(u32 op, u32 v)
{
	if (op == OP_a32_rscs)
		return a32_modimm(v) >= 0;
	return a32_imm_ok(op, v);
}
static INLINE bool pow2(u32 v)
{
	return v && !(v & (v - 1));
}
static INLINE u32 ctz(u32 v)
{
	return (u32)__builtin_ctz(v);
}
//m a run of ones [p , p + w) that doesn't wrap
static bool field(u32 m, u32* p, u32* w)
{
	if (!m)
		return false;
	u32 lo = ctz(m);
	u32 x = m >> lo;
	if (x & (x + 1))
		return false;
	*p = lo;
	*w = x == 0xFFFFFFFF ? 32 : ctz(x + 1);
	return true;
}

u16 s_add(sctx& S, u16 op, u8 ty, opnd a0, opnd a1, opnd a2, u32 aux)
{
	u32 hf = is_hop(op) ? hopi(op).hf : 0;
	if (hf & (HF_WF | HF_CALL))
		S.fok = 0;
	return nb_add(*S.f, op, ty, a0, a1, a2, aux, S.gi);
}
//the H operand of an immediate v (ty) : K_IMM if it fits , else a pool word
opnd s_kop(sctx& S, u32 v, u32 ty)
{
	v &= ty_mask(ty);
	s32 s = (s32)v;
	return imm_fits(s) ? mk_imm(s) : mk_pool(nir_pool(*S.f, v));
}
//a register value holding v
opnd s_const(sctx& S, u32 v, u32 ty)
{
	return vo(s_add(S, OP_h_const, (u8)ty, 0, 0, 0, v & ty_mask(ty)));
}
//v as operand 1 of row op : the imm if the row takes it , else a register
static opnd s_k(sctx& S, u16 op, u32 v, u32 ty)
{
	v &= ty_mask(ty);
	return imm_ok(op, v) ? s_kop(S, v, ty) : s_const(S, v, ty);
}

static void s_mat(sctx& S, u32 id);
//the H operand of M operand o (a deferred value gets materialized here)
opnd s_op(sctx& S, opnd o)
{
	if (okind(o) != K_VAL)
		return o;
	u32 id = val_id(o), r = val_res(o);
	if (!S.map[id][r] && S.dfr[id])
	{
		opnd m0 = S.map[id][0], m1 = S.map[id][1];
		s_mat(S, id);
		//made in another block than its own : this one's only (it may not dominate the other uses)
		if (S.sb[id] != S.cb)
		{
			opnd v = S.map[id][r];
			//(a cr field's context word stays , it was made in its block)
			S.map[id][0] = m0;
			S.map[id][1] = m1;
			S.dfr[id] = 1;
			return o_bare(v);
		}
	}
	return o_bare(S.map[id][r]);
}
//operand 1 of row op : an imm it encodes , else a register
static opnd s_in(sctx& S, u16 op, opnd o, u32 ty)
{
	if (!isk(S, o) || (!is_kop(o) && !imm_ok(op, kval(S, o, ty))))
		return s_op(S, o);
	return s_k(S, op, kval(S, o, ty), ty);
}
//an operand in a register (an M const : its h_const)
opnd s_reg(sctx& S, opnd o, u32 ty)
{
	if (is_kop(o))
		return s_const(S, kval(S, o, ty), ty);
	return s_op(S, o);
}
//the M node that defines o , 0 if o isn't a value
const irn* m_def(sctx& S, opnd o)
{
	if (okind(o) != K_VAL)
		return 0;
	return &S.f->n[val_id(o)];
}

//---- small builders (H operands) ----
//the shifter of a dp row's register operand 1 (ops_a32.def aux)
static INLINE u32 shf(u32 sh, u32 n)
{
	return (sh << 5) | (n & 31);
}
static opnd s_op2(sctx& S, u16 op, u32 ty, opnd a, opnd b, u32 aux = 0)
{
	return vo(s_add(S, op, (u8)ty, a, b, 0, aux));
}
static opnd s_op1(sctx& S, u16 op, u32 ty, opnd a, u32 aux = 0)
{
	return vo(s_add(S, op, (u8)ty, a, 0, 0, aux));
}
//~v in ty (mvn for i32 , eor w/ the mask for the narrow ones : values stay zero extended)
static opnd s_not(sctx& S, opnd v, u32 ty)
{
	if (ty_mask(ty) == 0xFFFFFFFF)
		return s_op1(S, OP_a32_mvn, ty, v);
	return s_op2(S, OP_a32_eor, ty, v, s_k(S, OP_a32_eor, ty_mask(ty), ty));
}
//a shift / rotate of register a by an imm count (0 : a)
static opnd s_shi(sctx& S, u16 op, u32 ty, opnd a, u32 k)
{
	if (!k)
		return a;
	return s_op2(S, op, ty, a, mk_imm((s32)k));
}
//(a >> lsb) & (2^w - 1) , lsr when the field reaches bit 31
static opnd s_ubfx(sctx& S, u32 ty, opnd a, u32 lsb, u32 w)
{
	if (lsb + w >= 32)
		return s_shi(S, OP_a32_lsr, ty, a, lsb);
	return s_op1(S, OP_a32_ubfx, ty, a, lsb | (w << 8));
}
//register h & k in ty : and / bic modimm , a field (ubfx , + lsl) , else an h_const
static opnd s_andk(sctx& S, opnd h, u32 k, u32 ty)
{
	k &= ty_mask(ty);
	if (k == 0)
		return s_const(S, 0, ty);
	if (k == ty_mask(ty))
		return h;
	if (imm_ok(OP_a32_and, k))
		return s_op2(S, OP_a32_and, ty, h, s_kop(S, k, ty));
	u32 p, w;
	if (field(k, &p, &w))
		return s_shi(S, OP_a32_lsl, ty, s_ubfx(S, ty, h, p, w), p);
	return s_op2(S, OP_a32_and, ty, h, s_const(S, k, ty));
}
//flags of cmp / tst a , b (ty) , reused when the last flags writer compared the same
static void s_cmp(sctx& S, u16 op, u32 ty, opnd a, opnd b)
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
	return vo(s_add(S, OP_a32_setcc, (u8)ty, mk_imm((s32)cc), keep, 0, 0));
}

//condition codes : the signed / unsigned compare of a field (lt gt eq) , swapped operands
static const u8 cc_s[3] = { AC_LT, AC_GT, AC_EQ };
static const u8 cc_u[3] = { AC_LO, AC_HI, AC_EQ };
static u32 cc_swap(u32 cc)
{
	switch (cc)
	{
	case AC_LT:
		return AC_GT;
	case AC_GT:
		return AC_LT;
	case AC_LE:
		return AC_GE;
	case AC_GE:
		return AC_LE;
	case AC_LO:
		return AC_HI;
	case AC_HI:
		return AC_LO;
	case AC_LS:
		return AC_HS;
	case AC_HS:
		return AC_LS;
	}
	return cc;
}
//compile time value of cc for a cmp of constants
static bool cc_eval(u32 cc, u32 a, u32 b)
{
	switch (cc)
	{
	case AC_EQ:
		return a == b;
	case AC_NE:
		return a != b;
	case AC_LT:
		return (s32)a < (s32)b;
	case AC_GT:
		return (s32)a > (s32)b;
	case AC_LO:
		return a < b;
	case AC_HI:
		return a > b;
	}
	verify(false);
	return false;
}

//flags for "cc holds iff a <op> b" (a , b i32 M operands) , returns cc , or CC_K | the constant result . both
//operands are in registers / imms before the cmp ; against 0 it is cmp r , #0 (V = 0 : every condition is right)
#define CC_K 0x10
static u32 s_cmpcc(sctx& S, opnd a, opnd b, u32 cc, u32 ty)
{
	if (isk(S, a) && isk(S, b))
		return CC_K | (cc_eval(cc, kval(S, a, ty), kval(S, b, ty)) ? 1 : 0);
	if (isk(S, a))
	{
		opnd t = a;
		a = b;
		b = t;
		cc = cc_swap(cc);
	}
	opnd ha = s_op(S, a), hb = s_in(S, OP_a32_cmp, b, ty);
	s_cmp(S, OP_a32_cmp, ty, ha, hb);
	return cc;
}

static INLINE bool cr_slot(u32 s)
{
	return s >= S_CR && s < S_CR + 8;
}
//cr4 M operand c is a field as loaded : the context's word (a byte per bit) , else 0
static opnd cr_word(sctx& S, opnd c)
{
	const irn* x = m_def(S, c);
	if (!x || !(x->op == OP_ld_slot ? cr_slot(slot_of(x->a[0])) : x->op == OP_phi && x->ty == T_CR4))
		return 0;
	return S.map[val_id(c)][1];
}

//and w/ constant bits put in it
static opnd cr_wform(sctx& S, opnd c)
{
	if (opnd w = cr_word(S, c))
		return w;
	const irn* x = m_def(S, c);
	if (!x || x->op != OP_crins || !isk(S, x->a[1]))
		return 0;
	opnd w = cr_wform(S, x->a[0]);
	if (!w)
		return 0;
	u32 b = 1u << (8 * (kval(S, x->a[2], T_I8) & 3));
	return s_op2(S, kval(S, x->a[1], T_I1) ? OP_a32_orr : OP_a32_bic, T_I32, w, mk_imm((s32)b));
}

//the condition (flags + cc) under which i1 M operand c is 1 , CC_K | value for constants
static u32 s_cond(sctx& S, opnd c);
static u32 s_cond_val(sctx& S, opnd c)
{
	if (isk(S, c))
		return CC_K | kval(S, c, T_I1);
	opnd h = s_op(S, c);
	s_cmp(S, OP_a32_cmp, T_I1, h, mk_imm(0));
	return AC_NE;
}
static u32 s_cond(sctx& S, opnd c)
{
	const irn* d = m_def(S, c);
	if (!d || !S.dfr[val_id(c)] || S.map[val_id(c)][0])
		return s_cond_val(S, c);
	switch (d->op)
	{
	case OP_cmpeq:
		return s_cmpcc(S, d->a[0], d->a[1], AC_EQ, T_I32);
	case OP_crbit: {
		u32 k = kval(S, d->a[1], T_I8) & 3;
		const irn* x = m_def(S, d->a[0]);
		if (x && (x->op == OP_cmp4s || x->op == OP_cmp4u))
		{
			if (k == 3)
				return s_cond(S, x->a[2]);
			return s_cmpcc(S, x->a[0], x->a[1], (x->op == OP_cmp4s ? cc_s : cc_u)[k], T_I32);
		}
		if (x && a32_sel_isfc(x->op))
			return a32_sel_fcc(S, *x, k);
		if (isk(S, d->a[0]))
			return CC_K | ((kval(S, d->a[0], T_CR4) >> (3 - k)) & 1);
		if (opnd w = cr_word(S, d->a[0]))
		{
			s_cmp(S, OP_a32_tst, T_I32, w, mk_imm(1 << (8 * k)));
			return AC_NE;
		}
		//a bit test : eq / ne only (tst's V / C aren't a compare's)
		opnd h = s_op(S, d->a[0]);
		s_cmp(S, OP_a32_tst, T_CR4, h, mk_imm(8 >> k));
		return AC_NE;
	}
	case OP_select:
		//!x
		if (isk(S, d->a[1]) && isk(S, d->a[2]) && kval(S, d->a[1], T_I1) == 0 && kval(S, d->a[2], T_I1) == 1)
			return s_cond(S, d->a[0]) ^ 1;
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

static bool sel_nop(sctx& S, u32 id, const irn& n)
{
	return true;
}
static bool sel_const(sctx& S, u32 id, const irn& n)
{
	//a 64 bit word only for an f64 (legal failed the rest) : the emitter fails it (P3 : the pool)
	s_def(S, id, 0, vo(s_add(S, OP_h_const, n.ty, n.a[0], 0, 0, S.f->aux[id])));
	return true;
}
static bool sel_copy(sctx& S, u32 id, const irn& n)
{
	s_def(S, id, 0, s_reg(S, n.a[0], n.ty));
	return true;
}
static bool sel_ld_slot(sctx& S, u32 id, const irn& n)
{
	u32 s = slot_of(n.a[0]);
	if (cr_slot(s))
	{
		//the field's word , packed when a use wants the nibble (its bits are tested in the word)
		S.map[id][1] = vo(s_add(S, OP_h_ldctx, T_I32, n.a[0], 0, 0, 0));
		S.dfr[id] = 1;
		return true;
	}
	s_def(S, id, 0, vo(s_add(S, OP_h_ldctx, n.ty, n.a[0], 0, 0, 0)));
	return true;
}
//a compare's cr field from the flags : the context word (w : a byte per bit , lt 1 gt 0x100 eq 0x10000 so
//0x1000000) or the cr4 nibble . so is in its register (or a constant) before the cmp
static opnd s_crcmp(sctx& S, const irn& d, bool w)
{
	const u8* cc = d.op == OP_cmp4s ? cc_s : cc_u;
	u32 sov = isk(S, d.a[2]) ? kval(S, d.a[2], T_I1) : 2;
	opnd so = sov == 2 ? s_op(S, d.a[2]) : 0;
	u32 ty = w ? T_I32 : T_CR4;
	u32 c0 = s_cmpcc(S, d.a[0], d.a[1], cc[0], T_I32);
	opnd t;
	if (c0 & CC_K)
	{
		u32 a = kval(S, d.a[0], T_I32), b = kval(S, d.a[1], T_I32);
		u32 k = cc_eval(cc[0], a, b) ? 0 : cc_eval(cc[1], a, b) ? 1
		                                                        : 2;
		u32 v = w ? 1u << (8 * k) : 8u >> k;
		t = s_const(S, v | (sov == 1 ? (w ? 0x01000000u : 1u) : 0), ty);
	}
	else
	{
		//s_cmpcc swapped the operands when a0 was the constant
		u32 kind = (d.op == OP_cmp4s ? 0 : 1) | (w ? 2 : 0) | (isk(S, d.a[0]) ? 4 : 0);
		t = vo(s_add(S, OP_a32_crf, (u8)ty, mk_imm((s32)kind), 0, 0, 0));
		if (sov == 1)
			t = s_op2(S, OP_a32_orr, ty, t, mk_imm(w ? 0x01000000 : 1));
	}
	if (so)
		t = s_op2(S, OP_a32_orr, ty, t, so, w ? shf(AS_LSL, 24) : 0);
	a32_st.fused++;
	return t;
}
//a constant cr4's context word
static u32 cr_kw(u32 v)
{
	return ((v * 0x08040201u) >> 3) & 0x01010101u;
}
//the context word of cr4 M operand c in a register
static opnd s_crw(sctx& S, opnd c)
{
	const irn* d = m_def(S, c);
	if (isk(S, c))
		return s_const(S, cr_kw(kval(S, c, T_CR4)), T_I32);
	if (d && (d->op == OP_cmp4s || d->op == OP_cmp4u))
		return s_crcmp(S, *d, true);
	if (d && a32_sel_isfc(d->op))
		return a32_sel_fcrw(S, *d);
	if (opnd x = cr_wform(S, c))
		return x;
	return s_op1(S, OP_a32_crunpk, T_I32, s_op(S, c));
}
static bool sel_st_slot(sctx& S, u32 id, const irn& n)
{
	if (cr_slot(slot_of(n.a[0])))
		s_add(S, OP_h_stctx, T_I32, n.a[0], s_crw(S, n.a[1]), 0, 0);
	else
		s_add(S, OP_h_stctx, n.ty, n.a[0], s_reg(S, n.a[1], n.ty), 0, 0);
	return true;
}
static bool sel_gblk(sctx& S, u32 id, const irn& n)
{
	s_add(S, OP_h_gblk, T_NONE, 0, 0, 0, S.f->aux[id]);
	return true;
}
static bool sel_gchg(sctx& S, u32 id, const irn& n)
{
	s_add(S, OP_h_gchg, T_NONE, 0, 0, 0, S.f->aux[id]);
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
		a32_st.fused++;
	s_add(S, OP_a32_bcc, T_NONE, mk_imm((s32)cc), n.a[1], n.a[2], 0);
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

#if NGC_AOT
//what the next call or ret passes in registers : its rows are right before it
static u16 cvp[CV_IN];
static u32 ncvp;
static bool sel_cv_put(sctx& S, u32 id, const irn& n)
{
	if (ncvp == CV_IN)
		return false;
	cvp[ncvp++] = (u16)id;
	return true;
}
static bool sel_cv_get(sctx& S, u32 id, const irn& n)
{
	s_def(S, id, 0, vo(s_add(S, OP_h_cvget, n.ty, n.a[0], 0, 0, S.f->aux[id])));
	return true;
}
//(the record's operand goes along)
static bool sel_call(sctx& S, u32 id, const irn& n)
{
	opnd v[CV_IN];
	const opnd to = n.op != OP_call && n.a[0] ? s_reg(S, n.a[0], T_I32) : 0;
	for (u32 k = 0; k < ncvp; k++)
		v[k] = cv_hr(S.f->aux[cvp[k]]) != HR_NONE ? s_reg(S, S.f->n[cvp[k]].a[1], S.f->n[cvp[k]].ty) : S.f->n[cvp[k]].a[1];
	for (u32 k = 0; k < ncvp; k++)
		s_add(S, OP_h_cvput, S.f->n[cvp[k]].ty, S.f->n[cvp[k]].a[0], v[k], 0, S.f->aux[cvp[k]]);
	ncvp = 0;
	if (n.op == OP_call)
		s_add(S, OP_h_call, T_NONE, n.a[0], 0, 0, S.f->aux[id]);
	else
		s_add(S, n.op == OP_ret ? OP_h_ret : OP_h_call_ind, T_NONE, to, n.a[1], 0, 0);
	return true;
}
static bool sel_chk_npc(sctx& S, u32 id, const irn& n)
{
	s_add(S, OP_h_chk_npc, T_NONE, n.a[0], 0, 0, S.f->aux[id]);
	return true;
}
#endif

//---- integer ----
//three address dp op , the imm on the right (commutative ops swap it there)
static opnd s_bin(sctx& S, u16 op, u32 ty, opnd a, opnd b, bool comm)
{
	if (comm && isk(S, a) && !isk(S, b))
	{
		opnd t = a;
		a = b;
		b = t;
	}
	opnd ha = s_reg(S, a, ty);
	opnd hb = s_in(S, op, b, ty);
	return s_op2(S, op, ty, ha, hb);
}
static bool sel_add(sctx& S, u32 id, const irn& n)
{
	opnd a = n.a[0], b = n.a[1];
	if (isk(S, a))
	{
		a = n.a[1];
		b = n.a[0];
	}
	if (isk(S, b) && kval(S, b, n.ty) == 0)
		s_def(S, id, 0, s_reg(S, a, n.ty));
	else
		s_def(S, id, 0, s_bin(S, OP_a32_add, n.ty, a, b, false));
	return true;
}
//k - b : rsb(s) b , #k (a modimm) , else sub(s) of the constant
static opnd s_rsbk(sctx& S, u16 op, u32 ty, u32 k, opnd b)
{
	if (imm_ok(op, k))
	{
		const opnd i = s_kop(S, k, ty);
		return s_op2(S, op, ty, s_reg(S, b, ty), i);
	}
	opnd hk = s_const(S, k, ty);
	return s_op2(S, op == OP_a32_rsbs ? OP_a32_subs : OP_a32_sub, ty, hk, s_reg(S, b, ty));
}
static bool sel_sub(sctx& S, u32 id, const irn& n)
{
	if (isk(S, n.a[0]))
		s_def(S, id, 0, s_rsbk(S, OP_a32_rsb, n.ty, kval(S, n.a[0], n.ty), n.a[1]));
	else if (isk(S, n.a[1]) && kval(S, n.a[1], n.ty) == 0)
		s_def(S, id, 0, s_reg(S, n.a[0], n.ty));
	else
		s_def(S, id, 0, s_bin(S, OP_a32_sub, n.ty, n.a[0], n.a[1], false));
	return true;
}
static bool sel_neg(sctx& S, u32 id, const irn& n)
{
	s_def(S, id, 0, s_rsbk(S, OP_a32_rsb, n.ty, 0, n.a[0]));
	return true;
}
static bool sel_and(sctx& S, u32 id, const irn& n)
{
	opnd a = n.a[0], b = n.a[1];
	if (isk(S, a))
	{
		a = n.a[1];
		b = n.a[0];
	}
	if (isk(S, b))
		s_def(S, id, 0, s_andk(S, s_reg(S, a, n.ty), kval(S, b, n.ty), n.ty));
	else
		s_def(S, id, 0, s_bin(S, OP_a32_and, n.ty, a, b, true));
	return true;
}
//| 0 , ^ 0 : the other operand (so | ov w/ a known clear so)
static bool s_id0(sctx& S, u32 id, const irn& n)
{
	for (u32 k = 0; k < 2; k++)
		if (isk(S, n.a[k]) && kval(S, n.a[k], n.ty) == 0)
		{
			s_def(S, id, 0, s_reg(S, n.a[k ^ 1], n.ty));
			return true;
		}
	return false;
}
static bool sel_or(sctx& S, u32 id, const irn& n)
{
	if (!s_id0(S, id, n))
		s_def(S, id, 0, s_bin(S, OP_a32_orr, n.ty, n.a[0], n.a[1], true));
	return true;
}
static bool sel_xor(sctx& S, u32 id, const irn& n)
{
	if (!s_id0(S, id, n))
		s_def(S, id, 0, s_bin(S, OP_a32_eor, n.ty, n.a[0], n.a[1], true));
	return true;
}
static bool sel_not(sctx& S, u32 id, const irn& n)
{
	s_def(S, id, 0, s_not(S, s_reg(S, n.a[0], n.ty), n.ty));
	return true;
}
//a & ~b : bic , an imm b : and ~k
static opnd s_andc(sctx& S, u32 ty, opnd a, opnd b)
{
	if (isk(S, b))
		return s_andk(S, s_reg(S, a, ty), ~kval(S, b, ty), ty);
	opnd ha = s_reg(S, a, ty);
	return s_op2(S, OP_a32_bic, ty, ha, s_op(S, b));
}
//a | ~b : mvn (eor mask) + orr , an imm b : orr ~k
static opnd s_orc(sctx& S, u32 ty, opnd a, opnd b)
{
	if (isk(S, b))
		return s_bin(S, OP_a32_orr, ty, a, s_kop(S, ~kval(S, b, ty), ty), true);
	opnd t = s_not(S, s_op(S, b), ty);
	return s_op2(S, OP_a32_orr, ty, t, s_in(S, OP_a32_orr, a, ty));
}
static bool sel_andc(sctx& S, u32 id, const irn& n)
{
	s_def(S, id, 0, s_andc(S, n.ty, n.a[0], n.a[1]));
	return true;
}
static bool sel_orc(sctx& S, u32 id, const irn& n)
{
	s_def(S, id, 0, s_orc(S, n.ty, n.a[0], n.a[1]));
	return true;
}
static bool sel_nand(sctx& S, u32 id, const irn& n)
{
	s_def(S, id, 0, s_not(S, s_bin(S, OP_a32_and, n.ty, n.a[0], n.a[1], true), n.ty));
	return true;
}
static bool sel_nor(sctx& S, u32 id, const irn& n)
{
	s_def(S, id, 0, s_not(S, s_bin(S, OP_a32_orr, n.ty, n.a[0], n.a[1], true), n.ty));
	return true;
}
static bool sel_eqv(sctx& S, u32 id, const irn& n)
{
	s_def(S, id, 0, s_not(S, s_bin(S, OP_a32_eor, n.ty, n.a[0], n.a[1], true), n.ty));
	return true;
}
//a * k : 0 , a , lsl (2^n) , add / rsb w/ a shifted operand 1 (2^n + 1 , 2^n - 1) , else mul of the constant
static bool sel_mul(sctx& S, u32 id, const irn& n)
{
	opnd a = n.a[0], b = n.a[1];
	if (isk(S, a))
	{
		a = n.a[1];
		b = n.a[0];
	}
	opnd ha = s_reg(S, a, T_I32);
	if (!isk(S, b))
	{
		s_def(S, id, 0, s_op2(S, OP_a32_mul, T_I32, ha, s_op(S, b)));
		return true;
	}
	u32 k = kval(S, b, T_I32);
	opnd r;
	if (k == 0)
		r = s_const(S, 0, T_I32);
	else if (pow2(k))
		r = s_shi(S, OP_a32_lsl, T_I32, ha, ctz(k));
	else if (pow2(k - 1))
		r = s_op2(S, OP_a32_add, T_I32, ha, ha, shf(AS_LSL, ctz(k - 1)));
	else if (pow2(k + 1))
		r = s_op2(S, OP_a32_rsb, T_I32, ha, ha, shf(AS_LSL, ctz(k + 1)));
	else if (pow2((k >> ctz(k)) - 1) || pow2((k >> ctz(k)) + 1))
	{
		//(2^n +- 1) << z : two insns , no constant
		u32 z = ctz(k), m = k >> z;
		bool up = pow2(m - 1);
		r = s_op2(S, up ? OP_a32_add : OP_a32_rsb, T_I32, ha, ha, shf(AS_LSL, ctz(up ? m - 1 : m + 1)));
		r = s_shi(S, OP_a32_lsl, T_I32, r, z);
	}
	else
		r = s_op2(S, OP_a32_mul, T_I32, ha, s_const(S, k, T_I32));
	s_def(S, id, 0, r);
	return true;
}
static bool sel_mulh(sctx& S, u32 id, const irn& n)
{
	opnd a = s_reg(S, n.a[0], T_I32), b = s_reg(S, n.a[1], T_I32);
	u16 m = s_add(S, n.op == OP_mulhs ? OP_a32_smull : OP_a32_umull, T_I32, a, b, 0, 0);
	s_def(S, id, 0, vo(m, 1));
	return true;
}
//smull ; cmp hi , lo , asr #31 ; setcc ne
static bool sel_mulov(sctx& S, u32 id, const irn& n)
{
	opnd a = s_reg(S, n.a[0], T_I32), b = s_reg(S, n.a[1], T_I32);
	u16 m = s_add(S, OP_a32_smull, T_I32, a, b, 0, 0);
	s_add(S, OP_a32_cmp, T_I32, vo(m, 1), vo(m, 0), 0, shf(AS_ASR, 31));
	s_def(S, id, 0, s_setcc(S, AC_NE, T_I1));
	return true;
}
static bool sel_clz(sctx& S, u32 id, const irn& n)
{
	s_def(S, id, 0, s_op1(S, OP_a32_clz, T_I32, s_reg(S, n.a[0], T_I32)));
	return true;
}
static bool sel_sext(sctx& S, u32 id, const irn& n)
{
	opnd a = s_reg(S, n.a[0], T_I32);
	s_def(S, id, 0, s_op1(S, n.op == OP_sext8 ? OP_a32_sxtb : OP_a32_sxth, T_I32, a));
	return true;
}
//rotl(a , n) & m . an imm count : lsl / lsr when m drops exactly the rotated in bits , ubfx (+ lsl) when m is a field
//whose source bits don't wrap , else ror / lsl / lsr + the and . a register count : rsb t , n , #32 ; ror (the low
//byte of 32 - n , mod 32 , is -n mod 32 for every n)
static opnd s_rotm(sctx& S, opnd a, opnd n, u32 m)
{
	if (m == 0)
		return s_const(S, 0, T_I32);
	opnd ha = s_reg(S, a, T_I32);
	if (!isk(S, n))
	{
		opnd t = s_op2(S, OP_a32_rsb, T_I32, s_op(S, n), mk_imm(32));
		t = s_op2(S, OP_a32_ror, T_I32, ha, t);
		return s_andk(S, t, m, T_I32);
	}
	u32 k = kval(S, n, T_I32) & 31;
	if (k == 0)
		return s_andk(S, ha, m, T_I32);
	u32 left = 0xFFFFFFFFu << k, right = 0xFFFFFFFFu >> (32 - k);
	if (m == left)
		return s_shi(S, OP_a32_lsl, T_I32, ha, k);
	if (m == right)
		return s_shi(S, OP_a32_lsr, T_I32, ha, 32 - k);
	u32 p, w;
	if (field(m, &p, &w))
	{
		//bit i of the rotate is bit (i - k) & 31 of a
		u32 src = (p - k) & 31;
		if (src + w <= 32)
			return s_shi(S, OP_a32_lsl, T_I32, s_ubfx(S, T_I32, ha, src, w), p);
	}
	opnd t;
	if ((m & ~left) == 0)
		t = s_shi(S, OP_a32_lsl, T_I32, ha, k);
	else if ((m & ~right) == 0)
		t = s_shi(S, OP_a32_lsr, T_I32, ha, 32 - k);
	else
		t = s_shi(S, OP_a32_ror, T_I32, ha, 32 - k);
	return s_andk(S, t, m, T_I32);
}
static bool sel_rotl(sctx& S, u32 id, const irn& n)
{
	u32 m = n.op == OP_rotl ? 0xFFFFFFFF : S.f->aux[id];
	s_def(S, id, 0, s_rotm(S, n.a[0], n.a[1], m));
	return true;
}
//rotl(a , n) & m | c & ~m : a field m w/ an imm count is ror (dropped at 0) + bfi into c , else the rotate , the and
//of c , orr
static bool sel_rotlmi(sctx& S, u32 id, const irn& n)
{
	u32 m = S.f->aux[id];
	if (m == 0)
	{
		s_def(S, id, 0, s_reg(S, n.a[2], T_I32));
		return true;
	}
	if (m == 0xFFFFFFFF)
	{
		s_def(S, id, 0, s_rotm(S, n.a[0], n.a[1], m));
		return true;
	}
	u32 p, w;
	if (isk(S, n.a[1]) && field(m, &p, &w))
	{
		u32 k = kval(S, n.a[1], T_I32) & 31;
		opnd c = s_reg(S, n.a[2], T_I32);
		opnd t = s_shi(S, OP_a32_ror, T_I32, s_reg(S, n.a[0], T_I32), (32 - k + p) & 31);
		s_def(S, id, 0, s_op2(S, OP_a32_bfi, T_I32, c, t, p | (w << 8)));
		return true;
	}
	opnd t = s_rotm(S, n.a[0], n.a[1], m);
	opnd u = isk(S, n.a[2]) ? s_k(S, OP_a32_orr, kval(S, n.a[2], T_I32) & ~m, T_I32) : s_andk(S, s_op(S, n.a[2]), ~m, T_I32);
	s_def(S, id, 0, s_op2(S, OP_a32_orr, T_I32, t, u));
	return true;
}
//slw / srw / sraw : a register count and t , n , #63 first (32..63 give 0 / the sign natively , 64..255 mustn't wrap
//into small counts) ; an imm count masked by 63 , >= 32 folds
static bool sel_shift(sctx& S, u32 id, const irn& n)
{
	u16 hop = n.op == OP_slw ? OP_a32_lsl : n.op == OP_srw ? OP_a32_lsr
	                                                       : OP_a32_asr;
	if (!isk(S, n.a[1]))
	{
		opnd a = s_reg(S, n.a[0], T_I32);
		opnd c = s_op2(S, OP_a32_and, T_I32, s_op(S, n.a[1]), mk_imm(63));
		s_def(S, id, 0, s_op2(S, hop, T_I32, a, c));
		return true;
	}
	u32 k = kval(S, n.a[1], T_I32) & 63;
	if (k >= 32 && n.op != OP_sraw)
	{
		s_def(S, id, 0, s_const(S, 0, T_I32));
		return true;
	}
	if (k >= 32)
		k = 31;
	s_def(S, id, 0, s_shi(S, hop, T_I32, s_reg(S, n.a[0], T_I32), k));
	return true;
}
//ca of sraw : negative and a 1 shifted out . an imm count : >= 32 the sign ; else the sign , then the flags of the
//shifted out bits (tst a , #(1 << k) - 1 when that's a modimm , else lsls t , a , #32 - k) and moveq #0 over the
//sign . a register count c (& 63) : the bits are back after (a asr c) lsl c (lsl by 32 .. 63 gives 0 , c = 0 a) ,
//cmp that w/ a and moveq #0 over the sign
static bool sel_sar_ca(sctx& S, u32 id, const irn& n)
{
	if (!isk(S, n.a[1]))
	{
		opnd a = s_reg(S, n.a[0], T_I32);
		opnd c = s_op2(S, OP_a32_and, T_I32, s_op(S, n.a[1]), mk_imm(63));
		opnd t = s_op2(S, OP_a32_lsl, T_I32, s_op2(S, OP_a32_asr, T_I32, a, c), c);
		opnd sg = s_op2(S, OP_a32_lsr, T_I1, a, mk_imm(31));
		s_cmp(S, OP_a32_cmp, T_I32, t, a);
		s_def(S, id, 0, vo(s_add(S, OP_a32_csel, T_I1, mk_imm(AC_EQ), mk_imm(0), sg, 0)));
		return true;
	}
	u32 k = kval(S, n.a[1], T_I32) & 63;
	if (k == 0)
	{
		s_def(S, id, 0, s_const(S, 0, T_I1));
		return true;
	}
	opnd a = s_reg(S, n.a[0], T_I32);
	opnd sg = s_op2(S, OP_a32_lsr, T_I1, a, mk_imm(31));
	if (k >= 32)
	{
		s_def(S, id, 0, sg);
		return true;
	}
	u32 m = (1u << k) - 1;
	if (a32_modimm(m) >= 0)
		s_cmp(S, OP_a32_tst, T_I32, a, mk_imm((s32)m));
	else
		s_op2(S, OP_a32_lsls, T_I32, a, mk_imm((s32)(32 - k)));
	s_def(S, id, 0, vo(s_add(S, OP_a32_csel, T_I1, mk_imm(AC_EQ), mk_imm(0), sg, 0)));
	return true;
}
//carry chains . r0 the sum , r1 the carry : C after adds / adcs is the carry out , after subs / sbcs / rsbs / rscs
//not borrow : both ppc CA . the carry in : cmp c , #1 (C = c) , after every other operand is in its register . a sum
//nobody reads still gets a used def (setcc keeps it)
static bool sel_carry(sctx& S, u32 id, const irn& n)
{
	bool r0 = S.uses[id][0] != 0, r1 = S.uses[id][1] != 0;
	opnd a = n.a[0], b = n.a[1], c = n.a[2];
	bool add = n.op == OP_addc || n.op == OP_adde;
	//the carry in : 2 none (addc / subfc , adde w/ 0 , subfe w/ 1) , 3 a register , else the constant
	u32 cv = (n.op == OP_addc || n.op == OP_subfc) ? 2 : isk(S, c) ? kval(S, c, T_I1)
	                                                               : 3;
	if ((n.op == OP_adde && cv == 0) || (n.op == OP_subfe && cv == 1))
		cv = 2;
	opnd sum;
	if (add && cv == 2)
	{
		if (isk(S, a))
		{
			a = n.a[1];
			b = n.a[0];
		}
		sum = s_bin(S, r1 ? OP_a32_adds : OP_a32_add, T_I32, a, b, false);
	}
	else if (cv == 2)
	{
		//b - a
		if (isk(S, b))
			sum = s_rsbk(S, r1 ? OP_a32_rsbs : OP_a32_rsb, T_I32, kval(S, b, T_I32), a);
		else
			sum = s_bin(S, r1 ? OP_a32_subs : OP_a32_sub, T_I32, b, a, false);
	}
	else
	{
		//a + b + c : adcs ; b - a - !c : sbcs b , a / rscs a , #k / adcs ~a , #k
		u16 op;
		opnd x, y;
		if (add)
		{
			if (isk(S, a))
			{
				a = n.a[1];
				b = n.a[0];
			}
			op = OP_a32_adcs;
			x = s_reg(S, a, T_I32);
			y = s_in(S, op, b, T_I32);
		}
		else if (!isk(S, b))
		{
			op = OP_a32_sbcs;
			x = s_reg(S, b, T_I32);
			y = s_in(S, op, a, T_I32);
		}
		else if (imm_ok(OP_a32_rscs, kval(S, b, T_I32)))
		{
			op = OP_a32_rscs;
			x = s_reg(S, a, T_I32);
			y = s_kop(S, kval(S, b, T_I32), T_I32);
		}
		else
		{
			op = OP_a32_adcs;
			x = s_not(S, s_reg(S, a, T_I32), T_I32);
			y = s_k(S, op, kval(S, b, T_I32), T_I32);
		}
		opnd hc = cv == 3 ? s_op(S, c) : s_const(S, cv, T_I1);
		s_add(S, OP_a32_cmp, T_I1, hc, mk_imm(1), 0, 0);
		sum = s_op2(S, op, T_I32, x, y);
	}
	s_def(S, id, 0, sum);
	if (r1)
		s_def(S, id, 1, s_setcc(S, AC_CS, T_I1, r0 ? 0 : sum));
	return true;
}
//((a ^ s) & (b ^ s)) >> 31
static bool sel_ovadd(sctx& S, u32 id, const irn& n)
{
	opnd t1 = s_bin(S, OP_a32_eor, T_I32, n.a[0], n.a[2], true);
	opnd t2 = s_bin(S, OP_a32_eor, T_I32, n.a[1], n.a[2], true);
	opnd t = s_op2(S, OP_a32_and, T_I32, t1, t2);
	s_def(S, id, 0, s_op2(S, OP_a32_lsr, T_I1, t, mk_imm(31)));
	return true;
}

static bool sel_crins(sctx& S, u32 id, const irn& n);
//---- deferred : cmp4s / cmp4u , cmpeq , crbit , i1 select ----
static void s_mat(sctx& S, u32 id)
{
	nfn& f = *S.f;
	const irn& d = f.n[id];
	S.dfr[id] = 0;
	switch (d.op)
	{
	case OP_ld_slot:
	case OP_phi:
		s_def(S, id, 0, s_op1(S, OP_a32_crpack, T_CR4, S.map[id][1]));
		return;
	case OP_cmp4s:
	case OP_cmp4u:
		s_def(S, id, 0, s_crcmp(S, d, false));
		return;
	case OP_crins:
		sel_crins(S, id, d);
		return;
	case OP_select: {
		//i1 selects w/ constants are logic ops
		opnd c = d.a[0], x = d.a[1], y = d.a[2];
		bool kx = isk(S, x), ky = isk(S, y);
		u32 vx = kx ? kval(S, x, T_I1) : 2, vy = ky ? kval(S, y, T_I1) : 2;
		if (vx == 0 && vy == 1)
		{
			S.dfr[id] = 1;
			s_def(S, id, 0, s_cond_reg(S, s_cond(S, mk_val(id, 0))));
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
			s_def(S, id, 0, s_op2(S, vy == 0 ? OP_a32_and : OP_a32_orr, T_I1, hc, o));
		}
		else if (vx == 0 || vy == 1)
		{
			opnd o = s_op(S, vx == 0 ? y : x);
			opnd nc = s_not(S, hc, T_I1);
			s_def(S, id, 0, s_op2(S, vx == 0 ? OP_a32_and : OP_a32_orr, T_I1, nc, o));
		}
		else
		{
			opnd hx = s_op(S, x), hy = s_op(S, y);
			s_cmp(S, OP_a32_cmp, T_I1, hc, mk_imm(0));
			s_def(S, id, 0, vo(s_add(S, OP_a32_csel, T_I1, mk_imm(AC_NE), hx, hy, 0)));
		}
		return;
	}
	default:
		if (a32_sel_fp_mat(S, id, d))
			return;
		if (d.op == OP_crbit)
		{
			u32 k = kval(S, d.a[1], T_I8) & 3;
			const irn* x = m_def(S, d.a[0]);
			bool cmp = x && (x->op == OP_cmp4s || x->op == OP_cmp4u);
			//a compare's so bit is its so operand
			if (cmp && k == 3)
			{
				s_def(S, id, 0, s_reg(S, x->a[2], T_I1));
				return;
			}
			//a bit of a cr4 register : ubfx (no flags)
			if (!cmp && cr_word(S, d.a[0]))
			{
				s_def(S, id, 0, s_ubfx(S, T_I1, cr_word(S, d.a[0]), 8 * k, 1));
				return;
			}
			if (!cmp && !(x && a32_sel_isfc(x->op)) && !isk(S, d.a[0]))
			{
				s_def(S, id, 0, s_ubfx(S, T_I1, s_op(S, d.a[0]), 3 - k, 1));
				return;
			}
		}
		//cmpeq , a compare's bit : the condition as 0 / 1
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
//non i1 selects : the flags + mov<cc> (a1 an imm the row takes)
static bool sel_select(sctx& S, u32 id, const irn& n)
{
	opnd x = s_in(S, OP_a32_csel, n.a[1], n.ty), y = s_reg(S, n.a[2], n.ty);
	u32 cc = s_cond(S, n.a[0]);
	if (cc & CC_K)
	{
		s_def(S, id, 0, (cc & 1) ? (isk(S, x) ? s_const(S, kval(S, n.a[1], n.ty), n.ty) : x) : y);
		return true;
	}
	s_def(S, id, 0, vo(s_add(S, OP_a32_csel, n.ty, mk_imm((s32)cc), x, y, 0)));
	return true;
}
//bit 3 - k of cr : bfi of b , an imm b : orr / bic
static bool sel_crins(sctx& S, u32 id, const irn& n)
{
	u32 sh = 3 - (kval(S, n.a[2], T_I8) & 3);
	opnd cr = s_reg(S, n.a[0], T_CR4);
	if (isk(S, n.a[1]))
	{
		u16 op = kval(S, n.a[1], T_I1) ? OP_a32_orr : OP_a32_bic;
		s_def(S, id, 0, s_op2(S, op, T_CR4, cr, mk_imm((s32)(1u << sh))));
		return true;
	}
	s_def(S, id, 0, s_op2(S, OP_a32_bfi, T_CR4, cr, s_op(S, n.a[1]), sh | (1u << 8)));
	return true;
}
//a0 == k[0] && a1 == k[1] (i1s) : and , bic , orr + eor #1
static bool sel_bcond(sctx& S, u32 id, const irn& n)
{
	u32 k = kval(S, n.a[2], T_I8) & 3;
	opnd x = s_reg(S, n.a[0], T_I1), y = s_reg(S, n.a[1], T_I1);
	opnd r;
	if (k == 3)
		r = s_op2(S, OP_a32_and, T_I1, x, y);
	else if (k == 1)
		r = s_op2(S, OP_a32_bic, T_I1, x, y);
	else if (k == 2)
		r = s_op2(S, OP_a32_bic, T_I1, y, x);
	else
		r = s_not(S, s_op2(S, OP_a32_orr, T_I1, x, y), T_I1);
	s_def(S, id, 0, r);
	return true;
}
static bool sel_brtgt(sctx& S, u32 id, const irn& n)
{
	s_def(S, id, 0, s_op2(S, OP_a32_bic, T_I32, s_reg(S, n.a[0], T_I32), mk_imm(3)));
	return true;
}
//cr logic , k the truth table bit (a0 << 1 | a1)
static bool sel_crlog(sctx& S, u32 id, const irn& n)
{
	u32 k = kval(S, n.a[2], T_I8) & 15;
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
		r = s_bin(S, OP_a32_and, T_I1, a, b, true);
		break;
	case 14:
		r = s_bin(S, OP_a32_orr, T_I1, a, b, true);
		break;
	case 6:
		r = s_bin(S, OP_a32_eor, T_I1, a, b, true);
		break;
	case 7:
		r = s_not(S, s_bin(S, OP_a32_and, T_I1, a, b, true), T_I1);
		break;
	case 1:
		r = s_not(S, s_bin(S, OP_a32_orr, T_I1, a, b, true), T_I1);
		break;
	case 9:
		r = s_not(S, s_bin(S, OP_a32_eor, T_I1, a, b, true), T_I1);
		break;
	case 4:
		r = s_andc(S, T_I1, a, b);
		break;
	case 2:
		r = s_andc(S, T_I1, b, a);
		break;
	case 13:
		r = s_orc(S, T_I1, a, b);
		break;
	case 11:
		r = s_orc(S, T_I1, b, a);
		break;
	default:
		return false;
	}
	s_def(S, id, 0, r);
	return true;
}
//a << 4 | cr : orr rd , cr , a , lsl #4
static bool sel_crcat(sctx& S, u32 id, const irn& n)
{
	//two of them at once (gc/aot/aot_idiom.cpp) : a bit a byte , the other one's four bits higher , they meet as one's do
	if (S.f->aux[id])
	{
		const irn& p = S.f->n[val_id(n.a[0])];
		const opnd x = cr_word(S, p.a[1]), y = cr_word(S, n.a[1]);
		if (x && y)
		{
			const opnd t = s_op1(S, OP_a32_crpack, T_I32, s_op2(S, OP_a32_orr, T_I32, y, x, shf(AS_LSL, 4)));
			const bool first = isk(S, p.a[0]) && kval(S, p.a[0], T_I32) == 0;
			s_def(S, id, 0, first ? t : s_op2(S, OP_a32_orr, T_I32, t, s_reg(S, p.a[0], T_I32), shf(AS_LSL, 8)));
			return true;
		}
	}
	//mfcr's chain starts at 0
	if (isk(S, n.a[0]) && kval(S, n.a[0], T_I32) == 0)
	{
		s_def(S, id, 0, s_reg(S, n.a[1], T_I32));
		return true;
	}
	opnd a = s_reg(S, n.a[0], T_I32);
	if (isk(S, n.a[1]))
	{
		u32 c = kval(S, n.a[1], T_CR4);
		opnd t = s_shi(S, OP_a32_lsl, T_I32, a, 4);
		s_def(S, id, 0, c ? s_op2(S, OP_a32_orr, T_I32, t, mk_imm((s32)c)) : t);
		return true;
	}
	s_def(S, id, 0, s_op2(S, OP_a32_orr, T_I32, s_op(S, n.a[1]), a, shf(AS_LSL, 4)));
	return true;
}
static bool sel_crfld(sctx& S, u32 id, const irn& n)
{
	s_def(S, id, 0, s_ubfx(S, T_CR4, s_reg(S, n.a[0], T_I32), kval(S, n.a[1], T_I8) & 31, 4));
	return true;
}
static bool sel_xbit(sctx& S, u32 id, const irn& n)
{
	s_def(S, id, 0, s_ubfx(S, T_I1, s_reg(S, n.a[0], T_I32), kval(S, n.a[1], T_I8) & 31, 1));
	return true;
}
static bool sel_str_ext(sctx& S, u32 id, const irn& n)
{
	s_def(S, id, 0, s_ubfx(S, T_I32, s_reg(S, n.a[0], T_I32), kval(S, n.a[1], T_I8) & 31, 8));
	return true;
}
//a | (b & 0xFF) << k : uxtb t , b ; orr rd , a , t , lsl #k
static bool sel_str_ins(sctx& S, u32 id, const irn& n)
{
	u32 k = kval(S, n.a[2], T_I8) & 31;
	opnd a = s_reg(S, n.a[0], T_I32);
	opnd t = s_op1(S, OP_a32_uxtb, T_I32, s_reg(S, n.a[1], T_I32));
	s_def(S, id, 0, s_op2(S, OP_a32_orr, T_I32, a, t, k ? shf(AS_LSL, k) : 0));
	return true;
}
//so << 31 | ov << 30 | ca << 29
static bool sel_xer_get(sctx& S, u32 id, const irn& n)
{
	opnd so = s_reg(S, n.a[0], T_I1), ov = s_reg(S, n.a[1], T_I1), ca = s_reg(S, n.a[2], T_I1);
	opnd t = s_shi(S, OP_a32_lsl, T_I32, ca, 29);
	t = s_op2(S, OP_a32_orr, T_I32, t, ov, shf(AS_LSL, 30));
	s_def(S, id, 0, s_op2(S, OP_a32_orr, T_I32, t, so, shf(AS_LSL, 31)));
	return true;
}
static bool sel_xer_bc(sctx& S, u32 id, const irn& n)
{
	opnd b = s_op2(S, OP_a32_and, T_I32, s_reg(S, n.a[1], T_I8), mk_imm(0x7F));
	s_def(S, id, 0, s_op2(S, OP_a32_orr, T_I32, b, s_in(S, OP_a32_orr, n.a[0], T_I32)));
	return true;
}
static bool sel_xer_bcw(sctx& S, u32 id, const irn& n)
{
	s_def(S, id, 0, s_op2(S, OP_a32_and, T_I8, s_reg(S, n.a[0], T_I32), mk_imm(0x7F)));
	return true;
}
//sprs w/ storage in the context : a plain load / store (a store past str's reach : the evcall)
static bool spr_ofs(u32 n, s32* ofs)
{
	s64 d = (s64)((u8*)spr_ref(n) - mem_base);
	if (d < GC_CTX_OFS || d + 4 > GC_CTX_OFS + (s64)sizeof(gc_context))
		return false;
	*ofs = a32_cofs((s32)d);
	return true;
}
static bool sel_ldspr(sctx& S, u32 id, const irn& n)
{
	s32 o;
	if (!spr_ofs(S.f->aux[id], &o) || o >= (1 << 20))
		return false;
	s_def(S, id, 0, vo(s_add(S, OP_a32_ldm, T_I32, 0, 0, 0, (u32)o)));
	return true;
}
static bool sel_stspr(sctx& S, u32 id, const irn& n)
{
	s32 o;
	if (!spr_ofs(S.f->aux[id], &o) || o > 4095)
		return false;
	s_add(S, OP_a32_stm, T_I32, s_reg(S, n.a[0], T_I32), 0, 0, (u32)o);
	return true;
}

//any op w/ an eval and at most one result : its eval as a helper call (a32.h) . the C side takes 32 bit words (r0 -
//r2 , the result in r0) : an operand or result wider than that has no evcall
static INLINE bool ty_word(u32 ty)
{
	return ty != T_I64 && ty != T_F64 && ty != T_V2F64 && ty != T_V2F32;
}
static bool sel_evcall(sctx& S, u32 id, const irn& n)
{
	const op_info& o = kOps[n.op];
	if (!o.eval || o.nr > 1 || (o.fl & (OF_TERM | OF_PHI)))
		return false;
	if (o.nr && !ty_word(n.ty))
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
		if (!ty_word(at))
			return false;
		a[k] = !n.a[k] ? 0 : isk(S, n.a[k]) ? s_kop(S, kval(S, n.a[k], at), at)
		                                    : s_op(S, n.a[k]);
	}
	u16 pi = nir_pool(f, ((u64)n.op << 32) | f.aux[id]);
	u16 h = s_add(S, o.nr ? OP_a32_evcall : OP_a32_evcallv, o.nr ? n.ty : (u8)T_NONE, a[0], a[1], a[2], pi);
	if (o.nr)
		s_def(S, id, 0, vo(h));
	a32_st.evcalls++;
	return true;
}

//rows per M op , first match wins , then the evcall fallback (divs / divu / divsov : the a9 has no divide , A.8.5)
#define SEL_MAX 4
struct sel_tab
{
	sel_fn* f[OP_COUNT][SEL_MAX];
};
static sel_tab st;
static bool st_done;

void sel_reg(u32 op, sel_fn* fn)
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
	sel_reg(OP_gchg, sel_gchg);
	sel_reg(OP_interp, sel_interp);
	sel_reg(OP_br, sel_br);
	sel_reg(OP_cbr, sel_cbr);
	sel_reg(OP_exit, sel_exit);
	sel_reg(OP_exit_npc, sel_exit_npc);
	sel_reg(OP_exit_ind, sel_exit_ind);
#if NGC_AOT
	sel_reg(OP_cv_put, sel_cv_put);
	sel_reg(OP_cv_get, sel_cv_get);
	sel_reg(OP_call, sel_call);
	sel_reg(OP_call_ind, sel_call);
	sel_reg(OP_ret, sel_call);
	sel_reg(OP_chk_npc, sel_chk_npc);
#endif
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
	sel_reg(OP_crins, sel_defer);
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
	//---- step 0 : the memory rows (a32_sel_mem.cpp) , the fp rows (a32_sel_fp.cpp) ----
	a32_sel_mem_reg(sel_reg);
	a32_sel_fp_reg(sel_reg);
#if NGC_AOT
	a32_sel_aot_reg(sel_reg);
#endif
	st_done = true;
}

static void sel_node(sctx& S, u32 id, const irn& n)
{
#if NGC_AOT
	u32 po = 0;
	const opnd pos = a32_sel_gp(S, id, &po);
	const u32 n0 = S.f->nn;
#endif
	bool done = false;
	for (u32 k = 0; k < SEL_MAX && st.f[n.op][k] && !done; k++)
		done = st.f[n.op][k](S, id, n);
	if (!done)
		done = sel_evcall(S, id, n);
	if (!done)
		nir_fail(*S.f, "no row for %s", op_name(n.op));
#if NGC_AOT
	if (pos)
		a32_sel_gp_to(S, n0, pos, po);
#endif
}

#if NGC_AOT
//---- over ssa ---- (gc/aot/aot_promote.cpp's M) in reverse post order : a use's def is there already . phis stay (h_phi) , a cr
//field's is its context word ; their operands are made at the ends of the ways in . the value maps go to the H node that may
//leave . a deferred value other blocks read is made where it is , a compare again in each
struct sssa
{
	u8 out[NIR_MAXN];//read in another block
	u16 vm[NIR_MAXN];//the map made of the M list at this pool index , in block at[]
	u16 at[NIR_MAXN];
	u16 ph[NIR_MAXN];//an M phi's list
	u8 wrd[NIR_MAXN];//a cr field a list of another block wants the word of : made once
	opnd w[NIR_MAXN];//the word
};
static sssa SS;
//a value of a list : a constant is one still , what is deferred is made . cr4 : the context's word
static opnd ss_opnd(sctx& S, opnd o, u32 ty)
{
	o = o_bare(o);
	if (ty == T_CR4)
	{
		if (isk(S, o))
			return s_kop(S, cr_kw(kval(S, o, T_CR4)), T_I32);
		opnd& w = SS.w[val_id(o)];
		if (!w)
			w = s_crw(S, o);
		return w;
	}
	if (kdef(*S.f, o))
		return s_kop(S, kval(S, o, ty), ty);
	return s_op(S, o);
}
static void ss_phi(sctx& S, u32 id, const irn& n, u32 np)
{
	nfn& f = *S.f;
	static const opnd none[NIR_MAXPRED] = { 0 };
	const bool cr = n.ty == T_CR4;
	const u16 h = s_add(S, OP_h_phi, cr ? (u8)T_I32 : n.ty, mk_pool(nir_list(f, none, np)), 0, 0, 0);
	S.map[id][cr] = vo(h);
	S.dfr[id] = cr;
}
//the operands of the phis b goes to
static void ss_edges(sctx& S, u32 b)
{
	nfn& f = *S.f;
	for (u32 x = 0; x < 2; x++)
	{
		const u32 t = f.b[b].succ[x];
		if (t == NIR_NOBLK || (x && t == f.b[b].succ[0]))
			continue;
		for (u32 k = 0; k < f.b[t].npred; k++)
			if (f.pred[f.b[t].pred_ofs + k] == b)
				for (u32 i = blk_beg(f, t); i < blk_lim(f, t) && f.n[f.seq[i]].op == OP_phi; i++)
				{
					const irn& n = f.n[f.seq[i]];
					if (S.uses[f.seq[i]][0])
						f.pool[SS.ph[f.seq[i]] + 1 + k] = ss_opnd(S, list_at(f, pool_idx(n.a[0]), k), n.ty);
				}
	}
}
//the value map at l for block S.cb (its values made here)
static u16 ss_vmap(sctx& S, u32 l)
{
	nfn& f = *S.f;
	if (SS.vm[l] != NIR_NOSMAP && SS.at[l] == S.cb)
		return SS.vm[l];
	static u64 e[NIR_MAXN];
	const u32 n = list_len(f, l);
	bool here = false;
	for (u32 j = 0; j < n; j++)
	{
		const u64 w = f.pool[l + 1 + j];
		const u32 s = vm_slot(w), k = vm_kind(w), ty = slot_inf(s).ty;
		const opnd v = (opnd)w;
		here |= okind(v) == K_VAL && S.dfr[val_id(v)];
		if (k == VMK_F32 && isk(S, v))
		{
			f32 x;
			const u32 b = kval(S, v, T_F32);
			memcpy(&x, &b, 4);
			const f64 d = x;
			u64 q;
			memcpy(&q, &d, 8);
			e[j] = vm_ent(s, VMK_VAL, mk_pool(nir_pool(f, q)));
		}
		else if (k == VMK_RET)
			e[j] = w;
		else
			e[j] = vm_ent(s, k == VMK_VAL && ty == T_CR4 ? (u32)VMK_WORD : k, ss_opnd(S, v, k == VMK_VAL ? ty : k == VMK_F32 ? (u32)T_F32
			                                                                                                                 : (u32)T_I32));
		if (vm_words(k) == 2)
		{
			const opnd b = (opnd)f.pool[l + 1 + ++j];
			here |= okind(b) == K_VAL && S.dfr[val_id(b)];
			e[j] = ss_opnd(S, b, T_I32);
		}
	}
	if (f.npool + n + 1 > f.maxpool)
	{
		f.oflow = 1;
		return NIR_NOSMAP;
	}
	const u16 r = nir_pool(f, n);
	for (u32 j = 0; j < n; j++)
		nir_pool(f, e[j]);
	//(values made for it are this block's)
	SS.vm[l] = r;
	SS.at[l] = here ? S.cb : (u16)NIR_NOBLK;
	return r;
}
static void ss_run(sctx& S)
{
	nfn& f = *S.f;
	cfg_build(f);
	memset(SS.out, 0, f.nn);
	memset(SS.wrd, 0, f.nn);
	memset(SS.w, 0, f.nn * sizeof(opnd));
	memset(SS.vm, 0xFF, sizeof(SS.vm));
	for (u32 b = 0; b < f.nb; b++)
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
			S.sb[f.seq[i]] = (u16)b;
	for (u32 i = 0; i < f.nseq; i++)
	{
		const u32 id = f.seq[i];
		const irn& n = f.n[id];
		auto far = [&](opnd o) {
			if (okind(o) == K_VAL && S.sb[val_id(o)] != S.sb[id])
				SS.out[val_id(o)] = 1;
		};
		for (u32 k = 0; k < kOps[n.op].na; k++)
			far(n.a[k]);
		nir_lists(f, id, [&](opnd& o) {
			if (okind(o) == K_VAL && S.uses[val_id(o)][val_res(o)] < 0xFFFF)
				S.uses[val_id(o)][val_res(o)]++;
			far(o);
			if (okind(o) == K_VAL && f.n[val_id(o)].ty == T_CR4)
				SS.wrd[val_id(o)] |= SS.out[val_id(o)] | (n.op == OP_phi);
		});
	}
	nb_begin(f);
	for (u32 b = 0; b < f.nb; b++)
		if (f.rpoi[b] == NIR_NOBLK)
		{
			nb_at(f, (u16)b);
			S.gi = NIR_NOGI;
			s_add(S, OP_h_br, T_NONE, mk_blk(b), 0, 0, 0);
		}
	//(a way back is made before its head's phis are read : they come first)
	for (u32 r = 0; r < f.nrpo && !f.oflow; r++)
	{
		const u32 b = f.rpo[r];
		nb_at(f, (u16)b);
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b) && f.n[f.seq[i]].op == OP_phi && !f.oflow; i++)
		{
			const irn n = f.n[f.seq[i]];
			if (!S.uses[f.seq[i]][0])
				continue;
			S.gi = f.gidx[f.seq[i]];
			ss_phi(S, f.seq[i], n, f.b[b].npred);
			SS.ph[f.seq[i]] = (u16)pool_idx(f.n[f.nn - 1].a[0]);
		}
	}
	for (u32 r = 0; r < f.nrpo && !f.fail && !f.oflow; r++)
	{
		const u32 b = f.rpo[r];
		nb_at(f, (u16)b);
		S.fok = 0;
		S.cb = (u16)b;
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b) && !f.fail && !f.oflow; i++)
		{
			const u32 id = f.seq[i];
			const irn n = f.n[id];
			const op_info& o = kOps[n.op];
			a32_st.sel_nodes++;
			if (n.op == OP_phi || ((o.fl & OF_PURE) && o.nr && !S.uses[id][0] && (o.nr < 2 || !S.uses[id][1])))
				continue;
			S.gi = f.gidx[id];
			if (i + 1 == blk_lim(f, b))
				ss_edges(S, b);
			//(an access has the pipe's position as an operand , nothing else is in its map)
			const u16 vm = f.vmap[id] == NIR_NOSMAP || aot_acc_n(n.op) ? (u16)NIR_NOSMAP : ss_vmap(S, f.vmap[id]);
			const u32 n1 = f.nn;
			sel_node(S, id, n);
			if (S.dfr[id] && SS.out[id] && (n.op == OP_fcvt_ds || n.op == OP_fcvt_sd || n.op == OP_fplane || n.op == OP_select))
				s_mat(S, id);
			if (n.ty == T_CR4 && SS.wrd[id])
				ss_opnd(S, mk_val(id, 0), T_CR4);
			if (vm == NIR_NOSMAP)
				continue;
			u32 h = f.nn;
			while (h-- > n1 && !nir_leaves(f, h) && !(hopi(f.n[h].op).hf & HF_MEM))
				;
			if (h < n1 || h >= f.nn)
				nir_fail(f, "%s has no row that leaves", op_name(n.op));
			else
				f.vmap[h] = vm;
		}
	}
	nb_end(f);
	if (f.fail || f.oflow)
		return;
	//(a decided branch has one way less : the phis there too)
	static u16 op[NIR_MAXPRED];
	static u32 oo[NIR_MAXB], on[NIR_MAXB];
	memcpy(op, f.pred, f.npred * sizeof(u16));
	for (u32 b = 0; b < f.nb; b++)
	{
		oo[b] = f.b[b].pred_ofs;
		on[b] = f.b[b].npred;
	}
	cfg_build(f);
	for (u32 b = 0; b < f.nb; b++)
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b) && f.n[f.seq[i]].op == OP_h_phi && on[b] != f.b[b].npred; i++)
		{
			const u32 l = pool_idx(f.n[f.seq[i]].a[0]);
			u32 n = 0;
			for (u32 k = 0; k < on[b]; k++)
				if (n < f.b[b].npred && op[oo[b] + k] == f.pred[f.b[b].pred_ofs + n])
					f.pool[l + 1 + n++] = f.pool[l + 1 + k];
			f.pool[l] = n;
		}
}
#endif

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
#if NGC_AOT
	if (f.props & P_SSA)
		return ss_run(S);
#endif
	nb_begin(f);
	for (u32 b = 0; b < f.nb && !f.fail && !f.oflow; b++)
	{
		nb_at(f, (u16)b);
		S.fok = 0;
		S.cb = (u16)b;
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b) && !f.fail && !f.oflow; i++)
		{
			u32 id = f.seq[i];
			const irn n = f.n[id];
			const op_info& o = kOps[n.op];
			S.gi = f.gidx[id];
			S.sb[id] = (u16)b;
			a32_st.sel_nodes++;
			//dead pure nodes (dce leaves none , a pass may)
			if ((o.fl & OF_PURE) && o.nr && !S.uses[id][0] && (o.nr < 2 || !S.uses[id][1]))
				continue;
			sel_node(S, id, n);
		}
	}
	nb_end(f);
}
const jit_pass P_a32_sel = { "a32_sel", sel_run, P_MIR, P_HIR, P_MIR | P_USES | P_CFG };
