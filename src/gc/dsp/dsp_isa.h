#pragma once
#include "types.h"

//dsp instruction set : one table for the decoder , the assembler and the disassembler (docs/hw/DSP.md)
//encodings and mnemonics : the community's gamecube dsp user's manual

//register numbers (the 5 bit field of lri , mrr , ..)
enum
{
	DR_AR0 = 0x00,
	DR_IX0 = 0x04,
	DR_WR0 = 0x08,
	DR_ST0 = 0x0C,
	DR_AC0H = 0x10,
	DR_AC1H = 0x11,
	DR_CR = 0x12,
	DR_SR = 0x13,
	DR_PRODL = 0x14,
	DR_PRODM1 = 0x15,
	DR_PRODH = 0x16,
	DR_PRODM2 = 0x17,
	DR_AX0L = 0x18,
	DR_AX1L = 0x19,
	DR_AX0H = 0x1A,
	DR_AX1H = 0x1B,
	DR_AC0L = 0x1C,
	DR_AC1L = 0x1D,
	DR_AC0M = 0x1E,
	DR_AC1M = 0x1F,
};

//sr bits
#define DSR_C 0x0001//carry
#define DSR_O 0x0002//overflow
#define DSR_Z 0x0004
#define DSR_S 0x0008
#define DSR_AS 0x0010//doesn't fit s32
#define DSR_TB 0x0020//bits 31 and 30 are equal
#define DSR_LZ 0x0040//andf / andcf
#define DSR_OS 0x0080//sticky O
#define DSR_IE 0x0200
#define DSR_EIE 0x0800
#define DSR_AM 0x2000//1 : products aren't doubled
#define DSR_SXM 0x4000//1 : 40 bit mode
#define DSR_SU 0x8000//1 : unsigned operands
#define DSR_ARITH (DSR_C | DSR_O | DSR_Z | DSR_S | DSR_AS | DSR_TB)

//instructions , DOP_x is the row of dsp_ops[] , names w/ CC take a condition in the low 4 bits
//X(id , name , opcode , mask , words , operands)
//operands : a kind and the bit its field starts at , see dsp_isa.cpp
#define DSP_OPS(X)                                    \
	X(NOP, "nop", 0x0000, 0xFFFF, 1, "")              \
	X(DAR, "dar", 0x0004, 0xFFFC, 1, "a0")            \
	X(IAR, "iar", 0x0008, 0xFFFC, 1, "a0")            \
	X(SUBARN, "subarn", 0x000C, 0xFFFC, 1, "a0")      \
	X(ADDARN, "addarn", 0x0010, 0xFFF0, 1, "a0 i2")   \
	X(HALT, "halt", 0x0021, 0xFFFF, 1, "")            \
	X(LOOP, "loop", 0x0040, 0xFFE0, 1, "r0")          \
	X(BLOOP, "bloop", 0x0060, 0xFFE0, 2, "r0 J0")     \
	X(LRI, "lri", 0x0080, 0xFFE0, 2, "r0 I0")         \
	X(LR, "lr", 0x00C0, 0xFFE0, 2, "r0 M0")           \
	X(SR, "sr", 0x00E0, 0xFFE0, 2, "M0 r0")           \
	X(ADDI, "addi", 0x0200, 0xFEFF, 2, "A8 I0")       \
	X(XORI, "xori", 0x0220, 0xFEFF, 2, "m8 I0")       \
	X(ANDI, "andi", 0x0240, 0xFEFF, 2, "m8 I0")       \
	X(ORI, "ori", 0x0260, 0xFEFF, 2, "m8 I0")         \
	X(CMPI, "cmpi", 0x0280, 0xFEFF, 2, "A8 I0")       \
	X(ANDF, "andf", 0x02A0, 0xFEFF, 2, "m8 I0")       \
	X(ANDCF, "andcf", 0x02C0, 0xFEFF, 2, "m8 I0")     \
	X(ILRR, "ilrr", 0x0210, 0xFEFC, 1, "m8 @0")       \
	X(ILRRD, "ilrrd", 0x0214, 0xFEFC, 1, "m8 @0")     \
	X(ILRRI, "ilrri", 0x0218, 0xFEFC, 1, "m8 @0")     \
	X(ILRRN, "ilrrn", 0x021C, 0xFEFC, 1, "m8 @0")     \
	X(LSRN, "lsrn", 0x02CA, 0xFFFF, 1, "")            \
	X(ASRN, "asrn", 0x02CB, 0xFFFF, 1, "")            \
	X(IFCC, "if", 0x0270, 0xFFF0, 1, "CC")            \
	X(JCC, "j", 0x0290, 0xFFF0, 2, "CC J0")           \
	X(CALLCC, "call", 0x02B0, 0xFFF0, 2, "CC J0")     \
	X(RETCC, "ret", 0x02D0, 0xFFF0, 1, "CC")          \
	X(RTICC, "rti", 0x02F0, 0xFFF0, 1, "CC")          \
	X(ADDIS, "addis", 0x0400, 0xFE00, 1, "A8 s0")     \
	X(CMPIS, "cmpis", 0x0600, 0xFE00, 1, "A8 s0")     \
	X(LRIS, "lris", 0x0800, 0xF800, 1, "L8 s0")       \
	X(LOOPI, "loopi", 0x1000, 0xFF00, 1, "u0")        \
	X(BLOOPI, "bloopi", 0x1100, 0xFF00, 2, "u0 J0")   \
	X(SBCLR, "sbclr", 0x1200, 0xFF00, 1, "b0")        \
	X(SBSET, "sbset", 0x1300, 0xFF00, 1, "b0")        \
	X(LSL, "lsl", 0x1400, 0xFEC0, 1, "A8 q0")         \
	X(LSR, "lsr", 0x1440, 0xFEC0, 1, "A8 n0")         \
	X(ASL, "asl", 0x1480, 0xFEC0, 1, "A8 q0")         \
	X(ASR, "asr", 0x14C0, 0xFEC0, 1, "A8 n0")         \
	X(SI, "si", 0x1600, 0xFF00, 2, "k0 I0")           \
	X(JRCC, "jr", 0x1700, 0xFF10, 1, "CC j5")         \
	X(CALLRCC, "callr", 0x1710, 0xFF10, 1, "CC j5")   \
	X(LRR, "lrr", 0x1800, 0xFF80, 1, "r0 @5")         \
	X(LRRD, "lrrd", 0x1880, 0xFF80, 1, "r0 @5")       \
	X(LRRI, "lrri", 0x1900, 0xFF80, 1, "r0 @5")       \
	X(LRRN, "lrrn", 0x1980, 0xFF80, 1, "r0 @5")       \
	X(SRR, "srr", 0x1A00, 0xFF80, 1, "@5 r0")         \
	X(SRRD, "srrd", 0x1A80, 0xFF80, 1, "@5 r0")       \
	X(SRRI, "srri", 0x1B00, 0xFF80, 1, "@5 r0")       \
	X(SRRN, "srrn", 0x1B80, 0xFF80, 1, "@5 r0")       \
	X(MRR, "mrr", 0x1C00, 0xFC00, 1, "r5 r0")         \
	X(LRS, "lrs", 0x2000, 0xF800, 1, "L8 c0")         \
	X(SRSH, "srsh", 0x2800, 0xFE00, 1, "c0 H8")       \
	X(SRS, "srs", 0x2C00, 0xFC00, 1, "c0 S8")         \
	X(XORR, "xorr", 0x3000, 0xFC80, 1, "m8 h9")       \
	X(ANDR, "andr", 0x3400, 0xFC80, 1, "m8 h9")       \
	X(ORR, "orr", 0x3800, 0xFC80, 1, "m8 h9")         \
	X(ANDC, "andc", 0x3C00, 0xFE80, 1, "m8 o8")       \
	X(ORC, "orc", 0x3E00, 0xFE80, 1, "m8 o8")         \
	X(XORC, "xorc", 0x3080, 0xFE80, 1, "m8 o8")       \
	X(NOT, "not", 0x3280, 0xFE80, 1, "m8")            \
	X(LSRNRX, "lsrnrx", 0x3480, 0xFC80, 1, "A8 h9")   \
	X(ASRNRX, "asrnrx", 0x3880, 0xFC80, 1, "A8 h9")   \
	X(LSRNR, "lsrnr", 0x3C80, 0xFE80, 1, "A8 o8")     \
	X(ASRNR, "asrnr", 0x3E80, 0xFE80, 1, "A8 o8")     \
	X(ADDR, "addr", 0x4000, 0xF800, 1, "A8 R9")       \
	X(ADDAX, "addax", 0x4800, 0xFC00, 1, "A8 X9")     \
	X(ADD, "add", 0x4C00, 0xFE00, 1, "A8 B8")         \
	X(ADDP, "addp", 0x4E00, 0xFE00, 1, "A8")          \
	X(SUBR, "subr", 0x5000, 0xF800, 1, "A8 R9")       \
	X(SUBAX, "subax", 0x5800, 0xFC00, 1, "A8 X9")     \
	X(SUB, "sub", 0x5C00, 0xFE00, 1, "A8 B8")         \
	X(SUBP, "subp", 0x5E00, 0xFE00, 1, "A8")          \
	X(MOVR, "movr", 0x6000, 0xF800, 1, "A8 R9")       \
	X(MOVAX, "movax", 0x6800, 0xFC00, 1, "A8 X9")     \
	X(MOV, "mov", 0x6C00, 0xFE00, 1, "A8 B8")         \
	X(MOVP, "movp", 0x6E00, 0xFE00, 1, "A8")          \
	X(ADDAXL, "addaxl", 0x7000, 0xFC00, 1, "A8 l9")   \
	X(INCM, "incm", 0x7400, 0xFE00, 1, "A8")          \
	X(INC, "inc", 0x7600, 0xFE00, 1, "A8")            \
	X(DECM, "decm", 0x7800, 0xFE00, 1, "A8")          \
	X(DEC, "dec", 0x7A00, 0xFE00, 1, "A8")            \
	X(NEG, "neg", 0x7C00, 0xFE00, 1, "A8")            \
	X(MOVNP, "movnp", 0x7E00, 0xFE00, 1, "A8")        \
	X(NX, "nx", 0x8000, 0xF700, 1, "")                \
	X(CLR, "clr", 0x8100, 0xF700, 1, "A11")           \
	X(CMP, "cmp", 0x8200, 0xFF00, 1, "")              \
	X(MULAXH, "mulaxh", 0x8300, 0xFF00, 1, "")        \
	X(CLRP, "clrp", 0x8400, 0xFF00, 1, "")            \
	X(TSTPROD, "tstprod", 0x8500, 0xFF00, 1, "")      \
	X(TSTAXH, "tstaxh", 0x8600, 0xFE00, 1, "h8")      \
	X(M2, "m2", 0x8A00, 0xFF00, 1, "")                \
	X(M0, "m0", 0x8B00, 0xFF00, 1, "")                \
	X(CLR15, "clr15", 0x8C00, 0xFF00, 1, "")          \
	X(SET15, "set15", 0x8D00, 0xFF00, 1, "")          \
	X(SET16, "set16", 0x8E00, 0xFF00, 1, "")          \
	X(SET40, "set40", 0x8F00, 0xFF00, 1, "")          \
	X(MUL, "mul", 0x9000, 0xF700, 1, "l11 h11")       \
	X(ASR16, "asr16", 0x9100, 0xF700, 1, "A11")       \
	X(MULMVZ, "mulmvz", 0x9200, 0xF600, 1, "l11 h11 A8") \
	X(MULAC, "mulac", 0x9400, 0xF600, 1, "l11 h11 A8") \
	X(MULMV, "mulmv", 0x9600, 0xF600, 1, "l11 h11 A8") \
	X(MULX, "mulx", 0xA000, 0xE700, 1, "x12 y11")     \
	X(ABS, "abs", 0xA100, 0xF700, 1, "A11")           \
	X(TST, "tst", 0xB100, 0xF700, 1, "A11")           \
	X(MULXMVZ, "mulxmvz", 0xA200, 0xE600, 1, "x12 y11 A8") \
	X(MULXAC, "mulxac", 0xA400, 0xE600, 1, "x12 y11 A8") \
	X(MULXMV, "mulxmv", 0xA600, 0xE600, 1, "x12 y11 A8") \
	X(MULC, "mulc", 0xC000, 0xE700, 1, "m12 h11")     \
	X(CMPAXH, "cmpaxh", 0xC100, 0xE700, 1, "A11 h12") \
	X(MULCMVZ, "mulcmvz", 0xC200, 0xE600, 1, "m12 h11 A8") \
	X(MULCAC, "mulcac", 0xC400, 0xE600, 1, "m12 h11 A8") \
	X(MULCMV, "mulcmv", 0xC600, 0xE600, 1, "m12 h11 A8") \
	X(MADDX, "maddx", 0xE000, 0xFC00, 1, "x9 y8")     \
	X(MSUBX, "msubx", 0xE400, 0xFC00, 1, "x9 y8")     \
	X(MADDC, "maddc", 0xE800, 0xFC00, 1, "m9 h8")     \
	X(MSUBC, "msubc", 0xEC00, 0xFC00, 1, "m9 h8")     \
	X(LSL16, "lsl16", 0xF000, 0xFE00, 1, "A8")        \
	X(MADD, "madd", 0xF200, 0xFE00, 1, "l8 h8")       \
	X(LSR16, "lsr16", 0xF400, 0xFE00, 1, "A8")        \
	X(MSUB, "msub", 0xF600, 0xFE00, 1, "l8 h8")       \
	X(ADDPAXZ, "addpaxz", 0xF800, 0xFC00, 1, "A8 X9") \
	X(CLRL, "clrl", 0xFC00, 0xFE00, 1, "A8")          \
	X(MOVPZ, "movpz", 0xFE00, 0xFE00, 1, "A8")

//the parallel load/store half , low 8 bits (7 for the 0x3xxx ops) of the instructions from 0x3000 up
//X(id , name , opcode , mask , operands)
#define DSP_EXTS(X)                            \
	X(NOP, "", 0x00, 0xFC, "")                 \
	X(DR, "dr", 0x04, 0xFC, "a0")              \
	X(IR, "ir", 0x08, 0xFC, "a0")              \
	X(NR, "nr", 0x0C, 0xFC, "a0")              \
	X(MV, "mv", 0x10, 0xF0, "R2 S0")           \
	X(S, "s", 0x20, 0xE4, "@0 S3")             \
	X(SN, "sn", 0x24, 0xE4, "@0 S3")           \
	X(L, "l", 0x40, 0xC4, "L3 @0")             \
	X(LN, "ln", 0x44, 0xC4, "L3 @0")           \
	X(LS, "ls", 0x80, 0xCE, "R4 m0")           \
	X(SL, "sl", 0x82, 0xCE, "m0 R4")           \
	X(LSN, "lsn", 0x84, 0xCE, "R4 m0")         \
	X(SLN, "sln", 0x86, 0xCE, "m0 R4")         \
	X(LSM, "lsm", 0x88, 0xCE, "R4 m0")         \
	X(SLM, "slm", 0x8A, 0xCE, "m0 R4")         \
	X(LSNM, "lsnm", 0x8C, 0xCE, "R4 m0")       \
	X(SLNM, "slnm", 0x8E, 0xCE, "m0 R4")       \
	X(LDAX, "ldax", 0xC3, 0xCF, "X4 e5")       \
	X(LDAXN, "ldaxn", 0xC7, 0xCF, "X4 e5")     \
	X(LDAXM, "ldaxm", 0xCB, 0xCF, "X4 e5")     \
	X(LDAXNM, "ldaxnm", 0xCF, 0xCF, "X4 e5")   \
	X(LD, "ld", 0xC0, 0xCC, "x5 y4 @0")        \
	X(LDN, "ldn", 0xC4, 0xCC, "x5 y4 @0")      \
	X(LDM, "ldm", 0xC8, 0xCC, "x5 y4 @0")      \
	X(LDNM, "ldnm", 0xCC, 0xCC, "x5 y4 @0")

enum
{
#define X(id, name, op, mask, words, opr) DOP_##id,
	DSP_OPS(X)
#undef X
	DOP_COUNT,
	DOP_BAD = DOP_COUNT,//no such instruction
};
enum
{
#define X(id, name, op, mask, opr) DEX_##id,
	DSP_EXTS(X)
#undef X
	DEX_COUNT,
};

struct dsp_op
{
	const char* name;
	u16 op, mask;
	u8 words;
	const char* opr;
};
extern const dsp_op dsp_ops[DOP_COUNT + 1];
extern const dsp_op dsp_exts[DEX_COUNT];

//opcode -> DOP_* , ext byte -> DEX_* , dsp_isa_init fills them (once , any number of calls)
extern u8 dsp_op_of[0x10000];
extern u8 dsp_ext_of[0x100];
void dsp_isa_init();

//ops w/ a parallel half , and its byte
static INLINE bool dsp_has_ext(u16 op)
{
	return op >= 0x3000;
}
static INLINE u8 dsp_ext_byte(u16 op)
{
	return (op & 0xF000) == 0x3000 ? op & 0x7F : op & 0xFF;
}

extern const char* const dsp_reg_names[32];

//text of the instruction op (imm : the word after it) , returns its length in words
u32 dsp_dis(u16 op, u16 imm, char* out, u32 out_n);
//two pass assembler , returns the words written (from address 0) or -1 , w/ the reason in err
//  label:   name equ expr   .org expr   .word expr , ..   op'ext operands : ext operands   ;comment or //comment
//  expr : terms w/ + and - (0x hex , decimal , labels , equs) , a leading # (immediate) or @ (address) is optional
s32 dsp_asm(const char* src, u16* out, u32 out_max, char* err, u32 err_n);
