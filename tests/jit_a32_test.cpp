//enc : the A32 encoder , kA32 and the A32 H rows (docs/dynarec/A32.md A.3 , A.6 , A.7 , A.10) . the encoder against
//an oracle (design sec. 21.6) : every case has its text and the bytes llvm-mc gave for it ; the emitters must give
//those bytes on every host , and where an llvm-mc is installed (jit_llvm_mc) the texts are assembled again and
//compared , w/ generated sweeps (every modimm , every shifter form , every register) . then the literal pool , the
//register description and ra on it (hand written H regions , random ones of the a32 rows)
#include "unit.h"
#include "gc/jit/a32_enc.h"
#include "gc/jit/a32.h"
#include "gc/jit/jit.h"
#include "gc/jit/ra.h"
#include "gc/jit/pins.h"
#include "gc/jit/rt.h"
#if defined(__unix__) || defined(__APPLE__)
#include <unistd.h>
#define A32T_POPEN 1
#else
#define A32T_POPEN 0
#endif

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d : %s\n",__FILE__,__LINE__,#c); } } while(0)

//the buffer's address : branches are relative to it (64 MB , so -32 MB reaches)
#define AT 0x4000000ull

struct ecase
{
	const char* text;//lines of assembly (llvm-mc syntax) , one per insn
	void (*emit)(cbuf& c);
	const char* hex;
};
static const ecase ecases[] = {
	//---- data processing , immediate : every opcode , S , rotations ----
	{ "and r0, r1, #255", [](cbuf& c) { a_and(c, A_R0, A_R1, a_imm(255)); }, "ff 00 01 e2" },
	{ "eors r2, r3, #0x3fc", [](cbuf& c) { a_eors(c, A_R2, A_R3, a_imm(0x3FC)); }, "ff 2f 33 e2" },
	{ "sub r4, r5, #0xff000000", [](cbuf& c) { a_sub(c, A_R4, A_R5, a_imm(0xFF000000)); }, "ff 44 45 e2" },
	{ "rsb r6, r7, #0", [](cbuf& c) { a_rsb(c, A_R6, A_R7, a_imm(0)); }, "00 60 67 e2" },
	{ "add r8, r9, #0xf000000f", [](cbuf& c) { a_add(c, A_R8, A_R9, a_imm(0xF000000F)); }, "ff 82 89 e2" },
	{ "adc r10, r11, #0x80000000", [](cbuf& c) { a_adc(c, A_R10, A_R11, a_imm(0x80000000)); }, "02 a1 ab e2" },
	{ "sbcs r12, lr, #1", [](cbuf& c) { a_sbcs(c, A_R12, A_LR, a_imm(1)); }, "01 c0 de e2" },
	{ "rsc r0, r1, #2", [](cbuf& c) { a_rsc(c, A_R0, A_R1, a_imm(2)); }, "02 00 e1 e2" },
	{ "tst r2, #1", [](cbuf& c) { a_tst(c, A_R2, a_imm(1)); }, "01 00 12 e3" },
	{ "teq r3, #0x40000000", [](cbuf& c) { a_teq(c, A_R3, a_imm(0x40000000)); }, "01 01 33 e3" },
	{ "cmp r10, #0", [](cbuf& c) { a_cmp(c, A_R10, a_imm(0)); }, "00 00 5a e3" },
	{ "cmn r1, #4", [](cbuf& c) { a_cmn(c, A_R1, a_imm(4)); }, "04 00 71 e3" },
	{ "orr r1, r1, #0x10000", [](cbuf& c) { a_orr(c, A_R1, A_R1, a_imm(0x10000)); }, "01 18 81 e3" },
	{ "mov r0, #0", [](cbuf& c) { a_mov(c, A_R0, a_imm(0)); }, "00 00 a0 e3" },
	{ "bic r12, lr, #0x10000", [](cbuf& c) { a_bic(c, A_R12, A_LR, a_imm(0x10000)); }, "01 c8 ce e3" },
	{ "mvn r1, #0", [](cbuf& c) { a_mvn(c, A_R1, a_imm(0)); }, "00 10 e0 e3" },
	{ "movs r2, #1", [](cbuf& c) { a_movs(c, A_R2, a_imm(1)); }, "01 20 b0 e3" },
	{ "mvns r3, #0xff00", [](cbuf& c) { a_mvns(c, A_R3, a_imm(0xFF00)); }, "ff 3c f0 e3" },
	{ "ands r4, r5, #0x3f0", [](cbuf& c) { a_ands(c, A_R4, A_R5, a_imm(0x3F0)); }, "3f 4e 15 e2" },
	{ "adds r6, r6, #16", [](cbuf& c) { a_adds(c, A_R6, A_R6, a_imm(16)); }, "10 60 96 e2" },
	{ "subs r7, r7, #256", [](cbuf& c) { a_subs(c, A_R7, A_R7, a_imm(256)); }, "01 7c 57 e2" },
	{ "rsbs r0, r1, #32", [](cbuf& c) { a_rsbs(c, A_R0, A_R1, a_imm(32)); }, "20 00 71 e2" },
	{ "adcs r1, r2, #0", [](cbuf& c) { a_adcs(c, A_R1, A_R2, a_imm(0)); }, "00 10 b2 e2" },
	{ "orrs r3, r4, #0xc0000003", [](cbuf& c) { a_orrs(c, A_R3, A_R4, a_imm(0xC0000003)); }, "0f 31 94 e3" },
	{ "bics r0, r0, #3", [](cbuf& c) { a_bics(c, A_R0, A_R0, a_imm(3)); }, "03 00 d0 e3" },
	{ "sub r9, r9, #64", [](cbuf& c) { a_dp_i(c, AD_SUB, 0, A_R9, A_R9, 64); }, "40 90 49 e2" },
	//every condition
	{ "moveq r0, #1", [](cbuf& c) { a_mov(c, A_R0, a_imm(1), AC_EQ); }, "01 00 a0 03" },
	{ "movne r0, #1", [](cbuf& c) { a_mov(c, A_R0, a_imm(1), AC_NE); }, "01 00 a0 13" },
	{ "movhs r0, #1", [](cbuf& c) { a_mov(c, A_R0, a_imm(1), AC_HS); }, "01 00 a0 23" },
	{ "movlo r0, #1", [](cbuf& c) { a_mov(c, A_R0, a_imm(1), AC_LO); }, "01 00 a0 33" },
	{ "movmi r0, #1", [](cbuf& c) { a_mov(c, A_R0, a_imm(1), AC_MI); }, "01 00 a0 43" },
	{ "movpl r0, #1", [](cbuf& c) { a_mov(c, A_R0, a_imm(1), AC_PL); }, "01 00 a0 53" },
	{ "movvs r0, #1", [](cbuf& c) { a_mov(c, A_R0, a_imm(1), AC_VS); }, "01 00 a0 63" },
	{ "movvc r0, #1", [](cbuf& c) { a_mov(c, A_R0, a_imm(1), AC_VC); }, "01 00 a0 73" },
	{ "movhi r0, #1", [](cbuf& c) { a_mov(c, A_R0, a_imm(1), AC_HI); }, "01 00 a0 83" },
	{ "movls r0, #1", [](cbuf& c) { a_mov(c, A_R0, a_imm(1), AC_LS); }, "01 00 a0 93" },
	{ "movge r0, #1", [](cbuf& c) { a_mov(c, A_R0, a_imm(1), AC_GE); }, "01 00 a0 a3" },
	{ "movlt r0, #1", [](cbuf& c) { a_mov(c, A_R0, a_imm(1), AC_LT); }, "01 00 a0 b3" },
	{ "movgt r0, #1", [](cbuf& c) { a_mov(c, A_R0, a_imm(1), AC_GT); }, "01 00 a0 c3" },
	{ "movle r0, #1", [](cbuf& c) { a_mov(c, A_R0, a_imm(1), AC_LE); }, "01 00 a0 d3" },
	{ "mov r0, #1", [](cbuf& c) { a_mov(c, A_R0, a_imm(1), AC_AL); }, "01 00 a0 e3" },
	//the cr field from compare flags (A.8.2)
	{ "mov r1, #0\norrlt r1, r1, #1\norrgt r1, r1, #256\norreq r1, r1, #65536", [](cbuf& c) {
	     a_mov(c, A_R1, a_imm(0));
	     a_orr(c, A_R1, A_R1, a_imm(1), AC_LT);
	     a_orr(c, A_R1, A_R1, a_imm(0x100), AC_GT);
	     a_orr(c, A_R1, A_R1, a_imm(0x10000), AC_EQ);
	 },
	  "00 10 a0 e3 01 10 81 b3 01 1c 81 c3 01 18 81 03" },
	//adr (add / sub rd , pc , #k)
	{ "add r0, pc, #8", [](cbuf& c) { a_adr(c, A_R0, c.at + 16); }, "08 00 8f e2" },
	{ "sub r1, pc, #16", [](cbuf& c) { a_adr(c, A_R1, c.at - 8); }, "10 10 4f e2" },
	//---- data processing , register (imm shift) : every shifter form ----
	{ "add r0, r1, r2", [](cbuf& c) { a_add(c, A_R0, A_R1, a_reg(A_R2)); }, "02 00 81 e0" },
	{ "orr r0, r0, r1, lsl #24", [](cbuf& c) { a_orr(c, A_R0, A_R0, a_reg(A_R1, AS_LSL, 24)); }, "01 0c 80 e1" },
	{ "cmp r1, r0, asr #31", [](cbuf& c) { a_cmp(c, A_R1, a_reg(A_R0, AS_ASR, 31)); }, "c0 0f 51 e1" },
	{ "mov r0, r1", [](cbuf& c) { a_mov(c, A_R0, a_reg(A_R1)); }, "01 00 a0 e1" },
	{ "mov r2, r3", [](cbuf& c) { a_shift(c, A_R2, A_R3, AS_LSR, 0); }, "03 20 a0 e1" },
	{ "lsl r0, r1, #31", [](cbuf& c) { a_shift(c, A_R0, A_R1, AS_LSL, 31); }, "81 0f a0 e1" },
	{ "lsl r0, r1, #1", [](cbuf& c) { a_shift(c, A_R0, A_R1, AS_LSL, 1); }, "81 00 a0 e1" },
	{ "lsr r2, r3, #32", [](cbuf& c) { a_shift(c, A_R2, A_R3, AS_LSR, 32); }, "23 20 a0 e1" },
	{ "lsr r2, r3, #1", [](cbuf& c) { a_shift(c, A_R2, A_R3, AS_LSR, 1); }, "a3 20 a0 e1" },
	{ "asr r4, r5, #32", [](cbuf& c) { a_shift(c, A_R4, A_R5, AS_ASR, 32); }, "45 40 a0 e1" },
	{ "asr r4, r5, #7", [](cbuf& c) { a_shift(c, A_R4, A_R5, AS_ASR, 7); }, "c5 43 a0 e1" },
	{ "ror r6, r7, #31", [](cbuf& c) { a_shift(c, A_R6, A_R7, AS_ROR, 31); }, "e7 6f a0 e1" },
	{ "ror r6, r7, #1", [](cbuf& c) { a_shift(c, A_R6, A_R7, AS_ROR, 1); }, "e7 60 a0 e1" },
	{ "rrx r8, r9", [](cbuf& c) { a_shift(c, A_R8, A_R9, AS_RRX, 0); }, "69 80 a0 e1" },
	{ "lsls r0, r1, #3", [](cbuf& c) { a_movs(c, A_R0, a_reg(A_R1, AS_LSL, 3)); }, "81 01 b0 e1" },
	{ "mvn r0, r1", [](cbuf& c) { a_mvn(c, A_R0, a_reg(A_R1)); }, "01 00 e0 e1" },
	{ "mvns r2, r3, lsl #4", [](cbuf& c) { a_mvns(c, A_R2, a_reg(A_R3, AS_LSL, 4)); }, "03 22 f0 e1" },
	{ "and r0, r1, r2, lsr #7", [](cbuf& c) { a_and(c, A_R0, A_R1, a_reg(A_R2, AS_LSR, 7)); }, "a2 03 01 e0" },
	{ "bic r3, r4, r5, ror #8", [](cbuf& c) { a_bic(c, A_R3, A_R4, a_reg(A_R5, AS_ROR, 8)); }, "65 34 c4 e1" },
	{ "rsb r0, r1, r2, asr #3", [](cbuf& c) { a_rsb(c, A_R0, A_R1, a_reg(A_R2, AS_ASR, 3)); }, "c2 01 61 e0" },
	{ "sbc r0, r1, r2", [](cbuf& c) { a_sbc(c, A_R0, A_R1, a_reg(A_R2)); }, "02 00 c1 e0" },
	{ "rsc r0, r1, r2", [](cbuf& c) { a_rsc(c, A_R0, A_R1, a_reg(A_R2)); }, "02 00 e1 e0" },
	{ "adcs r0, r1, r2", [](cbuf& c) { a_adcs(c, A_R0, A_R1, a_reg(A_R2)); }, "02 00 b1 e0" },
	{ "tst r0, r1", [](cbuf& c) { a_tst(c, A_R0, a_reg(A_R1)); }, "01 00 10 e1" },
	{ "teq r0, r1, lsl #2", [](cbuf& c) { a_teq(c, A_R0, a_reg(A_R1, AS_LSL, 2)); }, "01 01 30 e1" },
	{ "cmn r0, r1", [](cbuf& c) { a_cmn(c, A_R0, a_reg(A_R1)); }, "01 00 70 e1" },
	{ "subs r0, r1, r2, lsl #1", [](cbuf& c) { a_subs(c, A_R0, A_R1, a_reg(A_R2, AS_LSL, 1)); }, "82 00 51 e0" },
	{ "eors lr, r12, r11", [](cbuf& c) { a_eors(c, A_LR, A_R12, a_reg(A_R11)); }, "0b e0 3c e0" },
	{ "eor r0, r1, r2, lsl #0", [](cbuf& c) { a_dp_r(c, AD_EOR, 0, A_R0, A_R1, A_R2, AS_ROR, 0); }, "02 00 21 e0" },
	//---- data processing , register shifted by a register ----
	{ "lsl r0, r1, r2", [](cbuf& c) { a_shiftr(c, A_R0, A_R1, AS_LSL, A_R2); }, "11 02 a0 e1" },
	{ "lsr r0, r1, r2", [](cbuf& c) { a_shiftr(c, A_R0, A_R1, AS_LSR, A_R2); }, "31 02 a0 e1" },
	{ "asr r3, r4, r5", [](cbuf& c) { a_shiftr(c, A_R3, A_R4, AS_ASR, A_R5); }, "54 35 a0 e1" },
	{ "ror r6, r7, r8", [](cbuf& c) { a_shiftr(c, A_R6, A_R7, AS_ROR, A_R8); }, "77 68 a0 e1" },
	{ "orr r0, r1, r2, lsl r3", [](cbuf& c) { a_orr(c, A_R0, A_R1, a_regr(A_R2, AS_LSL, A_R3)); }, "12 03 81 e1" },
	{ "add r0, r1, r2, asr r3", [](cbuf& c) { a_add(c, A_R0, A_R1, a_regr(A_R2, AS_ASR, A_R3)); }, "52 03 81 e0" },
	{ "cmp r0, r1, ror r2", [](cbuf& c) { a_cmp(c, A_R0, a_regr(A_R1, AS_ROR, A_R2)); }, "71 02 50 e1" },
	{ "lsrs r0, r1, r2", [](cbuf& c) { a_movs(c, A_R0, a_regr(A_R1, AS_LSR, A_R2)); }, "31 02 b0 e1" },
	{ "rsb r4, r5, r6, lsr r7", [](cbuf& c) { a_dp_rr(c, AD_RSB, 0, A_R4, A_R5, A_R6, AS_LSR, A_R7); }, "36 47 65 e0" },
	//---- constants ----
	{ "movw r3, #0x1234", [](cbuf& c) { a_movw(c, A_R3, 0x1234); }, "34 32 01 e3" },
	{ "movt r3, #0x5678", [](cbuf& c) { a_movt(c, A_R3, 0x5678); }, "78 36 45 e3" },
	{ "movw r0, #0", [](cbuf& c) { a_movw(c, A_R0, 0); }, "00 00 00 e3" },
	{ "movw r12, #0xffff", [](cbuf& c) { a_movw(c, A_R12, 0xFFFF); }, "ff cf 0f e3" },
	{ "movt lr, #0xffff", [](cbuf& c) { a_movt(c, A_LR, 0xFFFF); }, "ff ef 4f e3" },
	{ "movweq r1, #0x8000", [](cbuf& c) { a_movw(c, A_R1, 0x8000, AC_EQ); }, "00 10 08 03" },
	{ "movtne r2, #1", [](cbuf& c) { a_movt(c, A_R2, 1, AC_NE); }, "01 20 40 13" },
	{ "mov r0, #255", [](cbuf& c) { a_movk(c, A_R0, 255); }, "ff 00 a0 e3" },
	{ "mvn r0, #0", [](cbuf& c) { a_movk(c, A_R0, 0xFFFFFFFF); }, "00 00 e0 e3" },
	{ "mvn r1, #0xff00", [](cbuf& c) { a_movk(c, A_R1, 0xFFFF00FF); }, "ff 1c e0 e3" },
	{ "movw r0, #0x1234", [](cbuf& c) { a_movk(c, A_R0, 0x1234); }, "34 02 01 e3" },
	{ "movw r0, #0x5678\nmovt r0, #0x1234", [](cbuf& c) { a_movk(c, A_R0, 0x12345678); }, "78 06 05 e3 34 02 41 e3" },
	{ "movw r5, #0x1234\nmovt r5, #0x7fff", [](cbuf& c) { a_movk(c, A_R5, 0x7FFF1234); }, "34 52 01 e3 ff 5f 47 e3" },
	{ "mvn r5, #0x80000000", [](cbuf& c) { a_movk(c, A_R5, 0x7FFFFFFF); }, "02 51 e0 e3" },
	//---- multiplies , misc , extends , bit fields ----
	{ "mul r0, r1, r2", [](cbuf& c) { a_mul(c, A_R0, A_R1, A_R2); }, "91 02 00 e0" },
	{ "mullt r3, r4, r5", [](cbuf& c) { a_mul(c, A_R3, A_R4, A_R5, AC_LT); }, "94 05 03 b0" },
	{ "mla r0, r1, r2, r3", [](cbuf& c) { a_mla(c, A_R0, A_R1, A_R2, A_R3); }, "91 32 20 e0" },
	{ "smull r0, r1, r2, r3", [](cbuf& c) { a_smull(c, A_R0, A_R1, A_R2, A_R3); }, "92 03 c1 e0" },
	{ "smull lr, r12, r0, r1", [](cbuf& c) { a_smull(c, A_LR, A_R12, A_R0, A_R1); }, "90 e1 cc e0" },
	{ "umull r4, r5, r6, r7", [](cbuf& c) { a_umull(c, A_R4, A_R5, A_R6, A_R7); }, "96 47 85 e0" },
	{ "clz r0, r1", [](cbuf& c) { a_clz(c, A_R0, A_R1); }, "11 0f 6f e1" },
	{ "clzeq r2, lr", [](cbuf& c) { a_clz(c, A_R2, A_LR, AC_EQ); }, "1e 2f 6f 01" },
	{ "sxtb r0, r1", [](cbuf& c) { a_sxtb(c, A_R0, A_R1); }, "71 00 af e6" },
	{ "sxth r2, r3", [](cbuf& c) { a_sxth(c, A_R2, A_R3); }, "73 20 bf e6" },
	{ "uxtb r4, r5", [](cbuf& c) { a_uxtb(c, A_R4, A_R5); }, "75 40 ef e6" },
	{ "uxth r6, lr", [](cbuf& c) { a_uxth(c, A_R6, A_LR); }, "7e 60 ff e6" },
	{ "ubfx r0, r1, #24, #4", [](cbuf& c) { a_ubfx(c, A_R0, A_R1, 24, 4); }, "51 0c e3 e7" },
	{ "ubfx r2, r3, #0, #32", [](cbuf& c) { a_ubfx(c, A_R2, A_R3, 0, 32); }, "53 20 ff e7" },
	{ "sbfx r4, r5, #31, #1", [](cbuf& c) { a_sbfx(c, A_R4, A_R5, 31, 1); }, "d5 4f a0 e7" },
	{ "bfi r0, r1, #8, #4", [](cbuf& c) { a_bfi(c, A_R0, A_R1, 8, 4); }, "11 04 cb e7" },
	{ "bfi r2, r3, #0, #32", [](cbuf& c) { a_bfi(c, A_R2, A_R3, 0, 32); }, "13 20 df e7" },
	{ "bfi r5, r6, #31, #1", [](cbuf& c) { a_bfi(c, A_R5, A_R6, 31, 1); }, "96 5f df e7" },
	{ "bfc r4, #4, #8", [](cbuf& c) { a_bfc(c, A_R4, 4, 8); }, "1f 42 cb e7" },
	//---- loads / stores ----
	{ "ldr r10, [r11, #680]", [](cbuf& c) { a_ldr(c, A_R10, A_R11, 680); }, "a8 a2 9b e5" },
	{ "ldr r0, [r1, #4095]", [](cbuf& c) { a_ldr(c, A_R0, A_R1, 4095); }, "ff 0f 91 e5" },
	{ "ldr r0, [r1, #-4095]", [](cbuf& c) { a_ldr(c, A_R0, A_R1, -4095); }, "ff 0f 11 e5" },
	{ "ldr r0, [r1]", [](cbuf& c) { a_ldr(c, A_R0, A_R1, 0); }, "00 00 91 e5" },
	{ "ldreq r0, [r1, #4]", [](cbuf& c) { a_ldr(c, A_R0, A_R1, 4, AC_EQ); }, "04 00 91 05" },
	{ "str r0, [sp, #8]", [](cbuf& c) { a_str(c, A_R0, A_SP, 8); }, "08 00 8d e5" },
	{ "str lr, [r11, #-4]", [](cbuf& c) { a_str(c, A_LR, A_R11, -4); }, "04 e0 0b e5" },
	{ "ldrb r1, [r11, #676]", [](cbuf& c) { a_ldrb(c, A_R1, A_R11, 676); }, "a4 12 db e5" },
	{ "strb r2, [r3, #-1]", [](cbuf& c) { a_strb(c, A_R2, A_R3, -1); }, "01 20 43 e5" },
	{ "str r4, [sp, #-4]!", [](cbuf& c) { a_str_pre(c, A_R4, A_SP, -4); }, "04 40 2d e5" },
	{ "ldr r5, [sp], #4", [](cbuf& c) { a_ldr_post(c, A_R5, A_SP, 4); }, "04 50 9d e4" },
	{ "ldr r0, [pc, #-8]", [](cbuf& c) { a_ldr_lit(c, A_R0, c.at); }, "08 00 1f e5" },
	{ "ldr r1, [pc, #4095]", [](cbuf& c) { a_ldr_lit(c, A_R1, c.at + 8 + 4095); }, "ff 1f 9f e5" },
	{ "ldr r0, [r1, r2]", [](cbuf& c) { a_ldr(c, A_R0, A_R1, a_ix(A_R2)); }, "02 00 91 e7" },
	{ "ldr r0, [r1, -r2]", [](cbuf& c) { a_ldr(c, A_R0, A_R1, a_ixn(A_R2)); }, "02 00 11 e7" },
	{ "ldr r0, [r1, r2, lsl #2]", [](cbuf& c) { a_ldr(c, A_R0, A_R1, a_ix(A_R2, AS_LSL, 2)); }, "02 01 91 e7" },
	{ "str r3, [r4, -r5, asr #31]", [](cbuf& c) { a_str(c, A_R3, A_R4, a_ixn(A_R5, AS_ASR, 31)); }, "c5 3f 04 e7" },
	{ "ldrb r6, [r7, r8, lsr #32]", [](cbuf& c) { a_ldrb(c, A_R6, A_R7, a_ix(A_R8, AS_LSR, 32)); }, "28 60 d7 e7" },
	{ "strb r9, [r10, r11, ror #1]", [](cbuf& c) { a_strb(c, A_R9, A_R10, a_ix(A_R11, AS_ROR, 1)); }, "eb 90 ca e7" },
	{ "ldr r0, [r1, r2, rrx]", [](cbuf& c) { a_ldr(c, A_R0, A_R1, a_ix(A_R2, AS_RRX)); }, "62 00 91 e7" },
	{ "ldrh r0, [r1, #255]", [](cbuf& c) { a_ldrh(c, A_R0, A_R1, 255); }, "bf 0f d1 e1" },
	{ "ldrh r0, [r1, #-255]", [](cbuf& c) { a_ldrh(c, A_R0, A_R1, -255); }, "bf 0f 51 e1" },
	{ "ldrhne r0, [r1]", [](cbuf& c) { a_ldrh(c, A_R0, A_R1, 0, AC_NE); }, "b0 00 d1 11" },
	{ "pld [r1]", [](cbuf& c) { a_pld(c, A_R1, 0); }, "00 f0 d1 f5" },
	{ "pld [r12, #-28]", [](cbuf& c) { a_pld(c, A32_IP, -28); }, "1c f0 5c f5" },
	{ "pld [r11, #4095]", [](cbuf& c) { a_pld(c, A32_BASE, 4095); }, "ff ff db f5" },
	{ "strh r2, [r3, #2]", [](cbuf& c) { a_strh(c, A_R2, A_R3, 2); }, "b2 20 c3 e1" },
	{ "strhne r2, [r12], #2", [](cbuf& c) { a_strh_post(c, A_R2, A_R12, 2, AC_NE); }, "b2 20 cc 10" },
	{ "ldrsb r4, [r5, #-1]", [](cbuf& c) { a_ldrsb(c, A_R4, A_R5, -1); }, "d1 40 55 e1" },
	{ "ldrsh r6, [r7]", [](cbuf& c) { a_ldrsh(c, A_R6, A_R7, 0); }, "f0 60 d7 e1" },
	{ "ldrd r0, r1, [r2, #8]", [](cbuf& c) { a_ldrd(c, A_R0, A_R2, 8); }, "d8 00 c2 e1" },
	{ "strd r4, r5, [sp, #-16]", [](cbuf& c) { a_strd(c, A_R4, A_SP, -16); }, "f0 41 4d e1" },
	{ "ldmda r12!, {r0, r1, r2, r3}", [](cbuf& c) { a_ldm(c, A_R12, AM_DA, true, 0xF); }, "0f 00 3c e8" },
	{ "push {r4, r5, r6, r7, r8, r9, r10, r11, r12, lr}", [](cbuf& c) { a_push(c, 0x5FF0); }, "f0 5f 2d e9" },
	{ "pop {r4, r5, r6, r7, r8, r9, r10, r11, r12, pc}", [](cbuf& c) { a_pop(c, 0x9FF0); }, "f0 9f bd e8" },
	{ "ldmia lr!, {r4, r5, r6, r7}", [](cbuf& c) { a_ldm(c, A_LR, AM_IA, true, 0xF0); }, "f0 00 be e8" },
	{ "stmib r0, {r1}", [](cbuf& c) { a_stm(c, A_R0, AM_IB, false, 0x2); }, "02 00 80 e9" },
	{ "ldm r0, {r1, pc}", [](cbuf& c) { a_ldm(c, A_R0, AM_IA, false, 0x8002); }, "02 80 90 e8" },
	{ "stmda r1, {r0, lr}", [](cbuf& c) { a_stm(c, A_R1, AM_DA, false, 0x4001); }, "01 40 01 e8" },
	{ "stmdb r2, {r3, r4}", [](cbuf& c) { a_stm(c, A_R2, AM_DB, false, 0x18); }, "18 00 02 e9" },
	{ "ldmib r3!, {r0, r12}", [](cbuf& c) { a_ldm(c, A_R3, AM_IB, true, 0x1001); }, "01 10 b3 e9" },
	{ "push {r4}", [](cbuf& c) { a_push(c, 0x10); }, "04 40 2d e5" },
	{ "pop {r4}", [](cbuf& c) { a_pop(c, 0x10); }, "04 40 9d e4" },
	{ "push {lr}", [](cbuf& c) { a_push(c, 0x4000); }, "04 e0 2d e5" },
	//---- branches (b #k : k bytes from pc + 8) ----
	{ "b #256", [](cbuf& c) { a_b(c, c.at + 8 + 256); }, "40 00 00 ea" },
	{ "ble #256", [](cbuf& c) { a_b(c, c.at + 8 + 256, AC_LE); }, "40 00 00 da" },
	{ "bl #256", [](cbuf& c) { a_bl(c, c.at + 8 + 256); }, "40 00 00 eb" },
	{ "bl #-8", [](cbuf& c) { a_bl(c, c.at); }, "fe ff ff eb" },
	{ "bne #-12", [](cbuf& c) { a_b(c, c.at - 4, AC_NE); }, "fd ff ff 1a" },
	{ "bl #33554428", [](cbuf& c) { a_bl(c, c.at + 8 + 33554428); }, "ff ff 7f eb" },
	{ "b #-33554432", [](cbuf& c) { a_b(c, c.at + 8 - 33554432); }, "00 00 80 ea" },
	{ "bllt #0", [](cbuf& c) { a_bl(c, c.at + 8, AC_LT); }, "00 00 00 bb" },
	{ "beq #0\nnop", [](cbuf& c) {
	     u32 f = a_b_fwd(c, AC_EQ);
	     a_nop(c);
	     a_bind(c, f);
	 },
	  "00 00 00 0a 00 f0 20 e3" },
	{ "bx lr", [](cbuf& c) { a_bx(c, A_LR); }, "1e ff 2f e1" },
	{ "bxne r0", [](cbuf& c) { a_bx(c, A_R0, AC_NE); }, "10 ff 2f 11" },
	{ "blx r12", [](cbuf& c) { a_blx(c, A_R12); }, "3c ff 2f e1" },
	//calls : bl in reach , movw / movt ip ; blx ip for a thumb or far target
	{ "bl #1024", [](cbuf& c) { a_call(c, c.at + 8 + 1024); }, "00 01 00 eb" },
	{ "movw r12, #0x5679\nmovt r12, #0x1234\nblx r12", [](cbuf& c) { a_call(c, 0x12345679); }, "79 c6 05 e3 34 c2 41 e3 3c ff 2f e1" },
	{ "movw r12, #0x1000\nmovt r12, #0x8000\nblx r12", [](cbuf& c) { a_call(c, 0x80001000); }, "00 c0 01 e3 00 c0 48 e3 3c ff 2f e1" },
	//---- vfp (d16-d31 / odd s registers : the split bits) ----
	{ "vldr d0, [r11, #8]", [](cbuf& c) { a_vldr(c, 0, A_R11, 8); }, "02 0b 9b ed" },
	{ "vldr d16, [r0, #-1020]", [](cbuf& c) { a_vldr(c, 16, A_R0, -1020); }, "ff 0b 50 ed" },
	{ "vldr d17, [r4]", [](cbuf& c) { a_vldr(c, 17, A_R4, 0); }, "00 1b d4 ed" },
	{ "vstr d16, [sp, #504]", [](cbuf& c) { a_vstr(c, 16, A_SP, 504); }, "7e 0b cd ed" },
	{ "vstr d31, [r1, #1020]", [](cbuf& c) { a_vstr(c, 31, A_R1, 1020); }, "ff fb c1 ed" },
	{ "vldr s3, [r2, #4]", [](cbuf& c) { a_vldr_s(c, 3, A_R2, 4); }, "01 1a d2 ed" },
	{ "vldr s0, [r0]", [](cbuf& c) { a_vldr_s(c, 0, A_R0, 0); }, "00 0a 90 ed" },
	{ "vstr s31, [r3, #-8]", [](cbuf& c) { a_vstr_s(c, 31, A_R3, -8); }, "02 fa 43 ed" },
	{ "vmov.f64 d0, d17", [](cbuf& c) { a_vmov_dd(c, 0, 17); }, "61 0b b0 ee" },
	{ "vmov.f64 d31, d1", [](cbuf& c) { a_vmov_dd(c, 31, 1); }, "41 fb f0 ee" },
	{ "vmov.f32 s3, s31", [](cbuf& c) { a_vmov_ss(c, 3, 31); }, "6f 1a f0 ee" },
	{ "vmov.f32 s0, s1", [](cbuf& c) { a_vmov_ss(c, 0, 1); }, "60 0a b0 ee" },
	{ "vmov s3, r0", [](cbuf& c) { a_vmov_sr(c, 3, A_R0); }, "90 0a 01 ee" },
	{ "vmov r1, s31", [](cbuf& c) { a_vmov_rs(c, A_R1, 31); }, "90 1a 1f ee" },
	{ "vmov d16, r2, r3", [](cbuf& c) { a_vmov_drr(c, 16, A_R2, A_R3); }, "30 2b 43 ec" },
	{ "vmov r1, r2, d31", [](cbuf& c) { a_vmov_rrd(c, A_R1, A_R2, 31); }, "3f 1b 52 ec" },
	{ "vmov d3, lr, r12", [](cbuf& c) { a_vmov_drr(c, 3, A_LR, A_R12); }, "13 eb 4c ec" },
	{ "vpush {d8, d9, d10, d11, d12, d13, d14, d15}", [](cbuf& c) { a_vpush(c, 8, 8); }, "10 8b 2d ed" },
	{ "vpop {d8, d9, d10, d11, d12, d13, d14, d15}", [](cbuf& c) { a_vpop(c, 8, 8); }, "10 8b bd ec" },
	{ "vstmia r0!, {d16-d31}", [](cbuf& c) { a_vstm(c, A_R0, AM_IA, true, 16, 16); }, "20 0b e0 ec" },
	{ "vldmia r0, {d0-d15}", [](cbuf& c) { a_vldm(c, A_R0, AM_IA, false, 0, 16); }, "20 0b 90 ec" },
	{ "vldmdb r1!, {d17}", [](cbuf& c) { a_vldm(c, A_R1, AM_DB, true, 17, 1); }, "02 1b 71 ed" },
	{ "vstmdb sp!, {d31}", [](cbuf& c) { a_vstm(c, A_SP, AM_DB, true, 31, 1); }, "02 fb 6d ed" },
	//---- fp ----
	{ "vadd.f64 d0, d1, d2", [](cbuf& c) { a_vadd(c, 0, 1, 2); }, "02 0b 31 ee" },
	{ "vadd.f64 d16, d31, d17", [](cbuf& c) { a_vadd(c, 16, 31, 17); }, "a1 0b 7f ee" },
	{ "vsub.f64 d5, d6, d7", [](cbuf& c) { a_vsub(c, 5, 6, 7); }, "47 5b 36 ee" },
	{ "vsubeq.f64 d20, d3, d30", [](cbuf& c) { a_vsub(c, 20, 3, 30, AC_EQ); }, "6e 4b 73 0e" },
	{ "vmul.f64 d1, d2, d3", [](cbuf& c) { a_vmul(c, 1, 2, 3); }, "03 1b 22 ee" },
	{ "vmul.f64 d18, d19, d20", [](cbuf& c) { a_vmul(c, 18, 19, 20); }, "a4 2b 63 ee" },
	{ "vdiv.f64 d0, d1, d2", [](cbuf& c) { a_vdiv(c, 0, 1, 2); }, "02 0b 81 ee" },
	{ "vdiv.f64 d17, d2, d29", [](cbuf& c) { a_vdiv(c, 17, 2, 29); }, "2d 1b c2 ee" },
	{ "vabs.f64 d3, d4", [](cbuf& c) { a_vabs(c, 3, 4); }, "c4 3b b0 ee" },
	{ "vabs.f64 d19, d20", [](cbuf& c) { a_vabs(c, 19, 20); }, "e4 3b f0 ee" },
	{ "vmla.f64 d0, d5, d6", [](cbuf& c) { a_vmla(c, VS_MLA, 0, 5, 6); }, "06 0b 05 ee" },
	{ "vmls.f64 d17, d2, d31", [](cbuf& c) { a_vmla(c, VS_MLS, 17, 2, 31); }, "6f 1b 42 ee" },
	{ "vnmla.f64 d1, d18, d3", [](cbuf& c) { a_vmla(c, VS_NMLA, 1, 18, 3); }, "c3 1b 12 ee" },
	{ "vnmls.f64 d30, d2, d3", [](cbuf& c) { a_vmla(c, VS_NMLS, 30, 2, 3); }, "03 eb 52 ee" },
	{ "vsqrt.f64 d2, d30", [](cbuf& c) { a_vsqrt(c, 2, 30); }, "ee 2b b1 ee" },
	{ "vneg.f64 d2, d30", [](cbuf& c) { a_vneg(c, 2, 30); }, "6e 2b b1 ee" },
	{ "vcmp.f64 d1, d2", [](cbuf& c) { a_vcmp(c, 1, 2); }, "42 1b b4 ee" },
	{ "vcmpeq.f64 d17, d18", [](cbuf& c) { a_vcmp(c, 17, 18, AC_EQ); }, "62 1b f4 0e" },
	{ "vcmp.f64 d1, #0", [](cbuf& c) { a_vcmpz(c, 1); }, "40 1b b5 ee" },
	{ "vcmp.f64 d31, #0", [](cbuf& c) { a_vcmpz(c, 31); }, "40 fb f5 ee" },
	{ "vcvt.f32.f64 s0, d1", [](cbuf& c) { a_vcvt_sd(c, 0, 1); }, "c1 0b b7 ee" },
	{ "vcvt.f32.f64 s31, d17", [](cbuf& c) { a_vcvt_sd(c, 31, 17); }, "e1 fb f7 ee" },
	{ "vcvt.f64.f32 d0, s1", [](cbuf& c) { a_vcvt_ds(c, 0, 1); }, "e0 0a b7 ee" },
	{ "vcvt.f64.f32 d17, s30", [](cbuf& c) { a_vcvt_ds(c, 17, 30); }, "cf 1a f7 ee" },
	{ "vcvt.f64.s32 d0, s1", [](cbuf& c) { a_vcvt_di(c, 0, 1, true); }, "e0 0b b8 ee" },
	{ "vcvt.f64.u32 d18, s14", [](cbuf& c) { a_vcvt_di(c, 18, 14, false); }, "47 2b f8 ee" },
	{ "vcvt.s32.f64 s0, d1", [](cbuf& c) { a_vcvt_id(c, 0, 1, true, true); }, "c1 0b bd ee" },
	{ "vcvt.u32.f64 s15, d20", [](cbuf& c) { a_vcvt_id(c, 15, 20, false, true); }, "e4 7b fc ee" },
	{ "vcvtr.s32.f64 s3, d2", [](cbuf& c) { a_vcvt_id(c, 3, 2, true, false); }, "42 1b fd ee" },
	{ "vmov.32 r0, d1[1]", [](cbuf& c) { a_vmov_rd(c, A_R0, 1, 1); }, "10 0b 31 ee" },
	{ "vmov.32 r12, d17[0]", [](cbuf& c) { a_vmov_rd(c, A_R12, 17, 0); }, "90 cb 11 ee" },
	{ "vmov.32 d1[0], r0", [](cbuf& c) { a_vmov_dr(c, 1, 0, A_R0); }, "10 0b 01 ee" },
	{ "vmov.32 d31[1], lr", [](cbuf& c) { a_vmov_dr(c, 31, 1, A_LR); }, "90 eb 2f ee" },
	{ "vmrs APSR_nzcv, fpscr", [](cbuf& c) { a_vmrs(c, 15); }, "10 fa f1 ee" },
	{ "vmrseq APSR_nzcv, fpscr", [](cbuf& c) { a_vmrs(c, 15, AC_EQ); }, "10 fa f1 0e" },
	{ "vmrs r0, fpscr", [](cbuf& c) { a_vmrs(c, A_R0); }, "10 0a f1 ee" },
	{ "vmsr fpscr, r1", [](cbuf& c) { a_vmsr(c, A_R1); }, "10 1a e1 ee" },
	{ "mrs r0, apsr", [](cbuf& c) { a_mrs(c, A_R0); }, "00 00 0f e1" },
	{ "msr APSR_nzcvq, r2", [](cbuf& c) { a_msr(c, A_R2); }, "02 f0 28 e1" },
	{ "ssat r0, #8, r1", [](cbuf& c) { a_ssat(c, A_R0, 8, A_R1); }, "11 00 a7 e6" },
	{ "ssat r12, #16, r3", [](cbuf& c) { a_ssat(c, A_R12, 16, A_R3); }, "13 c0 af e6" },
	{ "usat r0, #8, r1", [](cbuf& c) { a_usat(c, A_R0, 8, A_R1); }, "11 00 e8 e6" },
	{ "usat r2, #16, lr", [](cbuf& c) { a_usat(c, A_R2, 16, A_LR); }, "1e 20 f0 e6" },
	//---- fast fp ----
	{ "vadd.f32 s0, s1, s2", [](cbuf& c) { a_vs3(c, VS_ADD, 0, 1, 2); }, "81 0a 30 ee" },
	{ "vsub.f32 s31, s2, s29", [](cbuf& c) { a_vs3(c, VS_SUB, 31, 2, 29); }, "6e fa 71 ee" },
	{ "vmul.f32 s3, s4, s5", [](cbuf& c) { a_vs3(c, VS_MUL, 3, 4, 5); }, "22 1a 62 ee" },
	{ "vdiv.f32 s16, s17, s31", [](cbuf& c) { a_vs3(c, VS_DIV, 16, 17, 31); }, "af 8a 88 ee" },
	{ "vmla.f32 s1, s2, s3", [](cbuf& c) { a_vs3(c, VS_MLA, 1, 2, 3); }, "21 0a 41 ee" },
	{ "vmls.f32 s1, s2, s3", [](cbuf& c) { a_vs3(c, VS_MLS, 1, 2, 3); }, "61 0a 41 ee" },
	{ "vnmla.f32 s1, s2, s3", [](cbuf& c) { a_vs3(c, VS_NMLA, 1, 2, 3); }, "61 0a 51 ee" },
	{ "vnmls.f32 s30, s2, s3", [](cbuf& c) { a_vs3(c, VS_NMLS, 30, 2, 3); }, "21 fa 11 ee" },
	{ "vabs.f32 s1, s30", [](cbuf& c) { a_vs2(c, VS_ABS, 1, 30); }, "cf 0a f0 ee" },
	{ "vneg.f32 s1, s30", [](cbuf& c) { a_vs2(c, VS_NEG, 1, 30); }, "4f 0a f1 ee" },
	{ "vsqrt.f32 s1, s30", [](cbuf& c) { a_vs2(c, VS_SQRT, 1, 30); }, "cf 0a f1 ee" },
	{ "vcmp.f32 s1, s30", [](cbuf& c) { a_vs2(c, VS_CMP, 1, 30); }, "4f 0a f4 ee" },
	{ "vcmp.f32 s31, #0", [](cbuf& c) { a_vcmpz_s(c, 31); }, "40 fa f5 ee" },
	{ "vmoveq.f32 s1, s2", [](cbuf& c) { a_vmov_ss(c, 1, 2, AC_EQ); }, "41 0a f0 0e" },
	{ "vmov.f32 s14, #1.0", [](cbuf& c) { a_vmov_si(c, 14, 0x70); }, "00 7a b7 ee" },
	{ "vmov.f32 s1, #-2.0", [](cbuf& c) { a_vmov_si(c, 1, 0x80); }, "00 0a f8 ee" },
	{ "vcvt.f32.s32 s1, s2", [](cbuf& c) { a_vcvt_si(c, 1, 2); }, "c1 0a f8 ee" },
	{ "vcvt.s32.f32 s2, s1", [](cbuf& c) { a_vcvt_is(c, 2, 1, true); }, "e0 1a bd ee" },
	{ "vcvtr.s32.f32 s2, s1", [](cbuf& c) { a_vcvt_is(c, 2, 1, false); }, "60 1a bd ee" },
	{ "vcvt.f32.s32 s3, s3, #1", [](cbuf& c) { a_vcvt_fx(c, 3, false, 1); }, "ef 1a fa ee" },
	{ "vcvt.f32.s32 s2, s2, #32", [](cbuf& c) { a_vcvt_fx(c, 2, false, 32); }, "c0 1a ba ee" },
	{ "vcvt.s32.f32 s31, s31, #14", [](cbuf& c) { a_vcvt_fx(c, 31, true, 14); }, "c9 fa fe ee" },
	{ "vadd.f32 d0, d17, d2", [](cbuf& c) { a_vn3(c, VN_ADD, 0, 17, 2); }, "82 0d 01 f2" },
	{ "vsub.f32 d16, d1, d18", [](cbuf& c) { a_vn3(c, VN_SUB, 16, 1, 18); }, "22 0d 61 f2" },
	{ "vmul.f32 d3, d4, d5", [](cbuf& c) { a_vn3(c, VN_MUL, 3, 4, 5); }, "15 3d 04 f3" },
	{ "vmla.f32 d3, d4, d5", [](cbuf& c) { a_vn3(c, VN_MLA, 3, 4, 5); }, "15 3d 04 f2" },
	{ "vmls.f32 d3, d4, d5", [](cbuf& c) { a_vn3(c, VN_MLS, 3, 4, 5); }, "15 3d 24 f2" },
	{ "vbsl d7, d8, d31", [](cbuf& c) { a_vn3(c, VN_BSL, 7, 8, 31); }, "3f 71 18 f3" },
	{ "vpadd.f32 d3, d4, d21", [](cbuf& c) { a_vn3(c, VN_PADD, 3, 4, 21); }, "25 3d 04 f3" },
	{ "vmul.f32 d3, d20, d5[1]", [](cbuf& c) { a_vn3x(c, VN_MUL, 3, 20, 11); }, "e5 39 a4 f2" },
	{ "vmla.f32 d19, d4, d15[0]", [](cbuf& c) { a_vn3x(c, VN_MLA, 19, 4, 30); }, "4f 31 e4 f2" },
	{ "vmls.f32 d3, d4, d0[1]", [](cbuf& c) { a_vn3x(c, VN_MLS, 3, 4, 1); }, "60 35 a4 f2" },
	{ "vneg.f32 d1, d18", [](cbuf& c) { a_vn2(c, VN_NEG, 1, 18); }, "a2 17 b9 f3" },
	{ "vabs.f32 d17, d2", [](cbuf& c) { a_vn2(c, VN_ABS, 17, 2); }, "02 17 f9 f3" },
	{ "vcge.f32 d7, d2, #0", [](cbuf& c) { a_vn2(c, VN_GE0, 7, 2); }, "82 74 b9 f3" },
	{ "vrev64.32 d7, d8", [](cbuf& c) { a_vn2(c, VN_REV, 7, 8); }, "08 70 b8 f3" },
	{ "vdup.32 d3, d4[1]", [](cbuf& c) { a_vdup(c, 3, 9); }, "04 3c bc f3" },
	{ "vdup.32 d19, d15[0]", [](cbuf& c) { a_vdup(c, 19, 30); }, "0f 3c f4 f3" },
	{ "vdup.32 d3, r12", [](cbuf& c) { a_vdup_r(c, 3, 12); }, "10 cb 83 ee" },
	{ "vdup.32 d19, r2", [](cbuf& c) { a_vdup_r(c, 19, 2); }, "90 2b 83 ee" },
	{ "vext.32 d3, d19, d5, #1", [](cbuf& c) { a_vext1(c, 3, 19, 5); }, "85 34 b3 f2" },
	{ "vsli.64 d4, d18, #32", [](cbuf& c) { a_vsli32(c, 4, 18); }, "b2 45 a0 f3" },
	{ "vsri.64 d19, d6, #32", [](cbuf& c) { a_vsri32(c, 19, 6); }, "96 34 e0 f3" },
	{ "vmvn.i32 d7, #0x0", [](cbuf& c) { a_vones(c, 7); }, "30 70 80 f2" },
	{ "vmvn.i32 d18, #0x0", [](cbuf& c) { a_vones(c, 18); }, "30 20 c0 f2" },
	{ "vmov.f32 d7, #1.0", [](cbuf& c) { a_vone(c, 7); }, "10 7f 87 f2" },
	{ "vmov.f32 d18, #1.0", [](cbuf& c) { a_vone(c, 18); }, "10 2f c7 f2" },
	{ "vcvt.f32.s32 d1, d18", [](cbuf& c) { a_vncvt(c, 1, 18, false, 0); }, "22 16 bb f3" },
	{ "vcvt.s32.f32 d17, d2", [](cbuf& c) { a_vncvt(c, 17, 2, true, 0); }, "02 17 fb f3" },
	{ "vcvt.f32.s32 d1, d2, #1", [](cbuf& c) { a_vncvt(c, 1, 2, false, 1); }, "12 1e bf f2" },
	{ "vcvt.s32.f32 d1, d2, #32", [](cbuf& c) { a_vncvt(c, 1, 2, true, 32); }, "12 1f a0 f2" },
	{ "vmovl.s8 q3, d7", [](cbuf& c) { a_vmovl(c, 3, 7, false, 8); }, "17 6a 88 f2" },
	{ "vmovl.u8 q9, d6", [](cbuf& c) { a_vmovl(c, 9, 6, true, 8); }, "16 2a c8 f3" },
	{ "vmovl.s16 q3, d6", [](cbuf& c) { a_vmovl(c, 3, 6, false, 16); }, "16 6a 90 f2" },
	{ "vmovl.u16 q3, d17", [](cbuf& c) { a_vmovl(c, 3, 17, true, 16); }, "31 6a 90 f3" },
	{ "vqmovn.s32 d6, q3", [](cbuf& c) { a_vqmovn(c, 6, 3, false, 16); }, "86 62 b6 f3" },
	{ "vqmovun.s32 d6, q9", [](cbuf& c) { a_vqmovn(c, 6, 9, true, 16); }, "62 62 b6 f3" },
	{ "vqmovn.s16 d22, q3", [](cbuf& c) { a_vqmovn(c, 22, 3, false, 8); }, "86 62 f2 f3" },
	{ "vqmovun.s16 d6, q3", [](cbuf& c) { a_vqmovn(c, 6, 3, true, 8); }, "46 62 b2 f3" },
	{ "vld1.32 {d17}, [r12]", [](cbuf& c) { a_vld1(c, 17, A_R12); }, "8f 17 6c f4" },
	{ "vst1.32 {d1}, [r12]", [](cbuf& c) { a_vst1(c, 1, A_R12); }, "8f 17 0c f4" },
	{ "vld1.32 {d28-d30}, [r12]", [](cbuf& c) { a_vld1n(c, 28, 3, A_R12); }, "8f c6 6c f4" },
	{ "vst1.32 {d28-d29}, [r12]", [](cbuf& c) { a_vst1n(c, 28, 2, A_R12); }, "8f ca 4c f4" },
	{ "vst1.32 {d3[1]}, [r12]", [](cbuf& c) { a_vst1x(c, 7, A_R12); }, "8f 38 8c f4" },
	{ "vst1.32 {d15[0]}, [r3]", [](cbuf& c) { a_vst1x(c, 30, A_R3); }, "0f f8 83 f4" },
	{ "vst1.32 {d17[1]}, [r12]", [](cbuf& c) { a_vst1x(c, 35, A_R12); }, "8f 18 cc f4" },
	{ "vst1.32 {d30[0]}, [r3]", [](cbuf& c) { a_vst1x(c, 60, A_R3); }, "0f e8 c3 f4" },
	{ "vld1.32 {d3[1]}, [r12]", [](cbuf& c) { a_vld1x(c, 7, A_R12); }, "8f 38 ac f4" },
	{ "vld1.32 {d29[0]}, [lr]", [](cbuf& c) { a_vld1x(c, 58, A_LR); }, "0f d8 ee f4" },
	{ "vld1.32 {d5[]}, [r12]", [](cbuf& c) { a_vld1d(c, 5, A_R12); }, "8f 5c ac f4" },
	{ "vld1.32 {d22[]}, [r1]", [](cbuf& c) { a_vld1d(c, 22, A_R1); }, "8f 6c e1 f4" },
	{ "vmov.f32 d7, #0.5", [](cbuf& c) { a_vn_fimm(c, 7, 0x60); }, "10 7f 86 f2" },
	{ "vmov.f32 d20, #-2.0", [](cbuf& c) { a_vn_fimm(c, 20, 0x80); }, "10 4f c0 f3" },
	{ "vmov.f32 d19, #31.0", [](cbuf& c) { a_vn_fimm(c, 19, 0x3F); }, "1f 3f c3 f2" },
	//---- hints , udf ----
	{ "nop", [](cbuf& c) { a_nop(c); }, "00 f0 20 e3" },
	{ "nopeq", [](cbuf& c) { a_nop(c, AC_EQ); }, "00 f0 20 03" },
	{ "udf #0", [](cbuf& c) { a_udf(c); }, "f0 00 f0 e7" },
	{ "udf #65535", [](cbuf& c) { a_udf(c, 0xFFFF); }, "ff ff ff e7" },
	{ "udf #4660", [](cbuf& c) { a_udf(c, 0x1234); }, "f4 23 f1 e7" },
};
#define NCASES (sizeof(ecases) / sizeof(ecases[0]))

static u32 unhex(const char* h, u8* out)
{
	u32 n = 0;
	while (*h)
	{
		if (*h == ' ')
		{
			h++;
			continue;
		}
		out[n++] = (u8)strtoul(h, (char**)&h, 16);
	}
	return n;
}
static u32 le32(const u8* p)
{
	return p[0] | (p[1] << 8) | (p[2] << 16) | ((u32)p[3] << 24);
}

//---- the oracle's batch : texts (one insn a line) and the words we emitted for them ----
#define OB_MAX 12000
struct obatch
{
	u32 n;
	u32 w[OB_MAX];
	char* txt;//lines
	u32 tlen, tcap;
};
static obatch* ob;
static void ob_add(const char* text, const u8* bytes, u32 len)
{
	u32 nl = 1;
	for (const char* p = text; *p; p++)
		nl += *p == '\n';
	if (ob->n + nl > OB_MAX || ob->tlen + strlen(text) + 2 > ob->tcap || len != nl * 4)
	{
		printf("  oracle : '%s' doesn't fit the batch (or its words aren't one a line)\n", text);
		CHECK(false);
		return;
	}
	for (u32 i = 0; i < nl; i++)
		ob->w[ob->n++] = le32(bytes + 4 * i);
	ob->tlen += snprintf(ob->txt + ob->tlen, ob->tcap - ob->tlen, "%s\n", text);
}

//rows : the most specific row each word matches , counted (every row has a case)
static u32 row_hits[AE_COUNT];
static u32 row_of(u32 w)
{
	u32 best = AE_COUNT, bn = 0;
	for (u32 i = 0; i < AE_COUNT; i++)
	{
		u32 n = __builtin_popcount(kAenc[i].fixed);
		if ((w & kAenc[i].fixed) == kAenc[i].key && n > bn)
		{
			best = i;
			bn = n;
		}
	}
	return best;
}

static void t_known()
{
	u8 buf[64], want[64];
	for (u32 i = 0; i < NCASES; i++)
	{
		cbuf c;
		cb_init(c, buf, sizeof(buf), AT);
		ecases[i].emit(c);
		u32 n = unhex(ecases[i].hex, want);
		bool ok = !c.oflow && c.len == n && memcmp(buf, want, n) == 0;
		if (!ok)
		{
			printf("  enc %s : want %s , got", ecases[i].text, ecases[i].hex);
			for (u32 k = 0; k < c.len && k < sizeof(buf); k++)
				printf(" %02x", buf[k]);
			printf("%s\n", c.oflow ? " (oflow)" : "");
		}
		CHECK(ok);
		for (u32 k = 0; k + 4 <= c.len && k + 4 <= sizeof(buf); k += 4)
		{
			u32 r = row_of(le32(buf + k));
			if (r < AE_COUNT)
				row_hits[r]++;
		}
		if (ok)
			ob_add(ecases[i].text, buf, c.len);
	}
	for (u32 i = 0; i < AE_COUNT; i++)
	{
		if (!row_hits[i])
			printf("  row %s : no case\n", kAeName[i]);
		CHECK(row_hits[i] > 0);
	}
	printf("  %u encoding rows , %u cases\n", (u32)AE_COUNT, (u32)NCASES);
}

//operands that don't encode : nothing emitted , oflow , false
static void t_bad()
{
	u8 buf[64];
	cbuf c;
#define BAD(e)                                \
	do                                        \
	{                                         \
		cb_init(c, buf, sizeof(buf), AT);     \
		bool r_ = (e);                        \
		CHECK(!r_ && c.oflow && c.len == 0); \
	} while (0)
	BAD(a_add(c, A_R0, A_R1, a_imm(0x101)));
	BAD(a_mov(c, A_R0, a_imm(0x1FE00000)));
	BAD(a_shift(c, A_R0, A_R1, AS_LSL, 32));
	BAD(a_shift(c, A_R0, A_R1, AS_ROR, 32));
	BAD(a_ldr(c, A_R0, A_R1, 4096));
	BAD(a_str(c, A_R0, A_R1, -4096));
	BAD(a_ldrh(c, A_R0, A_R1, 256));
	BAD(a_pld(c, A_R1, -4096));
	BAD(a_ldrd(c, A_R1, A_R2, 0));
	BAD(a_strd(c, A_LR, A_R2, 0));
	BAD(a_vldr(c, 0, A_R0, 1024));
	BAD(a_vldr(c, 0, A_R0, 2));
	BAD(a_vstr(c, 32, A_R0, 0));
	BAD(a_ldm(c, A_R0, AM_IA, false, 0));
	BAD(a_vldm(c, A_R0, AM_DB, false, 0, 1));
	BAD(a_vstm(c, A_R0, AM_IA, false, 30, 3));
	BAD(a_vpush(c, 0, 17));
	BAD(a_ubfx(c, A_R0, A_R1, 24, 9));
	BAD(a_bfi(c, A_R0, A_R1, 0, 0));
	BAD(a_bfi(c, A_R0, A_PC, 0, 4));
	BAD(a_b(c, AT + 8 + (32 << 20)));
	BAD(a_bl(c, AT + 8 - (32 << 20) - 4));
	BAD(a_b(c, AT + 2));
	BAD(a_adr(c, A_R0, AT + 8 + 0x101));
	BAD(a_ldr_lit(c, A_R0, AT + 8 + 4096));
	BAD(a_enc(c, kAenc[AE_movw], { { 'i', 0x10000 } }));
	BAD(a_enc(c, kAenc[AE_movw], { { 'm', 1 } }));
#undef BAD
	//a missing field is 0 , one the row hasn't may be given as 0
	cb_init(c, buf, sizeof(buf), AT);
	CHECK(a_enc(c, kAenc[AE_nop], { { 'c', AC_AL }, { 'm', 0 } }) && le32(buf) == 0xE320F000 && !c.oflow);
	//a full buffer flags oflow , the length still counts
	u8 small[3];
	cb_init(c, small, sizeof(small), AT);
	a_ldr(c, A_R0, A_R1, 4);
	CHECK(c.oflow && c.len == 4);
	//a patch : cond and link bit kept
	cb_init(c, buf, sizeof(buf), AT);
	a_bl(c, AT + 0x100, AC_GT);
	CHECK(a_patch_b(c, 0, AT + 8 + 0x40) && le32(buf) == 0xCB000010);
	CHECK(!a_patch_b(c, 0, AT + 8 + (32 << 20)) && c.oflow);
}

//no row reaches the divide space (sdiv / udiv : the a9 has none) , no emitted word is in it
static void t_nodiv()
{
	static constexpr aenc sdiv = ae_parse("cccc 0111 0001 dddd 1111 mmmm 0001 nnnn");
	static constexpr aenc udiv = ae_parse("cccc 0111 0011 dddd 1111 mmmm 0001 nnnn");
	static_assert(!sdiv.bad && !udiv.bad, "the divide patterns");
	for (u32 i = 0; i < AE_COUNT; i++)
	{
		const aenc& e = kAenc[i];
		for (u32 k = 0; k < 2; k++)
		{
			const aenc& d = k ? udiv : sdiv;
			//both patterns fix the bits in common the same way : some word matches both
			bool meet = ((e.fixed & d.fixed) & (e.key ^ d.key)) == 0;
			if (meet)
				printf("  row %s reaches the %s space\n", kAeName[i], k ? "udiv" : "sdiv");
			CHECK(!meet);
		}
	}
	for (u32 i = 0; i < ob->n; i++)
	{
		u32 w = ob->w[i];
		CHECK((w & sdiv.fixed) != sdiv.key && (w & udiv.fixed) != udiv.key);
	}
}

//---- generated sweeps (oracle only : our words vs llvm-mc's) ----
static void gen(const char* text, void (*emit)(cbuf&, u32, u32, u32), u32 a, u32 b, u32 x)
{
	u8 buf[16];
	cbuf c;
	cb_init(c, buf, sizeof(buf), AT);
	emit(c, a, b, x);
	CHECK(!c.oflow);
	if (!c.oflow)
		ob_add(text, buf, c.len);
}
static const char* const sh_name[4] = { "lsl", "lsr", "asr", "ror" };
static const char* const cc_name[15] = { "eq", "ne", "hs", "lo", "mi", "pl", "vs", "vc", "hi", "ls", "ge", "lt", "gt", "le", "" };
static void t_sweeps()
{
	char t[128];
	//every modimm (each value once) , mov and the alternatives' mvn / cmn forms
	static u8 seen[4096];
	u32 nmod = 0;
	for (u32 rot = 0; rot < 16; rot++)
		for (u32 i8 = 0; i8 < 256; i8++)
		{
			u32 s = 2 * rot;
			u32 v = s ? (i8 >> s) | (i8 << (32 - s)) : i8;
			s32 m = a32_modimm(v);
			//it encodes , w/ the smallest rotation
			CHECK(m >= 0 && (u32)(m >> 8) <= rot);
			u32 back = (m & 0xFF) >> (2 * (m >> 8)) | (u32)((u64)(m & 0xFF) << (32 - 2 * (m >> 8)));
			CHECK(back == v);
			if (seen[m])
				continue;
			seen[m] = 1;
			nmod++;
			snprintf(t, sizeof(t), "mov r%u, #0x%x", nmod % 13, v);
			gen(t, [](cbuf& c, u32 r, u32 v, u32) { a_mov(c, r, a_imm(v)); }, nmod % 13, v, 0);
		}
	CHECK(nmod == 3073);
	//every shifter amount and type , register shifts , every condition of a few rows
	for (u32 sh = 0; sh < 4; sh++)
		for (u32 n = 1; n <= 32; n++)
		{
			if (n == 32 && (sh == AS_LSL || sh == AS_ROR))
				continue;
			snprintf(t, sizeof(t), "add r%u, r%u, r%u, %s #%u", n % 15, (n + 3) % 15, (n + 7) % 15, sh_name[sh], n);
			gen(t, [](cbuf& c, u32 a, u32 sh, u32 n) { a_add(c, a % 15, (a + 3) % 15, a_reg((a + 7) % 15, sh, n)); }, n, sh, n);
			snprintf(t, sizeof(t), "ldr r%u, [r%u, -r%u, %s #%u]", n % 15, (n + 5) % 15, (n + 9) % 15, sh_name[sh], n);
			gen(t, [](cbuf& c, u32 a, u32 sh, u32 n) { a_ldr(c, a % 15, (a + 5) % 15, a_ixn((a + 9) % 15, sh, n)); }, n, sh, n);
		}
	for (u32 cc = 0; cc < 15; cc++)
		for (u32 op = 0; op < 16; op++)
		{
			static const char* const dpn[16] = { "and", "eor", "sub", "rsb", "add", "adc", "sbc", "rsc", "tst", "teq", "cmp", "cmn", "orr", "mov", "bic", "mvn" };
			u32 s = (op + cc) & 1;
			//rd / rn not pc (unpredictable w/ a register shift)
			u32 d = op % 13;
			if (op >= AD_TST && op <= AD_CMN)
				snprintf(t, sizeof(t), "%s%s r%u, r%u, %s r%u", dpn[op], cc_name[cc], d, cc, sh_name[cc & 3], (op + cc) % 15);
			else if (op == AD_MOV || op == AD_MVN)
				snprintf(t, sizeof(t), "%s%s%s r%u, r%u, %s r%u", dpn[op], s ? "s" : "", cc_name[cc], d, cc, sh_name[cc & 3], (op + cc) % 15);
			else
				snprintf(t, sizeof(t), "%s%s%s r%u, r%u, r%u, %s r%u", dpn[op], s ? "s" : "", cc_name[cc], d, d, cc, sh_name[cc & 3], (op + cc) % 15);
			gen(t, [](cbuf& c, u32 op, u32 cc, u32 s) { a_dp_rr(c, op, s, op % 13, op % 13, cc, cc & 3, (op + cc) % 15, cc); }, op, cc, s);
		}
	//every register in every vfp form , gprs in the ld / st and mul forms
	for (u32 r = 0; r < 32; r++)
	{
		snprintf(t, sizeof(t), "vldr d%u, [r%u, #%d]", r, r % 13, -(s32)(4 * r));
		gen(t, [](cbuf& c, u32 r, u32, u32) { a_vldr(c, r, r % 13, -(s32)(4 * r)); }, r, 0, 0);
		snprintf(t, sizeof(t), "vstr s%u, [r%u, #%u]", r, (r + 1) % 13, 1020 - 4 * r);
		gen(t, [](cbuf& c, u32 r, u32, u32) { a_vstr_s(c, r, (r + 1) % 13, 1020 - 4 * r); }, r, 0, 0);
		snprintf(t, sizeof(t), "vmov.f64 d%u, d%u", r, 31 - r);
		gen(t, [](cbuf& c, u32 r, u32, u32) { a_vmov_dd(c, r, 31 - r); }, r, 0, 0);
		snprintf(t, sizeof(t), "vmov.f32 s%u, s%u", 31 - r, r);
		gen(t, [](cbuf& c, u32 r, u32, u32) { a_vmov_ss(c, 31 - r, r); }, r, 0, 0);
		snprintf(t, sizeof(t), "vmov s%u, r%u", r, r % 13);
		gen(t, [](cbuf& c, u32 r, u32, u32) { a_vmov_sr(c, r, r % 13); }, r, 0, 0);
		snprintf(t, sizeof(t), "vmov r%u, s%u", (r + 2) % 13, r);
		gen(t, [](cbuf& c, u32 r, u32, u32) { a_vmov_rs(c, (r + 2) % 13, r); }, r, 0, 0);
		snprintf(t, sizeof(t), "vmov d%u, r%u, r%u", r, r % 13, (r + 4) % 13);
		gen(t, [](cbuf& c, u32 r, u32, u32) { a_vmov_drr(c, r, r % 13, (r + 4) % 13); }, r, 0, 0);
		snprintf(t, sizeof(t), "vmov r%u, r%u, d%u", r % 13, (r + 6) % 13, r);
		gen(t, [](cbuf& c, u32 r, u32, u32) { a_vmov_rrd(c, r % 13, (r + 6) % 13, r); }, r, 0, 0);
		if (r < 16)
		{
			snprintf(t, sizeof(t), "vldmia r%u!, {d%u-d%u}", r % 13, r, r + 15 - r / 2);
			gen(t, [](cbuf& c, u32 r, u32, u32) { a_vldm(c, r % 13, AM_IA, true, r, 16 - r / 2); }, r, 0, 0);
			snprintf(t, sizeof(t), "ldr r%u, [r%u, #%d]", r, 15 - r, -(s32)(r * 273));
			gen(t, [](cbuf& c, u32 r, u32, u32) { a_ldr(c, r, 15 - r, -(s32)(r * 273)); }, r, 0, 0);
			snprintf(t, sizeof(t), "strb r%u, [r%u, #%u]", (r + 1) % 15, r, r * 255);
			gen(t, [](cbuf& c, u32 r, u32, u32) { a_strb(c, (r + 1) % 15, r, r * 255); }, r, 0, 0);
			snprintf(t, sizeof(t), "ldrsh r%u, [r%u, #%d]", r % 15, (r + 1) % 15, -(s32)(r * 17));
			gen(t, [](cbuf& c, u32 r, u32, u32) { a_ldrsh(c, r % 15, (r + 1) % 15, -(s32)(r * 17)); }, r, 0, 0);
			snprintf(t, sizeof(t), "umull r%u, r%u, r%u, r%u", r % 15, (r + 1) % 15, (r + 2) % 15, (r + 3) % 15);
			gen(t, [](cbuf& c, u32 r, u32, u32) { a_umull(c, r % 15, (r + 1) % 15, (r + 2) % 15, (r + 3) % 15); }, r, 0, 0);
			snprintf(t, sizeof(t), "mla r%u, r%u, r%u, r%u", r % 15, (r + 4) % 15, (r + 8) % 15, (r + 12) % 15);
			gen(t, [](cbuf& c, u32 r, u32, u32) { a_mla(c, r % 15, (r + 4) % 15, (r + 8) % 15, (r + 12) % 15); }, r, 0, 0);
			snprintf(t, sizeof(t), "ubfx r%u, r%u, #%u, #%u", r % 15, 14 - r % 15, r * 2, 32 - r * 2);
			gen(t, [](cbuf& c, u32 r, u32, u32) { a_ubfx(c, r % 15, 14 - r % 15, r * 2, 32 - r * 2); }, r, 0, 0);
			snprintf(t, sizeof(t), "bfi r%u, r%u, #%u, #%u", r % 15, 14 - r % 15, 31 - r, r + 1);
			gen(t, [](cbuf& c, u32 r, u32, u32) { a_bfi(c, r % 15, 14 - r % 15, 31 - r, r + 1); }, r, 0, 0);
		}
	}
	//register lists (pc / lr in them) , every mode
	static const char* const mn[4] = { "da", "ia", "db", "ib" };
	u32 rs = 0x1234567;
	for (u32 i = 0; i < 64; i++)
	{
		rs = rs * 1103515245 + 12345;
		u32 list = (rs >> 8) & 0xFFFF;
		u32 rn = i % 13, mode = i & 3;
		bool wb = (i >> 2) & 1;
		if (wb)
			list &= ~(1u << rn);
		if (!list)
			list = 1u << 14;
		u32 o = snprintf(t, sizeof(t), "%s%s r%u%s, {", i & 8 ? "ldm" : "stm", mn[mode], rn, wb ? "!" : "");
		for (u32 r = 0, first = 1; r < 16; r++)
			if (list >> r & 1)
			{
				o += snprintf(t + o, sizeof(t) - o, "%s%s", first ? "" : ", ", a32_gname[r]);
				first = 0;
			}
		snprintf(t + o, sizeof(t) - o, "}");
		u8 buf[16];
		cbuf c;
		cb_init(c, buf, sizeof(buf), AT);
		if (i & 8)
			a_ldm(c, rn, mode, wb, list);
		else
			a_stm(c, rn, mode, wb, list);
		CHECK(!c.oflow);
		ob_add(t, buf, c.len);
	}
	//branches over the range
	for (u32 i = 0; i < 48; i++)
	{
		s32 d = (s32)(((i * 0x9E3779B1u) >> 6) & ~3u) % (32 << 20);
		if (i & 1)
			d = -d;
		if (i == 0)
			d = (32 << 20) - 4;
		if (i == 1)
			d = -(32 << 20);
		snprintf(t, sizeof(t), "b%s%s #%d", i & 2 ? "l" : "", cc_name[i % 15], d);
		u8 buf[16];
		cbuf c;
		cb_init(c, buf, sizeof(buf), AT);
		if (i & 2)
			a_bl(c, AT + 8 + (s64)d, i % 15);
		else
			a_b(c, AT + 8 + (s64)d, i % 15);
		CHECK(!c.oflow);
		ob_add(t, buf, c.len);
	}
	printf("  %u modimms , %u oracle words in all\n", nmod, ob->n);
}

//the oracle : llvm-mc assembles the texts , its encodings must be ours
static void t_oracle()
{
#if A32T_POPEN
	const char* mc = jit_llvm_mc();
	if (!mc)
	{
		printf("  llvm-mc not found , the oracle check is skipped (the known bytes were checked)\n");
		return;
	}
	char src[64], cmd[320];
	const char* td = getenv("TMPDIR");
	snprintf(src, sizeof(src), "%s/ngc_a32_XXXXXX", td && strlen(td) < 40 ? td : "/tmp");
	int fd = mkstemp(src);
	if (fd < 0)
		return;
	bool wr = write(fd, ob->txt, ob->tlen) == (ssize_t)ob->tlen;
	close(fd);
	CHECK(wr);
	//errors to their own file (warnings would split the encoding lines)
	char efn[80];
	snprintf(efn, sizeof(efn), "%s.err", src);
	snprintf(cmd, sizeof(cmd), "%s --triple=armv7a-linux-gnueabihf -mattr=+neon,+vfp3 --show-encoding %s 2> %s", mc, src, efn);
	FILE* p = popen(cmd, "r");
	u32 k = 0, bad = 0, err = 0;
	static char line[1024];
	while (p && fgets(line, sizeof(line), p))
	{
		const char* e = strstr(line, "encoding: [");
		if (!e)
			continue;
		u8 got[8];
		u32 n = 0;
		for (const char* q = e + 11; *q && *q != ']' && n < sizeof(got);)
		{
			if (q[0] == '0' && q[1] == 'x')
				got[n++] = (u8)strtoul(q, (char**)&q, 16);
			else
				q++;
		}
		if (k < ob->n && (n != 4 || le32(got) != ob->w[k]))
		{
			if (++bad <= 8)
				printf("  oracle : word %u : llvm-mc %08X , ours %08X :%s", k, n == 4 ? le32(got) : 0, ob->w[k], line);
		}
		k++;
	}
	if (p)
		pclose(p);
	FILE* ef = fopen(efn, "r");
	while (ef && fgets(line, sizeof(line), ef))
	{
		//<file>:<line>:<col>: error , the text of that line
		const char* el = strstr(line, ": error");
		if (!el)
			continue;
		u32 ln = (u32)strtoul(line + strlen(src) + 1, 0, 10);
		const char* t = ob->txt;
		for (u32 i = 1; i < ln && t; i++)
		{
			t = strchr(t, '\n');
			t = t ? t + 1 : 0;
		}
		if (++err <= 8)
			printf("  oracle : llvm-mc refuses '%.*s'%s", t ? (int)(strchr(t, '\n') - t) : 0, t ? t : "", el);
	}
	if (ef)
		fclose(ef);
	unlink(efn);
	unlink(src);
	CHECK(err == 0 && bad == 0 && k == ob->n);
	printf("  oracle : %u encodings checked against %s (%u differ , %u errors)\n", k, mc, bad, err);
#else
	printf("  no popen here , the oracle check is skipped (the known bytes were checked)\n");
#endif
}

//---- immediates ----
static void t_imm()
{
	//every 8 bit value at every rotation encodes (t_sweeps) ; values w/ more than 8 significant bits in any rotation
	//don't
	static const u32 no[] = { 0x101, 0x1FE00000, 0x00FF00FF, 0x102, 0xFF0000FF, 0x12345678, 0xFFFFFFFE, 0x80000101, 0x1FF, 0x3FC00000 + 1 };
	for (u32 i = 0; i < sizeof(no) / 4; i++)
		CHECK(a32_modimm(no[i]) < 0);
	//random : encodes iff some even rotate left of v fits 8 bits ; the encoding decodes to v
	u32 rs = 0xACE1, nok = 0;
	for (u32 i = 0; i < 200000; i++)
	{
		rs ^= rs << 13;
		rs ^= rs >> 17;
		rs ^= rs << 5;
		//sparse values now and then (more of them encode)
		u32 v = i & 1 ? rs : rs & (rs >> 7) & (rs >> 13) & (rs >> 3);
		bool any = false;
		for (u32 r = 0; r < 32; r += 2)
			any |= ((v << r) | (r ? v >> (32 - r) : 0)) < 256;
		s32 m = a32_modimm(v);
		CHECK((m >= 0) == any);
		if (m >= 0)
		{
			u32 s = 2 * (m >> 8), x = m & 0xFF;
			CHECK((s ? (x >> s) | (x << (32 - s)) : x) == v);
			nok++;
		}
	}
	CHECK(nok > 1000);
	//the rows' alternatives (A.6)
	CHECK(a32_imm_ok(OP_a32_add, 4) && a32_imm_ok(OP_a32_add, 0xFFFFFFFC) && !a32_imm_ok(OP_a32_add, 0x101));
	CHECK(a32_imm_ok(OP_a32_sub, 0xFFFFFF00) && a32_imm_ok(OP_a32_sub, 0x3FC));
	CHECK(a32_imm_ok(OP_a32_adds, 0) && a32_imm_ok(OP_a32_adds, 0xFFFFFFFC) && a32_imm_ok(OP_a32_subs, 0xFFFFFFFF));
	CHECK(a32_imm_ok(OP_a32_adcs, 0xFFFFFFFE) && a32_imm_ok(OP_a32_sbcs, 0xFFFFFFFF) && !a32_imm_ok(OP_a32_adcs, 0x12345));
	CHECK(a32_imm_ok(OP_a32_and, 0xFFFFFF00) && a32_imm_ok(OP_a32_and, 0x7F) && !a32_imm_ok(OP_a32_and, 0xFFFF));
	CHECK(a32_imm_ok(OP_a32_cmp, 0xFFFFFFFF) && a32_imm_ok(OP_a32_cmp, 0) && a32_imm_ok(OP_a32_cmp, 0x80000000) && !a32_imm_ok(OP_a32_cmp, 0x101));
	CHECK(!a32_imm_ok(OP_a32_orr, 0xFFFFFF00) && !a32_imm_ok(OP_a32_eor, 0xFFFFFFFF) && a32_imm_ok(OP_a32_eor, 0x80000000));
	CHECK(!a32_imm_ok(OP_a32_bic, 0xFFFFFF00) && a32_imm_ok(OP_a32_bic, 3) && !a32_imm_ok(OP_a32_rsb, 0xFFFFFFFF) && a32_imm_ok(OP_a32_rsbs, 32));
	CHECK(a32_imm_ok(OP_a32_tst, 0x40000000) && !a32_imm_ok(OP_a32_tst, 0x7FFFFFFF) && a32_imm_ok(OP_a32_mvn, 0xFF00));
	CHECK(a32_imm_ok(OP_a32_csel, 0xFFFFFFFF) && a32_imm_ok(OP_a32_csel, 1) && !a32_imm_ok(OP_a32_csel, 0x1234));
	CHECK(a32_imm_ok(OP_a32_lsl, 31) && !a32_imm_ok(OP_a32_lsr, 32) && a32_imm_ok(OP_a32_ror, 0) && a32_imm_ok(OP_a32_lsls, 1));
	CHECK(a32_imm_ok(OP_h_const, 0x12345678) && !a32_imm_ok(OP_a32_mul, 2) && !a32_imm_ok(OP_a32_smull, 2) && !a32_imm_ok(OP_x64_add, 1));
	//reach
	CHECK(a32_reach24(AT, AT + 8 + (32 << 20) - 4) && !a32_reach24(AT, AT + 8 + (32 << 20)));
	CHECK(a32_reach24(AT, AT + 8 - (32 << 20)) && !a32_reach24(AT, AT + 4 - (32 << 20)) && !a32_reach24(AT, AT + 6));
	CHECK(ac_inv(AC_EQ) == AC_NE && ac_inv(AC_LT) == AC_GE && ac_inv(AC_HI) == AC_LS && ac_inv(AC_CS) == AC_CC);
}

//---- literal pool ----
//the word a use reads (ldr / vldr [pc , #+-d])
static u64 lit_at(const cbuf& c, u32 at, bool v)
{
	u32 w = cb_get32(c, at);
	s64 d = v ? 4 * (s64)(w & 0xFF) : (s64)(w & 0xFFF);
	if (!(w & (1u << 23)))
		d = -d;
	u64 a = at + 8 + d;
	if (a + (v ? 8 : 4) > c.len)
		return ~0ull;
	return v ? cb_get32(c, (u32)a) | ((u64)cb_get32(c, (u32)a + 4) << 32) : cb_get32(c, (u32)a);
}
static void t_pool()
{
	static u8 buf[16384];
	cbuf c;
	apool p;
	//dedup , both kinds , f64 8 aligned (the buffer at 4 mod 8) , no jump at the end
	cb_init(c, buf, sizeof(buf), 0x10004);
	ap_init(p);
	CHECK(!ap_due(c, p, 64));
	CHECK(ap_ldr(c, p, A_R0, 0x12345678));
	CHECK(ap_vldr(c, p, 17, 0x0123456789ABCDEFull));
	CHECK(ap_ldr(c, p, A_R1, 0xDEADBEEF));
	CHECK(ap_ldr(c, p, A_R2, 0x12345678, AC_NE));
	CHECK(ap_vldr(c, p, 3, 0x0123456789ABCDEFull));
	CHECK(ap_vldr(c, p, 4, 0x3FF0000000000000ull));
	CHECK(p.nw == 6 && p.nu == 6);
	u32 end = c.len;
	ap_flush(c, p, false);
	CHECK(!c.oflow && p.nw == 0 && p.nu == 0 && p.flushes == 1 && p.words == 6);
	//a pad , 2 f64 , 2 words
	CHECK(c.len == end + 4 + 24 && le32(buf + end) == A32_UDF && ((c.at + end + 4) & 7) == 0);
	CHECK(lit_at(c, 0, false) == 0x12345678 && lit_at(c, 4, true) == 0x0123456789ABCDEFull && lit_at(c, 8, false) == 0xDEADBEEF);
	CHECK(lit_at(c, 12, false) == 0x12345678 && lit_at(c, 16, true) == 0x0123456789ABCDEFull && lit_at(c, 20, true) == 0x3FF0000000000000ull);
	CHECK((cb_get32(c, 12) >> 28) == AC_NE && (cb_get32(c, 4) & 0x0FF00F00) == 0x0DD00B00);
	//mid code : b over the pool , no pad w/o f64
	cb_init(c, buf, sizeof(buf), 0x10000);
	ap_init(p);
	a_nop(c);
	ap_ldr(c, p, A_R3, 7);
	ap_flush(c, p, true);
	a_nop(c);
	CHECK(c.len == 20 && cb_get32(c, 8) == 0xEA000000 && lit_at(c, 4, false) == 7);
	//the oldest use decides : ap_due before every insn , flushed behind a b while every use still reaches
	for (u32 v = 0; v < 2; v++)
	{
		cb_init(c, buf, sizeof(buf), 0x20000);
		ap_init(p);
		u32 nuse = 0, maxd = 0;
		for (u32 i = 0; i < 3000 && !c.oflow; i++)
		{
			if (ap_due(c, p, 8))
				ap_flush(c, p, true);
			if (i % 97 == 0)
			{
				bool ok = v ? ap_vldr(c, p, i % 32, 0x100000000ull * i + i) : ap_ldr(c, p, i % 13, i * 3);
				CHECK(ok);
				nuse++;
			}
			else
				a_nop(c);
		}
		ap_flush(c, p, false);
		CHECK(!c.oflow && p.flushes >= 2);
		//every use reads its value
		u32 seen = 0;
		for (u32 at = 0; at < c.len; at += 4)
		{
			u32 w = cb_get32(c, at);
			bool isl = (w & 0x0F7F0000) == 0x051F0000, isv = (w & 0x0F3F0F00) == 0x0D1F0B00;
			if (!isl && !isv)
				continue;
			u32 d = v ? 4 * (w & 0xFF) : (w & 0xFFF);
			maxd = d > maxd ? d : maxd;
			u32 k = seen * 97;
			u64 want = v ? 0x100000000ull * k + k : k * 3;
			CHECK(lit_at(c, at, v) == want);
			seen++;
		}
		CHECK(seen == nuse && maxd <= (v ? 1020u : 4095u) && maxd > (v ? 900u : 3900u));
	}
	//full : due , then refused
	cb_init(c, buf, sizeof(buf), 0x10000);
	ap_init(p);
	u32 i = 0;
	while (ap_ldr(c, p, A_R0, i))
		i++;
	CHECK(i == AP_MAXW && ap_due(c, p, 0));
	//a use left out of reach : oflow at the flush
	cb_init(c, buf, sizeof(buf), 0x10000);
	ap_init(p);
	ap_vldr(c, p, 0, 1);
	for (u32 k = 0; k < 300; k++)
		a_nop(c);
	ap_flush(c, p, false);
	CHECK(c.oflow);
}

//---- kA32 ----
static void t_desc()
{
	const hdesc& d = kA32;
	CHECK(d.ncls == 5 && d.nbank == 2 && d.tgt == HT_A32 && d.nspill == 64);
	CHECK(hd_cls(d, T_I32) == A32C_G && hd_cls(d, T_I1) == A32C_G && hd_cls(d, T_CR4) == A32C_G && hd_cls(d, T_PTR) == A32C_G);
	CHECK(hd_cls(d, T_I64) == HC_NONE && hd_cls(d, T_F32) == A32C_S && hd_cls(d, T_F64) == A32C_D && hd_cls(d, T_V2F64) == A32C_Q && hd_cls(d, T_ANY) == HC_NONE);
	//units : s3 is d1's high half , d16 has no s alias , q8 = d16 + d17
	CHECK(hr_units(d, mk_hr(A32C_S, 3)) == (1ull << 3) && hr_units(d, mk_hr(A32C_D, 1)) == (3ull << 2));
	CHECK((hr_units(d, mk_hr(A32C_S, 3)) & hr_units(d, mk_hr(A32C_D, 1))) != 0 && (hr_units(d, mk_hr(A32C_S, 4)) & hr_units(d, mk_hr(A32C_D, 1))) == 0);
	CHECK(hr_units(d, mk_hr(A32C_D, 16)) == (3ull << 32));
	for (u32 s = 0; s < 32; s++)
		CHECK((hr_units(d, mk_hr(A32C_S, s)) & hr_units(d, mk_hr(A32C_D, 16))) == 0);
	CHECK(hr_units(d, mk_hr(A32C_Q, 8)) == (hr_units(d, mk_hr(A32C_D, 16)) | hr_units(d, mk_hr(A32C_D, 17))));
	CHECK(hr_units(d, mk_hr(A32C_Q, 15)) == (0xFull << 60) && hr_bank(d, mk_hr(A32C_Q, 15)) == 1);
	//alloc / callee : r10 r11 sp pc and d31 not handed out ; r4-r9 , d8-d15 survive calls
	CHECK(d.bank[0].alloc == 0x53FF && d.bank[0].callee == 0x03F0);
	for (u32 r = A_R10; r <= A_PC; r++)
		CHECK(!(d.bank[0].alloc >> r & 1) == (r != A_R12 && r != A_LR));
	CHECK(!(d.bank[1].alloc & hr_units(d, mk_hr(A32C_D, 31))) && (d.bank[1].alloc & hr_units(d, mk_hr(A32C_D, 30))) == hr_units(d, mk_hr(A32C_D, 30)));
	u64 dc = 0;
	for (u32 r = 8; r < 16; r++)
		dc |= hr_units(d, mk_hr(A32C_D, r));
	CHECK(d.bank[1].callee == dc && hb_caller(d, 0) == 0x500F);
	CHECK(hr_reg(d.base) == A_R11 && hr_cls(d.base) == A32C_G && hr_reg(d.sp) == A_SP && d.tmp[0] == HR_NONE && d.tmp[1] == mk_hr(A32C_D, 31));
	//names
	char n[16];
	CHECK(strcmp(hr_name(&d, mk_hr(A32C_G, A_LR), n), "lr") == 0 && strcmp(hr_name(&d, mk_hr(A32C_G, A_R12), n), "r12") == 0);
	CHECK(strcmp(hr_name(&d, mk_hr(A32C_S, 31), n), "s31") == 0 && strcmp(hr_name(&d, mk_hr(A32C_D, 17), n), "d17") == 0 && strcmp(hr_name(&d, mk_hr(A32C_Q, 15), n), "q15") == 0);
	CHECK(hr_find(&d, "lr", 2) == mk_hr(A32C_G, A_LR) && hr_find(&d, "r10", 3) == mk_hr(A32C_G, A_R10) && hr_find(&d, "d31", 3) == mk_hr(A32C_D, 31));
	CHECK(hr_find(&d, "s3", 2) == mk_hr(A32C_S, 3) && hr_find(&d, "q8", 2) == mk_hr(A32C_Q, 8) && hr_find(&d, "rax", 3) == HR_NONE);
	CHECK(hd_find("a32", 3) == &kA32 && hd_find("x64", 3) == &kX64 && hd_find("a3", 2) == 0);
}

//---- the A32 rows (ops_a32.def) ----
static void t_rows()
{
	//after every x64 row (their ids don't move) , the last rows of the table (the fp rows , the aot's , the vertex kernels')
	CHECK(OP_a32_add > OP_x64_evcallv);
#if !NGC_AOT
	CHECK(OP_a32_ffci + 1 == OP_a32_vadd);
#endif
	CHECK(OP_a32_xpld == OP_COUNT - 1);
	u32 n = 0;
	for (u32 op = OP_H_FIRST; op < OP_COUNT; op++)
	{
		const hop_info& h = hopi(op);
		if (h.tgt != HT_A32)
		{
			CHECK(strncmp(op_name(op), "a32_", 4) != 0);
			continue;
		}
		n++;
		CHECK(strncmp(op_name(op), "a32_", 4) == 0 && !h.bad && h.maxsz > 0 && h.maxsz % 4 == 0);
		for (u32 k = 0; k < 3; k++)
			if (h.a[k].k == HK_FIX)
				CHECK(h.a[k].cls < kA32.ncls && h.a[k].reg < kA32.cls[h.a[k].cls].nregs && (kA32.bank[0].alloc >> h.a[k].reg & 1));
		for (u32 k = 0; k < 2; k++)
			if (h.r[k].k == HK_FIX)
				CHECK(h.r[k].cls == A32C_G && h.r[k].reg == A_R0);
	}
	CHECK(n == OP_COUNT - OP_a32_add);
	const hop_info& e = hopi(OP_a32_evcall);
	CHECK((e.hf & HF_CALL) && (e.hf & HF_WF) && e.r[0].k == HK_FIX && e.r[0].reg == A_R0);
	CHECK(e.a[0].k == HK_FIX && e.a[0].reg == A_R0 && e.a[1].reg == A_R1 && e.a[2].reg == A_R2 && e.maxsz == 152);
	CHECK(hopi(OP_a32_evcallv).r[0].k == HK_NONE && (hopi(OP_a32_evcallv).hf & HF_CALL));
	//a call clobbers r0-r3 r12 lr , d0-d7 d16-d30
	u64 vc = 0;
	for (u32 r = 0; r < 31; r++)
		if (r < 8 || r >= 16)
			vc |= hr_units(kA32, mk_hr(A32C_D, r));
	CHECK(hop_clob(kA32, OP_a32_evcall, 0) == 0x500F && hop_clob(kA32, OP_a32_evcall, 1) == vc);
	CHECK(hop_clob(kA32, OP_a32_crpack, 0) == (1u << A_R12) && hop_clob(kA32, OP_a32_crunpk, 0) == (1u << A_R12) && hop_clob(kA32, OP_a32_add, 0) == 0);
	CHECK(hopi(OP_a32_bfi).r[0].k == HK_TIED && hopi(OP_a32_bfi).r[0].reg == 0 && hopi(OP_a32_csel).r[0].k == HK_TIED && hopi(OP_a32_csel).r[0].reg == 2);
	CHECK((hopi(OP_a32_adcs).hf & (HF_WF | HF_RF)) == (HF_WF | HF_RF) && (hopi(OP_a32_bcc).hf & HF_RF) && !(hopi(OP_a32_add).hf & HF_WF));
	CHECK(kOps[OP_a32_smull].nr == 2 && (kOps[OP_a32_bcc].fl & OF_TERM) && (kOps[OP_a32_stm].fl & OF_SIDE));
	CHECK(hopi(OP_a32_setcc).maxsz == 8 && hopi(OP_a32_crf).maxsz == 16 && hopi(OP_a32_crunpk).maxsz == 28 && hopi(OP_a32_ldm).maxsz == 8);
}

//---- ra on kA32 ----
static nir_arena* ar;
static char err[256];
static char tbuf[64 * 1024];
static nfn F;

static bool parse(nfn& f, const char* t)
{
	nfn_init(f, ar);
	if (!nir_parse(f, t, err, sizeof(err)))
	{
		printf("  parse: %s\n", err);
		return false;
	}
	cfg_build(f);
	return true;
}
static void dump(const nfn& f)
{
	nir_print(f, tbuf, sizeof(tbuf));
	printf("%s", tbuf);
}
//ra + the validators , false (+ the region) on a problem ; quiet : no print for a failed ra
static bool ra_chk(nfn& f, bool quiet = false)
{
	f.hd = &kA32;
	if (!ra_run(f, kA32))
	{
		if (!quiet)
			printf("  ra: %s\n", nir_fail_msg(f));
		return false;
	}
	cfg_build(f);
	bool ok = nir_validate(f, err, sizeof(err));
	if (!ok)
		printf("  nir_validate: %s\n", err);
	else if (!(ok = ra_validate(f, kA32, err, sizeof(err))))
		printf("  ra_validate: %s\n", err);
	if (!ok)
		dump(f);
	return ok;
}
static void hb_begin(u32 nb)
{
	nfn_init(F, ar);
	F.pc0 = 0x80003100;
	for (u32 b = 0; b < nb; b++)
		nir_blk(F, 0x80003100 + b * 0x40);
	nb_begin(F);
	nb_at(F, 0);
	F.props = P_HIR;
	F.hd = &kA32;
}
static u16 H(u16 op, u32 ty, opnd a0 = 0, opnd a1 = 0, opnd a2 = 0, u32 aux = 0)
{
	if (op == OP_h_stctx && ty == T_NONE)
		ty = okind(a1) == K_VAL ? res_ty(F.n[val_id(a1)], val_res(a1)) : (u32)T_I32;
	if ((op == OP_a32_cmp || op == OP_a32_tst) && ty == T_NONE)
		ty = okind(a0) == K_VAL ? res_ty(F.n[val_id(a0)], val_res(a0)) : (u32)T_I32;
	return nb_add(F, op, (u8)ty, a0, a1, a2, aux, NIR_NOGI);
}
static opnd V(u32 id, u32 r = 0)
{
	return mk_val(id, r);
}
static bool hb_end()
{
	nb_end(F);
	cfg_build(F);
	if (!nir_validate(F, err, sizeof(err)))
	{
		printf("  pre ra region: %s\n", err);
		dump(F);
		return false;
	}
	return true;
}
//the register of the value node id's operand k reads
static u32 opreg(const nfn& f, u32 id, u32 k)
{
	opnd o = f.n[id].a[k];
	return f.hreg[val_id(o)][val_res(o)];
}
static u32 find_op(const nfn& f, u32 op, u32 nth = 0)
{
	for (u32 i = 0; i < f.nseq; i++)
		if (f.n[f.seq[i]].op == op && nth-- == 0)
			return f.seq[i];
	return 0;
}

static const char* contract_txt =
"rgn @80003100 mtag=0x0000 props=0x82 host=a32\n"
"b0 @80003100 succ=-,-\n"
"  %0 = h_gblk aux=0x80003100\n"
"  %1:i32 = h_ldctx r3\n"
"  %2:i32 = h_ldctx r4\n"
"  %3:i32 = a32_add %1, %2\n"
"  %4:i32 = h_stctx r3, %3\n"
"  %5 = h_exit #0\n";

struct vneg
{
	const char* txt;
	const char* want;//in the message , 0 : valid
};
#define VA "rgn @80003100 mtag=0x0000 props=0x182 host=a32 nspill=1\nb0 @80003100 succ=-,-\n"
static const vneg vnegs[] = {
	//a value across a call in a callee saved register , the args / result in r0-r2 / r0
	{ VA "  %0:i32 = h_ldctx r3 hr=r4\n  %1:i32 = h_copy %0 hr=r0\n  %2:i32 = a32_evcall %1^ hr=r0\n  %3:i32 = h_stctx r5, %2^\n  %4:i32 = h_stctx r6, %0^\n  %5 = h_exit #0\n", 0 },
	//r12 / lr / r3 don't survive the call
	{ VA "  %0:i32 = h_ldctx r3 hr=r12\n  %1:i32 = h_copy %0 hr=r0\n  %2:i32 = a32_evcall %1^ hr=r0\n  %3:i32 = h_stctx r5, %2^\n  %4:i32 = h_stctx r6, %0^\n  %5 = h_exit #0\n", "clobbered" },
	{ VA "  %0:i32 = h_ldctx r3 hr=lr\n  %1:i32 = a32_evcall hr=r0\n  %2:i32 = h_stctx r5, %1^\n  %3:i32 = h_stctx r6, %0^\n  %4 = h_exit #0\n", "clobbered" },
	{ VA "  %0:i32 = h_ldctx r3 hr=r3\n  %1:i32 = a32_evcall hr=r0\n  %2:i32 = h_stctx r5, %1^\n  %3:i32 = h_stctx r6, %0^\n  %4 = h_exit #0\n", "clobbered" },
	//r12 named by crpack's clobber
	{ VA "  %0:i32 = h_ldctx r3 hr=r12\n  %1:i32 = h_ldctx cr0 hr=r1\n  %2:cr4 = a32_crpack %1^ hr=r2\n  %3:i32 = h_stctx r5, %0^\n  %4:i32 = a32_crunpk %2^ hr=r2\n  %5:i32 = h_stctx cr1, %4^\n  %6 = h_exit #0\n", "clobbered" },
	{ VA "  %0:i32 = h_ldctx r3 hr=lr\n  %1:i32 = h_ldctx cr0 hr=r1\n  %2:cr4 = a32_crpack %1^ hr=r2\n  %3:i32 = h_stctx r5, %0^\n  %4:i32 = a32_crunpk %2^ hr=r2\n  %5:i32 = h_stctx cr1, %4^\n  %6 = h_exit #0\n", 0 },
	//fp : d8 / q4 (d8 d9) / s16 (d8's low half) survive a call , d16 / q3 / s15 don't
	{ VA "  %0:f64 = h_ldctx f3.0 hr=d8\n  %1:i32 = a32_evcall hr=r0\n  %2:i32 = h_stctx r5, %1^\n  %3:f64 = h_stctx f4.0, %0^\n  %4 = h_exit #0\n", 0 },
	{ VA "  %0:f64 = h_ldctx f3.0 hr=d16\n  %1:i32 = a32_evcall hr=r0\n  %2:i32 = h_stctx r5, %1^\n  %3:f64 = h_stctx f4.0, %0^\n  %4 = h_exit #0\n", "clobbered" },
	{ VA "  %0:v2f64 = h_const hr=q4\n  %1:i32 = a32_evcall hr=r0\n  %2:i32 = h_stctx r5, %1^\n  %3:v2f64 = h_spill #0, %0^\n  %4 = h_exit #0\n", 0 },
	{ VA "  %0:v2f64 = h_const hr=q3\n  %1:i32 = a32_evcall hr=r0\n  %2:i32 = h_stctx r5, %1^\n  %3:v2f64 = h_spill #0, %0^\n  %4 = h_exit #0\n", "clobbered" },
	{ VA "  %0:f32 = h_const hr=s16\n  %1:i32 = a32_evcall hr=r0\n  %2:i32 = h_stctx r5, %1^\n  %3:f32 = h_spill #0, %0^\n  %4 = h_exit #0\n", 0 },
	{ VA "  %0:f32 = h_const hr=s15\n  %1:i32 = a32_evcall hr=r0\n  %2:i32 = h_stctx r5, %1^\n  %3:f32 = h_spill #0, %0^\n  %4 = h_exit #0\n", "clobbered" },
	//aliasing : s3 is half of d1 , s4 isn't ; d17 is half of q8
	{ VA "  %0:f64 = h_ldctx f3.0 hr=d1\n  %1:f32 = h_const hr=s3\n  %2:f32 = h_spill #0, %1^\n  %3:f64 = h_stctx f4.0, %0^\n  %4 = h_exit #0\n", "holds %1" },
	{ VA "  %0:f64 = h_ldctx f3.0 hr=d1\n  %1:f32 = h_const hr=s4\n  %2:f32 = h_spill #0, %1^\n  %3:f64 = h_stctx f4.0, %0^\n  %4 = h_exit #0\n", 0 },
	{ VA "  %0:v2f64 = h_const hr=q8\n  %1:f64 = h_ldctx f3.0 hr=d17\n  %2:f64 = h_stctx f4.0, %1^\n  %3:v2f64 = h_spill #0, %0^\n  %4 = h_exit #0\n", "holds %1" },
	{ VA "  %0:v2f64 = h_const hr=q8\n  %1:f64 = h_ldctx f3.0 hr=d18\n  %2:f64 = h_stctx f4.0, %1^\n  %3:v2f64 = h_spill #0, %0^\n  %4 = h_exit #0\n", 0 },
	//fixed : the evcall's argument isn't in r0 ; a tied bfi result isn't in operand 0's register
	{ VA "  %0:i32 = h_ldctx r3 hr=r4\n  %1:i32 = a32_evcall %0 hr=r0\n  %2:i32 = h_stctx r5, %1^\n  %3:i32 = h_stctx r6, %0^\n  %4 = h_exit #0\n", "fixed" },
	{ VA "  %0:i32 = h_ldctx r3 hr=r1\n  %1:i32 = h_ldctx r4 hr=r2\n  %2:i32 = a32_bfi %0^, %1^ aux=0x408 hr=r3\n  %3:i32 = h_stctx r5, %2^\n  %4 = h_exit #0\n", "operand 0's register" },
};

static void t_ra()
{
	if (!ar)
		ar = nir_arena_new();
	nfn f;
	//the contract : three address , the sum may take a dying operand's register
	CHECK(parse(f, contract_txt) && f.hd == &kA32);
	CHECK(ra_chk(f));
	CHECK(f.hreg[3][0] != HR_NONE && hr_cls(f.hreg[3][0]) == A32C_G && f.nspill == 0);
	nir_print(f, tbuf, sizeof(tbuf));
	nfn g;
	CHECK(parse(g, tbuf));
	g.props |= P_RA;
	CHECK(ra_validate(g, kA32, err, sizeof(err)));
	//the validator's cases on kA32
	for (u32 i = 0; i < sizeof(vnegs) / sizeof(vnegs[0]); i++)
	{
		if (!parse(f, vnegs[i].txt))
		{
			printf("  vneg %u doesn't parse\n", i);
			CHECK(false);
			continue;
		}
		bool ok = ra_validate(f, kA32, err, sizeof(err)) && h_validate(f, err, sizeof(err));
		bool want = !vnegs[i].want;
		if (ok != want || (!ok && !strstr(err, vnegs[i].want)))
			printf("  vneg %u : %s (want %s)\n", i, ok ? "valid" : err, want ? "valid" : vnegs[i].want);
		CHECK(ok == want && (ok || strstr(err, vnegs[i].want)));
	}
	//evcall : args in r0-r2 , the result in r0 , a value live across it in r4-r9 (or refilled from a slot)
	hb_begin(1);
	u16 a = H(OP_h_ldctx, T_I32, mk_slot(S_GPR + 3));
	u16 b = H(OP_h_ldctx, T_I32, mk_slot(S_GPR + 4));
	u16 x = H(OP_h_ldctx, T_I32, mk_slot(S_GPR + 5));
	u16 s = H(OP_a32_add, T_I32, V(a), V(b));
	u16 e = H(OP_a32_evcall, T_I32, V(a), V(b), V(x));
	H(OP_h_stctx, T_NONE, mk_slot(S_GPR + 6), V(e));
	H(OP_h_stctx, T_NONE, mk_slot(S_GPR + 7), V(s));
	H(OP_h_exit, T_NONE, mk_imm(0));
	CHECK(hb_end());
	CHECK(ra_chk(F));
	u32 ec = find_op(F, OP_a32_evcall);
	CHECK(ec && opreg(F, ec, 0) == mk_hr(A32C_G, A_R0) && opreg(F, ec, 1) == mk_hr(A32C_G, A_R1) && opreg(F, ec, 2) == mk_hr(A32C_G, A_R2));
	CHECK(ec && F.hreg[ec][0] == mk_hr(A32C_G, A_R0));
	u32 st = find_op(F, OP_h_stctx, 1);
	u32 sr = st ? opreg(F, st, 1) : HR_NONE;
	CHECK(sr != HR_NONE && ((kA32.bank[0].callee >> hr_reg(sr) & 1) || F.n[val_id(F.n[st].a[1])].op == OP_h_fill));
	//f64 across a call : d8-d15
	hb_begin(1);
	u16 fa = H(OP_h_ldctx, T_F64, mk_slot(S_PS0 + 1));
	u16 fb = H(OP_h_copy, T_F64, V(fa));
	H(OP_a32_evcallv, T_NONE);
	H(OP_h_stctx, T_NONE, mk_slot(S_PS0 + 2), V(fb));
	H(OP_h_stctx, T_NONE, mk_slot(S_PS1 + 2), V(fa));
	H(OP_h_exit, T_NONE, mk_imm(0));
	CHECK(hb_end());
	CHECK(ra_chk(F));
	for (u32 k = 0; k < 2; k++)
	{
		u32 sid = find_op(F, OP_h_stctx, k);
		u32 r = sid ? opreg(F, sid, 1) : HR_NONE;
		CHECK(r != HR_NONE && hr_cls(r) == A32C_D && hr_reg(r) >= 8 && hr_reg(r) < 16);
	}
	//pressure w/o calls : 12 gprs , lr among them ; then the same values across a call : lr evicted
	for (u32 call = 0; call < 2; call++)
	{
		hb_begin(1);
		u16 v[12];
		for (u32 i = 0; i < 12; i++)
			v[i] = H(OP_h_ldctx, T_I32, mk_slot(S_GPR + i));
		u16 t = v[0];
		for (u32 i = 1; i < 12; i++)
			t = H(OP_a32_eor, T_I32, V(t), V(v[i]));
		if (call)
			H(OP_a32_evcallv, T_NONE);
		for (u32 i = 0; i < 12; i++)
			H(OP_h_stctx, T_NONE, mk_slot(S_GPR + 16 + i), V(v[i]));
		H(OP_h_stctx, T_NONE, mk_slot(S_GPR + 31), V(t));
		H(OP_h_exit, T_NONE, mk_imm(0));
		CHECK(hb_end());
		CHECK(ra_chk(F));
		bool lr = false;
		for (u32 i = 0; i < F.nn; i++)
			for (u32 r = 0; r < 2; r++)
				lr |= F.hreg[i][r] == mk_hr(A32C_G, A_LR);
		if (!call)
			CHECK(lr);
		//r10 r11 sp pc never
		for (u32 i = 0; i < F.nn; i++)
			for (u32 r = 0; r < 2; r++)
			{
				u32 h = F.hreg[i][r];
				CHECK(h == HR_NONE || hr_cls(h) != A32C_G || (kA32.bank[0].alloc >> hr_reg(h) & 1));
			}
	}
	//f64 pressure : 30 live values fill d0-d30 (d16 up included , d31 never) ; across a call 8 stay in d8-d15
	for (u32 call = 0; call < 2; call++)
	{
		hb_begin(1);
		u16 v[30];
		for (u32 i = 0; i < 30; i++)
			v[i] = H(OP_h_ldctx, T_F64, mk_slot((i & 1 ? S_PS1 : S_PS0) + i / 2));
		if (call)
			H(OP_a32_evcallv, T_NONE);
		for (u32 i = 0; i < 30; i++)
			H(OP_h_stctx, T_NONE, mk_slot((i & 1 ? S_PS0 : S_PS1) + i / 2), V(v[i]));
		H(OP_h_exit, T_NONE, mk_imm(0));
		CHECK(hb_end());
		CHECK(ra_chk(F));
		u32 hi = 0, d31 = 0;
		for (u32 i = 0; i < F.nn; i++)
		{
			u32 h = F.hreg[i][0];
			hi += h != HR_NONE && hr_cls(h) == A32C_D && hr_reg(h) >= 16;
			d31 += h == mk_hr(A32C_D, 31);
		}
		CHECK(d31 == 0 && (call || hi > 0));
	}
	//smull : two results , never one register
	hb_begin(1);
	a = H(OP_h_ldctx, T_I32, mk_slot(S_GPR + 3));
	b = H(OP_h_ldctx, T_I32, mk_slot(S_GPR + 4));
	u16 m = H(OP_a32_smull, T_I32, V(a), V(b));
	H(OP_h_stctx, T_NONE, mk_slot(S_GPR + 5), V(m, 0));
	H(OP_h_stctx, T_NONE, mk_slot(S_GPR + 6), V(m, 1));
	H(OP_h_exit, T_NONE, mk_imm(0));
	CHECK(hb_end());
	CHECK(ra_chk(F));
	CHECK(F.hreg[m][0] != HR_NONE && F.hreg[m][1] != HR_NONE && F.hreg[m][0] != F.hreg[m][1]);
}

//a loop w/ r3 and r4 pinned and two registers left . t is a tied operand of r3's next value v and looked at again after ra
//ran out : it ends at v , but can't be in r3's register from its def on , each time for another reason (ra.cpp pin_used)
static void t_pin_used()
{
	static const char* const why[] = { "t's own def reads r3", "r3 is written (a move)", "a state map has r3" };
	const opnd r3 = mk_slot(S_GPR + 3), r4 = mk_slot(S_GPR + 4);
	jit_profile pr = {};
	pr.pins = true;
	for (u32 k = 0; k < 3; k++)
	{
		static hdesc hd;
		hd = kA32;
		hd.bank[0].alloc = 1 << A_R0 | 1 << A_R1;
		hb_begin(3);
		F.hd = &hd;
		H(OP_h_br, T_NONE, mk_blk(1));
		nb_at(F, 1);
		u16 y = H(OP_h_ldctx, T_I32, r4), t;
		if (k == 0)
		{
			u16 old = H(OP_h_ldctx, T_I32, r3), c = H(OP_a32_add, T_I32, V(y), mk_imm(3));
			t = H(OP_a32_bfi, T_I32, V(c), V(old), 0, 8 | 8 << 8);
		}
		else
		{
			if (k == 2)
				H(OP_h_stctx, T_I32, r3, V(H(OP_a32_add, T_I32, V(y), mk_imm(5))));
			t = H(OP_a32_add, T_I32, V(y), mk_imm(9));
			if (k == 1)
				H(OP_h_stctx, T_I32, r3, V(y));
			else
				H(OP_h_gblk, T_NONE, 0, 0, 0, 0x80003144);
		}
		u16 v = H(OP_a32_bfi, T_I32, V(t), V(y), 0, 16 | 8 << 8);
		H(OP_h_stctx, T_I32, r3, V(v));
		u16 a = H(OP_a32_add, T_I32, V(y), mk_imm(1)), b = H(OP_a32_add, T_I32, V(y), mk_imm(2));
		u16 e = H(OP_a32_add, T_I32, V(H(OP_a32_eor, T_I32, V(a), V(b))), V(t));
		H(OP_h_stctx, T_I32, r4, V(e));
		H(OP_a32_cmp, T_I32, V(e), mk_imm(0));
		H(OP_a32_bcc, T_NONE, mk_imm(0), mk_blk(1), mk_blk(2));
		nb_at(F, 2);
		H(OP_h_exit, T_NONE, mk_imm(0));
		CHECK(hb_end());
		P_pins.run(F, pr);
		CHECK(!F.fail && F.npin == 2);
		P_ra.run(F, pr);
		CHECK(!F.fail);
		cfg_build(F);
		bool ok = nir_validate(F, err, sizeof(err)) && ra_validate(F, *F.hd, err, sizeof(err));
		if (!ok)
			printf("  pin_used : %s : %s\n", why[k], err);
		CHECK(ok);
		//(the shape is still it : v made in r3's register , t copied there)
		u32 p = pin_of(F, S_GPR + 3), o = val_id(F.n[v].a[0]);
		CHECK(p != 0xFF && F.hreg[v][0] == F.pin[p].hr && F.n[o].op == OP_h_copy && val_id(F.n[o].a[0]) == t);
	}
}

//---- random H regions of the a32 rows ----
static u32 rs = 0x5EED;
static u32 rnd(u32 n)
{
	rs ^= rs << 13;
	rs ^= rs >> 17;
	rs ^= rs << 5;
	return rs % n;
}
static void gen_blk(u32 len, bool hot, u32 b, u32 nb)
{
	u16 gv[512], fv[64];
	u32 ng = 0, nf = 0;
	gv[ng++] = H(OP_h_ldctx, T_I32, mk_slot(S_GPR + rnd(32)));
	for (u32 i = 0; i < len && ng < 500 && nf < 60; i++)
	{
		u32 r = rnd(110);
		//the second draws of a call (an argument list's order is the compiler's : the same regions on every host)
		u32 x1 = rnd(1u << 20), x2 = rnd(1u << 20);
		u32 pa = hot && rnd(2) ? rnd(ng < 4 ? ng : 4) : rnd(ng);
		u32 pb = rnd(ng);
		opnd va = V(gv[pa]), vb = rnd(5) ? V(gv[pb]) : mk_imm((s32)rnd(64));
		if (r < 14)
			gv[ng++] = H(OP_h_ldctx, T_I32, mk_slot(S_GPR + rnd(32)));
		else if (r < 22)
			gv[ng++] = H(OP_h_const, T_I32, 0, 0, 0, rnd(4) ? rnd(8) : rnd(0x7FFFFFFF));
		else if (r < 42)
		{
			static const u16 al[] = { OP_a32_add, OP_a32_sub, OP_a32_rsb, OP_a32_and, OP_a32_bic, OP_a32_orr, OP_a32_eor, OP_a32_mul };
			u32 k = rnd(8);
			gv[ng++] = H(al[k], T_I32, va, k == 7 ? V(gv[pb]) : vb, 0, k < 7 && rnd(4) == 0 ? ((x1 % 4) << 5 | (1 + x2 % 31)) : 0);
		}
		else if (r < 46)
			gv[ng++] = H(rnd(2) ? OP_a32_mvn : OP_a32_clz, T_I32, va);
		else if (r < 52)
		{
			static const u16 sh[] = { OP_a32_lsl, OP_a32_lsr, OP_a32_asr, OP_a32_ror };
			gv[ng++] = H(sh[x1 % 4], T_I32, va, x2 % 3 ? V(gv[pb]) : mk_imm((s32)(x2 % 32)));
		}
		else if (r < 56)
		{
			H(rnd(2) ? OP_a32_cmp : OP_a32_tst, T_NONE, va, vb);
			u16 c = H(OP_a32_setcc, T_I1, mk_imm((s32)rnd(14)));
			H(OP_h_stctx, T_NONE, mk_slot(S_CA), V(c));
		}
		else if (r < 62)
		{
			opnd c = rnd(3) ? V(gv[rnd(ng)]) : 0;
			if (rnd(3))
				gv[ng++] = H(OP_a32_evcall, T_I32, va, vb, c);
			else
				H(OP_a32_evcallv, T_NONE, va, c, vb);
		}
		else if (r < 64)
			H(OP_h_interp, T_NONE, 0, 0, 0, 0x60000000);
		else if (r < 66)
			H(OP_h_gblk, T_NONE, 0, 0, 0, 0x80003100 + 4 * i);
		else if (r < 76)
			H(OP_h_stctx, T_NONE, mk_slot(S_GPR + rnd(32)), va);
		else if (r < 80)
			gv[ng++] = H(OP_h_copy, T_I32, va);
		else if (r < 86)
			fv[nf++] = H(OP_h_ldctx, T_F64, mk_slot(S_PS0 + rnd(32)));
		else if (r < 90 && nf)
		{
			u16 c = H(OP_h_copy, T_F64, V(fv[rnd(nf)]));
			fv[nf++] = c;
		}
		else if (r < 94 && nf)
			H(OP_h_stctx, T_NONE, mk_slot(S_PS1 + x1 % 32), V(fv[hot ? x2 % (nf < 2 ? nf : 2) : x2 % nf]));
		else if (r < 97)
			H(OP_h_stctx, T_NONE, mk_slot(S_SYN0 + rnd(8)), va);
		else if (r < 98)
			gv[ng++] = H(OP_h_ldctx, T_I32, mk_slot(S_SYN0 + rnd(8)));
		else
		{
			//the rest : two results , tied ones , clobbers , carry chains , flag readers , context words
			u32 k = rnd(10);
			if (k == 0)
			{
				u16 m = H(rnd(2) ? OP_a32_smull : OP_a32_umull, T_I32, va, V(gv[pb]));
				gv[ng++] = m;
				if (rnd(2))
					H(OP_h_stctx, T_NONE, mk_slot(S_GPR + rnd(32)), V(m, 1));
			}
			else if (k == 1)
				gv[ng++] = H(OP_a32_bfi, T_I32, va, V(gv[pb]), 0, x1 % 16 | (1 + x2 % 16) << 8);
			else if (k == 2)
				gv[ng++] = H(OP_a32_ubfx, T_I32, va, 0, 0, x1 % 16 | (1 + x2 % 16) << 8);
			else if (k == 3)
				gv[ng++] = H(rnd(2) ? OP_a32_crpack : OP_a32_crunpk, T_I32, va);
			else if (k == 4)
			{
				H(OP_a32_cmp, T_NONE, va, mk_imm(1));
				u16 s = H(rnd(2) ? OP_a32_adcs : OP_a32_sbcs, T_I32, V(gv[pb]), vb);
				u16 c = H(OP_a32_setcc, T_I1, mk_imm(AC_CS), V(s));
				gv[ng++] = s;
				H(OP_h_stctx, T_NONE, mk_slot(S_CA), V(c));
			}
			else if (k == 5)
			{
				H(OP_a32_cmp, T_NONE, va, vb);
				u16 c = H(OP_a32_csel, T_I32, mk_imm((s32)(x1 % 14)), V(gv[x2 % ng]), V(gv[pb]));
				gv[ng++] = c;
			}
			else if (k == 6)
				gv[ng++] = H(OP_a32_ldm, T_I32, 0, 0, 0, 0x100 + 4 * rnd(8));
			else if (k == 7)
				H(OP_a32_stm, T_I32, va, 0, 0, 0x100 + 4 * rnd(8));
			else if (k == 8)
			{
				H(OP_a32_cmp, T_NONE, va, vb);
				u16 c = H(OP_a32_crf, T_I32, mk_imm((s32)(x1 % 4)), x2 & 1 ? V(gv[(x2 >> 1) % ng]) : 0);
				gv[ng++] = c;
			}
			else
			{
				static const u16 fl[] = { OP_a32_adds, OP_a32_subs, OP_a32_rsbs, OP_a32_lsls };
				u16 s = H(fl[rnd(4)], T_I32, va, vb);
				gv[ng++] = s;
				gv[ng++] = H(OP_a32_setcc, T_I32, mk_imm((s32)rnd(14)), V(s));
			}
		}
	}
	for (u32 i = 0; i < 4 && ng; i++)
	{
		u32 x = rnd(1u << 20);
		H(OP_h_stctx, T_NONE, mk_slot(S_GPR + x % 32), V(gv[(x >> 5) % ng]));
	}
	for (u32 i = 0; i < 2 && nf; i++)
	{
		u32 x = rnd(1u << 20);
		H(OP_h_stctx, T_NONE, mk_slot(S_PS0 + x % 32), V(fv[(x >> 5) % nf]));
	}
	u32 t = rnd(4);
	if (b + 2 < nb && t < 2)
	{
		u32 x = rnd(1u << 20);
		H(OP_a32_cmp, T_NONE, V(gv[x % ng]), V(gv[(x >> 10) % ng]));
		H(OP_a32_bcc, T_NONE, mk_imm((s32)rnd(14)), mk_blk(b + 1), mk_blk(b + 2));
	}
	else if (b + 1 < nb && t < 3)
		H(OP_h_br, T_NONE, mk_blk(b + 1));
	else if (t == 3)
		H(OP_h_exit_ind, T_NONE, V(gv[rnd(ng)]), mk_imm(EK_IND));
	else
		H(OP_h_exit, T_NONE, mk_imm(0), 0, 0, 0x80004000);
}

static void t_random()
{
	const char* s = getenv("NGC_RA_SEED");
	rs = s ? (u32)strtoul(s, 0, 0) | 1 : 0xA32;
	u32 iters = getenv("NGC_RA_ITERS") ? (u32)strtoul(getenv("NGC_RA_ITERS"), 0, 0) : 1500;
	u32 bad = 0, nfail = 0, lr = 0, dhi = 0;
	for (u32 it = 0; it < iters; it++)
	{
		u32 nb = 1 + rnd(4);
		hb_begin(nb);
		bool hot = rnd(2);
		for (u32 b = 0; b < nb; b++)
		{
			nb_at(F, (u16)b);
			gen_blk(1 + rnd(120), hot, b, nb);
		}
		if (!hb_end())
		{
			bad++;
			continue;
		}
		if (!ra_chk(F, true))
		{
			//out of spill slots is an honest fallback , anything else a bug
			if (!F.fail || !strstr(nir_fail_msg(F), "spill slots"))
			{
				if (F.fail)
					printf("  ra: %s\n", nir_fail_msg(F));
				if (++bad <= 2)
					printf("  (it %u , seed 0x%X)\n", it, rs);
			}
			else
				nfail++;
			continue;
		}
		for (u32 i = 0; i < F.nn; i++)
			for (u32 r = 0; r < 2; r++)
			{
				lr += F.hreg[i][r] == mk_hr(A32C_G, A_LR);
				dhi += hr_cls(F.hreg[i][r]) == A32C_D && hr_reg(F.hreg[i][r]) >= 16 && F.hreg[i][r] != HR_NONE;
			}
	}
	printf("  %u random regions on a32 : %u bad , %u out of slots , lr used %u x , d16-d30 %u x\n", iters, bad, nfail, lr, dhi);
	CHECK(bad == 0 && lr > 0);
}

static int t_a32()
{
	fails = 0;
	if (!ob)
	{
		ob = (obatch*)malloc(sizeof(obatch));
		ob->tcap = 1 << 20;
		ob->txt = (char*)malloc(ob->tcap);
	}
	ob->n = ob->tlen = 0;
	memset(row_hits, 0, sizeof(row_hits));
	t_known();
	t_bad();
	t_sweeps();
	t_nodiv();
	t_oracle();
	t_imm();
	t_pool();
	t_desc();
	t_rows();
	t_ra();
	t_pin_used();
	t_random();
	return fails;
}
UNIT_TEST(jit_a32, t_a32);
