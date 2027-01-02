//what the rows do , for the checker of finished code (aot_a32_chk.h) : said from the op tables (ops_a32*.def) , in the order their
//code asks and stores in . a rule sees operands and says results ; that the code has them in the right places is x_row's caller's
#include "aot_a32_chk.h"
#include "aot_late.h"
#include "aot_opt.h"
#include "aot_run.h"
#include "gc/gc_context.h"
#include "gc/gekko/bits.h"
#include "gc/gekko/gisa.h"
#include "gc/gx/gx_note.h"
#include "gc/jit/a32.h"
#include "gc/jit/a32_sel.h"
#include "gc/jit/rt.h"
#include "gc/mem/gmem.h"
#include <algorithm>
#include <string.h>

enum : u8//conditions
{
	EQ,
	NE,
	CS,
	CC,
	MI,
	PL,
	VS,
	VC,
	HI,
	LS,
	GE,
	LT,
	GT,
	LE,
	AL
};
static struct
{
	const nfn* f;
	u32 id;
} G;
static u32 A(u32 k)
{
	return x_opnd(*G.f, G.id, k);
}
static bool has(u32 k)
{
	return G.f->n[G.id].a[k] != 0;
}
static bool isk(u32 k)
{
	const u32 q = okind(G.f->n[G.id].a[k]);
	return q == K_IMM || q == K_POOL;
}
static u32 imm(u32 k)
{
	const opnd o = G.f->n[G.id].a[k];
	return okind(o) == K_POOL ? (u32)G.f->pool[pool_idx(o)] : (u32)imm_val(o);
}
static u32 cls(u32 k)
{
	const opnd o = G.f->n[G.id].a[k];
	return hr_cls(G.f->hreg[val_id(o)][val_res(o)]);
}
static u32 gi()
{
	return G.f->gidx[G.id];
}
static u32 gpc()
{
	return gi() < G.f->ng ? G.f->g[gi()].gpc : 0;
}
static u32 shk(u32 a, u32 t, u32 k)
{
	return xshk(t, a, k);
}
static u32 ctx(s32 host)//a context offset (CTX_OFS)
{
	return x_ctx(a32_cofs(host));
}
#define FILL ctx(CTX_OFS(gp_fill))
#define LIM ctx(CTX_OFS(gp_lim))
//---- flags ----
static xflags nz(u32 r)
{
	return xflags{ { xn(r), xz(r), X_junk, X_junk } };
}
static xflags sum(u32 a, u32 b, u32 c)
{
	const u32 r = xadd(xadd(a, b), c);
	return xflags{ { xn(r), xz(r), xcy(a, b, c), xov(a, b, c) } };
}
static bool ne(u32 a, u32 b)
{
	return x_if(x_sub(a, b), NE);
}
static u32 pick(const xflags& f, u32 cc, u32 a, u32 b)
{
	return xsel(x_cc(f.v, cc), a, b);
}
//.. of a compare of floats
static xflags fcmp(u32 a, u32 b, bool d)
{
	const u32 x = xmk(X_FP, d ? XF_CMPD : XF_CMP, a, b, 4);
	xflags f;
	for (u32 k = 0; k < 4; k++)
		f.v[k] = xmk(X_FP, XF_FLAG, x, 0, k);
	return f;
}
static xflags fcmpz(u32 a, bool d)
{
	return fcmp(a, d ? xd(0) : xk(0), d);
}

//---- floats ----
static u32 d3(u32 op, u32 a, u32 b)
{
	return xfp(XF_V3D + op, a, b);
}
static u32 s3(u32 op, u32 a, u32 b, u32 c = 0)
{
	return xfp(XF_V3 + op, a, b, c);
}
static u32 dabs(u32 a)
{
	return xpr(xlo(a), xand(xhi(a), xk(0x7FFFFFFF)));
}
static u32 dneg(u32 a)
{
	return xpr(xlo(a), xeor(xhi(a), xk(0x80000000)));
}
static u32 sabs(u32 a)
{
	return xand(a, xk(0x7FFFFFFF));
}
static u32 sneg(u32 a)
{
	return xeor(a, xk(0x80000000));
}
static u32 rnd(u32 d)
{
	return xfp(XF_DS, xfp(XF_SD, d));
}
static u32 p2d(s32 e)
{
	return xd((u64)(u32)(1023 + e) << 52);
}
static u32 p2s(s32 e)
{
	return xk((u32)(127 + e) << 23);
}
static s32 scale(u32 s)
{
	return (s32)(s << 26) >> 26;
}
//an f32 operand : its own register , or a half of a pair's (aux says which)
static u32 S(u32 k)
{
	const u32 v = A(k);
	return isk(k) || cls(k) != A32C_P ? v : (G.f->aux[G.id] >> (8 + k)) & 1 ? xlo(v)
	                                                                        : xhi(v);
}
static u32 pr(u32 ps0, u32 ps1)
{
	return xpr(ps1, ps0);
}
static u32 iff(u32 m, u32 a, u32 b)//by bits
{
	return xor_(xand(m, a), xand(xnot(m), b));
}

//---- C ----
static xsite rec(u32 kind)
{
	xsite s = {};
	s.kind = (u8)kind;
	s.ha = HR_NONE;
	s.gpc = gpc();
	s.rem = (s32)jit_rem_at(*G.f, G.id);
	return s;
}
//M op o by the function native code has for it : its operands , its aux behind them
static u32 cfn(u32 op, bool fp)
{
	static const struct
	{
		u16 op, cf;
		bool fp;
	} k[] = {
#define AN_CFN(n, c)
#define AN_CEV(o, c, n, x) { OP_##o, ACF_aotc_##o, false },
#define AN_CFP(o, c) { OP_##o, ACF_ev_##o, true },
#define AN_CINT(o)
#include "aot_cfn.def"
#undef AN_CFN
		{ OP_stwcx, ACF_aotc_stwcx, false },
		{ OP_accis, ACF_aotc_accis, false },
		{ OP_iord8, ACF_aotc_iord8, false },
		{ OP_iord16, ACF_aotc_iord16, false },
		{ OP_iord16s, ACF_aotc_iord16s, false },
		{ OP_iord32, ACF_aotc_iord32, false },
		{ OP_iowr8, ACF_aotc_iowr8, false },
		{ OP_iowr16, ACF_aotc_iowr16, false },
		{ OP_iowr32, ACF_aotc_iowr32, false },
	};
	for (const auto& x : k)
		if (x.op == op && x.fp == fp)
			return x.cf;
	x_bad("no C function does this");
	return 0;
}
static s32 cf_aux(u32 op)//what argument its aux is , -1 : it takes none
{
	static const struct
	{
		u16 op;
		s8 at;
	} k[] = {
#define AN_CFN(n, c)
#define AN_CEV(o, c, n, x) { OP_##o, x ? n : -1 },
#define AN_CFP(o, c)
#define AN_CINT(o)
#include "aot_cfn.def"
#undef AN_CFN
	};
	for (const auto& x : k)
		if (x.op == op)
			return x.at;
	return -1;
}
//an fp op by its eval , from and to the row's registers . out of a cold tail
static void evall(u32 mop, u32 aux)
{
	const nfn& f = *G.f;
	xcall c = {};
	c.cf = cfn(mop, true);
	c.fp = true;
	c.a[2] = xk(aux);
	c.n = 3;
	for (u32 k = 0; k < kOps[mop].na && k < 3; k++)
		if (okind(f.n[G.id].a[k]) == K_VAL)
		{
			const u32 h = f.hreg[val_id(f.n[G.id].a[k])][val_res(f.n[G.id].a[k])];
			c.v[k] = x_reg(h);
			c.two[k] = hr_cls(h) == A32C_D || hr_cls(h) == A32C_P;
			c.nv = k + 1;
		}
	x_keep(f, G.id);
	u32 v[4] = { 0, 0, 0, 0 };
	x_c(f, G.id, c, v);
	x_kept();
	for (u32 k = 0; k < kOps[mop].nr; k++)
		if (const u32 h = f.hreg[G.id][k]; h != HR_NONE)
			x_res(k, hr_cls(h) == A32C_D || hr_cls(h) == A32C_P ? xpr(v[2 * k], v[2 * k + 1]) : v[2 * k]);
}
static void evall()//the row's own
{
	const u64 w = G.f->pool[G.f->aux[G.id]];
	evall((u32)(w >> 32), (u32)w);
}
static void burst()
{
	const xsite s = rec(ANS_GPB);
	x_stub(*G.f, G.id, ANT_GPB, &s, XC_ALL);
}
//a T function wants out
static void left()
{
	const xsite s = rec(ANS_INTERP);
	x_stub(*G.f, G.id, ANT_C, &s, XC_LEFT);
}
static void leave(u32 kind, u32 pc, u32 reg = HR_NONE)
{
	if (x_side(*G.f, G.id, kind, pc, reg))
		return;
	xsite s = rec(kind);
	s.gpc = kind == ANS_IND ? 0 : pc;
	s.rem = (s32)jit_rem_after(*G.f, G.id);
	s.ha = (u8)reg;
	x_stub(*G.f, G.id, ANT_C, &s, XC_LEFT);
}
static void look(u32 kind, u32 pc, u32 n, bool extra)
{
	xsite s = rec(kind);
	s.gpc = pc;
	s.n = n;
	s.rem = 0;
	s.extra = extra;
	x_stub(*G.f, G.id, an_stub_of(kind, pc), &s, XC_ALL);
}
//its position operand (the last one there may be) , a record says it too
static void faults(u32 go, const u8* ord = 0)
{
	const nfn& f = *G.f;
	const op_info& o = kOps[f.n[G.id].op];
	const opnd p = f.n[G.id].a[o.na - 1];
	const bool is = p && okind(p) == K_VAL && ((o.ak[o.na - 1] & AK_OPT) || ord);
	x_flt(gpc(), is ? hr_reg(f.hreg[val_id(p)][val_res(p)]) : (u32)HR_NONE, go, ord);
}

//---- integers ----
static u32 modimm(u32 v)
{
	for (u32 r = 0; r < 32; r += 2)
		if (!((v << r | (r ? v >> (32 - r) : 0)) & ~0xFFu))
			return 1;
	return 0;
}
static u32 shifted(u32 k)
{
	const u32 x = G.f->aux[G.id];
	return isk(k) || !x ? A(k) : shk(A(k), x >> 5, x & 31);
}
static bool ints(u32 op)
{
	const nfn& f = *G.f;
	const u32 aux = f.aux[G.id];
	const auto wf = [&](u32 a, u32 b, u32 c) {
		x_flags(sum(a, b, c));
		x_res(0, xadd(xadd(a, b), c));
	};
	switch (op)
	{
	case OP_a32_add:
		x_res(0, xadd(A(0), shifted(1)));
		return true;
	case OP_a32_sub:
		x_res(0, xsub(A(0), shifted(1)));
		return true;
	case OP_a32_rsb:
		x_res(0, xsub(shifted(1), A(0)));
		return true;
	case OP_a32_and:
		x_res(0, xand(A(0), shifted(1)));
		return true;
	case OP_a32_bic:
		x_res(0, xand(A(0), xnot(shifted(1))));
		return true;
	case OP_a32_orr:
		x_res(0, xor_(A(0), shifted(1)));
		return true;
	case OP_a32_eor:
		x_res(0, xeor(A(0), shifted(1)));
		return true;
	case OP_a32_mvn:
		x_res(0, xnot(shifted(0)));
		return true;
	case OP_a32_adds:
		wf(A(0), shifted(1), xk(0));
		return true;
	case OP_a32_adcs:
		wf(A(0), shifted(1), x_get(XL_N + 2));
		return true;
	case OP_a32_sbcs:
		wf(A(0), xnot(shifted(1)), x_get(XL_N + 2));
		return true;
	case OP_a32_rscs:
		wf(shifted(1), xnot(A(0)), x_get(XL_N + 2));
		return true;
	case OP_a32_subs:
	case OP_a32_cmp: {
		const u32 a = A(0), b = shifted(1);
		x_flags(x_sub(a, b));
		if (op == OP_a32_subs)
			x_res(0, xsub(a, b));
		return true;
	}
	case OP_a32_rsbs: {
		const u32 a = shifted(1), b = A(0);
		x_flags(x_sub(a, b));
		x_res(0, xsub(a, b));
		return true;
	}
	case OP_a32_tst:
		x_flags(nz(xand(A(0), shifted(1))));
		return true;
	case OP_a32_lsls:
	case OP_a32_lsrs: {
		const u32 t = op == OP_a32_lsls ? AH_LSL : AH_LSR, r = isk(1) ? shk(A(0), t, imm(1)) : xsh(t, A(0), A(1));
		x_flags(nz(r));
		x_res(0, r);
		return true;
	}
	case OP_a32_lsl:
	case OP_a32_lsr:
	case OP_a32_asr:
	case OP_a32_ror: {
		const u32 t = op == OP_a32_lsl ? AH_LSL : op == OP_a32_lsr   ? AH_LSR
		                                          : op == OP_a32_asr ? AH_ASR
		                                                             : AH_ROR;
		x_res(0, isk(1) ? shk(A(0), t, imm(1)) : xsh(t, A(0), A(1)));
		return true;
	}
	case OP_a32_mul:
	case OP_a32_smull:
	case OP_a32_umull: {
		u32 a = A(0), b = A(1);
		if (a > b)
			std::swap(a, b);
		x_res(0, xmk(X_MUL, 0, a, b));
		if (op != OP_a32_mul)
			x_res(1, xmk(op == OP_a32_umull ? X_MULHU : X_MULHS, 0, a, b));
		return true;
	}
	case OP_a32_clz:
		x_res(0, xmk(X_CLZ, 0, A(0)));
		return true;
	case OP_a32_sxtb:
	case OP_a32_sxth:
		x_res(0, xbf(A(0), 0, op == OP_a32_sxtb ? 8 : 16, true));
		return true;
	case OP_a32_uxtb:
	case OP_a32_uxth:
		x_res(0, xand(A(0), xk(op == OP_a32_uxtb ? 0xFF : 0xFFFF)));
		return true;
	case OP_a32_ubfx:
		x_res(0, xbf(A(0), aux & 31, aux >> 8 & 63, false));
		return true;
	case OP_a32_bfi:
		x_res(0, xbfi(A(0), A(1), aux & 31, aux >> 8 & 63));
		return true;
	case OP_a32_setcc:
	case OP_a32_csel: {
		const xflags fl = x_asked();
		x_res(0, op == OP_a32_setcc ? pick(fl, imm(0), xk(1), xk(0)) : pick(fl, imm(0), A(1), A(2)));
		return true;
	}
	case OP_a32_crf: {
		//(a nibble , lt 8 gt 4 eq 2 , or the context's word)
		const u32 k = imm(0);
		const bool w = k & 2;
		const xflags fl = x_asked();
		u32 lt = k & 1 ? CC : LT, gt = k & 1 ? HI : GT;
		if (k & 4)
			std::swap(lt, gt);
		u32 r = pick(fl, lt, xk(w ? 1 : 8), X_junk);
		r = pick(fl, gt, xk(w ? 0x100 : 4), r);
		x_res(0, pick(fl, EQ, xk(w ? 0x10000 : 2), r));
		return true;
	}
	case OP_a32_crpack:
	case OP_a32_crunpk: {
		const u32 a = A(0), b = xadd(a, shk(a, AH_LSL, 9)), c = xadd(b, shk(b, AH_LSL, 18));
		x_res(0, op == OP_a32_crpack ? shk(c, AH_LSR, 24) : xand(shk(c, AH_LSR, 3), xk(0x01010101)));
		return true;
	}
	case OP_a32_ldm:
		x_res(0, x_load(x_ctx((s32)aux), 4));
		return true;
	case OP_a32_stm:
		x_store(x_ctx((s32)aux), A(0), 4);
		return true;
	}
	return false;
}

//---- memory ----
static u32 host(u32 ea)//guest memory goes down from mem_base , the word at ea is at it
{
	return xsub(X_base, xand(ea, xk(0x7FFFFFFF)));
}
static u32 low(u32 p, s32 d, u32 n)//n bytes at distance d from a word's host pointer
{
	return xadd(p, xk((u32)(4 - (s32)n - d)));
}
struct acc
{
	u16 op;
	u8 n;
	bool ld, sx, hp;
};
static const acc kAcc[] = {
	{ OP_a32_fld8, 1, true, false, false },
	{ OP_a32_fld16, 2, true, false, false },
	{ OP_a32_fld16s, 2, true, true, false },
	{ OP_a32_fld32, 4, true, false, false },
	{ OP_a32_fst8, 1, false, false, false },
	{ OP_a32_fst16, 2, false, false, false },
	{ OP_a32_fst32, 4, false, false, false },
	{ OP_a32_hld8, 1, true, false, true },
	{ OP_a32_hld16, 2, true, false, true },
	{ OP_a32_hld16s, 2, true, true, true },
	{ OP_a32_hld32, 4, true, false, true },
	{ OP_a32_hst8, 1, false, false, true },
	{ OP_a32_hst16, 2, false, false, true },
	{ OP_a32_hst32, 4, false, false, true },
};
//both words of a double or a pair , the second one's (the lower) at p
static u32 ld2(u32 p)
{
	const u32 l = x_load(p, 4);
	return xpr(l, x_load(xadd(p, xk(4)), 4));
}
static void st2(u32 p, u32 v)
{
	x_store(p, xlo(v), 4);
	x_store(xadd(p, xk(4)), xhi(v), 4);
}
static u32 gpp(u32 p, u32 o, u32 n)//the pipe's byte o , p : r11 - gp_fill
{
	return xadd(p, xk((u32)(a32_cofs(CTX_OFS(gp_buf)) + GP_BUF_SIZE - (s32)(o + n))));
}
static void gp_add(u32 n)
{
	const u32 v = xadd(x_load(FILL, 4), xk(n));
	x_store(FILL, v, 4);
	if (x_if(x_sub(v, x_load(LIM, 4)), CS))
		burst();
}
static bool mem(u32 op)
{
	const nfn& f = *G.f;
	const u32 aux = f.aux[G.id];
	const u8* const hr = f.hreg[G.id];
	for (const acc& a : kAcc)
	{
		if (a.op != op)
			continue;
		const u64 w = a.hp ? f.pool[aux] : 0;
		const u32 p = low(a.hp ? A(0) : host(A(0)), a.hp ? hma_d(w) : 0, a.n);
		faults(a.hp ? hma_go(w) : aux >> FMA_GO_SHIFT);
		if (a.ld)
		{
			const u32 v = x_load(p, a.n | (a.sx ? 16u : 0u));
			x_res(0, hr_cls(hr[0]) == A32C_P ? xpr(hma_one(w) ? xk(0x3F800000) : v, v) : v);
		}
		else
		{
			const u32 v = A(1);
			x_store(p, cls(1) != A32C_P ? v : hma_lane(w) ? xlo(v)
			                                              : xhi(v),
			        a.n);
		}
		return true;
	}
	switch (op)
	{
	case OP_a32_hptr:
		x_res(0, isk(0) ? xsub(X_base, xk(imm(0) & 0x1FFFC00)) : host(A(0)));
		return true;
	case OP_a32_hpea:
		x_res(0, xbf(xsub(X_base, A(0)), 0, 31, true));
		return true;
	case OP_a32_ahead: {
		const ah_par w = ah_parts(f.pool[aux]);
		u32 a, s;
		bool neg;
		s32 at;
		x_flt(gpc(), HR_NONE, 0, 0);
		u32 x = x_load(low(A(0), w.d, w.n), w.n | (w.sx ? 16u : 0u));
		if (!ah_mul(w.k, &a, &neg, &s))
			//(what is in there is the rows' : an element's size)
			x = xmk(X_MUL, 0, x < A(2) ? x : A(2), x < A(2) ? A(2) : x);
		else
			x = xshk(AH_LSL, neg ? xsub(xshk(AH_LSL, x, a), x) : a ? xadd(x, xshk(AH_LSL, x, a))
			                                                       : x,
			         s);
		const u32 p = host(xadd(A(1), x));
		for (u32 i = 0; ah_line(w, i, &at); i++)
			x_pld(xadd(p, xk((u32)(3 - at))));
		return true;
	}
	case OP_a32_pld:
		x_pld(xadd(A(0), xk((u32)(3 - imm(1)))));
		return true;
	case OP_a32_hld64:
		faults(hma_go(f.pool[aux]));
		x_res(0, ld2(xadd(A(0), xk((u32)-hma_d(f.pool[aux])))));
		return true;
	case OP_a32_hst64:
		faults(hma_go(f.pool[aux]));
		st2(xadd(A(0), xk((u32)-hma_d(f.pool[aux]))), A(1));
		return true;
	case OP_a32_fmld:
	case OP_a32_fmst:
	case OP_a32_fmld2:
	case OP_a32_fmst2: {
		const bool two = op == OP_a32_fmld2 || op == OP_a32_fmst2;
		//(a constant : ram , a word's)
		const u32 p = isk(0) ? xsub(X_base, xk((imm(0) + (two ? 4 : 0)) & 0x1FFFFFC)) : host(A(0));
		if (!isk(0))
			faults(aux >> FMA_GO_SHIFT);
		if (op == OP_a32_fmld)
		{
			const u32 v = x_load(p, 4);
			x_res(0, hr_cls(hr[0]) == A32C_P ? xpr(aux & FMA_ONE ? xk(0x3F800000) : v, v) : v);
		}
		else if (op == OP_a32_fmst)
			x_store(p, S(1), 4);
		else if (op == OP_a32_fmld2)
			x_res(0, ld2(p));
		else
			st2(p, A(1));
		return true;
	}
	case OP_a32_al4:
	case OP_a32_al4g: {
		const u64 w = op == OP_a32_al4g ? f.pool[aux] : aux;
		if (x_if(nz(xand(A(0), xk(3))), NE))
		{
			const u32 go = op == OP_a32_al4g ? hma_go(w) : 0;
			xcall c = {};
			c.cf = go ? ACF_aotc_al4g : ACF_aotc_al4;
			c.a[0] = A(0);
			c.a[1] = xk((u32)w);
			c.n = 2;
			x_keep(f, G.id);
			if (go)
				x_store(FILL, xadd(x_load(FILL, 4), xk(go)), 4);
			x_c(f, G.id, c, 0);
			x_kept();
			left();
		}
		return true;
	}
	case OP_a32_gst8:
	case OP_a32_gst16:
	case OP_a32_gst32:
	case OP_a32_gpw8:
	case OP_a32_gpw16:
	case OP_a32_gpw32: {
		const bool st = op <= OP_a32_gst32;
		const u32 x = op - (st ? OP_a32_gst8 : OP_a32_gpw8), n = 1u << x;
		static const u16 mop[] = { OP_st8, OP_st16, OP_st32 };
		//(the registers it asks in)
		if (st && ne(xeor(A(0), xk(0xCC000000)), xk(0x8000)))
		{
			xcall c = {};
			c.cf = cfn(mop[x], false);
			c.a[0] = A(0);
			c.a[1] = A(1);
			c.n = 2;
			x_keep(f, G.id);
			x_c(f, G.id, c, 0);
			x_kept();
			return true;
		}
		x_store(gpp(xsub(X_base, x_load(FILL, 4)), 0, n), A(st), n);
		gp_add(n);
		return true;
	}
	//---- the config's access lines ----
	case OP_a32_accis:
	case OP_a32_mld8:
	case OP_a32_mld16:
	case OP_a32_mld16s:
	case OP_a32_mld32:
	case OP_a32_mst8:
	case OP_a32_mst16:
	case OP_a32_mst32: {
		static const u16 mop[] = { OP_accis, OP_ld8, OP_ld16, OP_ld16s, OP_ld32, OP_st8, OP_st16, OP_st32 };
		const u32 x = op - OP_a32_accis, at = xadd(A(0), xk(0x80000000));
		//(cached ram is 0x80000000 + 0 .. RAM_SIZE - 1)
		if (!x ? !ne(A(0), xk(aux)) : !x_if(x_sub(at, xk(RAM_SIZE)), CS))
		{
			if (!x)
				return true;
			const acc& a = kAcc[x - 1];
			const u32 p = low(xsub(X_base, at), 0, a.n);
			faults(0);
			if (a.ld)
				x_res(0, x_load(p, a.n | (a.sx ? 16u : 0u)));
			else
				x_store(p, A(1), a.n);
			return true;
		}
		xcall c = {};
		c.cf = cfn(mop[x], false);
		c.a[0] = A(0);
		c.a[1] = !x ? xk(aux) : kOps[mop[x]].na > 1 ? A(1)
		                                            : 0;
		c.n = 2;
		x_keep(f, G.id);
		u32 v[4] = { 0, 0, 0, 0 };
		x_c(f, G.id, c, v);
		x_kept();
		if (kOps[mop[x]].nr)
			x_res(0, v[0]);
		return true;
	}
	case OP_a32_gpopen:
	case OP_a32_gpos:
		x_res(0, xsub(X_base, x_load(FILL, 4)));
		return true;
	case OP_a32_gpp8:
	case OP_a32_gpp16:
	case OP_a32_gpp32:
	case OP_a32_gppf32: {
		const u32 n = op == OP_a32_gpp8 ? 1 : op == OP_a32_gpp16 ? 2
		                                                         : 4;
		x_store(gpp(A(0), hma_go(f.pool[aux]), n), A(1), n);
		return true;
	}
	case OP_a32_gpclose:
		gp_add(aux);
		return true;
	//---- over loops ----
	case OP_a32_gps8:
	case OP_a32_gps16:
	case OP_a32_gps32: {
		const u32 n = op == OP_a32_gps8 ? 1 : op == OP_a32_gps16 ? 2
		                                                         : 4;
		x_store(gpp(A(0), imm(2), n), A(1), n);
		return true;
	}
	case OP_a32_gpadv:
	case OP_a32_gpchk: {
		const u32 q = xsub(A(0), xk(imm(1)));
		x_res(0, q);
		//(gp_lim <= gp_fill)
		if (op == OP_a32_gpchk && x_if(x_sub(xadd(x_load(LIM, 4), q), X_base), LS))
		{
			x_store(FILL, xsub(X_base, q), 4);
			burst();
			x_res(0, xsub(X_base, x_load(FILL, 4)));
		}
		return true;
	}
	case OP_a32_gpdone:
		x_store(FILL, xsub(X_base, A(0)), 4);
		return true;
	case OP_a32_gpend: {
		const u32 v = xadd(xsub(X_base, A(0)), xk(imm(1)));
		x_store(FILL, v, 4);
		if (x_if(x_sub(v, x_load(LIM, 4)), CS))
			burst();
		return true;
	}
	case OP_a32_ntopen: {
		xcall c = {};
		c.cf = ACF_an_note;
		c.a[0] = A(0);
		c.a[1] = A(1);
		c.a[2] = xk(aux);
		c.a[3] = xk(okind(f.n[G.id].a[2]) == K_POOL ? (u32)f.pool[pool_idx(f.n[G.id].a[2])] : imm(2));
		c.n = 4;
		x_keep(f, G.id);
		x_c(f, G.id, c, 0);
		x_kept();
		return true;
	}
	case OP_a32_ntput: {
		const u32 at = x_load(ctx(CTX_OFS(NT_CTX)), 4);
		const u32 is = x_cc(x_sub(at, xk(0)).v, NE);
		x_store_if(is, at, A(0), 2);
		x_store_if(is, ctx(CTX_OFS(NT_CTX)), xadd(at, xk(2)), 4);
		return true;
	}
	case OP_a32_ntend:
		x_store(ctx(CTX_OFS(NT_CTX)), xk(0), 4);
		return true;
	case OP_a32_gpcp:
	case OP_a32_gpcpw:
	case OP_a32_gpcps: {
		//the words the guest reads one after the other are one below the other on both sides : the last one is lowest
		const u32 n = 2 * gpcp_n(aux);
		u32 v[8];
		u8 ord[4] = { 0, 0, 0, 0 };
		bool in = true;
		for (u32 k = 0; k < n; k++)
		{
			const u32 q = gpcp_ord(f.n[G.id].a[2], k);
			in &= q == k;
			ord[k / 2] |= (u8)(q << (k & 1) * 4);
		}
		if (in)
			memset(ord, 0, sizeof(ord));
		x_flt(gpc(), hr_reg(f.hreg[val_id(f.n[G.id].a[1])][val_res(f.n[G.id].a[1])]), gpcp_pos(f.n[G.id].a[2]), ord);
		for (u32 k = n; k-- > 0;)
			v[k] = x_load(low(A(0), (s32)(s16)aux + 4 * (s32)k, 4), 4);
		for (u32 k = n; k-- > 0;)
			x_store(gpp(A(1), gpcp_pos(f.n[G.id].a[2]) + 4 * k, 4), v[k], 4);
		if (op == OP_a32_gpcpw)
			x_res(0, v[gpcp_w(aux)]);
		if (op == OP_a32_gpcps)
		{
			x_res(0, v[gpcp_w(aux)]);
			x_res(1, v[gpcp_w2(aux)]);
		}
		return true;
	}
	}
	return false;
}

//---- --fp fast ----
static bool fast(u32 op)
{
	const nfn& f = *G.f;
	const u32 aux = f.aux[G.id], x = aux & 0xFF;
	switch (op)
	{
	case OP_a32_ff2: {
		const u32 v = d3(aux & 3, A(0), A(1));
		x_res(0, aux & 4 ? v : rnd(v));
		return true;
	}
	case OP_a32_ff3: {
		u32 v = d3(aux & 1 ? AV_SUB : AV_ADD, d3(AV_MUL, A(0), A(1)), A(2));
		v = aux & 2 ? dneg(v) : v;
		x_res(0, aux & 4 ? v : rnd(v));
		return true;
	}
	case OP_a32_fd3: {
		static const u8 k[4] = { AV_MLA, AV_NMLS, AV_NMLA, AV_MLS };
		if (!jit_fp_loose)
			return false;
		x_res(0, xfp(XF_V3D + k[x & 3], A(0), A(1), A(2)));
		return true;
	}
	case OP_a32_ff1: {
		const u32 v = !aux ? A(0) : d3(AV_DIV, p2d(0), aux == 1 ? A(0) : xfp(XF_SQRTD, A(0)));
		x_res(0, aux == 2 ? v : rnd(v));
		return true;
	}
	case OP_a32_ffsel: {
		const xflags fl = fcmpz(A(0), true);
		x_res(0, xpr(pick(fl, GE, xlo(A(1)), xlo(A(2))), pick(fl, GE, xhi(A(1)), xhi(A(2)))));
		x_flags(fl);
		return true;
	}
	case OP_a32_ffcmp: {
		const xflags fl = fcmp(A(0), A(1), true);
		x_res(0, pick(fl, VS, xk(1), pick(fl, GT, xk(4), pick(fl, MI, xk(8), xk(2)))));
		x_flags(fl);
		return true;
	}
	case OP_a32_ffctiw:
		if (aux & 2)
		{
			x_res(0, xpr(xfp(XF_ID, A(0), xk(0), xk(!(aux & 1))), X_junk));
			return true;
		}
		x_res(0, xpr(xfp(XF_ID, A(0), xk(0), xk(!(aux & 1))), xk(0xFFF80000)));
		return true;
	case OP_a32_fflds:
		x_res(0, xfp(XF_DS, A(0)));
		return true;
	case OP_a32_ffsts:
		x_res(0, xfp(XF_SD, A(0)));
		return true;
	case OP_a32_ffldd:
		x_res(0, xpr(A(1), A(0)));
		return true;
	case OP_a32_ffldq: {
		const s32 s = scale(aux >> 3);
		const u32 v = xfp(XF_DI, A(0));
		x_res(0, s ? d3(AV_MUL, v, p2d(-s)) : v);
		return true;
	}
	case OP_a32_ffstq:
	case OP_a32_fsstq: {
		//in range , of a byte or a half
		const bool d = op == OP_a32_ffstq;
		const s32 s = scale(aux >> (d ? 3 : 16));
		const u32 t = aux & 7, w = t & 1 ? 16 : 8;
		u32 v;
		if (d)
			v = xfp(XF_ID, s ? d3(AV_MUL, p2d(s), A(0)) : A(0), xk(0), xk(0));
		else if (s < 0)
			v = xfp(XF_IS, s3(AV_MUL, p2s(s), S(0)), xk(0), xk(0));
		else
			v = xfp(XF_IS, S(0), xk((u32)s), xk(0));
		v = xmk(X_SAT, w, v, 0, t >= 6);
		x_res(0, t >= 6 ? xand(v, xk((1u << w) - 1)) : v);
		return true;
	}
	//---- f32 ----
	case OP_a32_ffcvs:
		x_res(0, xfp(XF_DS, S(0)));
		return true;
	case OP_a32_ffcvd:
		x_res(0, xfp(XF_SD, A(0)));
		return true;
	case OP_a32_fs2:
		x_res(0, s3(x & 3, S(0), S(1)));
		return true;
	case OP_a32_fs3: {
		static const u8 k[4] = { AV_MLA, AV_NMLS, AV_NMLA, AV_MLS };
		x_res(0, s3(k[x & 3], S(0), S(1), A(2)));
		return true;
	}
	case OP_a32_fs1: {
		const u32 v = S(0);
		x_res(0, x == 3 ? v : x == 0   ? sneg(v)
		                      : x == 1 ? sabs(v)
		                               : sneg(sabs(v)));
		return true;
	}
	case OP_a32_fsrc:
		if (x == 5)
		{
			x_res(0, xfp(XF_SQRT, S(0)));
			return true;
		}
		x_res(0, s3(AV_DIV, xk(0x3F800000), x == 4 ? xfp(XF_SQRT, S(0)) : S(0)));
		return true;
	case OP_a32_fssel: {
		const xflags fl = fcmpz(S(0), false);
		x_res(0, pick(fl, GE, S(1), A(2)));
		x_flags(fl);
		return true;
	}
	case OP_a32_fcc: {
		const bool d = cls(0) == A32C_D;
		x_flags(d ? fcmp(A(0), A(1), true) : fcmp(S(0), S(1), false));
		return true;
	}
	case OP_a32_fcrw: {
		const xflags fl = x_asked();
		const auto bit = [&](u32 n) { return xk(x ? n : n == 8     ? 1u
			                                            : n == 4   ? 0x100u
			                                              : n == 2 ? 0x10000u
			                                                       : 0x1000000u); };
		x_res(0, pick(fl, VS, bit(1), pick(fl, GT, bit(4), pick(fl, MI, bit(8), bit(2)))));
		return true;
	}
	case OP_a32_fsctiw:
		if (x & 2)
		{
			const bool odd = cls(0) == A32C_P ? !(aux >> 8 & 1) : hr_reg(f.hreg[val_id(f.n[G.id].a[0])][val_res(f.n[G.id].a[0])]) & 1;
			x_res(0, xpr((x & 1) && hr_reg(f.hreg[G.id][0]) >= 16 && !odd ? xfp(XF_NIS, S(0), xk(0 | 256)) : xfp(XF_IS, S(0), xk(0), xk(!(x & 1))), X_junk));
		}
		//(neon's : any nan is there)
		else if (x & 1)
			x_res(0, xpr(xfp(XF_NIS, S(0), xk(0 | 256)), xk(~0u)));
		else
			x_res(0, xpr(xfp(XF_IS, S(0), xk(0), xk(1)), xk(0xFFF80000)));
		return true;
	case OP_a32_fsbits:
		x_res(0, S(0));
		return true;
	case OP_a32_fsldq: {
		const u32 t = x & 7;
		const s32 s = scale(aux >> 3);
		u32 v = A(0);
		if (t >= 4)
		{
			v = t < 6 ? v : xbf(v, 0, t == 6 ? 8 : 16, true);
			v = xfp(XF_SI, v, xk(s > 0 ? (u32)s : 0u));
			v = s < 0 ? s3(AV_MUL, v, p2s(-s)) : v;
		}
		x_res(0, v);
		return true;
	}
	//---- pairs ----
	case OP_a32_fp2:
	case OP_a32_fp2x: {
		const u32 a = A(0), b = op == OP_a32_fp2x ? S(1) : A(1), bl = op == OP_a32_fp2x ? b : xlo(b), bh = op == OP_a32_fp2x ? b : xhi(b);
		const u32 k = op == OP_a32_fp2x ? XF_N3 + AN_MUL : x == 3 ? XF_V3 + AV_DIV
		                                                          : XF_N3 + AN_ADD + x;
		//(a sum over each one's lanes : ps0 b's , ps1 a's .. as the row has them)
		if (op == OP_a32_fp2 && x == 4)
			x_res(0, xpr(xfp(XF_N3 + AN_ADD, xlo(b), xhi(b)), xfp(XF_N3 + AN_ADD, xlo(a), xhi(a))));
		else
			x_res(0, xpr(xfp(k, xlo(a), bl), xfp(k, xhi(a), bh)));
		return true;
	}
	case OP_a32_fp3:
	case OP_a32_fp3x: {
		const bool one = op == OP_a32_fp3x;
		const u32 a = A(0), b = one ? S(1) : A(1), c = A(2), k = XF_N3 + (x == 0 || x == 2 ? AN_MLA : AN_MLS);
		u32 l = xfp(k, xlo(a), one ? b : xlo(b), xlo(c)), h = xfp(k, xhi(a), one ? b : xhi(b), xhi(c));
		if (x == 1 || x == 2)
		{
			l = sneg(l);
			h = sneg(h);
		}
		x_res(0, xpr(l, h));
		return true;
	}
	case OP_a32_fp1: {
		u32 l = xlo(A(0)), h = xhi(A(0));
		if (x)
		{
			l = sabs(l);
			h = sabs(h);
		}
		x_res(0, x == 1 ? xpr(l, h) : xpr(sneg(l), sneg(h)));
		return true;
	}
	case OP_a32_fpsel: {
		const u32 a = A(0), b = A(1), c = A(2);
		x_res(0, xpr(iff(xfp(XF_N3 + AN_GE0, xlo(a)), xlo(b), xlo(c)), iff(xfp(XF_N3 + AN_GE0, xhi(a)), xhi(b), xhi(c))));
		return true;
	}
	//(one half of each)
	case OP_a32_fpin: {
		const u32 a = A(0), b = A(1);
		x_res(0, x & 1 ? xpr(xlo(a), xlo(b)) : xpr(xhi(b), xhi(a)));
		return true;
	}
	case OP_a32_fsci:
		x_res(0, xfp(XF_IS, S(0), xk(0), xk(!(x & 1))));
		return true;
	case OP_a32_ffci:
		x_res(0, xfp(XF_ID, A(0), xk(0), xk(!(x & 1))));
		return true;
	case OP_a32_fppn:
	case OP_a32_fppk:
		x_res(0, pr(S(0), isk(1) ? xk(0x3F800000) : S(1)));
		return true;
	case OP_a32_fppkd:
		x_res(0, pr(xfp(XF_SD, A(0)), xfp(XF_SD, A(1))));
		return true;
	case OP_a32_fpldq: {
		//both elements , ps0's the first one in memory
		const u32 t = x & 7, v = A(0);
		const s32 s = scale(aux >> 3);
		u32 o[2];
		for (u32 k = 0; k < 2; k++)
		{
			const u32 e = t & 1 ? xbf(v, 16 * k, 16, t >= 6) : x_widen(x_widen(v, 0, 1, t >= 6), k, 2, t >= 6);
			o[k] = xfp(XF_NSI, e, xk((s > 0 ? (u32)s : 0u) | 256));
			o[k] = s < 0 ? xfp(XF_N3 + AN_MUL, o[k], p2s(-s)) : o[k];
		}
		x_res(0, xpr(o[0], o[1]));
		return true;
	}
	case OP_a32_fpstq: {
		const u32 t = x & 7, v = A(0);
		const s32 s = scale(aux >> 3);
		u32 o[2];
		for (u32 k = 0; k < 2; k++)
		{
			const u32 e = k ? xhi(v) : xlo(v);
			o[k] = xfp(XF_NIS, s < 0 ? xfp(XF_N3 + AN_MUL, e, p2s(s)) : e, xk((s > 0 ? (u32)s : 0u) | 256));
		}
		const bool h = t & 1, uns = t < 6;
		u32 r = x_narrow(o[0], o[1], 4, true, !(h && uns));
		r = h ? r : xand(x_narrow(r, xk(0), 2, true, !uns), xk(0xFFFF));
		x_res(0, r);
		return true;
	}
	//---- pins , late f64s ----
	case OP_a32_fsqrt:
		x_res(0, xfp(XF_SQRTD, A(0)));
		return true;
	}
	return false;
}

//---- --fp exact ---- the fast path of each , whatever isn't on it is the eval's
static u32 expo(u32 d)
{
	return shk(shk(xhi(d), AH_LSL, 1), AH_LSR, 21);
}
static u32 bic(u32 a, u32 k)
{
	return xand(a, xk(~k));
}
static u32 orr(u32 a, u32 k)
{
	return xor_(a, xk(k));
}
static bool differ(u32 a, u32 b)//doubles
{
	return x_if(fcmp(a, b, true), NE);
}
#define FAIL 0x80000000u
static bool exact(u32 op)
{
	const nfn& f = *G.f;
	const u32 aux = f.aux[G.id];
	const u32 z = xd(0), FP = x_ctx(a32_cofs(slot_inf(S_FPSCR).ofs));
	switch (op)
	{
	case OP_a32_fpev2:
	case OP_a32_fpevp:
	case OP_a32_fpev1:
		evall();
		return true;
	case OP_a32_fla:
	case OP_a32_fla3:
	case OP_a32_fla1: {
		const u32 m = (u32)(f.pool[aux] >> 32);
		const bool ma = m == OP_fl_madd || m == OP_fl_msub, rsp = m == OP_fl_rsp;
		const u32 a = A(0), c = rsp ? 0u : A(1), b = ma ? A(2) : rsp ? a
		                                                             : c;
		//singles they are
		const u32 in[3] = { a, ma ? b : c, c };
		for (u32 k = 0; !rsp && k < (ma ? 3u : 2u); k++)
			if (x_if(nz(shk(xlo(in[k]), AH_LSL, 3)), NE))
				return evall(), true;
		u32 r = b;
		if (ma)
		{
			r = d3(AV_MUL, a, c);
			if (x_if(x_sub(xadd(expo(r), xk((u32)-64)), xk(0x780)), CS))
				return evall(), true;
			r = d3(m == OP_fl_madd ? AV_ADD : AV_SUB, r, b);
		}
		else if (!rsp)
			r = d3(m == OP_fl_add ? AV_ADD : m == OP_fl_sub   ? AV_SUB
			                                 : m == OP_fl_mul ? AV_MUL
			                                                  : AV_DIV,
			       a, c);
		const u32 s = xfp(XF_SD, r), e = shk(shk(s, AH_LSL, 1), AH_LSR, 24);
		if (x_if(x_sub(xadd(e, xk((u32)-2)), xk(252)), CS))
			return evall(), true;
		const u32 v = xfp(XF_DS, s);
		if (!differ(v, r))
		{
			//rounded once : back it goes
			bool bad = false;
			if (m == OP_fl_add)
				bad = differ(d3(AV_SUB, r, a), c) || differ(d3(AV_SUB, r, c), a);
			else if (m == OP_fl_sub)
				bad = differ(d3(AV_ADD, d3(AV_SUB, r, a), c), z) || differ(d3(AV_ADD, r, c), a);
			else if (m == OP_fl_div)
				bad = differ(d3(AV_MUL, r, c), a);
			else if (ma)
			{
				const u32 p = d3(AV_MUL, a, c), q = d3(AV_SUB, r, p);
				bad = m == OP_fl_madd ? differ(q, b) : differ(d3(AV_ADD, q, b), z);
				bad = bad || differ(d3(m == OP_fl_madd ? AV_SUB : AV_ADD, r, b), p);
			}
			if (bad)
				return evall(), true;
			x_res(0, r);
			x_res(1, xk(0));
			return true;
		}
		//(halfway)
		if (x_if(x_sub(shk(xlo(r), AH_LSL, 3), xk(FAIL)), EQ))
			return evall(), true;
		x_res(0, v);
		x_res(1, pick(fcmp(dabs(v), dabs(r), true), GT, xk(FPSCR_XX | FPSCR_FI | FPSCR_FR), xk(FPSCR_XX | FPSCR_FI)));
		return true;
	}
	case OP_a32_fpx:
	case OP_a32_fpx1:
	case OP_a32_fpx1i: {
		const u32 m = (u32)(f.pool[aux] >> 32), st = A(0), v0 = A(1), v1 = op == OP_a32_fpx && has(2) && m != OP_fpx2s ? A(2) : v0;
		if (x_if(nz(xand(st, xk(FAIL))), NE))
			return evall(), true;
		if (m != OP_fpx2n && m != OP_fpx1n)
		{
			const u32 fi = xand(st, xk(FPSCR_FI)), fr = xand(st, xk(FPSCR_FI | FPSCR_FR));
			u32 w = x_load(FP, 4);
			if (op == OP_a32_fpx1i)
			{
				w = xor_(bic(w, FPSCR_FI | FPSCR_FR), fr);
				w = pick(nz(xand(shk(fi, AH_LSL, 8), xnot(w))), NE, orr(w, FPSCR_FX), w);
				w = xor_(w, shk(fi, AH_LSL, 8));
				w = bic(w, FPSCR_VX | FPSCR_FEX);
				w = pick(nz(xand(w, xk(0x01F80000))), NE, orr(w, FPSCR_VX), w);
				w = pick(nz(xand(w, xk(0x700))), NE, orr(w, FPSCR_VX), w);
			}
			else
			{
				//its class : + 4 - 8 , + 0 2 , - 0 0x12
				const u32 h = xhi(m == OP_fpx2r ? v1 : v0), y = shk(h, AH_LSL, 1);
				xflags q = nz(y);
				q.v[2] = xn(h);
				w = bic(w, FPSCR_FPRF | FPSCR_FI | FPSCR_FR);
				w = pick(q, NE, orr(w, 0x4000), w);
				w = pick(q, EQ, orr(w, 0x2000), w);
				w = pick(q, CS, orr(w, 0x10000), w);
				w = pick(q, HI, xeor(w, xk(0x1C000)), w);
				w = xor_(w, fr);
				w = pick(nz(xand(shk(fi, AH_LSL, 8), xnot(w))), NE, orr(w, FPSCR_FX | FPSCR_XX), w);
			}
			x_store(FP, w, 4);
		}
		x_res(0, v0);
		if (op == OP_a32_fpx)
			x_res(1, v1);
		return true;
	}
	case OP_a32_fpxc:
		if (x_if(nz(xand(A(0), xk(FAIL))), NE))
			return evall(), true;
		x_store(FP, xor_(bic(x_load(FP, 4), FPSCR_FPCC), shk(A(1), AH_LSL, 12)), 4);
		x_res(0, A(1));
		return true;
	case OP_a32_flchk: {
		const u32 v = A(0);
		u32 r = aux ? pick(nz(shk(xlo(v), AH_LSL, 3)), NE, xk(FAIL), xk(0)) : xk(0);
		r = pick(x_sub(expo(v), xk(0x380)), LS, orr(r, FAIL), r);
		x_res(0, pick(fcmpz(v, true), EQ, bic(r, FAIL), r));
		return true;
	}
	case OP_a32_fsign:
		x_res(0, aux == 0 ? dneg(A(0)) : aux == 1 ? dabs(A(0))
		                                          : dneg(dabs(A(0))));
		return true;
	case OP_a32_fcut:
		x_res(0, xpr(xand(xlo(A(0)), xk(0xE0000000)), xhi(A(0))));
		return true;
	case OP_a32_fword:
		x_res(0, aux ? xhi(A(0)) : xlo(A(0)));
		return true;
	case OP_a32_fsts: {
		const u32 v = A(0), e = expo(v);
		if (!x_if(nz(e), NE) && differ(v, z))
			return evall(), true;
		if (x_if(x_sub(xadd(e, xk((u32)-0x36A)), xk(23)), CC))
			return evall(), true;
		const u32 h = xhi(v), r = xor_(shk(xlo(v), AH_LSR, 29), shk(h, AH_LSL, 3));
		x_res(0, xor_(bic(r, 0xC0000000), xand(h, xk(0xC0000000))));
		return true;
	}
	case OP_a32_flds: {
		const u32 t = shk(A(0), AH_LSL, 1);
		if (!x_if(nz(t), EQ) && x_if(x_sub(xadd(shk(t, AH_LSR, 24), xk(~0u)), xk(254)), CS))
			return evall(), true;
		x_res(0, xfp(XF_DS, A(0)));
		return true;
	}
	case OP_a32_fldd: {
		const u32 h = A(0), l = A(1);
		if (!x_if(x_sub(shk(shk(h, AH_LSL, 1), AH_LSR, 21), xk(0x380)), HI) && x_if(nz(xor_(l, shk(h, AH_LSL, 1))), NE))
			return evall(), true;
		x_res(0, xpr(l, h));
		return true;
	}
	case OP_a32_fcmp: {
		const u32 a = A(0), b = A(1);
		for (u32 k = 0; k < 2 && ((u32)f.pool[aux] & 1); k++)
			if (x_if(nz(xand(xlo(k ? b : a), xk(1))), NE))
				return evall(), true;
		const xflags q = fcmp(a, b, true);
		if (x_if(q, VS))
			return evall(), true;
		x_res(0, pick(q, GT, xk(4), pick(q, MI, xk(8), xk(2))));
		x_res(1, xk(0));
		return true;
	}
	case OP_a32_fld: {
		const bool sub = (u32)(f.pool[aux] >> 32) == OP_fl_dsub;
		const u32 a = A(0), b = A(1), r = d3(sub ? AV_SUB : AV_ADD, a, b), e = expo(r);
		if (x_if(x_sub(e, xk(0x380)), LS) ? differ(r, z) : x_if(x_sub(xadd(e, xk(2)), xk(0x800)), CS))
			return evall(), true;
		//what was lost
		const u32 bb = d3(AV_SUB, r, a), x = d3(AV_SUB, a, d3(AV_SUB, r, bb));
		const u32 t = sub ? d3(AV_SUB, x, d3(AV_ADD, b, bb)) : d3(AV_ADD, x, d3(AV_SUB, b, bb));
		u32 st = xk(0);
		if (!x_if(fcmpz(t, true), EQ))
			st = pick(nz(xand(xeor(xhi(t), xhi(r)), xk(0x80000000))), NE, xk(FPSCR_XX | FPSCR_FI | FPSCR_FR), xk(FPSCR_XX | FPSCR_FI));
		x_res(0, r);
		x_res(1, st);
		return true;
	}
	case OP_a32_fctiw: {
		const u32 b = A(0), e = expo(b);
		if (!x_if(x_sub(e, xk(0x400)), LS) && x_if(x_sub(xadd(e, xk((u32)-0x400)), xk(28)), HI))
			return evall(), true;
		const u32 i = xfp(XF_ID, b, xk(0), xk(!((u32)f.pool[aux] & 1))), d = xfp(XF_DI, i);
		const xflags q = fcmp(d, b, true);
		u32 st = pick(q, NE, xk(FPSCR_XX), xk(0));
		st = pick(q, NE, orr(st, FPSCR_FI), st);
		st = pick(fcmp(dabs(d), dabs(b), true), GT, orr(st, FPSCR_FR), st);
		const u32 neg = shk(pick(x_sub(i, xk(0)), NE, xk(0), xhi(b)), AH_LSR, 31);
		x_res(0, xpr(i, orr(orr(neg, 0xFF000000), 0x00F80000)));
		x_res(1, st);
		return true;
	}
	}
	return false;
}

//---- places , moves ----
static u32 place(u32 s, u32* n)//a slot's address , its bytes
{
	const slot_info si = slot_inf(s);
	*n = si.ty == T_I1 || si.ty == T_I8 ? 1 : 4;
	return x_ctx(a32_cofs(si.ofs));
}
static u32 ld_as(u32 at, u32 n, u32 c)
{
	return c == A32C_D || c == A32C_P ? ld2(at) : x_load(at, n);
}
static void st_as(u32 at, u32 n, u32 c, u32 v)
{
	c == A32C_D || c == A32C_P ? st2(at, v) : x_store(at, v, n);
}
static bool moves(u32 op)
{
	const nfn& f = *G.f;
	const irn& n = f.n[G.id];
	const u32 aux = f.aux[G.id], h = f.hreg[G.id][0];
	switch (op)
	{
	case OP_h_copy:
		if (hr_cls(h) == A32C_Q)
			return false;
		x_res(0, A(0));
		return true;
	case OP_h_const: {
		const u64 v = okind(n.a[0]) == K_POOL ? f.pool[pool_idx(n.a[0])] : aux;
		x_res(0, hr_cls(h) == A32C_D || hr_cls(h) == A32C_P ? xd(v) : xk((u32)v));
		return true;
	}
	//(it is in it)
	case OP_h_pinrd:
		x_res(0, x_reg(h));
		return true;
	case OP_h_pinwr: {
		const u32 v = A(1), r = hr_reg(aux), c = hr_cls(aux);
		if (c == A32C_G || c == A32C_S)
			x_put(c == A32C_G ? r : XL_S + r, v);
		else
		{
			x_put(XL_S + 2 * r, xlo(v));
			x_put(XL_S + 2 * r + 1, xhi(v));
		}
		return true;
	}
	case OP_a32_fclean:
		x_clean(h);
		return true;
	}
	return false;
}

//---- the function ----
static xflags sub_dc(u32 k)
{
	return x_sub(x_get(A_R10), xk(k));
}
static void charge(u32 k)
{
	x_put(A_R10, xsub(x_get(A_R10), xk(k)));
}
static bool frame(u32 op)
{
	const nfn& f = *G.f;
	const irn& n = f.n[G.id];
	const u32 aux = f.aux[G.id];
	switch (op)
	{
	//(where values are)
	case OP_h_phi:
	case OP_h_chk_npc:
	case OP_a32_swc:
		return true;
	case OP_a32_stk:
		if (x_if(x_sub(x_get(A_SP), x_load(ctx(CTX_OFS(AN_SP_LIM)), 4)), LS))
		{
			xsite s = rec(ANS_EXIT);
			s.gpc = f.pc0;
			s.rem = (s32)jit_rem_after(f, G.id);
			s.extra = true;
			x_stub(f, G.id, ANT_C, &s, XC_LEFT);
		}
		return true;
	case OP_a32_gblk: {
		//(a charge in one insn is the compare too)
		const u32 k = imm(0), c = modimm(k) ? k : 0;
		const xflags q = sub_dc(c);
		charge(c);
		if (x_if(q, LE))
			look(ANS_TIME, aux, c, false);
		charge(k - c);
		return true;
	}
	case OP_a32_gchg:
		charge(imm(0));
		return true;
	case OP_a32_fchg:
		//(the last insn's , if it is two : the same number)
		x_flags(modimm(imm(0)) ? sub_dc(imm(0)) : x_sub(xsub(x_get(A_R10), xk(imm(0) & 0xFF)), xk(imm(0) & ~0xFFu)));
		charge(imm(0));
		return true;
	case OP_a32_gcyc:
		x_put(A_R10, xsub(x_get(A_R10), has(0) ? A(0) : xk(aux & 0xFFFF)));
		return true;
	case OP_h_interp: {
		const u32 w = gi() < f.ng ? f.g[gi()].word : 0, g = gisa::decode(w);
		//(mtmsr that changes ee only , and not up to on . or up , w/ nothing waiting)
		if (g == gisa::GOP_mtmsr)
		{
			const u32 at = ctx(CTX_OFS(msr)), pc = ctx(CTX_OFS(npc)), r = x_load(x_ctx(a32_cofs(CTX_OFS(gpr)) + 4 * (s32)(w >> 21 & 31)), 4), m = x_load(at, 4), d = xeor(r, m);
			const u32 no = xor_(xand(d, xk(~0x8000u)), xand(xand(d, r), xk(0x8000)));
			if (!x_if(nz(xor_(no, xand(r, xk(0x4000)))), NE))
			{
				x_store(at, r, 4);
				x_store(pc, xk(gpc() + 4), 4);
				return true;
			}
			const u32 is = x_ee(f, G.id);
			x_store(at, xsel(is, r, m), 4);
			x_store(pc, xsel(is, xk(gpc() + 4), x_load(pc, 4)), 4);
			if (x_way(is))
				return true;
		}
		//(what C would read there)
		if (jit_fp_fast && an_sees(OP_h_interp, w))
			x_stub(f, G.id, ANT_LATE, 0, XC_CTX);
		xcall c = {};
		c.cf = ACF_aotc_int_twi + g;
		c.a[0] = xk(w);
		c.n = 1;
		u32 v[4] = { 0, 0, 0, 0 };
		x_c(f, G.id, c, v);
		if (x_if(x_sub(v[1], xk(AN_LEFT)), EQ))
			left();
		return true;
	}
	case OP_a32_divs:
	case OP_a32_divu: {
		const bool sg = op == OP_a32_divs;
		const u32 a = A(0), b = A(1), z = xz(b);
		u32 q = xfp(sg ? XF_ID : XF_UD, d3(AV_DIV, xfp(sg ? XF_DI : XF_DU, a), xfp(sg ? XF_DI : XF_DU, b)), xk(0), xk(0));
		if (!aux && sg)
		{
			//x / 0 , 0x80000000 / -1
			const u32 m = xz(xadd(b, xk(1)));
			q = xsel(xsel(m, xz(xsub(a, xk(0x80000000))), m), xk(~0u), xsel(z, shk(a, AH_ASR, 31), q));
		}
		else if (!aux)
			q = xsel(z, xk(0), q);
		x_res(0, q);
		return true;
	}
	case OP_a32_rdtime: {
		//cycles since the tick the context says -> ticks (/ 12)
		const u32 n = xsub(xsub(x_load(ctx(CTX_OFS(AN_TCYC)), 4), x_get(A_R10)), xk((u32)x_rem(f, G.id)));
		u32 a = n, b = xk(0xAAAAAAABu);
		if (a > b)
			std::swap(a, b);
		const u32 t = shk(xmk(X_MULHU, 0, a, b), AH_LSR, 3), lo = ctx(CTX_OFS(AN_TTB));
		if (aux == 2)
			x_res(0, xsub(x_load(ctx(CTX_OFS(AN_TDEC)), 4), t));
		else if (!aux)
			x_res(0, xadd(x_load(lo, 4), t));
		else
			x_res(0, xadd(x_load(ctx(CTX_OFS(AN_TTB) + 4), 4), xcy(x_load(lo, 4), t, xk(0))));
		return true;
	}
	case OP_h_exit:
		leave(ANS_EXIT, aux);
		return true;
	case OP_h_exit_npc:
		leave(ANS_NPC, 0);
		return true;
	case OP_h_exit_ind:
		A(0);
		leave(ANS_IND, 0, f.hreg[val_id(n.a[0])][val_res(n.a[0])]);
		return true;
	case OP_a32_evcall:
	case OP_a32_evcallv: {
		const u64 w = f.pool[aux];
		const u32 m = (u32)(w >> 32);
		static const u16 fm[] = { OP_ld8, OP_ld16, OP_ld16s, OP_ld32, OP_st8, OP_st16, OP_st32 };
		//(an argument that is a constant is as wide as its type)
		u32 a[3] = { 0, 0, 0 };
		for (u32 k = 0; k < 3; k++)
			if (has(k))
			{
				const u32 t = k >= kOps[m].na ? (u32)T_I32 : kOps[m].at[k] == T_ANY ? n.ty
				                                                                    : kOps[m].at[k];
				a[k] = A(k);
				if (isk(k))
					a[k] = xand(a[k], xk(t == T_I1 ? 1 : t == T_I8      ? 0xFF
					                                     : t == T_I16   ? 0xFFFF
					                                       : t == T_CR4 ? 0xF
					                                                    : ~0u));
			}
		for (u32 i = 0; i < sizeof(fm) / sizeof(fm[0]); i++)
		{
			if (fm[i] != m)
				continue;
			const u32 sz = kAcc[i].n, seg = xand(xsh(AH_LSR, x_load(ctx(CTX_OFS(AN_FAST)), 4), shk(a[0], AH_LSR, 29)), xk(1)), pa = xand(a[0], xk(0x1FFFFFFF));
			//ram , all of it
			if (x_if(nz(seg), EQ) || x_if(x_sub(xadd(pa, xk(sz)), xk(RAM_SIZE)), HI))
				break;
			const u32 p = low(xsub(X_base, pa), 0, sz);
			if (kAcc[i].ld)
				x_res(0, x_load(p, sz | (kAcc[i].sx ? 16u : 0u)));
			else
				x_store(p, a[1], sz);
			return true;
		}
		xcall c = {};
		c.cf = m == OP_hcpy ? ACF_aot_hcpy : m == OP_hset ? ACF_aot_hset
		                                                  : cfn(m, false);
		c.n = 3;
		for (u32 k = 0; k < 3; k++)
			c.a[k] = a[k];
		//(its aux behind them)
		if (const s32 k = cf_aux(m); k >= 0)
			c.a[k] = xk((u32)w);
		u32 v[4] = { 0, 0, 0, 0 };
		x_c(f, G.id, c, v);
		if (kOps[m].fl & OF_SYNC)
			if (x_if(x_sub(v[1], xk(AN_LEFT)), EQ))
			{
				left();
				return true;
			}
		if (op == OP_a32_evcall)
			x_res(0, v[0]);
		return true;
	}
	//---- late f64s ----
	case OP_a32_ltst: {
		//(ps1 ps0 , as a pair is in a register ; one alone is ps0's)
		const u32 r = slot_of(n.a[0]) - S_PS0, at = a32_cofs(slot_inf(S_PS1 + r).ofs);
		if (cls(1) == A32C_D || cls(1) == A32C_P)
			st2(x_ctx((s32)at), A(1));
		else
			x_store(x_ctx((s32)at + (n.ty == T_V2F32 ? 0 : 4)), A(1), 4);
		if (has(2))
			x_store(x_ctx((s32)at), A(2), 4);
		return true;
	}
	case OP_a32_ltmk:
		x_store(xadd(ctx(CTX_OFS(AN_LATE)), xk(slot_of(n.a[0]) - S_PS0)), A(1), (aux & 15) == 4 ? 4 : 1);
		return true;
	case OP_a32_ltlk: {
		const u32 r = slot_of(n.a[0]) - S_PS0, mk = x_load(xadd(ctx(CTX_OFS(AN_LATE)), xk(r)), 1);
		if (x_if(x_sub(mk, xk(0)), NE))
			x_stub(f, G.id, ANT_LOOK + r, 0, XC_CTX);
		return true;
	}
	case OP_a32_ltall:
		x_stub(f, G.id, ANT_LATE, 0, XC_CTX);
		return true;
	}
	return false;
}
//.. the frame's own places
static bool places(u32 op)
{
	const nfn& f = *G.f;
	const irn& n = f.n[G.id];
	const u32 aux = f.aux[G.id];
	switch (op)
	{
	case OP_h_fill:
		x_res(0, ld_as(x_spill(imm(0)), 4, hr_cls(f.hreg[G.id][0])));
		return true;
	case OP_h_spill:
		st_as(x_spill(imm(0)), 4, cls(1), A(1));
		return true;
	case OP_h_ldctx:
	case OP_h_stctx: {
		const u32 s = slot_of(n.a[0]);
		u32 z = 4;
		const u32 at = s >= S_SYN0 ? x_name(s) : place(s, &z);
		if (op == OP_h_ldctx)
			x_res(0, ld_as(at, z, hr_cls(f.hreg[G.id][0])));
		else
			st_as(at, z, cls(1), A(1));
		return true;
	}
	case OP_a32_pflg: {
		const u32 v = aux >> 16 & 1 ? x_get(A_SP) : xk(0);
		for (u32 k = 0; k < 16; k++)
			if (aux >> k & 1)
				x_store(x_pflag(k), v, 4);
		return true;
	}
	case OP_a32_fpst: {
		u32 z;
		const u32 at = place(slot_of(n.a[0]), &z), d = xfp(XF_DS, A(1)), up = xadd(at, xk(4));
		const xflags q = x_sub(x_load(x_pflag(aux & 0xFF), 4), xk(0));
		x_store(at, pick(q, NE, xlo(d), x_load(at, 4)), 4);
		x_store(up, pick(q, NE, xhi(d), x_load(up, 4)), 4);
		return true;
	}
	}
	return false;
}
bool x_row(const nfn& f, u32 id)
{
	G.f = &f;
	G.id = id;
	const u32 op = f.n[id].op;
	return ints(op) || moves(op) || places(op) || mem(op) || fast(op) || frame(op) || exact(op);
}
void x_look(const nfn& f, u32 id, u32 kind, u32 pc)
{
	G.f = &f;
	G.id = id;
	look(kind, pc, 0, true);
}
void x_leave(const nfn& f, u32 id, u32 reg)
{
	G.f = &f;
	G.id = id;
	leave(ANS_IND, 0, reg);
}
