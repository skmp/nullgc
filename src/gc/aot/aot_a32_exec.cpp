//the machine of the checker of finished code (aot_a32_chk.h) : words run one by one on values , from one place somebody has to look at
//to the next
#include "aot_a32_chk.h"
#include "aot_run.h"
#include "gc/jit/a32.h"
#include "gc/jit/pass.h"
#include <algorithm>
#include <stdio.h>
#include <string.h>

u32 xm_word(const xmach& m, u32 at)
{
	const u8* p = m.c->p + at;
	return p[0] | p[1] << 8 | p[2] << 16 | (u32)p[3] << 24;
}
//half h of a word as a word of its own , bytes : its two as halves
u32 x_widen(u32 w, u32 h, u32 n, bool sx)
{
	if (n == 2)
		return xbf(w, 16 * h, 16, sx);
	return xor_(xand(xbf(w, 16 * h, 8, sx), xk(0xFFFF)), xshk(AH_LSL, xbf(w, 16 * h + 8, 8, sx), 16));
}
//two words of n byte elements to one of half as big ones
u32 x_narrow(u32 a, u32 b, u32 n, bool from_s, bool to_s)
{
	u32 r = xk(0);
	for (u32 k = 0; k < 8 / n; k++)
	{
		const u32 w = k < 4 / n ? a : b, e = n == 4 ? w : xbf(w, 16 * (k & 1), 16, from_s);
		r = xor_(r, xshk(AH_LSL, xmk(X_FP, XF_NARROW, e, 0, n | (u32)from_s << 8 | (u32)to_s << 9), 4 * n * k));
	}
	return r;
}
//a load or a store it does now : its record
static void seen(xmach& m, const ad_insn& i)
{
	static const u8 mem[] = { AI_LDR, AI_STR, AI_LDM, AI_STM, AI_VLDR, AI_VSTR, AI_VLDM, AI_VSTM, AI_NLD, AI_NST, AI_NST1, AI_NLD1, AI_NLDD };
	const u32 k = m.flt ? m.flt[(m.pc - m.c->at) / 4] : 0;
	if (k && !memchr(mem, i.op, sizeof(mem)))
		x_bad("+%X: a record of an access that isn't one", m.pc - m.c->at);
	if (!memchr(mem, i.op, sizeof(mem)))
		return;
	m.flt0 = m.nmem ? m.flt0 : k;
	m.nmem++;
	m.fltn += k != 0;
}
static u32 g(xmach& m, u32 r)
{
	return xs_get(m.s, r);
}
//operand 2 , and the carry that comes with it
static u32 op2(xmach& m, const ad_insn& i, u32* cy)
{
	const u32 c = xs_get(m.s, XL_N + 2);
	*cy = c;
	if (i.sh == AH_IMM)
	{
		if (i.rot)
			*cy = xk(i.imm >> 31);
		return xk(i.imm);
	}
	const u32 a = g(m, i.m);
	if (i.sh == AH_RRX)
	{
		*cy = xand(a, xk(1));
		return xmk(X_RRX, 0, a, c);
	}
	if (i.sh & AH_RSR)
	{
		const u32 n = xand(g(m, i.a), xk(0xFF));
		*cy = xsel(xz(n), c, xmk(X_SC, i.sh & 3, a, n));
		return xsh(i.sh & 3, a, n);
	}
	if (!i.imm)
		return a;
	*cy = i.imm == 32 ? (i.sh == AH_LSR || i.sh == AH_ASR ? xn(a) : xk(0)) : xand(xshk(AH_LSR, a, i.sh == AH_LSL ? 32 - i.imm : i.imm - 1), xk(1));
	return xshk(i.sh, a, i.imm);
}
static void flags(xmach& m, u32 r, u32 c, u32 v)
{
	xs_set(m.s, XL_N, xn(r));
	xs_set(m.s, XL_N + 1, xz(r));
	xs_set(m.s, XL_N + 2, c);
	xs_set(m.s, XL_N + 3, v);
}
static bool dp(xmach& m, const ad_insn& i)
{
	u32 c, v = xs_get(m.s, XL_N + 3), r = 0;
	const u32 y = op2(m, i, &c), x = i.x == 13 || i.x == 15 ? 0 : i.n == 15 ? xk(m.pc + 8)
	                                                                        : g(m, i.n),
	          ci = xs_get(m.s, XL_N + 2);
	const auto sum = [&](u32 a, u32 b, u32 in) {
		r = xadd(xadd(a, b), in);
		c = xcy(a, b, in);
		v = xov(a, b, in);
	};
	switch (i.x)
	{
	case 0:
	case 8:
		r = xand(x, y);
		break;
	case 1:
	case 9:
		r = xeor(x, y);
		break;
	case 2:
	case 10:
		sum(x, xnot(y), xk(1));
		r = xsub(x, y);
		break;
	case 3:
		sum(y, xnot(x), xk(1));
		r = xsub(y, x);
		break;
	case 4:
	case 11:
		sum(x, y, xk(0));
		break;
	case 5:
		sum(x, y, ci);
		break;
	case 6:
		sum(x, xnot(y), ci);
		break;
	case 7:
		sum(y, xnot(x), ci);
		break;
	case 12:
		r = xor_(x, y);
		break;
	case 13:
		r = y;
		break;
	case 14:
		r = xand(x, xnot(y));
		break;
	case 15:
		r = xnot(y);
		break;
	}
	const bool test = i.x >= 8 && i.x <= 11;
	if (i.s)
		flags(m, r, c, v);
	if (!test)
		xs_set(m.s, i.d, r);
	return true;
}
//the address of a load or a store , n moved if it asks for that
static u32 addr(xmach& m, const ad_insn& i, bool by_reg)
{
	u32 c, o = by_reg && i.sh != AH_IMM ? op2(m, i, &c) : xk(i.imm);
	const u32 n = i.n == 15 ? 0 : g(m, i.n), a = i.am & AU_UP ? xadd(n, o) : xsub(n, o);
	if (i.am & AU_WB)
		xs_set(m.s, i.n, a);
	return i.am & AU_PRE ? a : n;
}
//.. of a constant next to the code
static bool lit(xmach& m, const ad_insn& i, u32* w)
{
	const u32 at = (m.pc + 8) + (i.am & AU_UP ? i.imm : 0 - i.imm);
	if (at < m.c->at || at + (i.f64 ? 8 : 4) > m.c->at + m.c->len || (at & 3))
		return x_bad("a constant from outside its code");
	*w = at;
	return true;
}
//false : it isn't one that goes on to the next (or told)
static bool step(xmach& m, const ad_insn& i, bool* on)
{
	xstate& s = m.s;
	const auto S = [&](u32 r) { return xs_get(s, XL_S + r); };
	const auto setS = [&](u32 r, u32 x) { xs_set(s, XL_S + r, x); };
	*on = true;
	//(those that have one there)
	static const u8 n_of[] = { AI_MUL, AI_MLA, AI_UMULL, AI_SMULL, AI_BFX, AI_SAT, AI_LDM, AI_STM, AI_VSTR, AI_VLDM, AI_VSTM, AI_VCORE1, AI_VCORE2, AI_VDUPC, AI_NLD, AI_NST, AI_NST1, AI_NLD1, AI_NLDD };
	if (i.n == 15 && memchr(n_of, i.op, sizeof(n_of)))
		return x_bad("the pc as a register");
	if (i.op == AI_DP && ((i.n == 15 && i.x != 13 && i.x != 15 && !(m.adr && i.sh == AH_IMM)) || (i.sh != AH_IMM && i.m == 15)))
		return x_bad("the pc as a register");
	switch (i.op)
	{
	case AI_DP:
		return dp(m, i);
	case AI_MOVW:
		xs_set(s, i.d, xk(i.imm));
		return true;
	case AI_MOVT:
		//(behind a movw on the same)
		xs_set(s, i.d, xbfi(m.cond ? xwhen(m.cond, g(m, i.d)) : g(m, i.d), xk(i.imm), 16, 16));
		return true;
	case AI_MUL:
	case AI_MLA: {
		u32 a = g(m, i.n), b = g(m, i.m);
		if (i.s)
			return x_bad("flags of a product");
		a = xmk(X_MUL, 0, a < b ? a : b, a < b ? b : a);
		xs_set(s, i.d, i.op == AI_MLA ? xadd(a, g(m, i.a)) : a);
		return true;
	}
	case AI_UMULL:
	case AI_SMULL: {
		u32 a = g(m, i.n), b = g(m, i.m);
		if (i.s)
			return x_bad("flags of a product");
		if (a > b)
			std::swap(a, b);
		xs_set(s, i.d, xmk(X_MUL, 0, a, b));
		xs_set(s, i.a, xmk(i.op == AI_UMULL ? X_MULHU : X_MULHS, 0, a, b));
		return true;
	}
	case AI_CLZ:
		xs_set(s, i.d, xmk(X_CLZ, 0, g(m, i.m)));
		return true;
	case AI_EXT:
		xs_set(s, i.d, xbf(g(m, i.m), 0, i.x & 1 ? 16 : 8, !(i.x & 2)));
		return true;
	case AI_BFX:
		xs_set(s, i.d, xbf(g(m, i.n), i.imm, i.x, i.s));
		return true;
	case AI_BFI:
		xs_set(s, i.d, xbfi(g(m, i.d), i.n == 15 ? xk(0) : g(m, i.n), i.imm, i.x));
		return true;
	case AI_SAT:
		xs_set(s, i.d, xmk(X_SAT, i.x, xshk(i.sh, g(m, i.n), i.imm), 0, i.s));
		return true;
	case AI_LDR: {
		if (i.n == 15 && i.sh != AH_IMM)
			return x_bad("a load off the pc");
		if (i.n == 15)
		{
			u32 at = 0;
			if (!lit(m, i, &at))
				return false;
			xs_set(s, i.d, xk(xm_word(m, at)));
			return i.x == 4 || x_bad("part of a constant");
		}
		const u32 a = addr(m, i, true);
		if (i.x == 8)
		{
			const u32 w = xs_load(s, a, 4);
			xs_set(s, i.d + 1, xs_load(s, xadd(a, xk(4)), 4));
			xs_set(s, i.d, w);
			return true;
		}
		xs_set(s, i.d, xs_load(s, a, i.x | (i.s ? 16 : 0)));
		*on = i.d != 15;
		return true;
	}
	case AI_STR: {
		if (i.n == 15)
			return x_bad("a store off the pc");
		const u32 v = g(m, i.d), a = addr(m, i, true);
		xs_store(s, a, v, i.x == 8 ? 4 : i.x);
		if (i.x == 8)
			xs_store(s, xadd(a, xk(4)), g(m, i.d + 1), 4);
		return true;
	}
	case AI_LDM:
	case AI_STM: {
		u32 n = 0;
		for (u32 r = 0; r < 16; r++)
			n += i.regs >> r & 1;
		const u32 b = g(m, i.n);
		//(the lowest one is lowest)
		u32 a = i.am & AU_UP ? (i.am & AU_PRE ? xadd(b, xk(4)) : b) : xadd(b, xk(0 - 4 * n + (i.am & AU_PRE ? 0 : 4)));
		if (i.op == AI_STM && (i.regs >> 15 & 1))
			return x_bad("the pc as a register");
		u32 v[16];
		for (u32 r = 0; r < 16; r++)
			if (i.regs >> r & 1)
			{
				if (i.op == AI_LDM)
					v[r] = xs_load(s, a, 4);
				else
					xs_store(s, a, g(m, r), 4);
				a = xadd(a, xk(4));
			}
		if (i.am & AU_WB)
			xs_set(s, i.n, xadd(b, xk(i.am & AU_UP ? 4 * n : 0 - 4 * n)));
		for (u32 r = 0; r < 16 && i.op == AI_LDM; r++)
			if (i.regs >> r & 1)
				xs_set(s, r, v[r]);
		*on = i.op == AI_STM || !(i.regs >> 15 & 1);
		return true;
	}
	case AI_NOP:
		return true;
	case AI_PLD:
		xs_set(s, XL_PLD, xmk(X_ST, 0, xs_get(s, XL_PLD), addr(m, i, false)));
		return true;
	case AI_VMRS:
		if (i.d != 15)
			return x_bad("fpscr read");
		for (u32 k = 0; k < 4; k++)
			xs_set(s, XL_N + k, xmk(X_FP, XF_FLAG, xs_get(s, XL_FCMP), 0, k));
		return true;
	case AI_VLDR: {
		if (i.n == 15)
		{
			u32 at = 0;
			if (!lit(m, i, &at))
				return false;
			if (i.f64)
				xs_setd(s, i.d, xd(xm_word(m, at) | (u64)xm_word(m, at + 4) << 32));
			else
				setS(i.d, xk(xm_word(m, at)));
			return true;
		}
		const u32 a = addr(m, i, false);
		if (!i.f64)
			setS(i.d, xs_load(s, a, 4));
		else
		{
			setS(2 * i.d, xs_load(s, a, 4));
			setS(2 * i.d + 1, xs_load(s, xadd(a, xk(4)), 4));
		}
		return true;
	}
	case AI_VSTR: {
		const u32 a = addr(m, i, false);
		xs_store(s, a, S(i.f64 ? 2 * i.d : i.d), 4);
		if (i.f64)
			xs_store(s, xadd(a, xk(4)), S(2 * i.d + 1), 4);
		return true;
	}
	case AI_VLDM:
	case AI_VSTM: {
		const u32 b = g(m, i.n), e = xadd(b, xk(i.am & AU_UP ? 8 * i.x : 0u - 8 * i.x));
		u32 a = i.am & AU_UP ? b : e;
		for (u32 k = 0; k < 2u * i.x; k++, a = xadd(a, xk(4)))
			i.op == AI_VLDM ? setS(2 * i.d + k, xs_load(s, a, 4)) : xs_store(s, a, S(2 * i.d + k), 4);
		if (i.am & AU_WB)
			xs_set(s, i.n, e);
		return true;
	}
	case AI_NLD:
	case AI_NST: {
		u32 a = g(m, i.n);
		for (u32 k = 0; k < 2u * i.x; k++, a = xadd(a, xk(4)))
			if (i.op == AI_NLD)
				setS(2 * i.d + k, xs_load(s, a, 4));
			else
				xs_store(s, a, S(2 * i.d + k), 4);
		return true;
	}
	case AI_NST1:
		xs_store(s, g(m, i.n), S(i.d), 4);
		return true;
	case AI_NLD1:
		setS(i.d, xs_load(s, g(m, i.n), 4));
		return true;
	case AI_NLDD: {
		const u32 x = xs_load(s, g(m, i.n), 4);
		setS(2 * i.d, x);
		setS(2 * i.d + 1, x);
		return true;
	}
	case AI_VMOVI:
		setS(i.d, xk(i.imm));
		return true;
	case AI_V3: {
		//(--fp fast's)
		if (i.x >= AV_MLA && i.f64 && !(jit_fp_fast && jit_fp_loose))
			return x_bad("a sum of products of doubles");
		const u32 a = i.f64 ? xs_d(s, i.n) : S(i.n), b = i.f64 ? xs_d(s, i.m) : S(i.m);
		u32 c = 0;
		if (i.x >= AV_MLA)
			c = i.f64 ? xs_d(s, i.d) : S(i.d);
		const u32 x = xfp((i.f64 ? XF_V3D : XF_V3) + i.x, a, b, c);
		if (i.f64)
			xs_setd(s, i.d, x);
		else
			setS(i.d, x);
		return true;
	}
	case AI_V2: {
		u32 x = i.f64 ? xs_d(s, i.m) : S(i.m);
		if (i.x == AW_ABS || i.x == AW_NEG)
		{
			//(a bit of it)
			const u32 h = i.f64 ? xhi(x) : x, y = i.x == AW_ABS ? xand(h, xk(0x7FFFFFFF)) : xeor(h, xk(0x80000000));
			x = i.f64 ? xpr(xlo(x), y) : y;
		}
		else if (i.x == AW_SQRT)
			x = xfp(i.f64 ? XF_SQRTD : XF_SQRT, x);
		if (i.f64)
			xs_setd(s, i.d, x);
		else
			setS(i.d, x);
		return true;
	}
	case AI_VCMP: {
		const u32 a = i.f64 ? xs_d(s, i.d) : S(i.d), b = i.s ? (i.f64 ? xd(0) : xk(0)) : i.f64 ? xs_d(s, i.m)
		                                                                                       : S(i.m);
		const u32 x = xmk(X_FP, i.f64 ? XF_CMPD : XF_CMP, a, b, 4);
		xs_set(s, XL_FCMP, x);
		return true;
	}
	case AI_VCVTF:
		if (i.f64)
			setS(i.d, xfp(XF_SD, xs_d(s, i.m)));
		else
			xs_setd(s, i.d, xfp(XF_DS, S(i.m)));
		return true;
	case AI_VCVTI:
		if (i.f64)
			xs_setd(s, i.d, xfp(i.s ? XF_DI : XF_DU, S(i.m)));
		else
			setS(i.d, xfp(i.s ? XF_SI : XF_SU, S(i.m), xk(0)));
		return true;
	case AI_VCVTR: {
		const u32 x = xfp(i.f64 ? (i.s ? XF_ID : XF_UD) : i.s ? XF_IS
		                                                      : XF_US,
		                  i.f64 ? xs_d(s, i.m) : S(i.m), xk(0), xk(!i.x));
		setS(i.d, x);
		return true;
	}
	case AI_VCVTX: {
		const u32 x = i.x ? xfp(XF_IS, S(i.d), xk(i.imm), xk(0)) : xfp(XF_SI, S(i.d), xk(i.imm));
		setS(i.d, x);
		return true;
	}
	case AI_VCORE1:
		if (i.x)
			xs_set(s, i.n, S(i.d));
		else
			setS(i.d, g(m, i.n));
		return true;
	case AI_VCORE2:
		if (i.x)
		{
			const u32 l = S(2 * i.m), h = S(2 * i.m + 1);
			xs_set(s, i.d, l);
			xs_set(s, i.n, h);
		}
		else
		{
			setS(2 * i.m, g(m, i.d));
			setS(2 * i.m + 1, g(m, i.n));
		}
		return true;
	case AI_VDUPC:
		setS(2 * i.d, g(m, i.n));
		setS(2 * i.d + 1, g(m, i.n));
		return true;
	case AI_N3:
	case AI_NX: {
		u32 o[2];
		for (u32 h = 0; h < 2; h++)
		{
			const u32 a = S(2 * i.n + h), b = S(i.op == AI_NX ? i.m : 2 * i.m + h), d = S(2 * i.d + h);
			if (i.x == AN_BSL)
				o[h] = xor_(xand(d, a), xand(xnot(d), b));
			else if (i.x == AN_PADD)
				o[h] = xfp(XF_N3 + AN_ADD, S(2 * (h ? i.m : i.n)), S(2 * (h ? i.m : i.n) + 1));
			else
				o[h] = xfp(XF_N3 + i.x, a, b, i.x == AN_MLA || i.x == AN_MLS ? d : 0);
		}
		setS(2 * i.d, o[0]);
		setS(2 * i.d + 1, o[1]);
		return true;
	}
	case AI_N2: {
		const u32 a = S(2 * i.m), b = S(2 * i.m + 1);
		const auto one = [&](u32 v) {
			return i.x == AN_NEG ? xeor(v, xk(0x80000000)) : i.x == AN_ABS ? xand(v, xk(0x7FFFFFFF))
			                                                               : xfp(XF_N3 + AN_GE0, v);
		};
		setS(2 * i.d, i.x == AN_REV ? b : one(a));
		setS(2 * i.d + 1, i.x == AN_REV ? a : one(b));
		return true;
	}
	case AI_NDUP: {
		const u32 a = S(i.m);
		setS(2 * i.d, a);
		setS(2 * i.d + 1, a);
		return true;
	}
	case AI_NEXT: {
		const u32 a = S(2 * i.n + 1), b = S(2 * i.m);
		setS(2 * i.d, a);
		setS(2 * i.d + 1, b);
		return true;
	}
	case AI_NSLI:
		setS(2 * i.d + 1, S(2 * i.m));
		return true;
	case AI_NSRI:
		setS(2 * i.d, S(2 * i.m + 1));
		return true;
	case AI_NIMM:
		setS(2 * i.d, xk(i.imm));
		setS(2 * i.d + 1, xk(i.imm));
		return true;
	case AI_NCVT: {
		u32 o[2];
		for (u32 h = 0; h < 2; h++)
			o[h] = xfp(i.x ? XF_NIS : XF_NSI, S(2 * i.m + h), xk(i.imm | (u32)i.s << 8));
		setS(2 * i.d, o[0]);
		setS(2 * i.d + 1, o[1]);
		return true;
	}
	case AI_NMOVL: {
		const u32 a = S(2 * i.m), b = S(2 * i.m + 1);
		for (u32 k = 0; k < 4; k++)
			setS(2 * i.d + k, x_widen(k < 2 ? a : b, k & 1, i.x, i.s));
		return true;
	}
	case AI_NQMOVN: {
		u32 w[4], o[2];
		for (u32 k = 0; k < 4; k++)
			w[k] = S(2 * i.m + k);
		for (u32 h = 0; h < 2; h++)
			o[h] = x_narrow(w[2 * h], w[2 * h + 1], i.x, i.s, i.a);
		setS(2 * i.d, o[0]);
		setS(2 * i.d + 1, o[1]);
		return true;
	}
	}
	*on = false;
	return true;
}
void xm_run(xmach& m, u32 stop, xevent* e)
{
	memset(e, 0, sizeof(*e));
	for (u32 n = 0;; n++)
	{
		e->at = m.pc;
		if (m.pc == stop)
		{
			e->k = XE_AT;
			return;
		}
		e->k = XE_BAD;
		if ((m.pc & 3) || m.pc < m.c->at || m.pc + 4 > m.c->at + m.c->len)
		{
			x_bad("it runs out of its code");
			return;
		}
		if (n > 100000)
		{
			x_bad("it doesn't end");
			return;
		}
		const u32 w = xm_word(m, m.pc);
		ad_insn i;
		const an_rel* r = m.rel[(m.pc - m.c->at) / 4] ? &m.c->rel[m.rel[(m.pc - m.c->at) / 4] - 1] : 0;
		if (!ad_decode(w, &i))
		{
			x_bad("%08X isn't an insn anybody makes", w);
			return;
		}
		if (const u32 k = m.relo ? m.relo[(m.pc - m.c->at) / 4] : 0; k && !r)
		{
			const an_reloc& q = m.c->relo[k - 1];
			if (q.kind != AFR_CALL || i.op != AI_BL || i.cc != 14 || q.v >= ACF_COUNT || w != (ANB_CALL | q.v))
			{
				x_bad("%08X isn't a call of C", w);
				return;
			}
			e->k = XE_C;
			e->to = q.v;
			m.pc += 4;
			return;
		}
		if (r && r->kind != ANR_TABLE)
		{
			//(where it goes the link has looked at)
			if ((i.op != AI_B && i.op != AI_BL) || (i.op == AI_B && i.cc != 14))
			{
				x_bad("%08X isn't a call", w);
				return;
			}
			e->k = i.op == AI_BL ? XE_BL : XE_B;
			e->cond = i.cc == 14 ? 0 : xs_cc(m.s, i.cc);
			e->rel = r;
			e->to = m.pc + 4;
			m.pc += 4;
			return;
		}
		if (r)
		{
			//movw movt of a table's address (less that of its lowest guest pc)
			ad_insn j;
			if (i.op != AI_MOVW || !ad_decode(xm_word(m, m.pc + 4), &j) || j.op != AI_MOVT || i.d != j.d || i.d != r->var || i.cc != 14 || j.cc != 14)
			{
				x_bad("a table's address isn't one");
				return;
			}
			xs_set(m.s, i.d, xmk(X_AFTER, 1, r->to));
			m.pc += 8;
			continue;
		}
		if (i.op == AI_B)
		{
			const u32 to = m.pc + i.imm;
			if (i.cc == 14)
			{
				//(over constants , or to another block : who has asked knows)
				m.pc = to;
				if (to == stop || (to - m.c->at < m.c->len && m.isb[(to - m.c->at) / 4]))
				{
					e->k = XE_AT;
					e->at = to;
					return;
				}
				continue;
			}
			e->k = XE_BCC;
			e->to = to;
			e->cond = xs_cc(m.s, i.cc);
			m.pc += 4;
			return;
		}
		if (i.op == AI_BL || i.op == AI_BX || i.op == AI_BLX || i.op == AI_UDF)
		{
			if (i.cc != 14)
			{
				x_bad("a condition on something else than a move");
				return;
			}
			e->k = i.op == AI_UDF ? XE_TRAP : i.op == AI_BL   ? XE_BL
			                                  : i.op == AI_BX ? XE_JUMP
			                                                  : XE_BLX;
			e->r = i.op == AI_UDF ? (u8)i.imm : i.m;
			e->x = i.op == AI_BX || i.op == AI_BLX ? xs_get(m.s, i.m) : 0;
			e->to = m.pc + i.imm;
			m.pc += 4;
			if (i.op == AI_BL)
				x_bad("a bl nobody has said where it goes");
			return;
		}
		bool on;
		seen(m, i);
		const u32 mk = xs_mark(m.s), cond = xs_cc(m.s, i.cc);
		m.cond = i.cc == 14 ? 0 : cond;
		const bool ok = step(m, i, &on);
		m.cond = 0;
		if (!ok)
			return;
		if (i.cc != 14)
		{
			if (!on)
			{
				x_bad("a condition on a jump");
				return;
			}
			//(what it was where it doesn't hold)
			for (u32 k = mk, e = xs_mark(m.s); k < e; k += 2)
			{
				const u32 l = m.s.log[k], is = xs_get(m.s, l), was = m.s.log[k + 1] ? m.s.log[k + 1] : xs_none(m.s, l);
				xs_set(m.s, l, xsel(cond, is, was));
			}
		}
		m.pc += 4;
		if (!on)
		{
			if (i.op != AI_LDR && i.op != AI_LDM)
			{
				x_bad("%08X : what it does isn't known", w);
				return;
			}
			e->k = XE_JUMP;
			e->x = xs_get(m.s, 15);
			return;
		}
	}
}
