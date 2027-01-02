#pragma once
//A32 encoder (design sec. 13 , docs/dynarec/A32.md A.10) , enc : constexpr encoding rows (a32_enc.def , the arm
//arm's diagrams as 32 position patterns) , the generic row emitter and typed emitters in assembler operand order
//(destination first) w/ the condition last (cc = AC_AL , the reicast idiom w/o its global word) . a literal pool
//(apool) . fresh code ; vixl (BSD-3) , reicast , xbyak , FEX , hex-emu were references , nothing vendored . host
//independent (cbuf.h writes little endian bytes) , so its oracle test runs on every target (tests/jit_a32_test.cpp)
//sel and rt use what is here ; an encoding w/o a typed emitter goes through a_enc on its row (sel / rt don't add rows)
//an operand that doesn't encode (an imm , an offset out of reach , a field too wide) emits nothing , sets c.oflow
//(rt_end refuses the block : the region fails , it never runs wrong) and the emitter returns false
#include <initializer_list>
#include "cbuf.h"
#include "a32_regs.h"

//condition codes (bits 31-28)
enum : u8
{
	AC_EQ,
	AC_NE,
	AC_CS,//carry set , hs
	AC_CC,//carry clear , lo
	AC_MI,
	AC_PL,
	AC_VS,
	AC_VC,
	AC_HI,
	AC_LS,
	AC_GE,
	AC_LT,
	AC_GT,
	AC_LE,
	AC_AL
};
#define AC_HS AC_CS
#define AC_LO AC_CC
//the opposite condition (not AC_AL)
static INLINE u32 ac_inv(u32 cc)
{
	return cc ^ 1;
}
//data processing opcodes (the o field)
enum : u8
{
	AD_AND,
	AD_EOR,
	AD_SUB,
	AD_RSB,
	AD_ADD,
	AD_ADC,
	AD_SBC,
	AD_RSC,
	AD_TST,
	AD_TEQ,
	AD_CMP,
	AD_CMN,
	AD_ORR,
	AD_MOV,
	AD_BIC,
	AD_MVN
};
//shift types (the y field) ; AS_RRX : ror #0 (the shifter's rotate through carry)
enum : u8
{
	AS_LSL,
	AS_LSR,
	AS_ASR,
	AS_ROR,
	AS_RRX
};
//ldm / stm / vldm / vstm addressing (p:u)
enum : u8
{
	AM_DA,
	AM_IA,
	AM_DB,
	AM_IB
};

//---- immediates ----
//the modified immediate of v (12 bit rot:imm8 , v = imm8 ror 2 rot) , -1 if none . the smallest rotation (the
//encoding llvm-mc picks)
static constexpr s32 a32_modimm(u32 v)
{
	s32 r = -1;
	for (u32 rot = 0; rot < 16 && r < 0; rot++)
	{
		u32 s = 2 * rot;
		u32 x = s ? (v << s) | (v >> (32 - s)) : v;
		if (x < 256)
			r = (s32)((rot << 8) | x);
	}
	return r;
}
//a K_IMM v can be operand 1 of A32 row op (ops_a32.def , A.6 : the row's form or its alternative)
bool a32_imm_ok(u32 op, u32 v);
//b / bl at address at reaches tgt (+-32 MB from at + 8 , word aligned)
static INLINE bool a32_reach24(u64 at, u64 tgt)
{
	s64 d = (s64)(tgt - (at + 8));
	return !(d & 3) && d >= -(1ll << 25) && d < (1ll << 25);
}

//---- encoding rows ----
//field letters :  c cond  s S  n Rn  d Rd (Vd)  m Rm (Vm)  t Rt  a Rs / Ra / RdHi / Rt2  i imm  y shift type
//                 h shift amount / lsb  u U  p P  w W  l register list  b imm24  D N M the vfp register's extra bit
//                 o dp opcode
#define AF_NUM 19
static constexpr char kAfLetters[AF_NUM + 1] = "csndmtaiyhupwlbDNMo";
static constexpr u32 af_of(char ch)
{
	u32 r = AF_NUM;
	for (u32 i = 0; i < AF_NUM; i++)
		if (kAfLetters[i] == ch)
			r = i;
	return r;
}
struct aenc
{
	u32 key, fixed;//fixed bits : (w & fixed) == key
	u32 fm[AF_NUM];//positions of each field (0 : the row has none)
	u8 bad;
};
static constexpr aenc ae_parse(const char* s)
{
	aenc e = { 0, 0, { 0 }, 0 };
	u32 pos = 32;
	for (u32 i = 0; s[i]; i++)
	{
		char ch = s[i];
		if (ch == ' ')
			;
		else if (pos == 0)
			e.bad = 1;
		else
		{
			pos--;
			u32 b = 1u << pos;
			if (ch == '0' || ch == '1')
			{
				e.fixed |= b;
				if (ch == '1')
					e.key |= b;
			}
			else if (af_of(ch) == AF_NUM)
				e.bad = 1;
			else
				e.fm[af_of(ch)] |= b;
		}
	}
	//32 positions , each one fixed or in exactly one field
	u32 all = e.fixed;
	for (u32 f = 0; f < AF_NUM; f++)
	{
		if (all & e.fm[f])
			e.bad = 1;
		all |= e.fm[f];
	}
	if (pos != 0 || all != ~0u)
		e.bad = 1;
	return e;
}
enum ae_id : u16
{
#define AE(n, s) AE_##n,
#include "a32_enc.def"
#undef AE
	AE_COUNT
};
extern const aenc kAenc[AE_COUNT];
extern const char* const kAeName[AE_COUNT];

//the generic emitter of a row : field values by letter (missing ones 0) , e.g.
//  a_enc(c , kAenc[AE_dp_i] , { { 'c' , AC_AL } , { 'o' , AD_ADD } , { 'd' , 0 } , { 'n' , 1 } , { 'i' , 4 } })
//a value wider than its field (or a letter the row hasn't) : nothing emitted , oflow , false
struct af
{
	char f;
	u32 v;
};
bool a_word(const aenc& e, std::initializer_list<af> v, u32* w);
bool a_enc(cbuf& c, const aenc& e, std::initializer_list<af> v);

//---- typed emitters (assembler operand order , cc last) ----
//data processing operand 2 : a_imm(v) the value (encoded as a modimm) , a_reg(rm , sh , n) rm shifted by an imm
//(n 0..31 , lsr / asr #32 too ; 0 is plain rm whatever sh says) , a_regr(rm , sh , rs) shifted by rs's low byte
enum : u8
{
	AO_IMM,
	AO_REG,
	AO_REGR
};
struct a_op2
{
	u8 k, rm, sh, rs;
	u32 v;
};
static INLINE a_op2 a_imm(u32 v)
{
	a_op2 o = { AO_IMM, 0, 0, 0, v };
	return o;
}
static INLINE a_op2 a_reg(u32 rm, u32 sh = AS_LSL, u32 n = 0)
{
	a_op2 o = { AO_REG, (u8)rm, (u8)sh, 0, n };
	return o;
}
static INLINE a_op2 a_regr(u32 rm, u32 sh, u32 rs)
{
	a_op2 o = { AO_REGR, (u8)rm, (u8)sh, (u8)rs, 0 };
	return o;
}
//the class emitters : op AD_* , s the S bit (forced for tst teq cmp cmn) , rn ignored by mov / mvn
bool a_dp(cbuf& c, u32 op, u32 s, u32 rd, u32 rn, const a_op2& o, u32 cc = AC_AL);
bool a_dp_i(cbuf& c, u32 op, u32 s, u32 rd, u32 rn, u32 v, u32 cc = AC_AL);
bool a_dp_r(cbuf& c, u32 op, u32 s, u32 rd, u32 rn, u32 rm, u32 sh, u32 n, u32 cc = AC_AL);
bool a_dp_rr(cbuf& c, u32 op, u32 s, u32 rd, u32 rn, u32 rm, u32 sh, u32 rs, u32 cc = AC_AL);
//rd = rn op o (+ the S forms)
#define A_DP3(n, op)                                                         \
	static INLINE bool a_##n(cbuf& c, u32 rd, u32 rn, const a_op2& o, u32 cc = AC_AL)  \
	{                                                                        \
		return a_dp(c, op, 0, rd, rn, o, cc);                                \
	}                                                                        \
	static INLINE bool a_##n##s(cbuf& c, u32 rd, u32 rn, const a_op2& o, u32 cc = AC_AL) \
	{                                                                        \
		return a_dp(c, op, 1, rd, rn, o, cc);                                \
	}
A_DP3(and, AD_AND)
A_DP3(eor, AD_EOR)
A_DP3(sub, AD_SUB)
A_DP3(rsb, AD_RSB)
A_DP3(add, AD_ADD)
A_DP3(adc, AD_ADC)
A_DP3(sbc, AD_SBC)
A_DP3(rsc, AD_RSC)
A_DP3(orr, AD_ORR)
A_DP3(bic, AD_BIC)
#undef A_DP3
static INLINE bool a_mov(cbuf& c, u32 rd, const a_op2& o, u32 cc = AC_AL)
{
	return a_dp(c, AD_MOV, 0, rd, 0, o, cc);
}
static INLINE bool a_movs(cbuf& c, u32 rd, const a_op2& o, u32 cc = AC_AL)
{
	return a_dp(c, AD_MOV, 1, rd, 0, o, cc);
}
static INLINE bool a_mvn(cbuf& c, u32 rd, const a_op2& o, u32 cc = AC_AL)
{
	return a_dp(c, AD_MVN, 0, rd, 0, o, cc);
}
static INLINE bool a_mvns(cbuf& c, u32 rd, const a_op2& o, u32 cc = AC_AL)
{
	return a_dp(c, AD_MVN, 1, rd, 0, o, cc);
}
static INLINE bool a_cmp(cbuf& c, u32 rn, const a_op2& o, u32 cc = AC_AL)
{
	return a_dp(c, AD_CMP, 1, 0, rn, o, cc);
}
static INLINE bool a_cmn(cbuf& c, u32 rn, const a_op2& o, u32 cc = AC_AL)
{
	return a_dp(c, AD_CMN, 1, 0, rn, o, cc);
}
static INLINE bool a_tst(cbuf& c, u32 rn, const a_op2& o, u32 cc = AC_AL)
{
	return a_dp(c, AD_TST, 1, 0, rn, o, cc);
}
static INLINE bool a_teq(cbuf& c, u32 rn, const a_op2& o, u32 cc = AC_AL)
{
	return a_dp(c, AD_TEQ, 1, 0, rn, o, cc);
}
//shifts (the mov forms) : rd = rm sh #n / rm sh rs
static INLINE bool a_shift(cbuf& c, u32 rd, u32 rm, u32 sh, u32 n, u32 cc = AC_AL)
{
	return a_dp(c, AD_MOV, 0, rd, 0, a_reg(rm, sh, n), cc);
}
static INLINE bool a_shiftr(cbuf& c, u32 rd, u32 rm, u32 sh, u32 rs, u32 cc = AC_AL)
{
	return a_dp(c, AD_MOV, 0, rd, 0, a_regr(rm, sh, rs), cc);
}
//constants : movw / movt (16 bits) , a_movk the shortest form (mov / mvn modimm , movw , movw + movt) , insns
void a_movw(cbuf& c, u32 rd, u32 v, u32 cc = AC_AL);
void a_movt(cbuf& c, u32 rd, u32 v, u32 cc = AC_AL);
u32 a_movk(cbuf& c, u32 rd, u32 v, u32 cc = AC_AL);
//multiplies , misc , extends , bit fields (lsb 0..31 , w 1..32 - lsb)
void a_mul(cbuf& c, u32 rd, u32 rn, u32 rm, u32 cc = AC_AL);
void a_mla(cbuf& c, u32 rd, u32 rn, u32 rm, u32 ra, u32 cc = AC_AL);
void a_smull(cbuf& c, u32 lo, u32 hi, u32 rn, u32 rm, u32 cc = AC_AL);
void a_umull(cbuf& c, u32 lo, u32 hi, u32 rn, u32 rm, u32 cc = AC_AL);
void a_clz(cbuf& c, u32 rd, u32 rm, u32 cc = AC_AL);
void a_sxtb(cbuf& c, u32 rd, u32 rm, u32 cc = AC_AL);
void a_sxth(cbuf& c, u32 rd, u32 rm, u32 cc = AC_AL);
void a_uxtb(cbuf& c, u32 rd, u32 rm, u32 cc = AC_AL);
void a_uxth(cbuf& c, u32 rd, u32 rm, u32 cc = AC_AL);
bool a_ubfx(cbuf& c, u32 rd, u32 rn, u32 lsb, u32 w, u32 cc = AC_AL);
bool a_sbfx(cbuf& c, u32 rd, u32 rn, u32 lsb, u32 w, u32 cc = AC_AL);
bool a_bfi(cbuf& c, u32 rd, u32 rn, u32 lsb, u32 w, u32 cc = AC_AL);
bool a_bfc(cbuf& c, u32 rd, u32 lsb, u32 w, u32 cc = AC_AL);

//loads / stores , [rn , #ofs] : word / byte +-4095 , half / signed / dual +-255 (ldrd / strd : rt even , not lr ,
//rt2 = rt + 1)
bool a_ldr(cbuf& c, u32 rt, u32 rn, s32 ofs, u32 cc = AC_AL);
bool a_str(cbuf& c, u32 rt, u32 rn, s32 ofs, u32 cc = AC_AL);
bool a_ldrb(cbuf& c, u32 rt, u32 rn, s32 ofs, u32 cc = AC_AL);
bool a_strb(cbuf& c, u32 rt, u32 rn, s32 ofs, u32 cc = AC_AL);
bool a_ldrh(cbuf& c, u32 rt, u32 rn, s32 ofs, u32 cc = AC_AL);
bool a_pld(cbuf& c, u32 rn, s32 ofs);
bool a_strh(cbuf& c, u32 rt, u32 rn, s32 ofs, u32 cc = AC_AL);
bool a_ldrsh(cbuf& c, u32 rt, u32 rn, s32 ofs, u32 cc = AC_AL);
bool a_ldrsb(cbuf& c, u32 rt, u32 rn, s32 ofs, u32 cc = AC_AL);
bool a_ldrd(cbuf& c, u32 rt, u32 rn, s32 ofs, u32 cc = AC_AL);
bool a_strd(cbuf& c, u32 rt, u32 rn, s32 ofs, u32 cc = AC_AL);
//pre indexed w/ writeback [rn , #ofs]! , post indexed [rn] , #ofs (word)
bool a_str_pre(cbuf& c, u32 rt, u32 rn, s32 ofs, u32 cc = AC_AL);
bool a_ldr_post(cbuf& c, u32 rt, u32 rn, s32 ofs, u32 cc = AC_AL);
bool a_strh_post(cbuf& c, u32 rt, u32 rn, s32 ofs, u32 cc = AC_AL);
//[rn , +-rm sh #n] (word / byte) : a_ix(rm , sh , n) adds , a_ixn subtracts
struct a_idx
{
	u8 rm, sub, sh, n;
};
static INLINE a_idx a_ix(u32 rm, u32 sh = AS_LSL, u32 n = 0)
{
	a_idx x = { (u8)rm, 0, (u8)sh, (u8)n };
	return x;
}
static INLINE a_idx a_ixn(u32 rm, u32 sh = AS_LSL, u32 n = 0)
{
	a_idx x = { (u8)rm, 1, (u8)sh, (u8)n };
	return x;
}
bool a_ldr(cbuf& c, u32 rt, u32 rn, const a_idx& x, u32 cc = AC_AL);
bool a_str(cbuf& c, u32 rt, u32 rn, const a_idx& x, u32 cc = AC_AL);
bool a_ldrb(cbuf& c, u32 rt, u32 rn, const a_idx& x, u32 cc = AC_AL);
bool a_strb(cbuf& c, u32 rt, u32 rn, const a_idx& x, u32 cc = AC_AL);
//multiple (AM_* , wb : rn!) , push / pop (one register : str [sp , #-4]! / ldr [sp] , #4 , as assemblers do)
bool a_ldm(cbuf& c, u32 rn, u32 mode, bool wb, u32 list, u32 cc = AC_AL);
bool a_stm(cbuf& c, u32 rn, u32 mode, bool wb, u32 list, u32 cc = AC_AL);
bool a_push(cbuf& c, u32 list, u32 cc = AC_AL);
bool a_pop(cbuf& c, u32 list, u32 cc = AC_AL);

//vfp : [rn , #ofs] ofs a multiple of 4 , +-1020 ; d0-d31 , s0-s31
bool a_vldr(cbuf& c, u32 dd, u32 rn, s32 ofs, u32 cc = AC_AL);
bool a_vstr(cbuf& c, u32 dd, u32 rn, s32 ofs, u32 cc = AC_AL);
bool a_vldr_s(cbuf& c, u32 sd, u32 rn, s32 ofs, u32 cc = AC_AL);
bool a_vstr_s(cbuf& c, u32 sd, u32 rn, s32 ofs, u32 cc = AC_AL);
void a_vmov_dd(cbuf& c, u32 dd, u32 dm, u32 cc = AC_AL);
void a_vmov_ss(cbuf& c, u32 sd, u32 sm, u32 cc = AC_AL);
void a_vmov_sr(cbuf& c, u32 sn, u32 rt, u32 cc = AC_AL);
void a_vmov_rs(cbuf& c, u32 rt, u32 sn, u32 cc = AC_AL);
void a_vmov_drr(cbuf& c, u32 dm, u32 rt, u32 rt2, u32 cc = AC_AL);
void a_vmov_rrd(cbuf& c, u32 rt, u32 rt2, u32 dm, u32 cc = AC_AL);
//d first .. first + n - 1 (1..16 registers) , mode AM_IA (wb optional) / AM_DB (wb) ; vpush / vpop : sp
bool a_vldm(cbuf& c, u32 rn, u32 mode, bool wb, u32 first, u32 n, u32 cc = AC_AL);
bool a_vstm(cbuf& c, u32 rn, u32 mode, bool wb, u32 first, u32 n, u32 cc = AC_AL);
bool a_vpush(cbuf& c, u32 first, u32 n, u32 cc = AC_AL);
bool a_vpop(cbuf& c, u32 first, u32 n, u32 cc = AC_AL);

//branches : to an address (false + oflow if out of +-32 MB) ; a_b_fwd emits a b<cc> to be patched and returns its
//offset in the buffer , a_patch_b aims the b / bl word there at tgt (cond and link bit kept) , a_bind at the
//current position
bool a_b(cbuf& c, u64 tgt, u32 cc = AC_AL);
bool a_bl(cbuf& c, u64 tgt, u32 cc = AC_AL);
u32 a_b_fwd(cbuf& c, u32 cc = AC_AL);
bool a_patch_b(cbuf& c, u32 ofs, u64 tgt);
static INLINE bool a_bind(cbuf& c, u32 ofs)
{
	return a_patch_b(c, ofs, cb_pc(c));
}
void a_bx(cbuf& c, u32 rm, u32 cc = AC_AL);
void a_blx(cbuf& c, u32 rm, u32 cc = AC_AL);
//a call to a C function : bl when fn is arm code (bit 0 clear) in reach , else movw / movt ip ; blx ip (thumb too) .
//clobbers ip , lr ; insns
u32 a_call(cbuf& c, u64 fn, u32 cc = AC_AL);
//rd = tgt (add / sub rd , pc , #modimm) , rt = [tgt] (ldr rt , [pc , #+-4095]) ; false + oflow if it doesn't encode
bool a_adr(cbuf& c, u32 rd, u64 tgt, u32 cc = AC_AL);
bool a_ldr_lit(cbuf& c, u32 rt, u64 tgt, u32 cc = AC_AL);
void a_udf(cbuf& c, u32 imm16 = 0);
void a_nop(cbuf& c, u32 cc = AC_AL);
#define A32_UDF 0xE7F000F0u

//---- literal pool (A.6) ----
//per block : a_ldr / vldr [pc , #d] uses recorded , words dedup'd , written at a flush point (behind a `b over`
//mid code , or after the cold blocks) and the uses patched . before each node the emitter asks ap_due w/ its
//maxsz : the oldest pending use would leave reach (ldr +-4095 , vldr +-1020) or the pool is nearly full -> flush
//there . f64 words go first , 8 aligned (a udf pad)
#define AP_MAXW 64//words (an f64 is two)
#define AP_MAXU 128//uses
struct apool
{
	u32 nw, nu;
	u32 w[AP_MAXW];
	u8 wk[AP_MAXW];//0 a word , 1 an f64's low word (the next one its high word) , 2 that high word
	struct
	{
		u32 at;//the use's offset in the buffer
		u16 wi;//its word
		u8 v;//vldr
	} u[AP_MAXU];
	u32 old_l, old_v;//oldest pending ldr / vldr use (~0 : none)
	//stats , not cleared by a flush
	u32 flushes, words;
};
void ap_init(apool& p);
//rt = word v / dd = f64 bits v from the pool ; false (nothing emitted) if the pool is full
bool ap_ldr(cbuf& c, apool& p, u32 rt, u32 v, u32 cc = AC_AL);
bool ap_vldr(cbuf& c, apool& p, u32 dd, u64 v, u32 cc = AC_AL);
//a flush is due before the next next bytes of code
bool ap_due(const cbuf& c, const apool& p, u32 next);
//writes the pending words here (jump : behind a b over them) and patches the uses ; a use out of reach : oflow
void ap_flush(cbuf& c, apool& p, bool jump);

//---- fp ----
//vfp .f64 : dd = dn op dm , dd = op dm , compares (vcmpz : against 0 ; the flags reach the apsr through a_vmrs(c , 15))
void a_vadd(cbuf& c, u32 dd, u32 dn, u32 dm, u32 cc = AC_AL);
void a_vsub(cbuf& c, u32 dd, u32 dn, u32 dm, u32 cc = AC_AL);
void a_vmul(cbuf& c, u32 dd, u32 dn, u32 dm, u32 cc = AC_AL);
void a_vdiv(cbuf& c, u32 dd, u32 dn, u32 dm, u32 cc = AC_AL);
void a_vabs(cbuf& c, u32 dd, u32 dm, u32 cc = AC_AL);
void a_vmla(cbuf& c, u32 op, u32 dd, u32 dn, u32 dm, u32 cc = AC_AL);//op : VS_MLA .. VS_NMLS
void a_vneg(cbuf& c, u32 dd, u32 dm, u32 cc = AC_AL);
void a_vsqrt(cbuf& c, u32 dd, u32 dm, u32 cc = AC_AL);
void a_vcmp(cbuf& c, u32 dd, u32 dm, u32 cc = AC_AL);
void a_vcmpz(cbuf& c, u32 dd, u32 cc = AC_AL);
//conversions : sd = f32(dm) , dd = f64(sm) (exact) , dd = f64(int sm) , sd = int(dm) (sgn : s32 , rz : toward zero ,
//else fpscr's mode) , saturating
void a_vcvt_sd(cbuf& c, u32 sd, u32 dm, u32 cc = AC_AL);
void a_vcvt_ds(cbuf& c, u32 dd, u32 sm, u32 cc = AC_AL);
void a_vcvt_di(cbuf& c, u32 dd, u32 sm, bool sgn, u32 cc = AC_AL);
void a_vcvt_id(cbuf& c, u32 sd, u32 dm, bool sgn, bool rz, u32 cc = AC_AL);
//rt = dn[x] , dd[x] = rt (x 0 the low word)
void a_vmov_rd(cbuf& c, u32 rt, u32 dn, u32 x, u32 cc = AC_AL);
void a_vmov_dr(cbuf& c, u32 dd, u32 x, u32 rt, u32 cc = AC_AL);
//rt = fpscr (rt 15 : the apsr's nzcv) , fpscr = rt ; rd = apsr , apsr_nzcvq = rn
void a_vmrs(cbuf& c, u32 rt, u32 cc = AC_AL);
void a_vmsr(cbuf& c, u32 rt, u32 cc = AC_AL);
void a_mrs(cbuf& c, u32 rd, u32 cc = AC_AL);
void a_msr(cbuf& c, u32 rn, u32 cc = AC_AL);
//rd = rn saturated to n bits , signed (n 1..32) / unsigned (n 0..31)
bool a_ssat(cbuf& c, u32 rd, u32 n, u32 rn, u32 cc = AC_AL);
bool a_usat(cbuf& c, u32 rd, u32 n, u32 rn, u32 cc = AC_AL);

//---- fast fp ----
//vfp .f32 , sd = sn op sm ; mla sd += n * m , mls sd -= n * m , nmla sd = -sd - n * m , nmls sd = n * m - sd
enum : u32
{
	VS_ADD,
	VS_SUB,
	VS_MUL,
	VS_DIV,
	VS_MLA,
	VS_MLS,
	VS_NMLA,
	VS_NMLS
};
void a_vs3(cbuf& c, u32 op, u32 sd, u32 sn, u32 sm, u32 cc = AC_AL);
enum : u32
{
	VS_ABS,
	VS_NEG,
	VS_SQRT,
	VS_CMP
};
void a_vs2(cbuf& c, u32 op, u32 sd, u32 sm, u32 cc = AC_AL);
void a_vcmpz_s(cbuf& c, u32 sd, u32 cc = AC_AL);
//sd = the vfp immediate imm8 (0x70 : 1.0)
void a_vmov_si(cbuf& c, u32 sd, u32 imm8, u32 cc = AC_AL);
//sd = f32(s32 sm) , sd = s32(sm) (rz toward zero , else fpscr's mode) ; in place w/ fbits (1..32) fraction bits (to int :
//toward zero) . saturating , a nan 0
void a_vcvt_si(cbuf& c, u32 sd, u32 sm, u32 cc = AC_AL);
void a_vcvt_is(cbuf& c, u32 sd, u32 sm, bool rz, u32 cc = AC_AL);
bool a_vcvt_fx(cbuf& c, u32 sd, bool to_int, u32 fbits, u32 cc = AC_AL);
//neon , f32 pairs in d registers . a_vn3x : by the scalar in s register sm (mul mla mls)
enum : u32
{
	VN_ADD,
	VN_SUB,
	VN_MUL,
	VN_MLA,
	VN_MLS,
	VN_BSL,//dd ? dn : dm , by bits
	VN_PADD//halves (dn.lo + dn.hi , dm.lo + dm.hi)
};
void a_vn3(cbuf& c, u32 op, u32 dd, u32 dn, u32 dm);
void a_vn3x(cbuf& c, u32 op, u32 dd, u32 dn, u32 sm);
enum : u32
{
	VN_NEG,
	VN_ABS,
	VN_GE0,//a mask
	VN_REV//the halves swapped
};
void a_vn2(cbuf& c, u32 op, u32 dd, u32 dm);
void a_vdup(cbuf& c, u32 dd, u32 sm);
void a_vdup_r(cbuf& c, u32 dd, u32 rt);
//halves (lo , hi) : dd = (dn.hi , dm.lo) ; dd = (dd.lo , dm.lo) ; dd = (dm.hi , dd.hi) ; (1.0 , 1.0)
void a_vext1(cbuf& c, u32 dd, u32 dn, u32 dm);
void a_vsli32(cbuf& c, u32 dd, u32 dm);
void a_vones(cbuf& c, u32 dd);
void a_vsri32(cbuf& c, u32 dd, u32 dm);
void a_vone(cbuf& c, u32 dd);
void a_vn_fimm(cbuf& c, u32 dd, u32 imm8);//both halves , imm8 as a_vmov_si's
//s32 pair <-> f32 pair , fbits 0..32 (to int : toward zero)
bool a_vncvt(cbuf& c, u32 dd, u32 dm, bool to_int, u32 fbits);
//q = widened d (bits 8 / 16 : the source's) , d = q narrowed to bits (8 / 16) w/ saturation , uns : to unsigned
void a_vmovl(cbuf& c, u32 qd, u32 dm, bool uns, u32 bits);
void a_vqmovn(cbuf& c, u32 dd, u32 qm, bool uns, u32 bits);
//{dd} / {sd} <-> [rn] , any address
void a_vld1(cbuf& c, u32 dd, u32 rn);
void a_vst1(cbuf& c, u32 dd, u32 rn);
void a_vld1n(cbuf& c, u32 dd, u32 n, u32 rn);
void a_vst1n(cbuf& c, u32 dd, u32 n, u32 rn);
//a lane : 2 * the double + the half , above s31 too . vld1d : the word in both halves
void a_vst1x(cbuf& c, u32 sd, u32 rn);
void a_vld1x(cbuf& c, u32 sd, u32 rn);
void a_vld1d(cbuf& c, u32 dd, u32 rn);
//sd = f32 bits v from the literal pool
bool ap_vldr_s(cbuf& c, apool& p, u32 sd, u32 v);
