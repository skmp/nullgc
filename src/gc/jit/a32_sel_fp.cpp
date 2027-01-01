//A32 select of the fp / ps M ops (ops_fp.def) , sel module (a32_sel.h) . the rows : ops_a32_fp.def , emitted in
//a32_emit_fp.cpp . the native rows first , fpev* (a call of the op's eval , every register kept) the fallback
#include "a32_sel.h"
#include "a32_enc.h"
#include "jit_hint.h"
#include "gc/mem/gmem.h"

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
	const u32 x = S.f->aux[id];
	//(a c that is wanted later is moved first : on the a9 still quicker than vmul vadd)
	if (n.op == OP_ff3 && (x & 4) && jit_fp_loose)
		sel_row(S, id, n, OP_a32_fd3, false, x & 3);
	else
		sel_row(S, id, n, (u16)(OP_a32_ff2 + (n.op - OP_ff2)), false, x);
	return true;
}

//---- --fp fast , f32 values ----
//deferred : a compare (its flags at the reader) , a lane of a pair and a rounded double (read in place by most rows) ,
//the f64 of a single (only the slots' stores at the block's end want it : no d register in between)
static bool sel_fdefer(sctx& S, u32 id, const irn& n)
{
	S.dfr[id] = 1;
	return true;
}
//an f32 operand of row operand k : a register , or the pair it is a lane of (the row's lane bit in *aux)
static opnd s_lane(sctx& S, opnd o, u32 k, u32* aux)
{
	const irn* d = m_def(S, o);
	if (d && d->op == OP_fplane && !S.map[val_id(o)][0])
	{
		*aux |= (S.f->aux[val_id(o)] & 1) << (8 + k);
		return s_reg(S, d->a[0], T_V2F32);
	}
	return s_reg(S, o, T_F32);
}
bool a32_sel_isfc(u32 op)
{
	return op == OP_fscmp || op == OP_ffcmp;
}
static void s_fcc(sctx& S, const irn& d)
{
	u32 x = 0;
	opnd a, b;
	if (d.op == OP_ffcmp)
	{
		a = s_reg(S, d.a[0], T_F64);
		b = s_reg(S, d.a[1], T_F64);
	}
	else
	{
		a = s_lane(S, d.a[0], 0, &x);
		b = s_lane(S, d.a[1], 1, &x);
	}
	//(the lane bits in the cached type : ps0 and ps1 of one pair are two values)
	u8 ty = (u8)(T_COUNT + (x >> 8));
	if (S.fok && S.fop == OP_a32_fcc && S.fty == ty && S.fa == a && S.fb == b)
		return;
	s_add(S, OP_a32_fcc, T_NONE, a, b, 0, x);
	S.fok = 1;
	S.fop = OP_a32_fcc;
	S.fty = ty;
	S.fa = a;
	S.fb = b;
}
u32 a32_sel_fcc(sctx& S, const irn& d, u32 k)
{
	static const u8 cc[4] = { AC_MI, AC_GT, AC_EQ, AC_VS };
	s_fcc(S, d);
	return cc[k & 3];
}
opnd a32_sel_fcrw(sctx& S, const irn& d)
{
	s_fcc(S, d);
	return vo(s_add(S, OP_a32_fcrw, T_I32, 0, 0, 0, 0));
}
bool a32_sel_fp_mat(sctx& S, u32 id, const irn& d)
{
	u32 x = 0;
	switch (d.op)
	{
	case OP_fscmp:
	case OP_ffcmp:
		s_fcc(S, d);
		s_def(S, id, 0, vo(s_add(S, OP_a32_fcrw, T_CR4, 0, 0, 0, 1)));
		return true;
	case OP_fplane: {
		opnd p = s_reg(S, d.a[0], T_V2F32);
		s_def(S, id, 0, vo(s_add(S, OP_a32_fs1, T_F32, p, 0, 0, 3 | (S.f->aux[id] & 1) << 8)));
		return true;
	}
	case OP_fcvt_ds:
		s_def(S, id, 0, vo(s_add(S, OP_a32_ffcvd, T_F32, s_reg(S, d.a[0], T_F64), 0, 0, 0)));
		return true;
	case OP_fcvt_sd: {
		opnd a = s_lane(S, d.a[0], 0, &x);
		s_def(S, id, 0, vo(s_add(S, OP_a32_ffcvs, T_F64, a, 0, 0, x)));
		return true;
	}
	}
	return false;
}
//one row w/ the M node's aux , its f32 operands as lanes . fs3 / fssel : the last operand tied , its own register
static bool sel_fs(sctx& S, u32 id, const irn& n)
{
	const op_info& o = kOps[n.op];
	u32 x = S.f->aux[id];
	u16 row = 0;
	bool tied = false;
	switch (n.op)
	{
	case OP_fs2:
		row = OP_a32_fs2;
		break;
	case OP_fs3:
		row = OP_a32_fs3;
		tied = true;
		break;
	case OP_fs1:
		row = x < 3 ? OP_a32_fs1 : OP_a32_fsrc;
		break;
	case OP_fssel:
		row = OP_a32_fssel;
		tied = true;
		break;
	case OP_fsctiw:
		row = OP_a32_fsctiw;
		break;
	case OP_fsbits:
		row = OP_a32_fsbits;
		break;
	case OP_fsstq:
		row = OP_a32_fsstq;
		break;
	case OP_fp2x:
		row = OP_a32_fp2x;
		break;
	case OP_fp3x:
		row = OP_a32_fp3x;
		break;
	}
	//(aux past bit 7 : psq's scale , moved off the lane bits)
	if (row == OP_a32_fsstq)
		x = (x & 7) | ((x >> 3) << 16);
	opnd a[3] = { 0, 0, 0 };
	for (u32 k = 0; k < o.na; k++)
		a[k] = o.at[k] == T_F32 && !(tied && k == 2) ? s_lane(S, n.a[k], k, &x) : s_reg(S, n.a[k], o.at[k]);
	s_def(S, id, 0, vo(s_add(S, row, n.ty, a[0], a[1], a[2], x)));
	return true;
}
static bool sel_fp(sctx& S, u32 id, const irn& n)
{
	u16 row = n.op == OP_fp2 ? OP_a32_fp2 : n.op == OP_fp3           ? OP_a32_fp3
	                                        : n.op == OP_fp1         ? OP_a32_fp1
	                                          : n.op == OP_fpsel     ? OP_a32_fpsel
	                                            : n.op == OP_fpldq   ? OP_a32_fpldq
	                                              : n.op == OP_fpstq ? OP_a32_fpstq
	                                                                 : OP_a32_fsldq;
	sel_row(S, id, n, row, false, S.f->aux[id]);
	return true;
}
//two doubles nothing else read as f32 : rounded in place
static bool sel_fppk(sctx& S, u32 id, const irn& n)
{
	opnd a[2];
	u32 nd = 0, x = 0;
	for (u32 k = 0; k < 2; k++)
	{
		const irn* d = m_def(S, n.a[k]);
		nd += d && d->op == OP_fcvt_ds && !S.map[val_id(n.a[k])][0] && S.dfr[val_id(n.a[k])];
	}
	bool one = nd < 2 && isk(S, n.a[1]) && kval(S, n.a[1], T_I32) == 0x3F800000;
	for (u32 k = 0; k < 2; k++)
		a[k] = k && one ? mk_imm(1) : nd == 2 ? s_reg(S, m_def(S, n.a[k])->a[0], T_F64)
		                                      : s_lane(S, n.a[k], k, &x);
	s_def(S, id, 0, vo(s_add(S, nd == 2 ? OP_a32_fppkd : OP_a32_fppk, T_V2F32, a[0], a[1], 0, x)));
	return true;
}
//a constant word aligned ea in ram : an imm operand (the physical address of the first word)
static bool s_kea(sctx& S, opnd o, u32 n, opnd* k)
{
	if (!isk(S, o))
		return false;
	u32 ea = kval(S, o, T_I32) - (n - 4), pa = mem_ram_pa(ea, n);
	//(0xC w/ two views of guest ram : the write combining one , the slow path's)
	if (pa == 0xFFFFFFFF || (pa & 3) || ((jit_board || gmem_two_views()) && (ea >> 29) == 6))
		return false;
	*k = mk_imm((s32)pa);
#if NGC_AOT
	if (S.gi < S.f->ng)
		S.f->g[S.gi].gfl |= GF_KNOWN;
#endif
	return true;
}
static opnd s_op3(sctx& S, u16 row, u8 ty, opnd a0, opnd a1, u32 aux)
{
	return vo(s_add(S, row, ty, a0, a1, 0, aux));
}
static bool sel_fml(sctx& S, u32 id, const irn& n)
{
	bool two = n.op != OP_fmld;
	u16 row = two ? OP_a32_fmld2 : OP_a32_fmld;
	opnd k;
	if (s_kea(S, n.a[0], two ? 8 : 4, &k))
	{
		s_def(S, id, 0, s_op3(S, row, n.ty, k, 0, S.f->aux[id]));
		return true;
	}
	opnd ea = s_reg(S, n.a[0], T_I32);
	if (a32_fm_ok(*S.f, S.gi))
	{
		s_def(S, id, 0, s_op3(S, row, n.ty, ea, 0, S.f->aux[id]));
		return true;
	}
	if (!two)
	{
		opnd w = a32_sel_ld32(S, ea);
		s_def(S, id, 0, s_op3(S, OP_a32_fsldq, T_F32, w, 0, 0));
		return true;
	}
	//(two insns' : each word is its own's)
	const u32 gi = S.gi, aux = S.f->aux[id], gj = gi + (aux & FMA_TWO ? aux & 0xFFFF : 0);
	S.gi = aux & FMA_LOW ? gj : gi;
	opnd hi = a32_sel_ld32(S, s_op3(S, OP_a32_sub, T_I32, ea, mk_imm(4), 0));
	S.gi = aux & FMA_LOW ? gi : gj;
	opnd lo = a32_sel_ld32(S, ea);
	S.gi = gi;
	s_def(S, id, 0, s_op3(S, OP_a32_ffldd, n.ty, hi, lo, 0));
	return true;
}
static bool sel_fms(sctx& S, u32 id, const irn& n)
{
	bool two = n.op != OP_fmst;
	u16 row = two ? OP_a32_fmst2 : OP_a32_fmst;
	u32 x = 0;
	opnd k, v = two ? s_reg(S, n.a[1], kOps[n.op].at[1]) : s_lane(S, n.a[1], 1, &x);
	if (s_kea(S, n.a[0], two ? 8 : 4, &k))
	{
		s_op3(S, row, T_NONE, k, v, x);
		return true;
	}
	opnd ea = s_reg(S, n.a[0], T_I32);
	u32 gi = S.gi;
	bool gp = gi < S.f->ng && hint_has(S.f->g[gi].gpc, HINT_GP);
	if (a32_fm_ok(*S.f, gi) && !gp)
	{
		s_op3(S, row, T_NONE, ea, v, x);
		return true;
	}
	if (!two)
	{
		a32_sel_st32(S, ea, s_op3(S, OP_a32_fsbits, T_I32, v, 0, (x >> 9) << 8));
		return true;
	}
	opnd e0 = s_op3(S, OP_a32_sub, T_I32, ea, mk_imm(4), 0);
	a32_sel_st32(S, e0, s_op3(S, OP_a32_fword, T_I32, v, 0, 1));
	a32_sel_st32(S, ea, s_op3(S, OP_a32_fword, T_I32, v, 0, 0));
	return true;
}

void a32_sel_fp_reg(sel_reg_fn* reg)
{
	reg(OP_ffcmp, sel_fdefer);
	reg(OP_fscmp, sel_fdefer);
	reg(OP_fplane, sel_fdefer);
	reg(OP_fcvt_ds, sel_fdefer);
	reg(OP_fcvt_sd, sel_fdefer);
	static const u16 fs[] = { OP_fs2, OP_fs3, OP_fs1, OP_fssel, OP_fsctiw, OP_fsbits, OP_fsstq, OP_fp2x, OP_fp3x };
	for (u32 i = 0; i < sizeof(fs) / sizeof(fs[0]); i++)
		reg(fs[i], sel_fs);
	static const u16 fp[] = { OP_fp2, OP_fp3, OP_fp1, OP_fpsel, OP_fpldq, OP_fpstq, OP_fsldq };
	for (u32 i = 0; i < sizeof(fp) / sizeof(fp[0]); i++)
		reg(fp[i], sel_fp);
	reg(OP_fppk, sel_fppk);
	reg(OP_fmld, sel_fml);
	reg(OP_fmldp, sel_fml);
	reg(OP_fmldd, sel_fml);
	reg(OP_fmst, sel_fms);
	reg(OP_fmstp, sel_fms);
	reg(OP_fmstd, sel_fms);
	for (u32 op = OP_ff2; op <= OP_ffstq; op++)
		if (op != OP_ffcmp)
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
