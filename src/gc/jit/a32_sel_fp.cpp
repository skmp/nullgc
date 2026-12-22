//A32 select of the fp / ps M ops (ops_fp.def) , sel module (a32_sel.h) . the rows : ops_a32_fp.def , emitted in
//a32_emit_fp.cpp . the native rows first , fpev* (a call of the op's eval , every register kept) the fallback
#include "a32_sel.h"

//---- fallback ----
static bool sel_fpev(sctx& S, u32 id, const irn& n)
{
	const op_info& o = kOps[n.op];
	nfn& f = *S.f;
	opnd a[3] = { 0, 0, 0 };
	for (u32 k = 0; k < o.na; k++)
		if (n.a[k])
			a[k] = s_reg(S, n.a[k], o.at[k] == T_ANY ? n.ty : o.at[k]);
	u16 row = OP_a32_fpev1;
	if (o.nr == 2)
		row = o.rt[1] == T_I32 && n.ty != T_I32 ? OP_a32_fpev2 : OP_a32_fpevp;
	u16 pi = nir_pool(f, ((u64)n.op << 32) | f.aux[id]);
	u16 h = s_add(S, row, n.ty, a[0], a[1], a[2], pi);
	for (u32 r = 0; r < o.nr; r++)
		s_def(S, id, r, vo(h, r));
	return true;
}

//---- native rows ----
//row w/ the M node's operands in registers , aux : the pool word { op << 32 | aux } (tail) or k
static void sel_row(sctx& S, u32 id, const irn& n, u16 row, bool tail, u32 k = 0)
{
	const op_info& o = kOps[n.op];
	nfn& f = *S.f;
	opnd a[3] = { 0, 0, 0 };
	for (u32 j = 0; j < o.na; j++)
		if (n.a[j])
			a[j] = s_reg(S, n.a[j], o.at[j] == T_ANY ? n.ty : o.at[j]);
	u32 aux = tail ? nir_pool(f, ((u64)n.op << 32) | f.aux[id]) : k;
	u16 h = s_add(S, row, n.ty, a[0], a[1], a[2], aux);
	for (u32 r = 0; r < o.nr; r++)
		s_def(S, id, r, vo(h, r));
}
static bool sel_fla(sctx& S, u32 id, const irn& n)
{
	u32 na = kOps[n.op].na;
	sel_row(S, id, n, na == 3 ? OP_a32_fla3 : na == 2 ? OP_a32_fla
	                                                  : OP_a32_fla1,
	        true);
	return true;
}
static bool sel_fpx(sctx& S, u32 id, const irn& n)
{
	sel_row(S, id, n, kOps[n.op].nr == 2 ? OP_a32_fpx : OP_a32_fpx1, true);
	return true;
}
static bool sel_fpxc(sctx& S, u32 id, const irn& n)
{
	sel_row(S, id, n, OP_a32_fpxc, true);
	return true;
}
static bool sel_flchk(sctx& S, u32 id, const irn& n)
{
	sel_row(S, id, n, OP_a32_flchk, false, n.op == OP_fl_plain);
	return true;
}
static bool sel_fsign(sctx& S, u32 id, const irn& n)
{
	sel_row(S, id, n, OP_a32_fsign, false, n.op == OP_fneg_b ? 0 : n.op == OP_fabs_b ? 1
	                                                                                 : 2);
	return true;
}
static bool sel_fcut(sctx& S, u32 id, const irn& n)
{
	sel_row(S, id, n, OP_a32_fcut, false);
	return true;
}
static bool sel_fword(sctx& S, u32 id, const irn& n)
{
	sel_row(S, id, n, OP_a32_fword, false, n.op == OP_f64hi);
	return true;
}
static bool sel_fsts(sctx& S, u32 id, const irn& n)
{
	sel_row(S, id, n, OP_a32_fsts, true);
	return true;
}
static bool sel_flds(sctx& S, u32 id, const irn& n)
{
	sel_row(S, id, n, OP_a32_flds, true);
	return true;
}
static bool sel_fldd(sctx& S, u32 id, const irn& n)
{
	sel_row(S, id, n, OP_a32_fldd, true);
	return true;
}
static bool sel_fcmp(sctx& S, u32 id, const irn& n)
{
	sel_row(S, id, n, OP_a32_fcmp, true);
	return true;
}

static bool sel_fld(sctx& S, u32 id, const irn& n)
{
	sel_row(S, id, n, OP_a32_fld, true);
	return true;
}
static bool sel_fctiw(sctx& S, u32 id, const irn& n)
{
	sel_row(S, id, n, OP_a32_fctiw, true);
	return true;
}
static bool sel_fpx1i(sctx& S, u32 id, const irn& n)
{
	sel_row(S, id, n, OP_a32_fpx1i, true);
	return true;
}
static bool sel_al4(sctx& S, u32 id, const irn& n)
{
	sel_row(S, id, n, OP_a32_al4, false, S.f->aux[id]);
	return true;
}

//the ff* ops : their rows in the same order
static bool sel_ff(sctx& S, u32 id, const irn& n)
{
	sel_row(S, id, n, (u16)(OP_a32_ff2 + (n.op - OP_ff2)), false, S.f->aux[id]);
	return true;
}

void a32_sel_fp_reg(sel_reg_fn* reg)
{
	for (u32 op = OP_ff2; op <= OP_ffstq; op++)
		reg(op, sel_ff);
	reg(OP_al4, sel_al4);
	reg(OP_fl_dadd, sel_fld);
	reg(OP_fl_dsub, sel_fld);
	reg(OP_fl_ctiw, sel_fctiw);
	reg(OP_fpx1i, sel_fpx1i);
	//NGC_FP_EVONLY=<op names> : those through fpev (bisecting a native row)
	const char* dbg = getenv("NGC_FP_EVONLY");
	if (dbg)
	{
		for (u32 op = OP_fl_add; op <= OP_ld_q; op++)
			if (strstr(dbg, op_name(op)))
				reg(op, sel_fpev);
	}
	static const u16 lanes[] = { OP_fl_add, OP_fl_sub, OP_fl_mul, OP_fl_div, OP_fl_madd, OP_fl_msub, OP_fl_rsp };
	for (u32 i = 0; i < sizeof(lanes) / sizeof(lanes[0]); i++)
		reg(lanes[i], sel_fla);
	static const u16 fpx[] = { OP_fpx2, OP_fpx2r, OP_fpx2s, OP_fpx2n, OP_fpx1, OP_fpx1n };
	for (u32 i = 0; i < sizeof(fpx) / sizeof(fpx[0]); i++)
		reg(fpx[i], sel_fpx);
	reg(OP_fpxc, sel_fpxc);
	reg(OP_fl_plain, sel_flchk);
	reg(OP_fl_den, sel_flchk);
	reg(OP_fneg_b, sel_fsign);
	reg(OP_fabs_b, sel_fsign);
	reg(OP_fnabs_b, sel_fsign);
	reg(OP_fcut, sel_fcut);
	reg(OP_f64hi, sel_fword);
	reg(OP_f64lo, sel_fword);
	reg(OP_st_s, sel_fsts);
	reg(OP_ld_s, sel_flds);
	reg(OP_ld_d, sel_fldd);
	reg(OP_fl_cmp, sel_fcmp);
	//every op of ops_fp.def : fl_add .. ld_q
	for (u32 op = OP_fl_add; op <= OP_ld_q; op++)
		reg(op, sel_fpev);
}
