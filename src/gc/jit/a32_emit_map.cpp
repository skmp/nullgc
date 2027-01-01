//A32 emit , a state map's slots into the context (whole functions : every kind of hreg.h , the operands may be in spill slots) .
//no register is changed , the flags are (the sites behind it are calls or leave)
#if NGC_AOT
#include "a32_emit.h"
#include "a32_sel.h"
#include "rt.h"
#include "gc/gc_context.h"
#include "gc/gekko/regs.h"

#define MS_KEEP 16//under the frame : r0 r1 d0 as they were
struct ms_ctx
{
	ectx& E;
	cbuf& c;
	u32 id;
	s32 up;//sp is that much lower
};
static void ms_chk(ms_ctx& M, bool ok)
{
	if (!ok && !M.E.bad)
	{
		M.E.bad = true;
		nir_fail(*M.E.f, "a32_emit: a map's slot out of reach (%%%u)", M.id);
	}
}
static s32 ms_ofs(u32 s)
{
	return a32_cofs(slot_inf(s).ofs);
}
//a general register's operand of a map : itself , or in t
static u32 ms_g(ms_ctx& M, u32 hr, u32 t)
{
	const u32 r = hr_reg(hr);
	if (sm_sp(hr))
		a_ldr(M.c, t, A_SP, M.up + RT_SPILL_OFS + 8 * (s32)sm_spn(hr));
	else if (r < 2)
		a_ldr(M.c, t, A_SP, M.up - MS_KEEP + 4 * r);
	else
		return r;
	return t;
}
//a double into d31 , an f32 widened
static void ms_f(ms_ctx& M, u32 hr, bool wide)
{
	const u32 r = hr_reg(hr);
	const bool sp = sm_sp(hr);
	const s32 at = sp ? M.up + RT_SPILL_OFS + 8 * (s32)sm_spn(hr) : M.up - MS_KEEP + 8 + (wide ? 4 * (s32)r : 0);
	if (!wide)
		a_vldr(M.c, 31, A_SP, at);
	else if (sp || r < 2)
	{
		a_vldr_s(M.c, 0, A_SP, at);
		a_vcvt_ds(M.c, 31, 0);
	}
	else
		a_vcvt_ds(M.c, 31, r);
}
static void ms_st(ms_ctx& M, u32 s, u32 r)
{
	const u8 ty = slot_inf(s).ty;
	ms_chk(M, ty == T_I1 || ty == T_I8 ? a_strb(M.c, r, A32_BASE, ms_ofs(s)) : a_str(M.c, r, A32_BASE, ms_ofs(s)));
}
static void ms_cp(ms_ctx& M, bool dbl, u32 bd, s32 od, u32 bs, s32 os)
{
	if (dbl)
	{
		//(a slot past vldr's reach)
		if (os > 1020)
		{
			ms_chk(M, a_add(M.c, A_R0, bs, a_imm(os & ~1023)));
			bs = A_R0;
			os &= 1023;
		}
		ms_chk(M, a_vldr(M.c, 31, bs, os));
		ms_chk(M, a_vstr(M.c, 31, bd, od));
		return;
	}
	ms_chk(M, a_ldr(M.c, A_R0, bs, os));
	ms_chk(M, a_str(M.c, A_R0, bd, od));
}
static void ms_one(ms_ctx& M, u64 e, u64 w)
{
	cbuf& c = M.c;
	const u32 s = sm_slot(e), k = sm_kind(e), lo = sm_loc(e);
	if (s == S_GP)
	{
		//(the gather pipe's position : r11 - gp_fill , and the bytes behind it)
		if (k == SMK_SPILL)
			a_ldr(c, A_R0, A_SP, M.up + RT_SPILL_OFS + 8 * (s32)lo);
		a_sub(c, A_R0, A32_BASE, a_reg(k == SMK_SPILL ? (u32)A_R0 : ms_g(M, lo & 0xFF, A_R0)));
		if (k == SMK_ADD)
			a_add(c, A_R0, A_R0, a_imm((u32)w));
		ms_chk(M, (k == SMK_REG || k == SMK_SPILL || k == SMK_ADD) && a_str(c, A_R0, A32_BASE, CTX_OFS(gp_fill)));
		return;
	}
	const bool dbl = slot_inf(s).ty == T_F64;
	switch (k)
	{
	case SMK_REG:
	case SMK_WORD:
	case SMK_SPILL: {
		const u32 hr = k == SMK_SPILL ? 0u : lo & 0xFF;
		if (k == SMK_SPILL)
			ms_cp(M, dbl, A32_BASE, ms_ofs(s), A_SP, M.up + RT_SPILL_OFS + 8 * (s32)lo);
		else if (!dbl)
			ms_st(M, s, ms_g(M, hr, A_R0));
		else if (hr_reg(hr))
			ms_chk(M, a_vstr(c, hr_reg(hr), A32_BASE, ms_ofs(s)));
		else
		{
			ms_f(M, hr, false);
			ms_chk(M, a_vstr(c, 31, A32_BASE, ms_ofs(s)));
		}
		return;
	}
	case SMK_F32:
		ms_f(M, lo & 0xFF, true);
		ms_chk(M, a_vstr(c, 31, A32_BASE, ms_ofs(s)));
		return;
	case SMK_K:
		for (u32 i = 0; i < (dbl ? 2u : 1u); i++)
		{
			a_movk(c, A_R0, (u32)(w >> (32 * i)));
			if (dbl)
				ms_chk(M, a_str(c, A_R0, A32_BASE, ms_ofs(s) + 4 * (s32)i));
			else
				ms_st(M, s, A_R0);
		}
		return;
	case SMK_ADD: {
		const u32 a = ms_g(M, lo & 0xFF, A_R0);
		a_movk(c, A_R1, (u32)w);
		a_add(c, A_R0, a, a_reg(A_R1));
		ms_st(M, s, A_R0);
		return;
	}
	case SMK_HPTR: {
		const u32 a = ms_g(M, lo & 0xFF, A_R0);
		u32 b = A_R1;
		if (lo >> 8 == HR_NONE)
			a_movk(c, A_R1, (u32)w);
		else
			b = ms_g(M, lo >> 8, A_R1);
		a_sub(c, A_R0, b, a_reg(a));
		ms_st(M, s, A_R0);
		return;
	}
	case SMK_CMPS:
	case SMK_CMPU: {
		const bool ka = (lo & 0xFF) == HR_NONE;
		u32 a = A_R0, b = A_R1;
		if (ka)
			a_movk(c, A_R0, (u32)w);
		else
			a = ms_g(M, lo & 0xFF, A_R0);
		if (lo >> 8 == HR_NONE)
			a_movk(c, A_R1, ka ? 0 : (u32)w);
		else
			b = ms_g(M, lo >> 8, A_R1);
		a_cmp(c, a, a_reg(b));
		a_mov(c, A_R0, a_imm(cr_unpack(2)));
		a_mov(c, A_R0, a_imm(cr_unpack(8)), k == SMK_CMPS ? AC_LT : AC_CC);
		a_mov(c, A_R0, a_imm(cr_unpack(4)), k == SMK_CMPS ? AC_GT : AC_HI);
		a_ldrb(c, A_R1, A32_BASE, ms_ofs(S_SO));
		a_orr(c, A_R0, A_R0, a_reg(A_R1, AS_LSL, (u32)__builtin_ctz(cr_unpack(1))));
		ms_st(M, s, A_R0);
		return;
	}
	}
	ms_chk(M, false);
}
bool a32_emit_map(ectx& E, u32 id)
{
	const nfn& f = *E.f;
	const u32 p = f.smap[id], n = (u32)f.pool[p];
	bool plain = true;
	u32 nx = 0;//values other slots of the context have
	sset to = ss_none(), from = ss_none();
	for (u32 i = 0; i < n; i += sm_words(sm_kind(f.pool[p + 1 + i])))
	{
		const u64 e = f.pool[p + 1 + i];
		const u32 k = sm_kind(e);
		plain &= k <= SMK_HOME && k != SMK_SPILL && !sm_sp(sm_loc(e) & 0xFF);
		plain &= sm_slot(e) < S_GUEST_END;
		//(the plain way widens in d7 , the allocator has values there)
		plain &= k != SMK_F32 || !(f.props & P_GRA);
		if (k != SMK_CTX || sm_loc(e) == sm_slot(e))
			continue;
		nx++;
		ss_add(from, sm_loc(e));
		ss_add(to, sm_slot(e));
	}
	if (plain)
		return false;
	ms_ctx M = { E, *E.c, id, MS_KEEP };
	cbuf& c = M.c;
	//(one of them where another comes from : all of them wait on the stack)
	const bool two = (from.m[0] & to.m[0]) | (from.m[1] & to.m[1]);
	a_sub(c, A_SP, A_SP, a_imm(MS_KEEP));
	a_str(c, A_R0, A_SP, 0);
	a_str(c, A_R1, A_SP, 4);
	a_vstr(c, 0, A_SP, 8);
	if (two)
	{
		a_movk(c, A_R0, 8 * nx);
		a_sub(c, A_SP, A_SP, a_reg(A_R0));
		M.up += 8 * (s32)nx;
	}
	for (u32 q = two ? 0 : 1; q < 2; q++)
		for (u32 i = 0, j = 0; i < n; i += sm_words(sm_kind(f.pool[p + 1 + i])))
		{
			const u64 e = f.pool[p + 1 + i];
			const u32 s = sm_slot(e);
			if (sm_kind(e) != SMK_CTX || sm_loc(e) == s)
				continue;
			const s32 at = 8 * (s32)j++, os = ms_ofs(sm_loc(e));
			ms_cp(M, slot_inf(s).ty == T_F64, two && !q ? (u32)A_SP : (u32)A32_BASE, two && !q ? at : ms_ofs(s), two && q ? (u32)A_SP : (u32)A32_BASE, two && q ? at : os);
		}
	for (u32 q = 0; q < 2; q++)
		for (u32 i = 0; i < n; i += sm_words(sm_kind(f.pool[p + 1 + i])))
		{
			const u64 e = f.pool[p + 1 + i];
			const u32 k = sm_kind(e);
			if (k != SMK_CTX && k != SMK_HOME && (k == SMK_CMPS || k == SMK_CMPU) == (q != 0))
				ms_one(M, e, sm_words(k) == 2 ? f.pool[p + 2 + i] : 0);
		}
	if (two)
	{
		a_movk(c, A_R0, 8 * nx);
		a_add(c, A_SP, A_SP, a_reg(A_R0));
	}
	a_ldr(c, A_R0, A_SP, 0);
	a_ldr(c, A_R1, A_SP, 4);
	a_vldr(c, 0, A_SP, 8);
	a_add(c, A_SP, A_SP, a_imm(MS_KEEP));
	return true;
}
#endif
