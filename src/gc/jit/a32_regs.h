#pragma once
//A32 (armv7-a , aapcs-vfp) register description (design sec. 12.1 , docs/dynarec/A32.md A.3) , enc . constexpr data ,
//hreg.h has the types . gprs : class 0 (g) , bank 0 , 16 units ; vfp : one bank of 64 s units , classes s (1 unit) ,
//d (2 units , d16-d31 have no s alias) , q (4 units) , p (d0-d15 , f32 pairs) , so s3 / d1 / q0 alias by their units . reg numbers are the
//encoding ones
//fixed : r11 = mem_base (guest ram below , the context at r11 + CTX_OFS) , r10 = dc (the downcount) , sp = the
//dispatcher's frame , pc ; d31 the emitter's scratch . no gpr scratch : rows that need one say `! r12`
//allocatable : r0-r9 r12 lr (12) , callee saved r4-r9 ; d0-d30 , callee saved d8-d15
#include "hreg.h"

enum : u8
{
	A_R0,
	A_R1,
	A_R2,
	A_R3,
	A_R4,
	A_R5,
	A_R6,
	A_R7,
	A_R8,
	A_R9,
	A_R10,
	A_R11,
	A_R12,
	A_SP,
	A_LR,
	A_PC
};
enum : u8
{
	A32C_G,//gpr class
	A32C_S,//f32 , s0-s31
	A32C_D,//f64 , d0-d31
	A32C_Q,//lane pairs , q0-q15
	A32C_P//f32 pairs , d0-d31 (each half of p0-p15 an s register , a32_p_low) , named p0-p31 . the jit has p0-p15 alone
};
#define A32_BASE A_R11
#define A32_DC A_R10
#define A32_IP A_R12
//aapcs integer argument registers , return
#define A32_ARG0 A_R0
#define A32_ARG1 A_R1
#define A32_ARG2 A_R2
#define A32_ARG3 A_R3
#define A32_RET A_R0

inline constexpr const char* const a32_gname[16] = { "r0", "r1", "r2", "r3", "r4", "r5", "r6", "r7", "r8", "r9", "r10", "r11", "r12", "sp", "lr", "pc" };
inline constexpr const char* const a32_sname[32] = { "s0", "s1", "s2", "s3", "s4", "s5", "s6", "s7", "s8", "s9", "s10", "s11", "s12", "s13", "s14", "s15", "s16", "s17", "s18", "s19", "s20", "s21", "s22", "s23", "s24", "s25", "s26", "s27", "s28", "s29", "s30", "s31" };
inline constexpr const char* const a32_dname[32] = { "d0", "d1", "d2", "d3", "d4", "d5", "d6", "d7", "d8", "d9", "d10", "d11", "d12", "d13", "d14", "d15", "d16", "d17", "d18", "d19", "d20", "d21", "d22", "d23", "d24", "d25", "d26", "d27", "d28", "d29", "d30", "d31" };
inline constexpr const char* const a32_pname[32] = { "p0", "p1", "p2", "p3", "p4", "p5", "p6", "p7", "p8", "p9", "p10", "p11", "p12", "p13", "p14", "p15", "p16", "p17", "p18", "p19", "p20", "p21", "p22", "p23", "p24", "p25", "p26", "p27", "p28", "p29", "p30", "p31" };
inline constexpr const char* const a32_qname[16] = { "q0", "q1", "q2", "q3", "q4", "q5", "q6", "q7", "q8", "q9", "q10", "q11", "q12", "q13", "q14", "q15" };

//r0-r9 , r12 , lr ; callee saved r4-r9
#define A32_GALLOC 0x53FFu
#define A32_GCALLEE 0x03F0u
//s units : d0-d30 (d31 = units 62 , 63 the scratch) ; callee saved d8-d15 (units 16-31)
#define A32_VALLOC ((1ull << 62) - 1)
#define A32_VCALLEE 0xFFFF0000ull
//d0-d15 , the only ones f32 values live in : the f64s , and pairs nobody reads a half of , take them last
#define A32_VLOW 0xFFFFFFFFull

//inline : one object (one address) in every tu
inline constexpr hdesc kA32 = {
	"a32",
	HT_A32,
	2,
	5,
	{ { "gpr", 16, A32_GALLOC, A32_GCALLEE }, { "vfp", 64, A32_VALLOC, A32_VCALLEE, A32_VLOW }, { 0, 0, 0, 0 }, { 0, 0, 0, 0 } },
	{ { "g", 0, 1, 16, a32_gname }, { "s", 1, 1, 32, a32_sname }, { "d", 1, 2, 32, a32_dname }, { "q", 1, 4, 16, a32_qname }, { "p", 1, 2, 32, a32_pname, 16 }, { 0, 0, 0, 0, 0 }, { 0, 0, 0, 0, 0 }, { 0, 0, 0, 0, 0 } },
	//none i1 i8 i16 i32 i64 f32 f64 v2f64 v2f32 cr4 ptr , the 4 of a q , the 4 of a d , any unk (i64 : no class , a32_legal fails a region holding one)
	{ HC_NONE, A32C_G, A32C_G, A32C_G, A32C_G, HC_NONE, A32C_S, A32C_D, A32C_Q, A32C_P, A32C_G, A32C_G, A32C_Q, A32C_Q, A32C_Q, A32C_Q, A32C_D, A32C_D, A32C_D, A32C_D, HC_NONE, HC_NONE },
	(A32C_G << 5) | A32_BASE,
	(A32C_G << 5) | A_SP,
	{ HR_NONE, (A32C_D << 5) | 31, HR_NONE, HR_NONE },
	64
};
static_assert(T_COUNT == 22, "kA32.ty_cls has a class per type");
