//integer lifters (see lift_int.h) : the cpu_ops_int.cpp group (cr logic / mcrf are lift_brls') . hand lifters over
//a few shared tails (gpr write , xer[ca] , xer[ov]/[so] , cr0) . every value is made before any guest write , so
//slot mode (a read is a K_SLOT use at the node , a write a store at once) sees the old registers like the ssa forms
//idioms (sec. 5 / 6.3 som , the single insn ones) : mr / not / li-like folds , rlwinm as and / shifts / rotl ; the
//multi insn ones (lis+addi/ori , addc/adde chains) come from fold on emit and ssa values . tw / twi stay on interp
#include "lift_int.h"
#include "irint.h"

//---- fields ----
#define fD(op) (((op) >> 21) & 31)
#define fA(op) (((op) >> 16) & 31)
#define fB(op) (((op) >> 11) & 31)
#define fSH(op) (((op) >> 11) & 31)
#define fMB(op) (((op) >> 6) & 31)
#define fME(op) (((op) >> 1) & 31)
#define fCRFD(op) (((op) >> 23) & 7)
#define fCRFS(op) (((op) >> 18) & 7)
#define fSIMM(op) ((u32)(s32)(s16)(op))
#define fUIMM(op) ((op) & 0xFFFF)
#define fRC(op) ((op) & 1)
#define fOE(op) (((op) >> 10) & 1)

//---- fold on emit (sec. 6.4) : a pure op w/ every operand constant is its eval ----
//the value of a constant operand (an imm , or a const node) , zero extended to ty
static bool kval(lctx& L, opnd o, u32 ty, u64* v)
{
	if (okind(o) == K_IMM)
	{
		*v = ty_mask(ty, (u64)(s64)imm_val(o));
		return true;
	}
	if (okind(o) != K_VAL || val_res(o))
		return false;
	const irn& n = L.f.n[val_id(o)];
	if (n.op != OP_const)
		return false;
	u64 x = L.f.aux[val_id(o)];
	if (okind(n.a[0]) == K_POOL)
		x |= L.f.pool[pool_idx(n.a[0])];
	*v = ty_mask(ty, x);
	return true;
}
//a constant of type ty
static opnd kmk(lctx& L, u32 ty, u64 v)
{
	if (ty == T_I32)
		return l_k32(L, (u32)v);
	if (v <= (u64)IMM_MAX)
		return mk_imm((s32)v);
	return l_k64(L, (u8)ty, v);
}
//op(a0 , a1 , a2) , folded when it can be ; r1 (if given) gets result 1
static opnd emit(lctx& L, u16 op, u8 ty, opnd a0, opnd a1 = 0, opnd a2 = 0, u32 aux = 0, opnd* r1 = 0)
{
	const op_info& o = opi(op);
	opnd a[3] = { a0, a1, a2 };
	u64 k[3] = { 0, 0, 0 };
	bool fold = (o.fl & OF_PURE) != 0;
	for (u32 i = 0; i < o.na && fold; i++)
		fold = kval(L, a[i], o.at[i] == T_ANY ? ty : o.at[i], &k[i]);
	if (fold)
	{
		u64 r[2] = { 0, 0 };
		o.eval(r, k, aux);
		if (r1)
			*r1 = kmk(L, o.rt[1] == T_ANY ? ty : o.rt[1], ty_mask(o.rt[1] == T_ANY ? ty : o.rt[1], r[1]));
		return kmk(L, ty, ty_mask(ty, r[0]));
	}
	opnd v = l_emit(L, op, ty, a0, a1, a2, aux);
	if (r1)
		*r1 = l_res1(v);
	return v;
}
static INLINE opnd e32(lctx& L, u16 op, opnd a0, opnd a1 = 0, opnd a2 = 0, u32 aux = 0)
{
	return emit(L, op, T_I32, a0, a1, a2, aux);
}

static INLINE opnd rg(lctx& L, u32 r)
{
	return l_rd(L, s_gpr(r));
}
//a dead flag bit of the insn's G node (NF_NORC NF_NOCA NF_NOOV , P_gdead)
static INLINE bool dead(lctx& L, u8 f)
{
	return (L.f.n[L.nid].fl & f) != 0;
}

//---- tails ----
//the parts of an insn's result , made first , written by put()
struct ires
{
	u32 dst;
	opnd r;
	opnd ca;//0 : no ca write
	opnd ov;//0 : no oe
	bool rc;
};
static INLINE ires mk(u32 dst, opnd r)
{
	ires x;
	x.dst = dst;
	x.r = r;
	x.ca = 0;
	x.ov = 0;
	x.rc = false;
	return x;
}
//oe : ov <- v , so |= v ; rc : cr0 <- r vs 0 , so (after the oe update) . the dead ones (NF_NO*) are skipped
static void put(lctx& L, const ires& x)
{
	bool wov = x.ov && !dead(L, NF_NOOV);
	bool wrc = x.rc && !dead(L, NF_NORC);
	bool wca = x.ca && !dead(L, NF_NOCA);
	opnd so = 0, cr = 0;
	if (x.ov && (wov || wrc))
		so = emit(L, OP_or, T_I1, l_rd(L, S_SO), x.ov);
	if (wrc)
	{
		if (!so)
			so = l_rd(L, S_SO);
		cr = emit(L, OP_cmp4s, T_CR4, x.r, mk_imm(0), so);
	}
	l_wr(L, s_gpr(x.dst), x.r);
	if (wca)
		l_wr(L, S_CA, x.ca);
	if (wov)
	{
		l_wr(L, S_OV, x.ov);
		l_wr(L, S_SO, so);
	}
	if (wrc)
		l_wr(L, s_cr(0), cr);
}

//---- immediate forms ----
//(the constant first , in a statement : an argument list's order is the compiler's)
static opnd e32k(lctx& L, u16 op, u32 r, u32 k)
{
	const opnd c = l_k32(L, k);
	return e32(L, op, rg(L, r), c);
}
static bool l_addi(lctx& L)
{
	u32 a = fA(L.op), k = fSIMM(L.op);
	if (L.gop == gisa::GOP_addis)
		k <<= 16;
	put(L, mk(fD(L.op), a ? e32k(L, OP_add, a, k) : l_k32(L, k)));
	return true;
}
static bool l_mulli(lctx& L)
{
	put(L, mk(fD(L.op), e32k(L, OP_mul, fA(L.op), fSIMM(L.op))));
	return true;
}
//addic addic. : addc w/ an imm , subfic : subfc
static bool l_addic(lctx& L)
{
	opnd ca = 0;
	u16 op = L.gop == gisa::GOP_subfic ? (u16)OP_subfc : (u16)OP_addc;
	bool noca = dead(L, NF_NOCA);
	opnd a = rg(L, fA(L.op)), k = l_k32(L, fSIMM(L.op));
	ires x = mk(fD(L.op), 0);
	if (noca)
		x.r = op == OP_addc ? e32(L, OP_add, a, k) : e32(L, OP_sub, k, a);
	else
		x.r = emit(L, op, T_I32, a, k, 0, 0, &ca);
	x.ca = noca ? 0 : ca;
	x.rc = L.gop == gisa::GOP_addic_dot;
	put(L, x);
	return true;
}
//ori oris xori xoris andi. andis. : rA = rS op uimm
static bool l_logi(lctx& L)
{
	u32 k = fUIMM(L.op), s = fD(L.op);
	u16 op = OP_or;
	bool rc = false;
	switch (L.gop)
	{
	case gisa::GOP_oris:
		k <<= 16;
		break;
	case gisa::GOP_xori:
		op = OP_xor;
		break;
	case gisa::GOP_xoris:
		op = OP_xor;
		k <<= 16;
		break;
	case gisa::GOP_andi_dot:
		op = OP_and;
		rc = true;
		break;
	case gisa::GOP_andis_dot:
		op = OP_and;
		rc = true;
		k <<= 16;
		break;
	}
	//ori/xori w/ 0 is a move (ori 0,0,0 the nop)
	opnd r = !k && op != OP_and ? rg(L, s) : e32k(L, op, s, k);
	ires x = mk(fA(L.op), r);
	x.rc = rc;
	put(L, x);
	return true;
}

//---- compares ----
//cr[crfD] <- cmp(rA , rB / imm) , L is ignored (32 bit) like the interpreter does . a field nobody reads is skipped
static bool l_cmp(lctx& L)
{
	u32 f = fCRFD(L.op);
	if ((L.f.props & P_DEADF) && ((L.f.dead[L.nid] >> (28 - 4 * f)) & 0xF) == 0xF)
		return true;
	opnd a = rg(L, fA(L.op)), b;
	u16 op = OP_cmp4s;
	switch (L.gop)
	{
	case gisa::GOP_cmpi:
		b = l_k32(L, fSIMM(L.op));
		break;
	case gisa::GOP_cmpli:
		b = l_k32(L, fUIMM(L.op));
		op = OP_cmp4u;
		break;
	case gisa::GOP_cmpl:
		b = rg(L, fB(L.op));
		op = OP_cmp4u;
		break;
	default:
		b = rg(L, fB(L.op));
		break;
	}
	opnd so = l_rd(L, S_SO);
	l_wr(L, s_cr(f), emit(L, op, T_CR4, a, b, so));
	return true;
}

//---- XO forms : rD = rA op rB [oe] [rc] ----
static bool l_arith(lctx& L)
{
	u32 ia = fA(L.op), ib = fB(L.op);
	opnd a = rg(L, ia), b = gisa::has(L.gop, gisa::K_rB) ? rg(L, ib) : 0;
	bool oe = fOE(L.op) && !(dead(L, NF_NOOV) && (!fRC(L.op) || dead(L, NF_NORC)));
	bool noca = dead(L, NF_NOCA);
	ires x = mk(fD(L.op), 0);
	x.rc = fRC(L.op) != 0;
	opnd ca = 0, ov = 0;
	switch (L.gop)
	{
	case gisa::GOP_addx:
		x.r = e32(L, OP_add, a, b);
		if (oe)
			ov = emit(L, OP_ovadd, T_I1, a, b, x.r);
		break;
	case gisa::GOP_subfx:
		x.r = ia == ib ? l_k32(L, 0) : e32(L, OP_sub, b, a);
		if (oe)
			ov = emit(L, OP_ovadd, T_I1, e32(L, OP_not, a), b, x.r);
		break;
	case gisa::GOP_addcx:
		x.r = noca ? e32(L, OP_add, a, b) : emit(L, OP_addc, T_I32, a, b, 0, 0, &ca);
		if (oe)
			ov = emit(L, OP_ovadd, T_I1, a, b, x.r);
		break;
	case gisa::GOP_subfcx:
		x.r = noca ? e32(L, OP_sub, b, a) : emit(L, OP_subfc, T_I32, a, b, 0, 0, &ca);
		if (oe)
			ov = emit(L, OP_ovadd, T_I1, e32(L, OP_not, a), b, x.r);
		break;
	//the extended forms read ca , addze / addme / subfze / subfme w/ a 0 / -1 rB
	case gisa::GOP_addex:
	case gisa::GOP_addzex:
	case gisa::GOP_addmex:
		if (L.gop != gisa::GOP_addex)
			b = l_k32(L, L.gop == gisa::GOP_addzex ? 0 : 0xFFFFFFFF);
		x.r = emit(L, OP_adde, T_I32, a, b, l_rd(L, S_CA), 0, &ca);
		if (oe)
			ov = emit(L, OP_ovadd, T_I1, a, b, x.r);
		break;
	case gisa::GOP_subfex:
	case gisa::GOP_subfzex:
	case gisa::GOP_subfmex:
		if (L.gop != gisa::GOP_subfex)
			b = l_k32(L, L.gop == gisa::GOP_subfzex ? 0 : 0xFFFFFFFF);
		x.r = emit(L, OP_subfe, T_I32, a, b, l_rd(L, S_CA), 0, &ca);
		if (oe)
			ov = emit(L, OP_ovadd, T_I1, e32(L, OP_not, a), b, x.r);
		break;
	case gisa::GOP_negx:
		x.r = e32(L, OP_neg, a);
		if (oe)
			ov = emit(L, OP_cmpeq, T_I1, a, l_k32(L, 0x80000000));
		break;
	case gisa::GOP_mullwx:
		x.r = e32(L, OP_mul, a, b);
		if (oe)
			ov = emit(L, OP_mulov, T_I1, a, b);
		break;
	case gisa::GOP_mulhwx:
		x.r = e32(L, OP_mulhs, a, b);
		break;
	case gisa::GOP_mulhwux:
		x.r = e32(L, OP_mulhu, a, b);
		break;
	case gisa::GOP_divwx:
		x.r = e32(L, OP_divs, a, b);
		if (oe)
			ov = emit(L, OP_divsov, T_I1, a, b);
		break;
	case gisa::GOP_divwux:
		x.r = e32(L, OP_divu, a, b);
		if (oe)
			ov = emit(L, OP_cmpeq, T_I1, b, mk_imm(0));
		break;
	default:
		return false;
	}
	x.ca = noca ? 0 : ca;
	x.ov = ov;
	put(L, x);
	return true;
}

//---- X forms : rA = rS op rB [rc] ----
static bool l_logx(lctx& L)
{
	u32 is = fD(L.op), ib = fB(L.op);
	opnd s = rg(L, is), b = rg(L, ib), r;
	u16 op;
	switch (L.gop)
	{
	case gisa::GOP_andx:
		op = OP_and;
		break;
	case gisa::GOP_orx:
		op = OP_or;
		break;
	case gisa::GOP_xorx:
		op = OP_xor;
		break;
	case gisa::GOP_andcx:
		op = OP_andc;
		break;
	case gisa::GOP_orcx:
		op = OP_orc;
		break;
	case gisa::GOP_nandx:
		op = OP_nand;
		break;
	case gisa::GOP_norx:
		op = OP_nor;
		break;
	case gisa::GOP_eqvx:
		op = OP_eqv;
		break;
	case gisa::GOP_slwx:
		op = OP_slw;
		break;
	case gisa::GOP_srwx:
		op = OP_srw;
		break;
	default:
		return false;
	}
	//rS == rB : mr , not , 0 , -1
	if (is == ib && op != OP_slw && op != OP_srw)
	{
		if (op == OP_and || op == OP_or)
			r = s;
		else if (op == OP_xor || op == OP_andc)
			r = l_k32(L, 0);
		else if (op == OP_eqv || op == OP_orc)
			r = l_k32(L, 0xFFFFFFFF);
		else
			r = e32(L, OP_not, s);
	}
	else
		r = e32(L, op, s, b);
	ires x = mk(fA(L.op), r);
	x.rc = fRC(L.op) != 0;
	put(L, x);
	return true;
}
//sraw srawi : ca
static bool l_sraw(lctx& L)
{
	opnd s = rg(L, fD(L.op));
	opnd n = L.gop == gisa::GOP_srawix ? mk_imm((s32)fSH(L.op)) : rg(L, fB(L.op));
	ires x = mk(fA(L.op), e32(L, OP_sraw, s, n));
	if (!dead(L, NF_NOCA))
		x.ca = emit(L, OP_sar_ca, T_I1, s, n);
	x.rc = fRC(L.op) != 0;
	put(L, x);
	return true;
}
//cntlzw extsb extsh
static bool l_unary(lctx& L)
{
	u16 op = L.gop == gisa::GOP_cntlzwx ? (u16)OP_clz : L.gop == gisa::GOP_extsbx ? (u16)OP_sext8
	                                                                              : (u16)OP_sext16;
	ires x = mk(fA(L.op), e32(L, op, rg(L, fD(L.op))));
	x.rc = fRC(L.op) != 0;
	put(L, x);
	return true;
}

//---- rotates ----
//RotMask[mb][me] (gekko_int.cpp) , mb > me wraps
static u32 rmask(u32 mb, u32 me)
{
	u32 m = (0xFFFFFFFFu >> mb) ^ (me >= 31 ? 0 : 0xFFFFFFFFu >> (me + 1));
	return mb > me ? ~m : m;
}
//rlwinm : copy , and , slwi , srwi , rotl , else rotlmask
//one bit of an mfcr : that field's , the others aren't put together for it
static opnd crcat_bit(lctx& L, opnd s, u32 sh, u32 m)
{
	if (!m || (m & (m - 1)))
		return 0;
	u32 p = (u32)__builtin_ctz(m), q = (p - sh) & 31;
	for (u32 i = 0;; i++)
	{
		if (okind(s) != K_VAL || val_res(s) || L.f.n[val_id(s)].op != OP_crcat)
			return 0;
		const irn& n = L.f.n[val_id(s)];
		if (i == q / 4)
		{
			opnd cr = n.a[1];
			opnd b = l_emit(L, OP_crbit, T_I1, cr, mk_imm((s32)(3 - (q & 3))));
			return l_emit(L, OP_select, T_I32, b, l_k32(L, m), mk_imm(0));
		}
		s = n.a[0];
	}
}
static bool l_rlwinm(lctx& L)
{
	u32 sh = fSH(L.op), mb = fMB(L.op), me = fME(L.op), m = rmask(mb, me);
	opnd s = rg(L, fD(L.op)), r;
	if (opnd x = crcat_bit(L, s, sh, m))
		r = x;
	else if (m == 0xFFFFFFFF)
		r = sh ? e32(L, OP_rotl, s, mk_imm((s32)sh)) : s;
	else if (!sh)
		r = e32(L, OP_and, s, l_k32(L, m));
	else if (mb == 0 && me == 31 - sh)
		r = e32(L, OP_slw, s, mk_imm((s32)sh));
	else if (me == 31 && sh == 32 - mb)
		r = e32(L, OP_srw, s, mk_imm((s32)mb));
	else
		r = e32(L, OP_rotlmask, s, mk_imm((s32)sh), 0, m);
	ires x = mk(fA(L.op), r);
	x.rc = fRC(L.op) != 0;
	put(L, x);
	return true;
}
static bool l_rlwnm(lctx& L)
{
	u32 m = rmask(fMB(L.op), fME(L.op));
	opnd s = rg(L, fD(L.op)), n = rg(L, fB(L.op));
	opnd r = m == 0xFFFFFFFF ? e32(L, OP_rotl, s, n) : e32(L, OP_rotlmask, s, n, 0, m);
	ires x = mk(fA(L.op), r);
	x.rc = fRC(L.op) != 0;
	put(L, x);
	return true;
}
static bool l_rlwimi(lctx& L)
{
	u32 sh = fSH(L.op), m = rmask(fMB(L.op), fME(L.op)), ia = fA(L.op);
	opnd s = rg(L, fD(L.op)), r;
	if (m == 0xFFFFFFFF)
		r = sh ? e32(L, OP_rotl, s, mk_imm((s32)sh)) : s;
	else
		r = e32(L, OP_rotlmi, s, mk_imm((s32)sh), rg(L, ia), m);
	ires x = mk(ia, r);
	x.rc = fRC(L.op) != 0;
	put(L, x);
	return true;
}

void lift_int_reg(lift_tab& t)
{
	using namespace gisa;
	t.f[GOP_addi] = l_addi;
	t.f[GOP_addis] = l_addi;
	t.f[GOP_mulli] = l_mulli;
	t.f[GOP_addic] = l_addic;
	t.f[GOP_addic_dot] = l_addic;
	t.f[GOP_subfic] = l_addic;
	static const u16 logi[] = { GOP_ori, GOP_oris, GOP_xori, GOP_xoris, GOP_andi_dot, GOP_andis_dot };
	for (u16 g : logi)
		t.f[g] = l_logi;
	static const u16 cmps[] = { GOP_cmp, GOP_cmpi, GOP_cmpl, GOP_cmpli };
	for (u16 g : cmps)
		t.f[g] = l_cmp;
	static const u16 arith[] = { GOP_addx, GOP_subfx, GOP_addcx, GOP_subfcx, GOP_addex, GOP_addzex, GOP_addmex, GOP_subfex, GOP_subfzex, GOP_subfmex, GOP_negx, GOP_mullwx, GOP_mulhwx, GOP_mulhwux, GOP_divwx, GOP_divwux };
	for (u16 g : arith)
		t.f[g] = l_arith;
	static const u16 logx[] = { GOP_andx, GOP_orx, GOP_xorx, GOP_andcx, GOP_orcx, GOP_nandx, GOP_norx, GOP_eqvx, GOP_slwx, GOP_srwx };
	for (u16 g : logx)
		t.f[g] = l_logx;
	t.f[GOP_srawx] = l_sraw;
	t.f[GOP_srawix] = l_sraw;
	t.f[GOP_cntlzwx] = l_unary;
	t.f[GOP_extsbx] = l_unary;
	t.f[GOP_extshx] = l_unary;
	t.f[GOP_rlwinmx] = l_rlwinm;
	t.f[GOP_rlwnmx] = l_rlwnm;
	t.f[GOP_rlwimix] = l_rlwimi;
}
