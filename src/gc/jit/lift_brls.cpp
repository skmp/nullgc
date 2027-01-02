//branch / cr / spr / load-store lifters (see lift_brls.h)
#include "lift_brls.h"
#include "ssa.h"
#include "rt.h"
#include "gc/mem/gmem.h"
#include "gc/mem/gpipe.h"
#include "gc/gekko/mtag.h"
//spr numbers only , the storage macros would hit names here
#undef spr
#undef lr
#undef ctr

//insn fields
#define I_D(op) (((op) >> 21) & 31)
#define I_A(op) (((op) >> 16) & 31)
#define I_B(op) (((op) >> 11) & 31)
#define I_SI(op) ((s32)(s16)(op))

//---- values ----
//v is a known constant (an imm , a const node)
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

//a + b , folded when both are known
static opnd add32(lctx& L, opnd a, opnd b)
{
	u32 x, y;
	bool ka = kv(L, a, &x), kb = kv(L, b, &y);
	if (ka && kb)
		return l_k32(L, x + y);
	if (kb && y == 0)
		return a;
	if (ka && x == 0)
		return b;
	return l_emit(L, OP_add, T_I32, a, b);
}

static opnd add_k(lctx& L, opnd a, u32 k)
{
	return add32(L, a, imm_fits((s32)k) ? mk_imm((s32)k) : l_k32(L, k));
}

static opnd gpr_rd(lctx& L, u32 r)
{
	return l_rd(L, s_gpr(r));
}

//rA0 : r0 reads as 0
static opnd gpr_rd0(lctx& L, u32 r)
{
	return r ? gpr_rd(L, r) : mk_imm(0);
}

//cr bit n (ppc order) , i1
static opnd crb_rd(lctx& L, u32 n)
{
	return l_emit(L, OP_crbit, T_I1, l_rd(L, s_cr(n >> 2)), mk_imm(n & 3));
}

static void crb_wr(lctx& L, u32 n, opnd v)
{
	u32 s = s_cr(n >> 2);
	l_wr(L, s, l_emit(L, OP_crins, T_CR4, l_rd(L, s), v, mk_imm(n & 3)));
}

//user mode and a supervisor op : interp raises the exception
static bool user(lctx& L)
{
	return (L.f.mtag & MT_PR) != 0;
}

//---- branches ----
#if NGC_AOT
//(calls and returns are nodes , the function goes on after a call)
static INLINE bool l_fn(lctx& L)
{
	return (L.f.b[L.gb].fl & BF_FN) != 0;
}
#endif
//bo bits (cpu_ops_br.h)
#define BO_NOCOND 0x10
#define BO_TRUE 0x08
#define BO_NOCTR 0x04
#define BO_CTRZ 0x02

//the branch condition (decrements ctr when bo says so) : *c the i1 , *sense the value that takes it , false if it is
//always taken
static bool br_cond(lctx& L, u32 bo, u32 bi, opnd* c, bool* sense)
{
	opnd zc = 0, cb = 0;
	if (!(bo & BO_NOCTR))
	{
		opnd n = l_emit(L, OP_add, T_I32, l_rd(L, S_CTR), mk_imm(-1));
		l_wr(L, S_CTR, n);
		zc = l_emit(L, OP_cmpeq, T_I1, n, mk_imm(0));
	}
	if (!(bo & BO_NOCOND))
		cb = crb_rd(L, bi);
#if NGC_AOT
	if (cb && l_fn(L) && lift_fenv && lift_fenv->crb)
		if (const u32 k = lift_fenv->crb(lift_fenv->u, L.gi))
			cb = mk_imm(k - 1);
#endif
	bool wz = (bo & BO_CTRZ) != 0, wc = (bo & BO_TRUE) != 0;
	if (zc && cb)
	{
		*c = l_emit(L, OP_bcond, T_I1, zc, cb, mk_imm((wz ? 1 : 0) | (wc ? 2 : 0)));
		*sense = true;
		return true;
	}
	if (zc)
	{
		*c = zc;
		*sense = wz;
		return true;
	}
	if (cb)
	{
		*c = cb;
		*sense = wc;
		return true;
	}
	return false;
}

//to pc : the in region block b , else leave
static void go(lctx& L, u16 b, u32 pc, u32 kind)
{
	if (b != NIR_NOBLK)
		l_br(L, b);
	else
		l_exit(L, pc, kind);
}

//cbr on c (sense : the value that takes t) , t / f the in region blocks (NIR_NOBLK : an exit block to tpc / fpc)
static void br2(lctx& L, opnd c, bool sense, u16 t, u32 tpc, u32 tk, u16 f, u32 fpc, u32 fk)
{
	u16 te = t != NIR_NOBLK ? t : l_newblk(L, BF_EXIT);
	u16 fe = f != NIR_NOBLK ? f : l_newblk(L, BF_EXIT);
	if (sense)
		l_cbr(L, c, te, fe);
	else
		l_cbr(L, c, fe, te);
	if (t == NIR_NOBLK)
	{
		l_at(L, te);
		l_exit(L, tpc, tk);
	}
	if (f == NIR_NOBLK)
	{
		l_at(L, fe);
		l_exit(L, fpc, fk);
	}
}

//an idle loop's back edge (BF_IDLE) : to C (EK_IDLE) , the region former left it out of the region
static INLINE u32 l_tk(lctx& L, u32 t, u32 kind)
{
	return (L.f.b[L.gb].fl & BF_IDLE) && t == L.f.b[L.gb].gpc ? (u32)EK_IDLE : kind;
}

#if NGC_AOT
//---- whole functions ----
//the effect record of this site , false if the environment has none
static bool fn_eff(lctx& L, u32 kind, u32 target, u16* id)
{
	*id = nir_eff(L.f);
	ir_eff& e = L.f.eff[*id];
	bool ok = lift_fenv && lift_fenv->eff(lift_fenv->u, kind, L.gpc, target, &e);
	if (kind == LE_RET)
	{
		e.out = ss_none();
		e.fl = (e.fl & ~EF_NORET) | EF_RET;
	}
	return ok;
}
//lr : where to (0 : the lr now)
static void fn_ret(lctx& L, opnd lr = 0)
{
	u16 e;
	const bool is = fn_eff(L, LE_RET, 0, &e);
	if (!lr)
		lr = l_rd(L, S_LR);
	u32 k;
	//(an lr this function made up isn't the caller's , nor one the environment says nothing of)
	opnd t = lift_fenv && lift_fenv->lr_paired && is && !kv(L, lr, &k) ? 0 : l_emit(L, OP_brtgt, T_I32, lr);
	l_emit(L, OP_ret, T_NONE, t, mk_ext(e));
}
//the call (tv : its target when that isn't known) , then ret (a tail call) or on to block fb
static void fn_call(lctx& L, u32 kind, u32 target, opnd tv, u16 fb)
{
	u16 e, own = NIR_NOBLK;
	if (!tv && lift_fenv && lift_fenv->hle && lift_fenv->hle(lift_fenv->u, L, &own))
	{
		if (kind == LE_TAIL)
			fn_ret(L);
		else
			go(L, fb, L.gpc + 4, EK_FIXED);
		if (own == NIR_NOBLK)
			return;
		l_at(L, own);
	}
	fn_eff(L, kind, target, &e);
	const bool tail = kind == LE_TAIL || kind == LE_ITAIL;
	//(a tail call comes back to the lr it was made w/ , what the callee leaves there is nobody's)
	const opnd lr = tail ? l_rd(L, S_LR) : 0;
	l_sync(L);
	if (tv)
		l_emit(L, OP_call_ind, T_NONE, tv, mk_ext(e));
	else
		l_emit(L, OP_call, T_NONE, mk_ext(e), 0, 0, target);
	const ir_eff& x = L.f.eff[e];
	if (x.fl & EF_UNK)
		l_forget(L);
	else
		ssa_forget_set(L, x.out);
	if (tail && !(x.fl & EF_NORET))
		fn_ret(L, lr);
	else if (fb != NIR_NOBLK && !(x.fl & EF_NORET))
		l_br(L, fb);
	else
		l_exit(L, L.gpc + 4, EK_FIXED);
}
//b / bc
static bool fn_br(lctx& L, bool cond, u32 t)
{
	const bool lk = L.op & 1;
	const u32 fpc = L.gpc + 4;
	const u16 tb = lk && !(L.f.b[L.gb].fl & BF_INL) ? (u16)NIR_NOBLK : l_taken_blk(L), fb = l_fall_blk(L);
	if (lk)
		l_wr(L, S_LR, l_k32(L, fpc));
	//(bl to the next insn : how code finds out where it is , no call)
	if (lk && t == fpc)
	{
		opnd c;
		bool sense;
		if (cond)
			br_cond(L, I_D(L.op), I_A(L.op), &c, &sense);
		go(L, fb, fpc, EK_FIXED);
		return true;
	}
	opnd c = 0;
	bool sense = true;
	if (cond && br_cond(L, I_D(L.op), I_A(L.op), &c, &sense))
	{
		u16 te = tb != NIR_NOBLK ? tb : l_newblk(L, 0), fe = fb != NIR_NOBLK ? fb : l_newblk(L, BF_EXIT);
		l_cbr(L, c, sense ? te : fe, sense ? fe : te);
		if (fb == NIR_NOBLK)
		{
			l_at(L, fe);
			l_exit(L, fpc, EK_COND);
		}
		if (tb != NIR_NOBLK)
			return true;
		l_at(L, te);
	}
	if (tb != NIR_NOBLK)
		l_br(L, tb);
	else
		fn_call(L, lk ? LE_CALL : LE_TAIL, t, 0, fb);
	return true;
}
//bclr / bcctr (ts : lr , ctr) . the taken block of a bctr : its jump table (BF_SW)
static void fn_bind(lctx& L, u32 ts, u32 bo, u32 bi, bool lk)
{
	const u32 fpc = L.gpc + 4;
	const u16 tb = lk ? (u16)NIR_NOBLK : l_taken_blk(L), fb = l_fall_blk(L);
	opnd c;
	bool sense;
	if (br_cond(L, bo, bi, &c, &sense))
	{
		u16 te = tb != NIR_NOBLK ? tb : l_newblk(L, 0), fe = fb != NIR_NOBLK && !lk ? fb : l_newblk(L, 0);
		l_cbr(L, c, sense ? te : fe, sense ? fe : te);
		if (fe != fb)
		{
			//(lk writes lr on both ways)
			l_at(L, fe);
			if (lk)
				l_wr(L, S_LR, l_k32(L, fpc));
			go(L, fb, fpc, EK_COND);
		}
		if (tb != NIR_NOBLK)
			return;
		l_at(L, te);
	}
	if (tb != NIR_NOBLK)
	{
		l_br(L, tb);
		return;
	}
	if (!lk && ts == S_LR)
	{
		fn_ret(L);
		return;
	}
	opnd tv = l_emit(L, OP_brtgt, T_I32, l_rd(L, ts));
	if (lk)
		l_wr(L, S_LR, l_k32(L, fpc));
	else
	{
		ir_eff e;
		memset(&e, 0, sizeof(e));
		if (!lift_fenv || !lift_fenv->eff(lift_fenv->u, LE_ITAIL, L.gpc, 0, &e))
		{
			l_exit_ind(L, tv, EK_IND);
			return;
		}
	}
	fn_call(L, lk ? LE_IND : LE_ITAIL, 0, tv, fb);
}
#endif

//b ba bl bla
static bool l_bx(lctx& L)
{
	bool lk = L.op & 1;
	u32 t = (((L.op >> 1) & 1) ? 0 : L.gpc) + (u32)((s32)(L.op << 6) >> 6 & ~3);
#if NGC_AOT
	if (l_fn(L))
		return fn_br(L, false, t);
#endif
	if (lk)
		l_wr(L, S_LR, l_k32(L, L.gpc + 4));
	go(L, l_taken_blk(L), t, lk ? EK_CALL : l_tk(L, t, EK_FIXED));
	return true;
}

//bc , in region targets when the region former took them (not w/ lk)
static bool l_bcx(lctx& L)
{
	u32 bo = I_D(L.op), bi = I_A(L.op);
	bool lk = L.op & 1;
	u32 t = (((L.op >> 1) & 1) ? 0 : L.gpc) + (u32)(I_SI(L.op) & ~3);
	u32 fpc = L.gpc + 4;
#if NGC_AOT
	if (l_fn(L))
		return fn_br(L, true, t);
#endif
	if (lk)
		l_wr(L, S_LR, l_k32(L, fpc));
	u16 tb = lk ? (u16)NIR_NOBLK : l_taken_blk(L);
	u16 fb = lk ? (u16)NIR_NOBLK : l_fall_blk(L);
	opnd c;
	bool sense;
	if (!br_cond(L, bo, bi, &c, &sense))
		go(L, tb, t, lk ? EK_CALL : l_tk(L, t, EK_FIXED));
	else if (t == fpc)
		go(L, fb, fpc, EK_FIXED);
	else
		br2(L, c, sense, tb, t, lk ? EK_CALL : l_tk(L, t, EK_COND), fb, fpc, EK_COND);
	return true;
}

//bclr / bcctr : the target is the old lr / ctr , lk writes lr on both paths . the region former may have taken a blr's
//return (of a call it followed) and its fall through
static void l_bind(lctx& L, u32 ts, u32 bo, u32 bi, bool lk, u32 kind)
{
	u32 fpc = L.gpc + 4;
#if NGC_AOT
	if (l_fn(L))
	{
		fn_bind(L, ts, bo, bi, lk);
		return;
	}
#endif
	opnd c;
	bool sense;
	bool cond = br_cond(L, bo, bi, &c, &sense);
	u16 te = NIR_NOBLK, fe = NIR_NOBLK;
	u16 rt = lk ? (u16)NIR_NOBLK : l_taken_blk(L), rf = lk ? (u16)NIR_NOBLK : l_fall_blk(L);
	if (cond)
	{
		te = rt != NIR_NOBLK ? rt : l_newblk(L, BF_EXIT);
		fe = rf != NIR_NOBLK ? rf : l_newblk(L, BF_EXIT);
		if (sense)
			l_cbr(L, c, te, fe);
		else
			l_cbr(L, c, fe, te);
		if (rt == NIR_NOBLK)
			l_at(L, te);
	}
	else if (rt != NIR_NOBLK)
		l_br(L, rt);
	if (rt == NIR_NOBLK)
	{
		opnd tv = l_emit(L, OP_brtgt, T_I32, l_rd(L, ts));
		if (lk)
			l_wr(L, S_LR, l_k32(L, fpc));
		l_exit_ind(L, tv, kind);
	}
	if (cond && rf == NIR_NOBLK)
	{
		l_at(L, fe);
		if (lk)
			l_wr(L, S_LR, l_k32(L, fpc));
		l_exit(L, fpc, EK_COND);
	}
}

static bool l_bclrx(lctx& L)
{
	bool lk = L.op & 1;
	l_bind(L, S_LR, I_D(L.op), I_A(L.op), lk, lk ? EK_INDCALL : EK_RET);
	return true;
}

static bool l_bcctrx(lctx& L)
{
	u32 bo = I_D(L.op);
	//the ctr decrement form is invalid (interp raises)
	if (!(bo & BO_NOCTR))
		return false;
	bool lk = L.op & 1;
	l_bind(L, S_CTR, bo, I_A(L.op), lk, lk ? EK_INDCALL : EK_IND);
	return true;
}

//---- cr ----
//truth tables , bit (a<<1 | b)
static u8 cr_tt(u32 gop)
{
	switch (gop)
	{
	case gisa::GOP_crand:
		return 0x8;
	case gisa::GOP_cror:
		return 0xE;
	case gisa::GOP_crxor:
		return 0x6;
	case gisa::GOP_crnand:
		return 0x7;
	case gisa::GOP_crnor:
		return 0x1;
	case gisa::GOP_creqv:
		return 0x9;
	case gisa::GOP_crandc:
		return 0x4;
	case gisa::GOP_crorc:
		return 0xD;
	}
	return 0;
}

static bool l_crop(lctx& L)
{
	//of one bit : crclr , crset , crmove
	u32 tt = cr_tt(L.gop);
	if (I_A(L.op) == I_B(L.op))
	{
		bool v0 = tt & 1, v1 = (tt & 8) != 0;
		if (v0 == v1 || v1)
		{
			crb_wr(L, I_D(L.op), v0 == v1 ? mk_imm(v1) : crb_rd(L, I_A(L.op)));
			return true;
		}
	}
	opnd a = crb_rd(L, I_A(L.op)), b = crb_rd(L, I_B(L.op));
	crb_wr(L, I_D(L.op), l_emit(L, OP_crlog, T_I1, a, b, mk_imm(cr_tt(L.gop))));
	return true;
}

static bool l_mcrf(lctx& L)
{
	l_wr(L, s_cr(I_D(L.op) >> 2), l_rd(L, s_cr(I_A(L.op) >> 2)));
	return true;
}

static bool l_mfcr(lctx& L)
{
	opnd v = mk_imm(0);
	for (u32 i = 0; i < 8; i++)
		v = l_emit(L, OP_crcat, T_I32, v, l_rd(L, s_cr(i)));
	l_wr(L, s_gpr(I_D(L.op)), v);
	return true;
}

static bool l_mtcrf(lctx& L)
{
	u32 crm = (L.op >> 12) & 0xFF;
	opnd v = gpr_rd(L, I_D(L.op));
	for (u32 i = 0; i < 8; i++)
		if (crm & (0x80 >> i))
			l_wr(L, s_cr(i), l_emit(L, OP_crfld, T_CR4, v, mk_imm(28 - i * 4)));
	return true;
}

//cr[D] = so ov ca 0 , xer[so ov ca] = 0
static bool l_mcrxr(lctx& L)
{
	opnd f = l_emit(L, OP_crins, T_CR4, mk_imm(0), l_rd(L, S_SO), mk_imm(0));
	f = l_emit(L, OP_crins, T_CR4, f, l_rd(L, S_OV), mk_imm(1));
	f = l_emit(L, OP_crins, T_CR4, f, l_rd(L, S_CA), mk_imm(2));
	l_wr(L, s_cr(I_D(L.op) >> 2), f);
	l_wr(L, S_SO, mk_imm(0));
	l_wr(L, S_OV, mk_imm(0));
	l_wr(L, S_CA, mk_imm(0));
	return true;
}

//---- spr , msr , time ----
static bool l_mfmsr(lctx& L)
{
	if (user(L))
		return false;
	l_wr(L, s_gpr(I_D(L.op)), l_rd(L, S_MSR));
	return true;
}

//no side effects , plain storage (cpu_ops_br.cpp's lists) ; lr ctr xer gqr are slots , the rest goes to interp
static bool spr_plain(u32 n, bool wr)
{
	if (n >= SPR_IBAT0U && n < SPR_DBAT0U + 8)
		return true;
	switch (n)
	{
	case SPR_DSISR:
	case SPR_DAR:
	case SPR_SDR1:
	case SPR_SRR0:
	case SPR_SRR1:
	case SPR_SPRG0:
	case SPR_SPRG1:
	case SPR_SPRG2:
	case SPR_SPRG3:
	case SPR_EAR:
	case SPR_DMAU:
	case SPR_MMCR0:
	case SPR_PMC1:
	case SPR_PMC2:
	case SPR_SIA:
	case SPR_MMCR1:
	case SPR_PMC3:
	case SPR_PMC4:
	case SPR_IABR:
	case SPR_DABR:
	case SPR_L2CR:
	case SPR_ICTC:
	case SPR_THRM3:
		return true;
	//read only views / reads
	case SPR_PVR:
	case SPR_DMAL:
	case SPR_HID0:
	case SPR_HID1:
		return !wr;
	}
	return false;
}

static bool l_mfspr(lctx& L)
{
	u32 n = gisa::spr_num(L.op), rd = s_gpr(I_D(L.op));
	if ((n & 0x10) && user(L))
		return false;
	opnd v;
	if (n == SPR_LR)
		v = l_rd(L, S_LR);
	else if (n == SPR_CTR)
		v = l_rd(L, S_CTR);
	else if (n == SPR_XER)
	{
		//(statements : an argument list's order is the compiler's)
		const opnd ca = l_rd(L, S_CA), ov = l_rd(L, S_OV), so = l_rd(L, S_SO);
		v = l_emit(L, OP_xer_get, T_I32, so, ov, ca);
		v = l_emit(L, OP_xer_bc, T_I32, v, l_rd(L, S_XERBC));
	}
	else if (n >= SPR_GQR0 && n < SPR_GQR0 + 8)
		v = l_rd(L, S_GQR + n - SPR_GQR0);
	else if (n == SPR_DEC)
		v = l_emit(L, OP_rdtime, T_I32, mk_imm(2));
	else if (n == SPR_TBRL || n == SPR_TBRU)
		v = l_emit(L, OP_rdtime, T_I32, mk_imm(n - SPR_TBRL));
	else if (n >= SPR_UMMCR0 && n <= SPR_UPMC4)
		v = l_emit(L, OP_ldspr, T_I32, 0, 0, 0, n + (SPR_MMCR0 - SPR_UMMCR0));
	else if (spr_plain(n, false))
		v = l_emit(L, OP_ldspr, T_I32, 0, 0, 0, n);
	else
		return false;
	l_wr(L, rd, v);
	return true;
}

static bool l_mftb(lctx& L)
{
	u32 n = gisa::spr_num(L.op);
	if (n != SPR_TBRL && n != SPR_TBRU)
		return false;
	l_wr(L, s_gpr(I_D(L.op)), l_emit(L, OP_rdtime, T_I32, mk_imm(n - SPR_TBRL)));
	return true;
}

//block ending numbers (hid0 hid2 gqr wpar dmal dec tb) and the ones w/ side effects go to interp
static bool l_mtspr(lctx& L)
{
	u32 n = gisa::spr_num(L.op);
	if (gisa::mtspr_ends(n) || ((n & 0x10) && user(L)))
		return false;
	opnd v = gpr_rd(L, I_D(L.op));
	if (n == SPR_LR)
		l_wr(L, S_LR, v);
	else if (n == SPR_CTR)
		l_wr(L, S_CTR, v);
	else if (n == SPR_XER)
	{
		l_wr(L, S_SO, l_emit(L, OP_xbit, T_I1, v, mk_imm(31)));
		l_wr(L, S_OV, l_emit(L, OP_xbit, T_I1, v, mk_imm(30)));
		l_wr(L, S_CA, l_emit(L, OP_xbit, T_I1, v, mk_imm(29)));
		l_wr(L, S_XERBC, l_emit(L, OP_xer_bcw, T_I8, v));
	}
	else if (n == SPR_PVR || n == SPR_HID1)
		;//dropped
	else if (spr_plain(n, true))
		l_emit(L, OP_stspr, T_NONE, v, 0, 0, n);
	else
		return false;
	return true;
}

//---- system , cache ----
//nothing to do (isync ends the block , the core closes it)
static bool l_nop(lctx& L)
{
	return true;
}

//supervisor no-ops (dcbi tlbie tlbsync)
static bool l_snop(lctx& L)
{
	return !user(L);
}

//dcbst dcbf sync , dcbi : no-ops but w/ two views of guest ram (gmem.h , the host's cache maintenance the guest
//drives) , the interpreter's then (the same code as before w/o)
static bool l_cm(lctx& L)
{
	return !jit_board && !gmem_cm_fn;
}

static bool l_cms(lctx& L)
{
	return !jit_board && !gmem_cm_fn && !user(L);
}

//---- load / store ----
//slot mode : a slot use reads the slot when its node runs , the insn may write that gpr before a later use
static opnd pin(lctx& L, opnd v)
{
	return okind(v) == K_SLOT ? l_emit(L, OP_copy, T_I32, v) : v;
}

//the ea of a d / x form , upd : rA (not rA0)
static opnd ea_of(lctx& L, bool upd, bool x)
{
	u32 a = I_A(L.op);
	opnd b = upd ? gpr_rd(L, a) : gpr_rd0(L, a);
	return pin(L, l_ea(L, x ? add32(L, b, gpr_rd(L, I_B(L.op))) : add_k(L, b, (u32)I_SI(L.op))));
}

static u32 sz_ix(u32 n)
{
	return n == 1 ? 0 : n == 2 ? 1
	                           : 2;
}
static const u16 op_ld[3] = { OP_ld8, OP_ld16, OP_ld32 };
static const u16 op_st[3] = { OP_st8, OP_st16, OP_st32 };
static const u16 op_mr[3] = { OP_mmio_r8, OP_mmio_r16, OP_mmio_r32 };
static const u16 op_mw[3] = { OP_mmio_w8, OP_mmio_w16, OP_mmio_w32 };
static const u16 op_gp[3] = { OP_gp_w8, OP_gp_w16, OP_gp_w32 };

//int loads / stores , d / x , update , sign extended , byte reversed
static bool l_ldst(lctx& L)
{
	const gisa::op_desc& o = gisa::desc(L.gop);
	u32 m = o.mem, n = m & gisa::MF_SIZE, ix = sz_ix(n);
	bool upd = (m & gisa::MF_UPD) != 0;
	opnd ea = ea_of(L, upd, (m & gisa::MF_X) != 0);
	u32 k;
	//a constant ea outside ram : the slow path / the gather pipe straight away
	bool slow = kv(L, ea, &k) && mem_ram_pa(k, n) == 0xFFFFFFFF && !(m & (gisa::MF_SX | gisa::MF_BR));
	u32 rd = s_gpr(I_D(L.op));
	if (o.flags & gisa::F_LOAD)
	{
		u16 op = op_ld[ix];
		if (m & gisa::MF_SX)
			op = OP_ld16s;
		else if (m & gisa::MF_BR)
			op = n == 2 ? OP_ld16br : OP_ld32br;
		opnd v = slow ? l_emit(L, op_mr[ix], T_I32, 0, 0, 0, k) : l_emit(L, op, T_I32, ea);
		//rA = rD (invalid) : rA wins , as the interpreter
		l_wr(L, rd, v);
	}
	else
	{
		opnd v = l_rd(L, rd);
		if (slow)
			l_emit(L, gp_hit(k) ? op_gp[ix] : op_mw[ix], T_NONE, v, 0, 0, k);
		else
		{
			u16 op = op_st[ix];
			if (m & gisa::MF_BR)
				op = n == 2 ? OP_st16br : OP_st32br;
			l_emit(L, op, T_NONE, ea, v);
		}
	}
	if (upd)
		l_wr(L, s_gpr(I_A(L.op)), ea);
	return true;
}

//lmw / stmw , word aligned or an alignment exception
static bool l_lmstmw(lctx& L)
{
	opnd ea = ea_of(L, false, false);
	u32 k;
	//(--fp fast : no alignment exceptions , ldr / str take any address)
	if (!jit_fp_fast && (!kv(L, ea, &k) || (k & 3)))
	{
		l_sync(L);
		l_emit(L, OP_al4, T_NONE, ea, 0, 0, L.op);
	}
	bool ld = L.gop == gisa::GOP_lmw;
	u32 no = 0;
#if NGC_AOT
	if ((L.f.props & P_FN) && lift_fenv && lift_fenv->skip)
		no = lift_fenv->skip(lift_fenv->u, L.gpc);
#endif
	for (u32 r = I_D(L.op), i = 0; r < 32; r++, i += 4)
	{
		if ((no >> r) & 1)
			continue;
		opnd a = add_k(L, ea, i);
		if (ld)
			l_wr(L, s_gpr(r), l_emit(L, OP_ld32, T_I32, a));
		else
			l_emit(L, OP_st32, T_NONE, a, gpr_rd(L, r));
	}
	return true;
}

//lswi / stswi , nb bytes (0 : 32) from rD up , wrapping to r0 , high byte first , the last reg 0 padded
static bool l_lstswi(lctx& L)
{
	u32 nb = I_B(L.op);
	if (!nb)
		nb = 32;
	opnd ea = pin(L, gpr_rd0(L, I_A(L.op)));
	bool ld = L.gop == gisa::GOP_lswi;
	u32 r = (I_D(L.op) - 1) & 31, sh = 0;
	opnd v = 0;
	for (u32 i = 0; i < nb; i++)
	{
		if (sh == 0)
		{
			if (ld && i)
				l_wr(L, s_gpr(r), v);
			r = (r + 1) & 31;
			v = ld ? mk_imm(0) : gpr_rd(L, r);
		}
		opnd a = add_k(L, ea, i);
		if (ld)
			v = l_emit(L, OP_str_ins, T_I32, v, l_emit(L, OP_ld8, T_I32, a), mk_imm(24 - sh));
		else
			l_emit(L, OP_st8, T_NONE, a, l_emit(L, OP_str_ext, T_I32, v, mk_imm(24 - sh)));
		sh = (sh + 8) & 31;
	}
	if (ld)
		l_wr(L, s_gpr(r), v);
	return true;
}

static bool l_lwarx(lctx& L)
{
	opnd ea = ea_of(L, false, true);
	l_sync(L);
	l_wr(L, s_gpr(I_D(L.op)), l_emit(L, OP_lwarx, T_I32, ea, 0, 0, L.op));
	return true;
}

//cr0 = 0 0 stored so
static bool l_stwcx(lctx& L)
{
	opnd ea = ea_of(L, false, true);
	opnd v = gpr_rd(L, I_D(L.op));
	l_sync(L);
	opnd ok = l_emit(L, OP_stwcx, T_I1, ea, v, 0, L.op);
	opnd f = l_emit(L, OP_crins, T_CR4, mk_imm(0), ok, mk_imm(2));
	l_wr(L, s_cr(0), l_emit(L, OP_crins, T_CR4, f, l_rd(L, S_SO), mk_imm(3)));
	return true;
}

static bool l_dcbz(lctx& L)
{
	opnd ea = ea_of(L, false, true);
	l_sync(L);
	l_emit(L, OP_dcbz, T_NONE, ea, 0, 0, L.op);
	return true;
}

//dcbst , dcbf : nothing to do . --fp fast's icfi looks at what was written back only (rt_icfi) : an icbi
static bool l_icbi(lctx& L);
static bool l_dcst(lctx& L)
{
	if (jit_board || gmem_cm_fn)
		return false;
	return jit_board || rt_icfi_lazy() ? l_icbi(L) : l_nop(L);
}

static bool l_icbi(lctx& L)
{
	l_emit(L, OP_icbi, T_NONE, ea_of(L, false, true));
	return true;
}

//the plain int loads / stores (no fp , string , multiple , reservation , external control , cache line)
static bool plain_ls(u32 g)
{
	const gisa::op_desc& o = gisa::desc(g);
	if (!(o.flags & (gisa::F_LOAD | gisa::F_STORE)) || (o.flags & (gisa::F_FPU | gisa::F_PS | gisa::F_CACHE)))
		return false;
	if (o.mem & ~(gisa::MF_SIZE | gisa::MF_SX | gisa::MF_BR | gisa::MF_UPD | gisa::MF_X))
		return false;
	u32 n = o.mem & gisa::MF_SIZE;
	return n == 1 || n == 2 || n == 4;
}

void lift_brls_reg(lift_tab& t)
{
	t.f[gisa::GOP_bx] = l_bx;
	t.f[gisa::GOP_bcx] = l_bcx;
	t.f[gisa::GOP_bclrx] = l_bclrx;
	t.f[gisa::GOP_bcctrx] = l_bcctrx;
	static const u16 crops[] = { gisa::GOP_crand, gisa::GOP_cror, gisa::GOP_crxor, gisa::GOP_crnand, gisa::GOP_crnor, gisa::GOP_creqv, gisa::GOP_crandc, gisa::GOP_crorc };
	for (u32 i = 0; i < sizeof(crops) / sizeof(crops[0]); i++)
		t.f[crops[i]] = l_crop;
	t.f[gisa::GOP_mcrf] = l_mcrf;
	t.f[gisa::GOP_mfcr] = l_mfcr;
	t.f[gisa::GOP_mtcrf] = l_mtcrf;
	t.f[gisa::GOP_mcrxr] = l_mcrxr;
	t.f[gisa::GOP_mfmsr] = l_mfmsr;
	t.f[gisa::GOP_mfspr] = l_mfspr;
	t.f[gisa::GOP_mftb] = l_mftb;
	t.f[gisa::GOP_mtspr] = l_mtspr;
	//sc rfi mtmsr mtsr* mfsr* eciwx ecowx lswx stswx dcbz_l : interp
	t.f[gisa::GOP_isync] = l_nop;
	t.f[gisa::GOP_sync] = l_cm;
	t.f[gisa::GOP_eieio] = l_nop;
	t.f[gisa::GOP_dcbst] = l_dcst;
	t.f[gisa::GOP_dcbf] = l_dcst;
	t.f[gisa::GOP_dcbt] = l_nop;
	t.f[gisa::GOP_dcbtst] = l_nop;
	t.f[gisa::GOP_dcbi] = l_cms;
	t.f[gisa::GOP_tlbie] = l_snop;
	t.f[gisa::GOP_tlbsync] = l_snop;
	t.f[gisa::GOP_icbi] = l_icbi;
	t.f[gisa::GOP_dcbz] = l_dcbz;
	for (u32 g = 0; g < gisa::GOP_COUNT; g++)
		if (plain_ls(g))
			t.f[g] = l_ldst;
	t.f[gisa::GOP_lmw] = l_lmstmw;
	t.f[gisa::GOP_stmw] = l_lmstmw;
	t.f[gisa::GOP_lswi] = l_lstswi;
	t.f[gisa::GOP_stswi] = l_lstswi;
	t.f[gisa::GOP_lwarx] = l_lwarx;
	t.f[gisa::GOP_stwcx_dot] = l_stwcx;
}
