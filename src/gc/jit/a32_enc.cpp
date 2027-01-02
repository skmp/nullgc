//A32 encoder (a32_enc.h)
#include "a32_enc.h"

constexpr aenc kAenc[AE_COUNT] = {
#define AE(n, s) ae_parse(s),
#include "a32_enc.def"
#undef AE
};
const char* const kAeName[AE_COUNT] = {
#define AE(n, s) #n,
#include "a32_enc.def"
#undef AE
};
static constexpr bool ae_ok()
{
	bool ok = true;
	for (u32 i = 0; i < AE_COUNT; i++)
		if (kAenc[i].bad)
			ok = false;
	return ok;
}
static_assert(ae_ok(), "an encoding row doesn't parse , hasn't 32 positions or has overlapping fields (a32_enc.def)");
static_assert(a32_modimm(0xFF) == 0xFF && a32_modimm(0x3FC) == 0xFFF && a32_modimm(0xFF000000) == 0x4FF && a32_modimm(0xF000000F) == 0x2FF && a32_modimm(0x101) == -1, "modimm");

//---- immediates ----
bool a32_imm_ok(u32 op, u32 v)
{
	bool m = a32_modimm(v) >= 0;
	switch (op)
	{
	case OP_a32_add:
	case OP_a32_sub:
		return m || a32_modimm(0 - v) >= 0;
	case OP_a32_adds:
	case OP_a32_subs:
		//the other one's C differs only for 0
		return m || (v != 0 && a32_modimm(0 - v) >= 0);
	case OP_a32_adcs:
	case OP_a32_sbcs:
		//adc(a , k , C) == sbc(a , ~k , C) , result and C
		return m || a32_modimm(~v) >= 0;
	case OP_a32_and:
		return m || a32_modimm(~v) >= 0;
	case OP_a32_cmp:
		return m || (v != 0 && a32_modimm(0 - v) >= 0);
	case OP_a32_orr:
	case OP_a32_eor:
	case OP_a32_bic:
	case OP_a32_rsb:
	case OP_a32_rsbs:
	case OP_a32_tst:
	case OP_a32_mvn:
		return m;
	//mov<cc> / mvn<cc>
	case OP_a32_csel:
		return m || a32_modimm(~v) >= 0;
	//shift counts (lsl #0 is mov , counts >= 32 fold in select)
	case OP_a32_lsl:
	case OP_a32_lsr:
	case OP_a32_asr:
	case OP_a32_ror:
	case OP_a32_lsls:
	case OP_a32_lsrs:
		return v < 32;
	case OP_h_const:
		return true;
	}
	return false;
}

//---- generic row emitter ----
//v's bits into the positions of m , lowest first
static INLINE u32 dep(u32 m, u32 v)
{
	u32 w = 0;
	while (m)
	{
		u32 b = m & (0 - m);
		if (v & 1)
			w |= b;
		v >>= 1;
		m &= m - 1;
	}
	return w;
}

bool a_word(const aenc& e, std::initializer_list<af> v, u32* w)
{
	u32 r = e.key;
	bool ok = !e.bad;
	for (const af& x : v)
	{
		u32 f = af_of(x.f);
		u32 m = f < AF_NUM ? e.fm[f] : 0;
		u32 n = __builtin_popcount(m);
		//a letter the row hasn't takes only 0 , a value must fit
		if (n < 32 && (x.v >> n) != 0)
			ok = false;
		r |= dep(m, x.v);
	}
	*w = r;
	return ok;
}

bool a_enc(cbuf& c, const aenc& e, std::initializer_list<af> v)
{
	u32 w;
	if (!a_word(e, v, &w))
	{
		c.oflow = 1;
		return false;
	}
	cb_u32(c, w);
	return true;
}

static bool fail(cbuf& c)
{
	c.oflow = 1;
	return false;
}

#define E(n) kAenc[AE_##n]

//---- data processing ----
static INLINE bool dp_test(u32 op)
{
	return op >= AD_TST && op <= AD_CMN;
}

bool a_dp_i(cbuf& c, u32 op, u32 s, u32 rd, u32 rn, u32 v, u32 cc)
{
	s32 m = a32_modimm(v);
	if (m < 0)
		return fail(c);
	if (dp_test(op))
		s = 1, rd = 0;
	if (op == AD_MOV || op == AD_MVN)
		rn = 0;
	return a_enc(c, E(dp_i), { { 'c', cc }, { 'o', op }, { 's', s }, { 'n', rn }, { 'd', rd }, { 'i', (u32)m } });
}

bool a_dp_r(cbuf& c, u32 op, u32 s, u32 rd, u32 rn, u32 rm, u32 sh, u32 n, u32 cc)
{
	if (dp_test(op))
		s = 1, rd = 0;
	if (op == AD_MOV || op == AD_MVN)
		rn = 0;
	//rm alone ; lsr / asr #32 are amount 0 ; rrx is ror #0
	if (sh == AS_RRX)
		sh = AS_ROR, n = 0;
	else if (n == 0)
		sh = AS_LSL;
	else if (n == 32 && (sh == AS_LSR || sh == AS_ASR))
		n = 0;
	else if (n > 31 || sh > AS_ROR)
		return fail(c);
	return a_enc(c, E(dp_r), { { 'c', cc }, { 'o', op }, { 's', s }, { 'n', rn }, { 'd', rd }, { 'h', n }, { 'y', sh }, { 'm', rm } });
}

bool a_dp_rr(cbuf& c, u32 op, u32 s, u32 rd, u32 rn, u32 rm, u32 sh, u32 rs, u32 cc)
{
	if (dp_test(op))
		s = 1, rd = 0;
	if (op == AD_MOV || op == AD_MVN)
		rn = 0;
	if (sh > AS_ROR)
		return fail(c);
	return a_enc(c, E(dp_rr), { { 'c', cc }, { 'o', op }, { 's', s }, { 'n', rn }, { 'd', rd }, { 'a', rs }, { 'y', sh }, { 'm', rm } });
}

bool a_dp(cbuf& c, u32 op, u32 s, u32 rd, u32 rn, const a_op2& o, u32 cc)
{
	if (o.k == AO_IMM)
		return a_dp_i(c, op, s, rd, rn, o.v, cc);
	if (o.k == AO_REG)
		return a_dp_r(c, op, s, rd, rn, o.rm, o.sh, o.v, cc);
	return a_dp_rr(c, op, s, rd, rn, o.rm, o.sh, o.rs, cc);
}

//---- constants ----
void a_movw(cbuf& c, u32 rd, u32 v, u32 cc)
{
	a_enc(c, E(movw), { { 'c', cc }, { 'd', rd }, { 'i', v } });
}

void a_movt(cbuf& c, u32 rd, u32 v, u32 cc)
{
	a_enc(c, E(movt), { { 'c', cc }, { 'd', rd }, { 'i', v } });
}

u32 a_movk(cbuf& c, u32 rd, u32 v, u32 cc)
{
	if (a32_modimm(v) >= 0 || a32_modimm(~v) >= 0)
	{
		if (a32_modimm(v) >= 0)
			a_mov(c, rd, a_imm(v), cc);
		else
			a_mvn(c, rd, a_imm(~v), cc);
		return 1;
	}
	a_movw(c, rd, v & 0xFFFF, cc);
	if (v >> 16 == 0)
		return 1;
	a_movt(c, rd, v >> 16, cc);
	return 2;
}

//---- multiplies , misc ----
void a_mul(cbuf& c, u32 rd, u32 rn, u32 rm, u32 cc)
{
	a_enc(c, E(mul), { { 'c', cc }, { 'd', rd }, { 'm', rm }, { 'n', rn } });
}

void a_mla(cbuf& c, u32 rd, u32 rn, u32 rm, u32 ra, u32 cc)
{
	a_enc(c, E(mla), { { 'c', cc }, { 'd', rd }, { 'a', ra }, { 'm', rm }, { 'n', rn } });
}

void a_smull(cbuf& c, u32 lo, u32 hi, u32 rn, u32 rm, u32 cc)
{
	a_enc(c, E(smull), { { 'c', cc }, { 'a', hi }, { 'd', lo }, { 'm', rm }, { 'n', rn } });
}

void a_umull(cbuf& c, u32 lo, u32 hi, u32 rn, u32 rm, u32 cc)
{
	a_enc(c, E(umull), { { 'c', cc }, { 'a', hi }, { 'd', lo }, { 'm', rm }, { 'n', rn } });
}

void a_clz(cbuf& c, u32 rd, u32 rm, u32 cc)
{
	a_enc(c, E(clz), { { 'c', cc }, { 'd', rd }, { 'm', rm } });
}

void a_sxtb(cbuf& c, u32 rd, u32 rm, u32 cc)
{
	a_enc(c, E(sxtb), { { 'c', cc }, { 'd', rd }, { 'm', rm } });
}

void a_sxth(cbuf& c, u32 rd, u32 rm, u32 cc)
{
	a_enc(c, E(sxth), { { 'c', cc }, { 'd', rd }, { 'm', rm } });
}

void a_uxtb(cbuf& c, u32 rd, u32 rm, u32 cc)
{
	a_enc(c, E(uxtb), { { 'c', cc }, { 'd', rd }, { 'm', rm } });
}

void a_uxth(cbuf& c, u32 rd, u32 rm, u32 cc)
{
	a_enc(c, E(uxth), { { 'c', cc }, { 'd', rd }, { 'm', rm } });
}

static bool bf_ok(u32 lsb, u32 w)
{
	return lsb < 32 && w >= 1 && w <= 32 - lsb;
}

bool a_ubfx(cbuf& c, u32 rd, u32 rn, u32 lsb, u32 w, u32 cc)
{
	if (!bf_ok(lsb, w))
		return fail(c);
	return a_enc(c, E(ubfx), { { 'c', cc }, { 'i', w - 1 }, { 'd', rd }, { 'h', lsb }, { 'n', rn } });
}

bool a_sbfx(cbuf& c, u32 rd, u32 rn, u32 lsb, u32 w, u32 cc)
{
	if (!bf_ok(lsb, w))
		return fail(c);
	return a_enc(c, E(sbfx), { { 'c', cc }, { 'i', w - 1 }, { 'd', rd }, { 'h', lsb }, { 'n', rn } });
}

bool a_bfi(cbuf& c, u32 rd, u32 rn, u32 lsb, u32 w, u32 cc)
{
	//rn = pc is bfc
	if (!bf_ok(lsb, w) || rn == A_PC)
		return fail(c);
	return a_enc(c, E(bfi), { { 'c', cc }, { 'i', lsb + w - 1 }, { 'd', rd }, { 'h', lsb }, { 'n', rn } });
}

bool a_bfc(cbuf& c, u32 rd, u32 lsb, u32 w, u32 cc)
{
	if (!bf_ok(lsb, w))
		return fail(c);
	return a_enc(c, E(bfc), { { 'c', cc }, { 'i', lsb + w - 1 }, { 'd', rd }, { 'h', lsb } });
}

//---- loads / stores ----
//imm12 forms , pw : 2 offset , 3 pre (writeback) , 0 post
static bool ls12(cbuf& c, const aenc& e, u32 rt, u32 rn, s32 ofs, u32 pw, u32 cc)
{
	u32 a = ofs < 0 ? 0u - (u32)ofs : (u32)ofs;
	if (a > 4095)
		return fail(c);
	return a_enc(c, e, { { 'c', cc }, { 'p', pw >> 1 }, { 'u', ofs >= 0 }, { 'w', pw & 1 }, { 'n', rn }, { 't', rt }, { 'i', a } });
}
//imm8 (misc) forms
static bool ls8(cbuf& c, const aenc& e, u32 rt, u32 rn, s32 ofs, u32 cc, u32 p = 1)
{
	u32 a = ofs < 0 ? 0u - (u32)ofs : (u32)ofs;
	if (a > 255)
		return fail(c);
	return a_enc(c, e, { { 'c', cc }, { 'p', p }, { 'u', ofs >= 0 }, { 'n', rn }, { 't', rt }, { 'i', a } });
}
static bool lsr(cbuf& c, const aenc& e, u32 rt, u32 rn, const a_idx& x, u32 cc)
{
	u32 sh = x.sh, n = x.n;
	if (sh == AS_RRX)
		sh = AS_ROR, n = 0;
	else if (n == 0)
		sh = AS_LSL;
	else if (n == 32 && (sh == AS_LSR || sh == AS_ASR))
		n = 0;
	else if (n > 31 || sh > AS_ROR)
		return fail(c);
	return a_enc(c, e, { { 'c', cc }, { 'p', 1 }, { 'u', !x.sub }, { 'n', rn }, { 't', rt }, { 'h', n }, { 'y', sh }, { 'm', x.rm } });
}

bool a_ldr(cbuf& c, u32 rt, u32 rn, s32 ofs, u32 cc)
{
	return ls12(c, E(ldr_i), rt, rn, ofs, 2, cc);
}
bool a_str(cbuf& c, u32 rt, u32 rn, s32 ofs, u32 cc)
{
	return ls12(c, E(str_i), rt, rn, ofs, 2, cc);
}
bool a_ldrb(cbuf& c, u32 rt, u32 rn, s32 ofs, u32 cc)
{
	return ls12(c, E(ldrb_i), rt, rn, ofs, 2, cc);
}
bool a_strb(cbuf& c, u32 rt, u32 rn, s32 ofs, u32 cc)
{
	return ls12(c, E(strb_i), rt, rn, ofs, 2, cc);
}
bool a_str_pre(cbuf& c, u32 rt, u32 rn, s32 ofs, u32 cc)
{
	return ls12(c, E(str_i), rt, rn, ofs, 3, cc);
}
bool a_ldr_post(cbuf& c, u32 rt, u32 rn, s32 ofs, u32 cc)
{
	return ls12(c, E(ldr_i), rt, rn, ofs, 0, cc);
}
bool a_ldrh(cbuf& c, u32 rt, u32 rn, s32 ofs, u32 cc)
{
	return ls8(c, E(ldrh), rt, rn, ofs, cc);
}
bool a_pld(cbuf& c, u32 rn, s32 ofs)
{
	const u32 a = ofs < 0 ? 0u - (u32)ofs : (u32)ofs;
	if (a > 4095)
		return fail(c);
	return a_enc(c, E(pld_i), { { 'u', ofs >= 0 }, { 'n', rn }, { 'i', a } });
}
bool a_strh(cbuf& c, u32 rt, u32 rn, s32 ofs, u32 cc)
{
	return ls8(c, E(strh), rt, rn, ofs, cc);
}
bool a_strh_post(cbuf& c, u32 rt, u32 rn, s32 ofs, u32 cc)
{
	return ls8(c, E(strh), rt, rn, ofs, cc, 0);
}
bool a_ldrsh(cbuf& c, u32 rt, u32 rn, s32 ofs, u32 cc)
{
	return ls8(c, E(ldrsh), rt, rn, ofs, cc);
}
bool a_ldrsb(cbuf& c, u32 rt, u32 rn, s32 ofs, u32 cc)
{
	return ls8(c, E(ldrsb), rt, rn, ofs, cc);
}
bool a_ldrd(cbuf& c, u32 rt, u32 rn, s32 ofs, u32 cc)
{
	if ((rt & 1) || rt == A_LR)
		return fail(c);
	return ls8(c, E(ldrd), rt, rn, ofs, cc);
}
bool a_strd(cbuf& c, u32 rt, u32 rn, s32 ofs, u32 cc)
{
	if ((rt & 1) || rt == A_LR)
		return fail(c);
	return ls8(c, E(strd), rt, rn, ofs, cc);
}
bool a_ldr(cbuf& c, u32 rt, u32 rn, const a_idx& x, u32 cc)
{
	return lsr(c, E(ldr_r), rt, rn, x, cc);
}
bool a_str(cbuf& c, u32 rt, u32 rn, const a_idx& x, u32 cc)
{
	return lsr(c, E(str_r), rt, rn, x, cc);
}
bool a_ldrb(cbuf& c, u32 rt, u32 rn, const a_idx& x, u32 cc)
{
	return lsr(c, E(ldrb_r), rt, rn, x, cc);
}
bool a_strb(cbuf& c, u32 rt, u32 rn, const a_idx& x, u32 cc)
{
	return lsr(c, E(strb_r), rt, rn, x, cc);
}

static bool lsm(cbuf& c, const aenc& e, u32 rn, u32 mode, bool wb, u32 list, u32 cc)
{
	if (!list || list > 0xFFFF || mode > AM_IB)
		return fail(c);
	return a_enc(c, e, { { 'c', cc }, { 'p', mode >> 1 }, { 'u', mode & 1 }, { 'w', wb }, { 'n', rn }, { 'l', list } });
}
bool a_ldm(cbuf& c, u32 rn, u32 mode, bool wb, u32 list, u32 cc)
{
	return lsm(c, E(ldm), rn, mode, wb, list, cc);
}
bool a_stm(cbuf& c, u32 rn, u32 mode, bool wb, u32 list, u32 cc)
{
	return lsm(c, E(stm), rn, mode, wb, list, cc);
}
bool a_push(cbuf& c, u32 list, u32 cc)
{
	if (list && !(list & (list - 1)))
		return a_str_pre(c, __builtin_ctz(list), A_SP, -4, cc);
	return a_stm(c, A_SP, AM_DB, true, list, cc);
}
bool a_pop(cbuf& c, u32 list, u32 cc)
{
	if (list && !(list & (list - 1)))
		return a_ldr_post(c, __builtin_ctz(list), A_SP, 4, cc);
	return a_ldm(c, A_SP, AM_IA, true, list, cc);
}

//---- vfp ----
//d registers : Vd = r & 15 , D = r >> 4 (the split field 'D:d' does it) ; s registers : Vd = r >> 1 , D = r & 1
static bool vls(cbuf& c, const aenc& e, u32 vd, u32 vD, u32 rn, s32 ofs, u32 cc)
{
	u32 a = ofs < 0 ? 0u - (u32)ofs : (u32)ofs;
	if (a > 1020 || (a & 3))
		return fail(c);
	return a_enc(c, e, { { 'c', cc }, { 'u', ofs >= 0 }, { 'D', vD }, { 'n', rn }, { 'd', vd }, { 'i', a >> 2 } });
}
bool a_vldr(cbuf& c, u32 dd, u32 rn, s32 ofs, u32 cc)
{
	return dd < 32 ? vls(c, E(vldr_d), dd & 15, dd >> 4, rn, ofs, cc) : fail(c);
}
bool a_vstr(cbuf& c, u32 dd, u32 rn, s32 ofs, u32 cc)
{
	return dd < 32 ? vls(c, E(vstr_d), dd & 15, dd >> 4, rn, ofs, cc) : fail(c);
}
bool a_vldr_s(cbuf& c, u32 sd, u32 rn, s32 ofs, u32 cc)
{
	return sd < 32 ? vls(c, E(vldr_s), sd >> 1, sd & 1, rn, ofs, cc) : fail(c);
}
bool a_vstr_s(cbuf& c, u32 sd, u32 rn, s32 ofs, u32 cc)
{
	return sd < 32 ? vls(c, E(vstr_s), sd >> 1, sd & 1, rn, ofs, cc) : fail(c);
}
void a_vmov_dd(cbuf& c, u32 dd, u32 dm, u32 cc)
{
	a_enc(c, E(vmov_dd), { { 'c', cc }, { 'D', dd >> 4 }, { 'd', dd & 15 }, { 'M', dm >> 4 }, { 'm', dm & 15 } });
}
void a_vmov_ss(cbuf& c, u32 sd, u32 sm, u32 cc)
{
	a_enc(c, E(vmov_ss), { { 'c', cc }, { 'D', sd & 1 }, { 'd', sd >> 1 }, { 'M', sm & 1 }, { 'm', sm >> 1 } });
}
void a_vmov_sr(cbuf& c, u32 sn, u32 rt, u32 cc)
{
	a_enc(c, E(vmov_sr), { { 'c', cc }, { 'n', sn >> 1 }, { 'N', sn & 1 }, { 't', rt } });
}
void a_vmov_rs(cbuf& c, u32 rt, u32 sn, u32 cc)
{
	a_enc(c, E(vmov_rs), { { 'c', cc }, { 'n', sn >> 1 }, { 'N', sn & 1 }, { 't', rt } });
}
void a_vmov_drr(cbuf& c, u32 dm, u32 rt, u32 rt2, u32 cc)
{
	a_enc(c, E(vmov_drr), { { 'c', cc }, { 'a', rt2 }, { 't', rt }, { 'M', dm >> 4 }, { 'm', dm & 15 } });
}
void a_vmov_rrd(cbuf& c, u32 rt, u32 rt2, u32 dm, u32 cc)
{
	a_enc(c, E(vmov_rrd), { { 'c', cc }, { 'a', rt2 }, { 't', rt }, { 'M', dm >> 4 }, { 'm', dm & 15 } });
}
static bool vlsm(cbuf& c, const aenc& e, u32 rn, u32 mode, bool wb, u32 first, u32 n, u32 cc)
{
	//ia (wb or not) , db (wb : db w/o it is vldr / vstr)
	if (n < 1 || n > 16 || first + n > 32 || !(mode == AM_IA || (mode == AM_DB && wb)))
		return fail(c);
	return a_enc(c, e, { { 'c', cc }, { 'p', mode >> 1 }, { 'u', mode & 1 }, { 'D', first >> 4 }, { 'w', wb }, { 'n', rn }, { 'd', first & 15 }, { 'i', 2 * n } });
}
bool a_vldm(cbuf& c, u32 rn, u32 mode, bool wb, u32 first, u32 n, u32 cc)
{
	return vlsm(c, E(vldm_d), rn, mode, wb, first, n, cc);
}
bool a_vstm(cbuf& c, u32 rn, u32 mode, bool wb, u32 first, u32 n, u32 cc)
{
	return vlsm(c, E(vstm_d), rn, mode, wb, first, n, cc);
}
bool a_vpush(cbuf& c, u32 first, u32 n, u32 cc)
{
	return a_vstm(c, A_SP, AM_DB, true, first, n, cc);
}
bool a_vpop(cbuf& c, u32 first, u32 n, u32 cc)
{
	return a_vldm(c, A_SP, AM_IA, true, first, n, cc);
}

//---- branches ----
static INLINE u32 imm24(u64 at, u64 tgt)
{
	return (u32)((tgt - (at + 8)) >> 2) & 0xFFFFFF;
}
bool a_b(cbuf& c, u64 tgt, u32 cc)
{
	if (!a32_reach24(cb_pc(c), tgt))
		return fail(c);
	return a_enc(c, E(b), { { 'c', cc }, { 'b', imm24(cb_pc(c), tgt) } });
}
bool a_bl(cbuf& c, u64 tgt, u32 cc)
{
	if (!a32_reach24(cb_pc(c), tgt))
		return fail(c);
	return a_enc(c, E(bl), { { 'c', cc }, { 'b', imm24(cb_pc(c), tgt) } });
}
u32 a_b_fwd(cbuf& c, u32 cc)
{
	u32 o = c.len;
	a_enc(c, E(b), { { 'c', cc }, { 'b', 0 } });
	return o;
}
bool a_patch_b(cbuf& c, u32 ofs, u64 tgt)
{
	u64 at = c.at + ofs;
	if (!a32_reach24(at, tgt))
		return fail(c);
	cb_put32(c, ofs, (cb_get32(c, ofs) & 0xFF000000) | imm24(at, tgt));
	return true;
}
void a_bx(cbuf& c, u32 rm, u32 cc)
{
	a_enc(c, E(bx), { { 'c', cc }, { 'm', rm } });
}
void a_blx(cbuf& c, u32 rm, u32 cc)
{
	a_enc(c, E(blx_r), { { 'c', cc }, { 'm', rm } });
}
u32 a_call(cbuf& c, u64 fn, u32 cc)
{
	if (!(fn & 1) && a32_reach24(cb_pc(c), fn))
	{
		a_bl(c, fn, cc);
		return 1;
	}
	a_movw(c, A32_IP, (u32)fn & 0xFFFF, cc);
	a_movt(c, A32_IP, ((u32)fn >> 16) & 0xFFFF, cc);
	a_blx(c, A32_IP, cc);
	return 3;
}
bool a_adr(cbuf& c, u32 rd, u64 tgt, u32 cc)
{
	s64 d = (s64)(tgt - (cb_pc(c) + 8));
	if (d >= 0 && a32_modimm((u32)d) >= 0 && d < (1ll << 32))
		return a_dp_i(c, AD_ADD, 0, rd, A_PC, (u32)d, cc);
	if (d < 0 && -d < (1ll << 32) && a32_modimm((u32)-d) >= 0)
		return a_dp_i(c, AD_SUB, 0, rd, A_PC, (u32)-d, cc);
	return fail(c);
}
bool a_ldr_lit(cbuf& c, u32 rt, u64 tgt, u32 cc)
{
	s64 d = (s64)(tgt - (cb_pc(c) + 8));
	if (d < -4095 || d > 4095)
		return fail(c);
	return a_ldr(c, rt, A_PC, (s32)d, cc);
}
void a_udf(cbuf& c, u32 imm16)
{
	a_enc(c, E(udf), { { 'i', imm16 & 0xFFFF } });
}
void a_nop(cbuf& c, u32 cc)
{
	a_enc(c, E(nop), { { 'c', cc } });
}

//---- literal pool ----
void ap_init(apool& p)
{
	p.nw = p.nu = 0;
	p.old_l = p.old_v = ~0u;
	p.flushes = p.words = 0;
}

static bool ap_use(cbuf& c, apool& p, u32 wi, bool v)
{
	p.u[p.nu].at = c.len;
	p.u[p.nu].wi = (u16)wi;
	p.u[p.nu].v = v;
	p.nu++;
	if (v && p.old_v == ~0u)
		p.old_v = c.len;
	if (!v && p.old_l == ~0u)
		p.old_l = c.len;
	return true;
}

bool ap_ldr(cbuf& c, apool& p, u32 rt, u32 v, u32 cc)
{
	u32 wi = p.nw;
	for (u32 i = 0; i < p.nw && wi == p.nw; i++)
		if (p.wk[i] == 0 && p.w[i] == v)
			wi = i;
	if (p.nu >= AP_MAXU || (wi == p.nw && p.nw >= AP_MAXW))
		return false;
	if (wi == p.nw)
	{
		p.w[p.nw] = v;
		p.wk[p.nw++] = 0;
	}
	ap_use(c, p, wi, false);
	//[pc , #0] , patched at the flush
	return ls12(c, E(ldr_i), rt, A_PC, 0, 2, cc);
}

bool ap_vldr(cbuf& c, apool& p, u32 dd, u64 v, u32 cc)
{
	u32 wi = p.nw;
	for (u32 i = 0; i + 1 < p.nw && wi == p.nw; i++)
		if (p.wk[i] == 1 && p.w[i] == (u32)v && p.w[i + 1] == (u32)(v >> 32))
			wi = i;
	if (p.nu >= AP_MAXU || (wi == p.nw && p.nw + 2 > AP_MAXW))
		return false;
	if (wi == p.nw)
	{
		p.w[p.nw] = (u32)v;
		p.wk[p.nw++] = 1;
		p.w[p.nw] = (u32)(v >> 32);
		p.wk[p.nw++] = 2;
	}
	ap_use(c, p, wi, true);
	return a_vldr(c, dd, A_PC, 0, cc);
}

bool ap_due(const cbuf& c, const apool& p, u32 next)
{
	if (!p.nu)
		return false;
	if (p.nw + 2 > AP_MAXW || p.nu + 1 >= AP_MAXU)
		return true;
	//the pool's last byte if it went after the next code : b over , an align pad , the words
	u32 end = c.len + next + 8 + 4 * p.nw;
	if (p.old_l != ~0u && end - (p.old_l + 8) > 4095)
		return true;
	if (p.old_v != ~0u && end - (p.old_v + 8) > 1020)
		return true;
	return false;
}

void ap_flush(cbuf& c, apool& p, bool jump)
{
	if (!p.nu)
	{
		p.nw = 0;
		return;
	}
	u32 over = jump ? a_b_fwd(c) : 0;
	bool f64 = false;
	for (u32 i = 0; i < p.nw; i++)
		f64 |= p.wk[i] == 1;
	if (f64 && (cb_pc(c) & 7))
		a_udf(c);
	//f64 pairs first (8 aligned) , then the words
	u32 pos[AP_MAXW] = { 0 };
	for (u32 pass = 0; pass < 2; pass++)
		for (u32 i = 0; i < p.nw; i++)
			if ((pass == 0) == (p.wk[i] != 0))
			{
				pos[i] = c.len;
				cb_u32(c, p.w[i]);
			}
	for (u32 i = 0; i < p.nu; i++)
	{
		u32 at = p.u[i].at;
		s64 d = (s64)pos[p.u[i].wi] - (s64)(at + 8);
		u32 w = cb_get32(c, at);
		if (d < 0 || d > (p.u[i].v ? 1020 : 4095))
		{
			c.oflow = 1;
			continue;
		}
		//u stays 1 (the pool is after its uses)
		if (p.u[i].v)
			w = (w & ~0xFFu) | (u32)(d >> 2);
		else
			w = (w & ~0xFFFu) | (u32)d;
		cb_put32(c, at, w);
	}
	if (jump)
		a_bind(c, over);
	p.flushes++;
	p.words += p.nw;
	p.nw = p.nu = 0;
	p.old_l = p.old_v = ~0u;
}

//---- fp ----
static void v3(cbuf& c, const aenc& e, u32 dd, u32 dn, u32 dm, u32 cc)
{
	a_enc(c, e, { { 'c', cc }, { 'D', dd >> 4 }, { 'd', dd & 15 }, { 'N', dn >> 4 }, { 'n', dn & 15 }, { 'M', dm >> 4 }, { 'm', dm & 15 } });
}
void a_vadd(cbuf& c, u32 dd, u32 dn, u32 dm, u32 cc)
{
	v3(c, E(vadd_d), dd, dn, dm, cc);
}
void a_vsub(cbuf& c, u32 dd, u32 dn, u32 dm, u32 cc)
{
	v3(c, E(vsub_d), dd, dn, dm, cc);
}
void a_vmul(cbuf& c, u32 dd, u32 dn, u32 dm, u32 cc)
{
	v3(c, E(vmul_d), dd, dn, dm, cc);
}
void a_vdiv(cbuf& c, u32 dd, u32 dn, u32 dm, u32 cc)
{
	v3(c, E(vdiv_d), dd, dn, dm, cc);
}
static void v2(cbuf& c, const aenc& e, u32 dd, u32 dm, u32 cc)
{
	a_enc(c, e, { { 'c', cc }, { 'D', dd >> 4 }, { 'd', dd & 15 }, { 'M', dm >> 4 }, { 'm', dm & 15 } });
}
void a_vabs(cbuf& c, u32 dd, u32 dm, u32 cc)
{
	v2(c, E(vabs_d), dd, dm, cc);
}
void a_vmla(cbuf& c, u32 op, u32 dd, u32 dn, u32 dm, u32 cc)
{
	static const aenc* const e[] = { &E(vmla_d), &E(vmls_d), &E(vnmla_d), &E(vnmls_d) };
	v3(c, *e[op - VS_MLA], dd, dn, dm, cc);
}
void a_vneg(cbuf& c, u32 dd, u32 dm, u32 cc)
{
	v2(c, E(vneg_d), dd, dm, cc);
}
void a_vsqrt(cbuf& c, u32 dd, u32 dm, u32 cc)
{
	v2(c, E(vsqrt_d), dd, dm, cc);
}
void a_vcmp(cbuf& c, u32 dd, u32 dm, u32 cc)
{
	v2(c, E(vcmp_d), dd, dm, cc);
}
void a_vcmpz(cbuf& c, u32 dd, u32 cc)
{
	a_enc(c, E(vcmpz_d), { { 'c', cc }, { 'D', dd >> 4 }, { 'd', dd & 15 } });
}
void a_vcvt_sd(cbuf& c, u32 sd, u32 dm, u32 cc)
{
	a_enc(c, E(vcvt_sd), { { 'c', cc }, { 'D', sd & 1 }, { 'd', sd >> 1 }, { 'M', dm >> 4 }, { 'm', dm & 15 } });
}
void a_vcvt_ds(cbuf& c, u32 dd, u32 sm, u32 cc)
{
	a_enc(c, E(vcvt_ds), { { 'c', cc }, { 'D', dd >> 4 }, { 'd', dd & 15 }, { 'M', sm & 1 }, { 'm', sm >> 1 } });
}
void a_vcvt_di(cbuf& c, u32 dd, u32 sm, bool sgn, u32 cc)
{
	a_enc(c, E(vcvt_di), { { 'c', cc }, { 'D', dd >> 4 }, { 'd', dd & 15 }, { 'o', sgn }, { 'M', sm & 1 }, { 'm', sm >> 1 } });
}
void a_vcvt_id(cbuf& c, u32 sd, u32 dm, bool sgn, bool rz, u32 cc)
{
	a_enc(c, E(vcvt_id), { { 'c', cc }, { 'D', sd & 1 }, { 'd', sd >> 1 }, { 'o', sgn }, { 'y', rz }, { 'M', dm >> 4 }, { 'm', dm & 15 } });
}
void a_vmov_rd(cbuf& c, u32 rt, u32 dn, u32 x, u32 cc)
{
	a_enc(c, E(vmov_rd), { { 'c', cc }, { 'i', x }, { 'N', dn >> 4 }, { 'n', dn & 15 }, { 't', rt } });
}
void a_vmov_dr(cbuf& c, u32 dd, u32 x, u32 rt, u32 cc)
{
	a_enc(c, E(vmov_dr), { { 'c', cc }, { 'i', x }, { 'D', dd >> 4 }, { 'd', dd & 15 }, { 't', rt } });
}
void a_vmrs(cbuf& c, u32 rt, u32 cc)
{
	a_enc(c, E(vmrs), { { 'c', cc }, { 't', rt } });
}
void a_vmsr(cbuf& c, u32 rt, u32 cc)
{
	a_enc(c, E(vmsr), { { 'c', cc }, { 't', rt } });
}
void a_mrs(cbuf& c, u32 rd, u32 cc)
{
	a_enc(c, E(mrs), { { 'c', cc }, { 'd', rd } });
}
void a_msr(cbuf& c, u32 rn, u32 cc)
{
	a_enc(c, E(msr_r), { { 'c', cc }, { 'n', rn } });
}
bool a_ssat(cbuf& c, u32 rd, u32 n, u32 rn, u32 cc)
{
	if (n < 1 || n > 32)
		return fail(c);
	return a_enc(c, E(ssat), { { 'c', cc }, { 'i', n - 1 }, { 'd', rd }, { 'n', rn } });
}
bool a_usat(cbuf& c, u32 rd, u32 n, u32 rn, u32 cc)
{
	if (n > 31)
		return fail(c);
	return a_enc(c, E(usat), { { 'c', cc }, { 'i', n }, { 'd', rd }, { 'n', rn } });
}

//---- fast fp ----
void a_vs3(cbuf& c, u32 op, u32 sd, u32 sn, u32 sm, u32 cc)
{
	static const aenc* const e[] = { &E(vadd_s), &E(vsub_s), &E(vmul_s), &E(vdiv_s), &E(vmla_s), &E(vmls_s), &E(vnmla_s), &E(vnmls_s) };
	a_enc(c, *e[op], { { 'c', cc }, { 'D', sd & 1 }, { 'd', sd >> 1 }, { 'N', sn & 1 }, { 'n', sn >> 1 }, { 'M', sm & 1 }, { 'm', sm >> 1 } });
}
void a_vs2(cbuf& c, u32 op, u32 sd, u32 sm, u32 cc)
{
	static const aenc* const e[] = { &E(vabs_s), &E(vneg_s), &E(vsqrt_s), &E(vcmp_s) };
	a_enc(c, *e[op], { { 'c', cc }, { 'D', sd & 1 }, { 'd', sd >> 1 }, { 'M', sm & 1 }, { 'm', sm >> 1 } });
}
void a_vcmpz_s(cbuf& c, u32 sd, u32 cc)
{
	a_enc(c, E(vcmpz_s), { { 'c', cc }, { 'D', sd & 1 }, { 'd', sd >> 1 } });
}
void a_vmov_si(cbuf& c, u32 sd, u32 imm8, u32 cc)
{
	a_enc(c, E(vmov_si), { { 'c', cc }, { 'D', sd & 1 }, { 'd', sd >> 1 }, { 'i', imm8 } });
}
void a_vcvt_si(cbuf& c, u32 sd, u32 sm, u32 cc)
{
	a_enc(c, E(vcvt_si), { { 'c', cc }, { 'D', sd & 1 }, { 'd', sd >> 1 }, { 'o', 1 }, { 'M', sm & 1 }, { 'm', sm >> 1 } });
}
void a_vcvt_is(cbuf& c, u32 sd, u32 sm, bool rz, u32 cc)
{
	a_enc(c, E(vcvt_is), { { 'c', cc }, { 'D', sd & 1 }, { 'd', sd >> 1 }, { 'o', 1 }, { 'y', rz }, { 'M', sm & 1 }, { 'm', sm >> 1 } });
}
bool a_vcvt_fx(cbuf& c, u32 sd, bool to_int, u32 fbits, u32 cc)
{
	if (fbits < 1 || fbits > 32)
		return fail(c);
	u32 i = 32 - fbits;
	return a_enc(c, E(vcvt_fx), { { 'c', cc }, { 'D', sd & 1 }, { 'd', sd >> 1 }, { 'o', to_int }, { 'h', i & 1 }, { 'i', i >> 1 } });
}
void a_vn3(cbuf& c, u32 op, u32 dd, u32 dn, u32 dm)
{
	static const aenc* const e[] = { &E(vn_add), &E(vn_sub), &E(vn_mul), &E(vn_mla), &E(vn_mls), &E(vn_bsl), &E(vn_padd) };
	a_enc(c, *e[op], { { 'D', dd >> 4 }, { 'd', dd & 15 }, { 'N', dn >> 4 }, { 'n', dn & 15 }, { 'M', dm >> 4 }, { 'm', dm & 15 } });
}
void a_vn3x(cbuf& c, u32 op, u32 dd, u32 dn, u32 sm)
{
	const aenc& e = op == VN_MUL ? E(vn_mulx) : op == VN_MLA ? E(vn_mlax)
	                                                         : E(vn_mlsx);
	a_enc(c, e, { { 'D', dd >> 4 }, { 'd', dd & 15 }, { 'N', dn >> 4 }, { 'n', dn & 15 }, { 'M', sm & 1 }, { 'm', sm >> 1 } });
}
void a_vn2(cbuf& c, u32 op, u32 dd, u32 dm)
{
	static const aenc* const e[] = { &E(vn_neg), &E(vn_abs), &E(vn_ge0), &E(vn_rev) };
	a_enc(c, *e[op], { { 'D', dd >> 4 }, { 'd', dd & 15 }, { 'M', dm >> 4 }, { 'm', dm & 15 } });
}
void a_vdup(cbuf& c, u32 dd, u32 sm)
{
	a_enc(c, E(vn_dup), { { 'D', dd >> 4 }, { 'd', dd & 15 }, { 'h', sm & 1 }, { 'M', sm >> 5 }, { 'm', (sm >> 1) & 15 } });
}
void a_vdup_r(cbuf& c, u32 dd, u32 rt)
{
	a_enc(c, E(vdup_r), { { 'c', AC_AL }, { 'D', dd >> 4 }, { 'd', dd & 15 }, { 't', rt } });
}
void a_vext1(cbuf& c, u32 dd, u32 dn, u32 dm)
{
	a_enc(c, E(vn_ext1), { { 'D', dd >> 4 }, { 'd', dd & 15 }, { 'N', dn >> 4 }, { 'n', dn & 15 }, { 'M', dm >> 4 }, { 'm', dm & 15 } });
}
void a_vsli32(cbuf& c, u32 dd, u32 dm)
{
	a_enc(c, E(vn_sli32), { { 'D', dd >> 4 }, { 'd', dd & 15 }, { 'M', dm >> 4 }, { 'm', dm & 15 } });
}
void a_vsri32(cbuf& c, u32 dd, u32 dm)
{
	a_enc(c, E(vn_sri32), { { 'D', dd >> 4 }, { 'd', dd & 15 }, { 'M', dm >> 4 }, { 'm', dm & 15 } });
}
void a_vones(cbuf& c, u32 dd)
{
	a_enc(c, E(vn_ones), { { 'D', dd >> 4 }, { 'd', dd & 15 } });
}
void a_vone(cbuf& c, u32 dd)
{
	a_enc(c, E(vn_one), { { 'D', dd >> 4 }, { 'd', dd & 15 } });
}
void a_vn_fimm(cbuf& c, u32 dd, u32 imm8)
{
	a_enc(c, E(vn_fimm), { { 'D', dd >> 4 }, { 'd', dd & 15 }, { 'i', imm8 } });
}
bool a_vncvt(cbuf& c, u32 dd, u32 dm, bool to_int, u32 fbits)
{
	if (fbits > 32)
		return fail(c);
	if (!fbits)
		return a_enc(c, E(vn_cvt), { { 'D', dd >> 4 }, { 'd', dd & 15 }, { 'o', to_int }, { 'M', dm >> 4 }, { 'm', dm & 15 } });
	return a_enc(c, E(vn_cvtn), { { 'D', dd >> 4 }, { 'd', dd & 15 }, { 'i', 64 - fbits }, { 'o', to_int }, { 'M', dm >> 4 }, { 'm', dm & 15 } });
}
void a_vmovl(cbuf& c, u32 qd, u32 dm, bool uns, u32 bits)
{
	a_enc(c, E(vn_movl), { { 'D', qd >> 3 }, { 'd', (qd << 1) & 15 }, { 'u', uns }, { 'i', bits >> 3 }, { 'M', dm >> 4 }, { 'm', dm & 15 } });
}
void a_vqmovn(cbuf& c, u32 dd, u32 qm, bool uns, u32 bits)
{
	a_enc(c, E(vn_qmovn), { { 'D', dd >> 4 }, { 'd', dd & 15 }, { 'i', bits == 16 }, { 'y', uns ? 1u : 2u }, { 'M', qm >> 3 }, { 'm', (qm << 1) & 15 } });
}
void a_vld1(cbuf& c, u32 dd, u32 rn)
{
	a_enc(c, E(vld1), { { 'D', dd >> 4 }, { 'd', dd & 15 }, { 'n', rn } });
}
void a_vst1(cbuf& c, u32 dd, u32 rn)
{
	a_enc(c, E(vst1), { { 'D', dd >> 4 }, { 'd', dd & 15 }, { 'n', rn } });
}
//(n registers from dd on , 1 .. 4)
static u32 vldst_t(u32 n)
{
	return n == 1 ? 7 : n == 2   ? 10
	                    : n == 3 ? 6
	                             : 2;
}
void a_vld1n(cbuf& c, u32 dd, u32 n, u32 rn)
{
	a_enc(c, E(vld1n), { { 'D', dd >> 4 }, { 'd', dd & 15 }, { 'n', rn }, { 't', vldst_t(n) } });
}
void a_vst1n(cbuf& c, u32 dd, u32 n, u32 rn)
{
	a_enc(c, E(vst1n), { { 'D', dd >> 4 }, { 'd', dd & 15 }, { 'n', rn }, { 't', vldst_t(n) } });
}
void a_vst1x(cbuf& c, u32 sd, u32 rn)
{
	a_enc(c, E(vst1x), { { 'D', sd >> 5 }, { 'd', (sd >> 1) & 15 }, { 'n', rn }, { 'h', sd & 1 } });
}
void a_vld1x(cbuf& c, u32 sd, u32 rn)
{
	a_enc(c, E(vld1x), { { 'D', sd >> 5 }, { 'd', (sd >> 1) & 15 }, { 'n', rn }, { 'h', sd & 1 } });
}
void a_vld1d(cbuf& c, u32 dd, u32 rn)
{
	a_enc(c, E(vld1d), { { 'D', dd >> 4 }, { 'd', dd & 15 }, { 'n', rn } });
}
bool ap_vldr_s(cbuf& c, apool& p, u32 sd, u32 v)
{
	//an f64 word pair w/ both halves v
	u32 at = c.len;
	if (!ap_vldr(c, p, sd >> 1, ((u64)v << 32) | v))
		return false;
	c.len = at;
	return a_vldr_s(c, sd, A_PC, 0);
}
