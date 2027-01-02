#pragma once
//what an A32 word does (aot_a32_dec.cpp) , for who checks finished code (aot_a32_valid.cpp) : made from the arm arm's encoding
//tables by itself , nothing of a32_enc / a32_emit is in it . only the forms the compiler has a use for , another word is none .
//tests/aot_a32_dec_test.cpp : against objdump , all code there is and words by lot
#include "types.h"

enum : u8
{
	AI_NONE,
	//x : the opcode (0 and .. 15 mvn) , s , the second operand : sh AH_IMM imm (rot : as it stands there) , AS_REG m by sh and imm ,
	//AH_RSR m by register a
	AI_DP,
	AI_MOVW,
	AI_MOVT,
	AI_MUL,//d = n * m , s
	AI_MLA,//.. + a
	AI_UMULL,//d the low word , a the high one
	AI_SMULL,
	AI_CLZ,
	AI_EXT,//x : 0 sxtb 1 sxth 2 uxtb 3 uxth
	AI_BFX,//d = n's bits imm , x of them . s : signed
	AI_BFI,//d's bits imm , x of them = n's lowest (n 15 : 0)
	AI_SAT,//d = n shifted (sh , imm) , no more than x bits . s : signed
	AI_LDR,//x bytes (s : signed) d , [n , +- imm / m by sh and a]
	AI_STR,
	AI_LDM,//regs , [n]
	AI_STM,
	AI_B,//imm : the bytes from here
	AI_BL,
	AI_BX,//m
	AI_BLX,
	AI_NOP,
	AI_PLD,//[n , +- imm]
	AI_UDF,
	AI_MRS,//d = the flags
	AI_MSR,//.. = n
	AI_VMRS,//d (15 : the flags) = fpscr
	AI_VMSR,
	//vfp , f64 : doubles , else singles
	AI_VLDR,//d , [n , +- imm]
	AI_VSTR,
	AI_VLDM,//x registers from d on
	AI_VSTM,
	AI_VMOVI,//d = imm , a single's bits (x : as they stand there)
	AI_V3,//d = n <x> m (AV_*)
	AI_V2,//d = <x> m (AW_*)
	AI_VCMP,//d with m (s : with 0)
	AI_VCVTF,//single d of double m (f64) , or the other way
	AI_VCVTI,//d (f64 : a double) of the word in single m . s : signed
	AI_VCVTR,//the word in single d of m (f64 : a double) . s : signed , x : toward zero , else as fpscr says
	AI_VCVTX,//single d in place , a 32 bit fixed point number of imm fraction bits . x : to an integer
	AI_VCORE1,//single d (d's half) <-> core register n . x : to the core
	AI_VCORE2,//double m <-> core registers d (low) , n . x : to the core
	AI_VDUPC,//both halves of double d = core register n
	//neon , doubles of two singles
	AI_N3,//d = n <x> m (AN_*)
	AI_NX,//.. by single m (AN_MUL MLA MLS)
	AI_N2,//d = <x> m (AN_NEG ..)
	AI_NDUP,//both halves = single m
	AI_NEXT,//d = n's high half , m's low one
	AI_NSLI,//d's high half = m's low one
	AI_NSRI,//d's low half = m's high one
	AI_NIMM,//both halves imm (x , s : turned round)
	AI_NCVT,//both halves : x to a word (toward zero) , else of one . s signed , imm fraction bits
	AI_NMOVL,//quad d = double m's x byte elements widened . s signed
	AI_NQMOVN,//double d = quad m's elements , x bytes each , narrowed to half of that and kept in range . s : of signed ones , a : to
	//signed ones
	AI_NLD,//x doubles from d on , [n]
	AI_NST,
	AI_NST1,//single d , [n]
	AI_NLD1,
	AI_NLDD,//both halves of double d , [n]
	AI_COUNT
};
enum : u8
{
	AH_LSL,
	AH_LSR,
	AH_ASR,
	AH_ROR,
	AH_RRX,
	AH_RSR = 8,//| by register a
	AH_IMM = 16
};
enum : u8
{
	AV_ADD,
	AV_SUB,
	AV_MUL,
	AV_DIV,
	AV_MLA,
	AV_MLS,
	AV_NMLA,
	AV_NMLS
};
enum : u8
{
	AW_MOV,
	AW_ABS,
	AW_NEG,
	AW_SQRT
};
enum : u8
{
	AN_ADD,
	AN_SUB,
	AN_MUL,
	AN_MLA,
	AN_MLS,
	AN_BSL,
	AN_PADD,
	AN_NEG,
	AN_ABS,
	AN_GE0,
	AN_REV
};
#define AU_PRE 1//the address has the offset on it (else it is added behind)
#define AU_UP 2//.. added
#define AU_WB 4//n is it afterwards
struct ad_insn
{
	u8 op, cc, x, s, f64;
	u8 d, n, m, a;
	u8 sh, rot, am;
	u16 regs;
	u32 imm;
};
//false : not one of them
bool ad_decode(u32 w, ad_insn* o);
//as objdump writes it (w/o what stands behind an @) , at pc
u32 ad_text(const ad_insn& i, u32 pc, char* t, u32 cap);
