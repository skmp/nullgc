//x86-64 encoder base (x64_enc.h)
#include "x64_enc.h"

constexpr xenc kXenc[XE_COUNT] = {
#define XE(n, s) xe_parse(s),
#include "x64_enc.def"
#undef XE
};
static constexpr bool xe_ok()
{
	bool ok = true;
	for (u32 i = 0; i < XE_COUNT; i++)
		if (kXenc[i].bad)
			ok = false;
	return ok;
}
static_assert(xe_ok(), "an encoding row doesn't parse (x64_enc.def)");

//---- buffer ----
bool cb_reach32(const cbuf& c, u32 ofs, u64 tgt)
{
	s64 d = (s64)(tgt - (c.at + ofs + 4));
	return d >= -0x80000000ll && d <= 0x7FFFFFFFll;
}

bool cb_rel32(cbuf& c, u32 ofs, u64 tgt)
{
	if (!cb_reach32(c, ofs, tgt))
		return false;
	cb_put32(c, ofs, (u32)(tgt - (c.at + ofs + 4)));
	return true;
}

bool cb_rel8(cbuf& c, u32 ofs, u64 tgt)
{
	s64 d = (s64)(tgt - (c.at + ofs + 1));
	if (d < -128 || d > 127)
		return false;
	if (ofs < c.cap)
		c.p[ofs] = (u8)d;
	else
		c.oflow = 1;
	return true;
}

//---- generic row emitter ----
static void modrm_m(cbuf& c, u32 reg, const xm& m)
{
	reg &= 7;
	if (m.base == XR_NONE)
	{
		//[idx*sc + disp32] or [disp32] , sib w/ base 101 mod 00
		cb_u8(c, (reg << 3) | 4);
		cb_u8(c, (m.sc << 6) | ((m.idx == XR_NONE ? 4 : (m.idx & 7)) << 3) | 5);
		cb_u32(c, (u32)m.disp);
		return;
	}
	u32 b = m.base & 7;
	u32 mod = m.disp == 0 && b != 5 ? 0 : (m.disp >= -128 && m.disp <= 127) ? 1
	                                                                        : 2;
	bool sib = m.idx != XR_NONE || b == 4;
	cb_u8(c, (mod << 6) | (reg << 3) | (sib ? 4 : b));
	if (sib)
		cb_u8(c, (m.sc << 6) | ((m.idx == XR_NONE ? 4 : (m.idx & 7)) << 3) | b);
	if (mod == 1)
		cb_u8(c, (u32)m.disp);
	else if (mod == 2)
		cb_u32(c, (u32)m.disp);
}

void x_enc(cbuf& c, const xenc& e, u32 w, u32 add, u32 reg, u32 rm, const xm* m, u64 imm)
{
	if (e.pfx)
		cb_u8(c, e.pfx);
	u32 rex = 0;
	if (e.w == 1 || (e.w == 2 && w == 64))
		rex |= 8;
	if (e.plus == 'r')
		rex |= (add >> 3) & 1;
	else if (e.form != XF_NONE)
	{
		if (e.form == XF_R)
			rex |= ((reg >> 3) & 1) << 2;
		if (m)
		{
			if (m->idx != XR_NONE)
				rex |= ((m->idx >> 3) & 1) << 1;
			if (m->base != XR_NONE)
				rex |= (m->base >> 3) & 1;
		}
		else
			rex |= (rm >> 3) & 1;
	}
	//byte forms : spl bpl sil dil exist only w/ a rex
	bool force = e.byte && ((e.byte == 1 && e.form == XF_R && reg >= 4 && reg < 8) || (!m && rm >= 4 && rm < 8));
	if (rex || force)
		cb_u8(c, 0x40 | rex);
	for (u32 i = 0; i + 1 < e.nop; i++)
		cb_u8(c, e.op[i]);
	cb_u8(c, e.op[e.nop - 1] + (e.plus == 'r' ? (add & 7) : add));
	if (e.form != XF_NONE)
	{
		u32 r = e.form == XF_R ? reg : e.dig + reg;
		if (m)
			modrm_m(c, r, *m);
		else
			cb_u8(c, 0xC0 | ((r & 7) << 3) | (rm & 7));
	}
	for (u32 i = 0; i < e.imm; i++)
		cb_u8(c, (u32)(imm >> (i * 8)));
	for (u32 i = 0; i < e.rel; i++)
		cb_u8(c, 0);
}

#define E(n) kXenc[XE_##n]

//---- typed ----
static bool s8_ok(s64 v)
{
	return v >= -128 && v <= 127;
}

void x_mov(cbuf& c, u32 w, u32 d, u32 s)
{
	x_enc(c, E(mov_mr), w, 0, s, d, 0, 0);
}

void x_mov_ri(cbuf& c, u32 w, u32 d, u64 v)
{
	if (w != 64 || v <= 0xFFFFFFFFull)
		x_enc(c, E(mov_oi), 32, d, 0, 0, 0, (u32)v);
	else if ((s64)v >= -0x80000000ll && (s64)v <= 0x7FFFFFFFll)
		x_enc(c, E(mov_mi), 64, 0, 0, d, 0, (u32)v);
	else
		x_enc(c, E(mov_oi64), 64, d, 0, 0, 0, v);
}

void x_ld(cbuf& c, u32 w, u32 d, const xm& m)
{
	x_enc(c, E(mov_rm), w, 0, d, 0, &m, 0);
}

void x_st(cbuf& c, u32 w, const xm& m, u32 s)
{
	x_enc(c, E(mov_mr), w, 0, s, 0, &m, 0);
}

void x_st_i(cbuf& c, u32 w, const xm& m, s32 v)
{
	x_enc(c, E(mov_mi), w, 0, 0, 0, &m, (u32)v);
}

void x_alu(cbuf& c, u32 op, u32 w, u32 d, u32 s)
{
	x_enc(c, E(alu_mr), w, op, s, d, 0, 0);
}

void x_alu_ri(cbuf& c, u32 op, u32 w, u32 d, s32 v)
{
	if (s8_ok(v))
		x_enc(c, E(alu_mi8), w, 0, op >> 3, d, 0, (u32)v);
	else
		x_enc(c, E(alu_mi), w, 0, op >> 3, d, 0, (u32)v);
}

void x_alu_rm(cbuf& c, u32 op, u32 w, u32 d, const xm& m)
{
	x_enc(c, E(alu_rm), w, op, d, 0, &m, 0);
}

void x_alu_mr(cbuf& c, u32 op, u32 w, const xm& m, u32 s)
{
	x_enc(c, E(alu_mr), w, op, s, 0, &m, 0);
}

void x_alu_mi(cbuf& c, u32 op, u32 w, const xm& m, s32 v)
{
	if (s8_ok(v))
		x_enc(c, E(alu_mi8), w, 0, op >> 3, 0, &m, (u32)v);
	else
		x_enc(c, E(alu_mi), w, 0, op >> 3, 0, &m, (u32)v);
}

void x_test(cbuf& c, u32 w, u32 a, u32 b)
{
	x_enc(c, E(test_mr), w, 0, b, a, 0, 0);
}

void x_lea(cbuf& c, u32 w, u32 d, const xm& m)
{
	x_enc(c, E(lea), w, 0, d, 0, &m, 0);
}

void x_shift(cbuf& c, u32 op, u32 w, u32 d)
{
	x_enc(c, E(shf_m1), w, 0, op, d, 0, 0);
}

void x_shift_i(cbuf& c, u32 op, u32 w, u32 d, u32 n)
{
	x_enc(c, E(shf_mi), w, 0, op, d, 0, n & (w == 64 ? 63 : 31));
}

void x_neg(cbuf& c, u32 w, u32 d)
{
	x_enc(c, E(neg), w, 0, 0, d, 0, 0);
}

void x_not(cbuf& c, u32 w, u32 d)
{
	x_enc(c, E(not), w, 0, 0, d, 0, 0);
}

void x_setcc(cbuf& c, u32 cc, u32 d)
{
	x_enc(c, E(setcc), 32, cc & 15, 0, d, 0, 0);
}

void x_movzx8(cbuf& c, u32 d, u32 s)
{
	x_enc(c, E(movzx8), 32, 0, d, s, 0, 0);
}

//---- x64 module ----
void x_test_ri(cbuf& c, u32 w, u32 a, u32 v)
{
	x_enc(c, E(test_mi), w, 0, 0, a, 0, v);
}

void x_imul(cbuf& c, u32 w, u32 d, u32 s)
{
	x_enc(c, E(imul_rm), w, 0, d, s, 0, 0);
}

void x_imul_ri(cbuf& c, u32 w, u32 d, u32 s, s32 v)
{
	if (s8_ok(v))
		x_enc(c, E(imul_rmi8), w, 0, d, s, 0, (u32)v);
	else
		x_enc(c, E(imul_rmi), w, 0, d, s, 0, (u32)v);
}

void x_grp3(cbuf& c, u32 op, u32 w, u32 r)
{
	x_enc(c, E(grp3), w, 0, op, r, 0, 0);
}

void x_cdq(cbuf& c)
{
	x_enc(c, E(cdq), 32, 0, 0, 0, 0, 0);
}

void x_cmov(cbuf& c, u32 cc, u32 w, u32 d, u32 s)
{
	x_enc(c, E(cmov), w, cc & 15, d, s, 0, 0);
}

void x_bsr(cbuf& c, u32 w, u32 d, u32 s)
{
	x_enc(c, E(bsr), w, 0, d, s, 0, 0);
}

void x_bt_i(cbuf& c, u32 w, u32 r, u32 k)
{
	x_enc(c, E(bt_mi), w, 0, 0, r, 0, k & (w == 64 ? 63 : 31));
}

void x_movsx8(cbuf& c, u32 d, u32 s)
{
	x_enc(c, E(movsx8), 32, 0, d, s, 0, 0);
}

void x_movsx16(cbuf& c, u32 d, u32 s)
{
	x_enc(c, E(movsx16), 32, 0, d, s, 0, 0);
}

void x_movzx16(cbuf& c, u32 d, u32 s)
{
	x_enc(c, E(movzx16), 32, 0, d, s, 0, 0);
}

void x_movsxd(cbuf& c, u32 d, u32 s)
{
	x_enc(c, E(movsxd), 64, 0, d, s, 0, 0);
}

void x_ld8zx(cbuf& c, u32 d, const xm& m)
{
	x_enc(c, E(movzx8), 32, 0, d, 0, &m, 0);
}

void x_st8(cbuf& c, const xm& m, u32 s)
{
	x_enc(c, E(mov8_mr), 32, 0, s, 0, &m, 0);
}

void x_st8_i(cbuf& c, const xm& m, u32 v)
{
	x_enc(c, E(mov8_mi), 32, 0, 0, 0, &m, v & 0xFF);
}

void x_setcc_m(cbuf& c, u32 cc, const xm& m)
{
	x_enc(c, E(setcc), 32, cc & 15, 0, 0, &m, 0);
}

void x_movsd_ld(cbuf& c, u32 d, const xm& m)
{
	x_enc(c, E(movsd_rm), 32, 0, d, 0, &m, 0);
}

void x_movsd_st(cbuf& c, const xm& m, u32 s)
{
	x_enc(c, E(movsd_mr), 32, 0, s, 0, &m, 0);
}

void x_movaps(cbuf& c, u32 d, u32 s)
{
	x_enc(c, E(movaps), 32, 0, d, s, 0, 0);
}

u32 x_jcc8(cbuf& c, u32 cc)
{
	x_enc(c, E(jcc_d8), 64, cc & 15, 0, 0, 0, 0);
	return c.len - 1;
}

u32 x_jmp8(cbuf& c)
{
	x_enc(c, E(jmp_d8), 64, 0, 0, 0, 0, 0);
	return c.len - 1;
}

void x_push(cbuf& c, u32 r)
{
	x_enc(c, E(push), 64, r, 0, 0, 0, 0);
}

void x_pop(cbuf& c, u32 r)
{
	x_enc(c, E(pop), 64, r, 0, 0, 0, 0);
}

bool x_call(cbuf& c, u64 tgt)
{
	x_enc(c, E(call_d), 64, 0, 0, 0, 0, 0);
	if (cb_rel32(c, c.len - 4, tgt))
		return true;
	c.oflow = 1;
	return false;
}

bool x_jmp(cbuf& c, u64 tgt)
{
	x_enc(c, E(jmp_d), 64, 0, 0, 0, 0, 0);
	if (cb_rel32(c, c.len - 4, tgt))
		return true;
	c.oflow = 1;
	return false;
}

void x_call_r(cbuf& c, u32 r)
{
	x_enc(c, E(call_m), 64, 0, 0, r, 0, 0);
}

void x_jmp_r(cbuf& c, u32 r)
{
	x_enc(c, E(jmp_m), 64, 0, 0, r, 0, 0);
}

void x_call_m(cbuf& c, const xm& m)
{
	x_enc(c, E(call_m), 64, 0, 0, 0, &m, 0);
}

void x_jmp_m(cbuf& c, const xm& m)
{
	x_enc(c, E(jmp_m), 64, 0, 0, 0, &m, 0);
}

u32 x_jcc32(cbuf& c, u32 cc)
{
	x_enc(c, E(jcc_d), 64, cc & 15, 0, 0, 0, 0);
	return c.len - 4;
}

u32 x_jmp32(cbuf& c)
{
	x_enc(c, E(jmp_d), 64, 0, 0, 0, 0, 0);
	return c.len - 4;
}

bool x_jcc(cbuf& c, u32 cc, u64 tgt)
{
	s64 d8 = (s64)(tgt - (cb_pc(c) + 2));
	if (s8_ok(d8))
	{
		x_enc(c, E(jcc_d8), 64, cc & 15, 0, 0, 0, 0);
		return cb_rel8(c, c.len - 1, tgt);
	}
	u32 f = x_jcc32(c, cc);
	if (cb_rel32(c, f, tgt))
		return true;
	c.oflow = 1;
	return false;
}

void x_ret(cbuf& c)
{
	x_enc(c, E(ret), 64, 0, 0, 0, 0, 0);
}

void x_int3(cbuf& c)
{
	x_enc(c, E(int3), 64, 0, 0, 0, 0, 0);
}

void x_nop(cbuf& c, u32 n)
{
	//intel's recommended forms , 1 .. 9 bytes
	static const u8 nops[9][9] = {
		{ 0x90 },
		{ 0x66, 0x90 },
		{ 0x0F, 0x1F, 0x00 },
		{ 0x0F, 0x1F, 0x40, 0x00 },
		{ 0x0F, 0x1F, 0x44, 0x00, 0x00 },
		{ 0x66, 0x0F, 0x1F, 0x44, 0x00, 0x00 },
		{ 0x0F, 0x1F, 0x80, 0x00, 0x00, 0x00, 0x00 },
		{ 0x0F, 0x1F, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00 },
		{ 0x66, 0x0F, 0x1F, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00 },
	};
	while (n)
	{
		u32 k = n > 9 ? 9 : n;
		for (u32 i = 0; i < k; i++)
			cb_u8(c, nops[k - 1][i]);
		n -= k;
	}
}
