#pragma once
//x86-64 (SysV) register description (design sec. 12.1 , 12.4) , core . constexpr data , hreg.h has the types
//gprs : class 0 (g) , bank 0 , 16 units ; xmms : class 1 (x) , bank 1 , 16 units . reg numbers are the encoding ones
//fixed : r15 = mem_base (the context at r15 + CTX_OFS , gc_context.h) , rsp = the dispatcher's frame (rt.h) ,
//xmm15 the emitter's scratch . ctx.dc stays in memory ([r15 + CTX_OFS(dc)] , saves a register , sec. 12.1)
//allocatable : rax rcx rdx rbx rsi rdi rbp r8-r14 (14) , callee saved rbx rbp r12-r14 ; xmm0-14 , all caller saved
#include "hreg.h"

enum : u8
{
	X_RAX,
	X_RCX,
	X_RDX,
	X_RBX,
	X_RSP,
	X_RBP,
	X_RSI,
	X_RDI,
	X_R8,
	X_R9,
	X_R10,
	X_R11,
	X_R12,
	X_R13,
	X_R14,
	X_R15
};
enum : u8
{
	X64C_G,//gpr class
	X64C_X//xmm class
};
#define X64_BASE X_R15
//SysV integer argument registers , return
#define X64_ARG0 X_RDI
#define X64_ARG1 X_RSI
#define X64_ARG2 X_RDX
#define X64_ARG3 X_RCX
#define X64_RET X_RAX

inline constexpr const char* const x64_gname[16] = { "rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi", "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15" };
inline constexpr const char* const x64_xname[16] = { "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7", "xmm8", "xmm9", "xmm10", "xmm11", "xmm12", "xmm13", "xmm14", "xmm15" };

#define X64_GALLOC (0xFFFFu & ~(1u << X_RSP) & ~(1u << X_R15))
#define X64_GCALLEE ((1u << X_RBX) | (1u << X_RBP) | (1u << X_R12) | (1u << X_R13) | (1u << X_R14))

//inline : one object (one address) in every tu
inline constexpr hdesc kX64 = {
	"x64",
	HT_X64,
	2,
	2,
	{ { "gpr", 16, X64_GALLOC, X64_GCALLEE }, { "xmm", 16, 0x7FFF, 0 }, { 0, 0, 0, 0 }, { 0, 0, 0, 0 } },
	{ { "g", 0, 1, 16, x64_gname }, { "x", 1, 1, 16, x64_xname }, { 0, 0, 0, 0, 0 }, { 0, 0, 0, 0, 0 }, { 0, 0, 0, 0, 0 }, { 0, 0, 0, 0, 0 }, { 0, 0, 0, 0, 0 }, { 0, 0, 0, 0, 0 } },
	//none i1 i8 i16 i32 i64 f32 f64 v2f64 v2f32 cr4 ptr , the a32 vectors , any unk
	{ HC_NONE, X64C_G, X64C_G, X64C_G, X64C_G, X64C_G, X64C_X, X64C_X, X64C_X, X64C_X, X64C_G, X64C_G, HC_NONE, HC_NONE, HC_NONE, HC_NONE, HC_NONE, HC_NONE, HC_NONE, HC_NONE, HC_NONE, HC_NONE },
	(X64C_G << 5) | X_R15,
	(X64C_G << 5) | X_RSP,
	{ HR_NONE, (X64C_X << 5) | 15, HR_NONE, HR_NONE },
	64
};
static_assert(T_COUNT == 22, "kX64.ty_cls has a class per type");
