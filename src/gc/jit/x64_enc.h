#pragma once
//x86-64 encoder (design sec. 13) : the code buffer w/ patch points , constexpr encoding rows (x64_enc.def , written
//like the intel manual's opcode column) and typed emitters in assembler operand order (intel : destination first) .
//core writes the base (buffer , modrm / sib / rex , the rows the stubs need) , the x64 module adds rows and emitters
//as select needs them . fresh code ; xbyak (BSD-3) was a reference , nothing vendored . host independent (bytes are
//written little endian one at a time) , so its oracle test runs on every target (tests/jit_x64_test.cpp)
#include "cbuf.h"
#include "x64_regs.h"

//---- code buffer (cbuf.h) , x86 patch points ----
//patch points : the 4 / 1 byte field at ofs (a branch's displacement , its insn ends right after it) aimed at
//absolute address tgt , false if out of reach (rel8 : -128..127)
bool cb_rel32(cbuf& c, u32 ofs, u64 tgt);
bool cb_rel8(cbuf& c, u32 ofs, u64 tgt);
//aim the field at the current position (forward branches : x_jcc32 / x_jmp32 return the field)
static INLINE bool cb_bind32(cbuf& c, u32 ofs)
{
	return cb_rel32(c, ofs, cb_pc(c));
}
//rel32 reach from the field at ofs (s32 range)
bool cb_reach32(const cbuf& c, u32 ofs, u64 tgt);

//---- operands ----
#define XR_NONE 0xFF
//memory : [base + idx << sc + disp] , base XR_NONE : [disp32] (absolute , sib form) , idx XR_NONE : none (no rip
//relative form , nothing needs it : the context is r15 based)
struct xm
{
	u8 base, idx, sc;
	s32 disp;
};
static INLINE xm xm_b(u32 base, s32 d)
{
	xm m = { (u8)base, XR_NONE, 0, d };
	return m;
}
static INLINE xm xm_bi(u32 base, u32 idx, u32 sc, s32 d)
{
	xm m = { (u8)base, (u8)idx, (u8)sc, d };
	return m;
}
//condition codes (the low nibble of jcc / setcc / cmovcc)
enum : u8
{
	XC_O,
	XC_NO,
	XC_B,//carry
	XC_AE,
	XC_E,
	XC_NE,
	XC_BE,
	XC_A,
	XC_S,
	XC_NS,
	XC_P,
	XC_NP,
	XC_L,
	XC_GE,
	XC_LE,
	XC_G
};

//---- encoding rows ----
//XE(name , "encoding") , tokens :
//  p66 pF2 pF3     legacy prefix (before rex)
//  W               rex.w = 1 ;  W?  rex.w from the operand width (64)
//  <hex>           opcode bytes (1-3)
//  /r              modrm , reg = a register operand ;  /0 .. /7  modrm reg = that digit
//  +r              register in the last opcode byte ;  +c  condition code added to it
//  ib iw id iq     immediate ;  cb cd  branch displacement (patch point)
//  b               byte registers (spl bpl sil dil need a rex) ;  bm  only the r/m operand is a byte (movzx , setcc)
enum : u8
{
	XF_NONE,//opcode only (+r / +c)
	XF_R,// /r
	XF_D// /digit
};
struct xenc
{
	u8 bad;
	u8 pfx;//0 or the prefix byte
	u8 w;//0 none , 1 W , 2 W?
	u8 nop;
	u8 op[3];
	u8 form;//XF_*
	u8 dig;
	u8 imm;//bytes : 0 1 2 4 8
	u8 rel;//bytes : 0 1 4
	u8 plus;//0 , 'r' , 'c'
	u8 byte;//1 : reg and r/m are bytes , 2 : r/m only
};
static constexpr u32 xe_hex(char c)
{
	return c >= '0' && c <= '9' ? (u32)(c - '0') : c >= 'A' && c <= 'F'   ? (u32)(c - 'A' + 10)
	                                               : c >= 'a' && c <= 'f' ? (u32)(c - 'a' + 10)
	                                                                      : 16u;
}
static constexpr bool xe_eq(const char* s, u32 n, const char* w)
{
	u32 i = 0;
	while (i < n && w[i] && s[i] == w[i])
		i++;
	return i == n && w[i] == 0;
}
static constexpr xenc xe_parse(const char* s)
{
	xenc e = { 0, 0, 0, 0, { 0, 0, 0 }, XF_NONE, 0, 0, 0, 0, 0 };
	u32 i = 0;
	while (s[i])
	{
		u32 j = i;
		while (s[j] && s[j] != ' ')
			j++;
		const char* t = s + i;
		u32 n = j - i;
		if (n == 0)
			j++;
		else if (xe_eq(t, n, "p66"))
			e.pfx = 0x66;
		else if (xe_eq(t, n, "pF2"))
			e.pfx = 0xF2;
		else if (xe_eq(t, n, "pF3"))
			e.pfx = 0xF3;
		else if (xe_eq(t, n, "W"))
			e.w = 1;
		else if (xe_eq(t, n, "W?"))
			e.w = 2;
		else if (xe_eq(t, n, "/r"))
			e.form = XF_R;
		else if (n == 2 && t[0] == '/' && t[1] >= '0' && t[1] <= '7')
		{
			e.form = XF_D;
			e.dig = (u8)(t[1] - '0');
		}
		else if (xe_eq(t, n, "+r"))
			e.plus = 'r';
		else if (xe_eq(t, n, "+c"))
			e.plus = 'c';
		else if (xe_eq(t, n, "ib"))
			e.imm = 1;
		else if (xe_eq(t, n, "iw"))
			e.imm = 2;
		else if (xe_eq(t, n, "id"))
			e.imm = 4;
		else if (xe_eq(t, n, "iq"))
			e.imm = 8;
		else if (xe_eq(t, n, "cb"))
			e.rel = 1;
		else if (xe_eq(t, n, "cd"))
			e.rel = 4;
		else if (xe_eq(t, n, "b"))
			e.byte = 1;
		else if (xe_eq(t, n, "bm"))
			e.byte = 2;
		else if (n == 2 && xe_hex(t[0]) < 16 && xe_hex(t[1]) < 16 && e.nop < 3)
			e.op[e.nop++] = (u8)(xe_hex(t[0]) * 16 + xe_hex(t[1]));
		else
			e.bad = 1;
		i = j;
	}
	if (e.nop == 0 || (e.plus == 'r' && e.form != XF_NONE))
		e.bad = 1;
	return e;
}
enum xe_id : u16
{
#define XE(n, s) XE_##n,
#include "x64_enc.def"
#undef XE
	XE_COUNT
};
extern const xenc kXenc[XE_COUNT];

//the generic emitter of a row : w operand width (32 / 64 , W? rows) ; add goes to the last opcode byte (+r : the
//register , +c : the cc , group rows : the alu op) ; reg is the modrm reg operand (/r) or is added to the digit
//(/digit group rows : the shift op) ; rm the register form or m the memory form (rm ignored) ; imm (ib .. iq ; rel
//rows write a 0 field , patched later)
void x_enc(cbuf& c, const xenc& e, u32 w, u32 add, u32 reg, u32 rm, const xm* m, u64 imm);

//---- typed emitters , intel operand order , w = 32 / 64 ----
//alu group (00 add 08 or 10 adc 18 sbb 20 and 28 sub 30 xor 38 cmp : the /digit is op >> 3)
enum : u8
{
	XA_ADD = 0x00,
	XA_OR = 0x08,
	XA_ADC = 0x10,
	XA_SBB = 0x18,
	XA_AND = 0x20,
	XA_SUB = 0x28,
	XA_XOR = 0x30,
	XA_CMP = 0x38
};
//shift group (the /digit)
enum : u8
{
	XS_ROL = 0,
	XS_ROR = 1,
	XS_SHL = 4,
	XS_SHR = 5,
	XS_SAR = 7
};
void x_mov(cbuf& c, u32 w, u32 d, u32 s);
//mov d , imm : the shortest form (32 bit zero extends , imm32 sign extended for 64 , else movabs)
void x_mov_ri(cbuf& c, u32 w, u32 d, u64 v);
void x_ld(cbuf& c, u32 w, u32 d, const xm& m);
void x_st(cbuf& c, u32 w, const xm& m, u32 s);
void x_st_i(cbuf& c, u32 w, const xm& m, s32 v);
void x_alu(cbuf& c, u32 op, u32 w, u32 d, u32 s);
void x_alu_ri(cbuf& c, u32 op, u32 w, u32 d, s32 v);
void x_alu_rm(cbuf& c, u32 op, u32 w, u32 d, const xm& m);
void x_alu_mr(cbuf& c, u32 op, u32 w, const xm& m, u32 s);
void x_alu_mi(cbuf& c, u32 op, u32 w, const xm& m, s32 v);
void x_test(cbuf& c, u32 w, u32 a, u32 b);
void x_lea(cbuf& c, u32 w, u32 d, const xm& m);
void x_shift(cbuf& c, u32 op, u32 w, u32 d);//by cl
void x_shift_i(cbuf& c, u32 op, u32 w, u32 d, u32 n);
void x_neg(cbuf& c, u32 w, u32 d);
void x_not(cbuf& c, u32 w, u32 d);
void x_setcc(cbuf& c, u32 cc, u32 d);//the low byte only
void x_movzx8(cbuf& c, u32 d, u32 s);//movzx d32 , s8
//x64 module : the rest select needs
void x_test_ri(cbuf& c, u32 w, u32 a, u32 v);
void x_imul(cbuf& c, u32 w, u32 d, u32 s);
void x_imul_ri(cbuf& c, u32 w, u32 d, u32 s, s32 v);//d = s * v
//one operand group (F7) : edx:eax = eax op r
enum : u8
{
	XG_MUL = 4,
	XG_IMUL = 5,
	XG_DIV = 6,
	XG_IDIV = 7
};
void x_grp3(cbuf& c, u32 op, u32 w, u32 r);
void x_cdq(cbuf& c);
void x_cmov(cbuf& c, u32 cc, u32 w, u32 d, u32 s);
void x_bsr(cbuf& c, u32 w, u32 d, u32 s);
void x_bt_i(cbuf& c, u32 w, u32 r, u32 k);
void x_movsx8(cbuf& c, u32 d, u32 s);//movsx d32 , s8
void x_movsx16(cbuf& c, u32 d, u32 s);
void x_movzx16(cbuf& c, u32 d, u32 s);
void x_movsxd(cbuf& c, u32 d, u32 s);//movsxd d64 , s32
void x_ld8zx(cbuf& c, u32 d, const xm& m);//movzx d32 , byte [m]
void x_st8(cbuf& c, const xm& m, u32 s);
void x_st8_i(cbuf& c, const xm& m, u32 v);
void x_setcc_m(cbuf& c, u32 cc, const xm& m);
//sse2 scalar moves (f64 bits , xmm class)
void x_movsd_ld(cbuf& c, u32 d, const xm& m);
void x_movsd_st(cbuf& c, const xm& m, u32 s);
void x_movaps(cbuf& c, u32 d, u32 s);
//short forward branches (the rel8 field , cb_rel8 it)
u32 x_jcc8(cbuf& c, u32 cc);
u32 x_jmp8(cbuf& c);
void x_push(cbuf& c, u32 r);
void x_pop(cbuf& c, u32 r);
//direct call / jmp , false (oflow set) if tgt is out of rel32 reach
bool x_call(cbuf& c, u64 tgt);
bool x_jmp(cbuf& c, u64 tgt);
void x_call_r(cbuf& c, u32 r);
void x_jmp_r(cbuf& c, u32 r);
void x_call_m(cbuf& c, const xm& m);
void x_jmp_m(cbuf& c, const xm& m);
//forward branches , return the rel32 field (cb_bind32 / cb_rel32 it)
u32 x_jcc32(cbuf& c, u32 cc);
u32 x_jmp32(cbuf& c);
//to a known target (rel8 when it fits)
bool x_jcc(cbuf& c, u32 cc, u64 tgt);
void x_ret(cbuf& c);
void x_int3(cbuf& c);
//n bytes of nops (the recommended multi byte forms)
void x_nop(cbuf& c, u32 n);
