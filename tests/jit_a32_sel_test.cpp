//sel module : the A32 select , peephole and emit (src/gc/jit/a32.h , docs/dynarec/A32.md A.12) on every host
#include "unit.h"
#include "jit_fuzz.h"
#include "gc/gc_context.h"
#include "gc/mem/gmem.h"
#include "gc/gekko/gisa.h"
#include "gc/jit/nir.h"
#include "gc/jit/hreg.h"
#include "gc/jit/a32.h"
#include "gc/jit/a32_enc.h"
#include "gc/jit/jit.h"
#include "gc/jit/ra.h"
#include "gc/jit/rt.h"
#include "gc/jit/passes.h"
#include "gc/gekko/cpu_ops.h"
#if defined(__unix__) || defined(__APPLE__)
#include <unistd.h>
#define SELT_POPEN 1
#else
#define SELT_POPEN 0
#endif
//an A32 host runs the regions (run sites , a trampoline) against the interpreter
#if defined(__arm__) && !defined(__thumb__) || defined(__arm__) && defined(__ARM_ARCH_7A__)
#include <sys/mman.h>
#define SELT_RUN 1
#else
#define SELT_RUN 0
#endif

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d : %s\n",__FILE__,__LINE__,#c); } } while(0)

static char err[512];
static char tbuf[64 * 1024];
static bool show;//NGC_A32_SEL_SHOW=1 : print the regions (writing golden texts)
static bool trace;//NGC_A32_SEL_TRACE=1 : a line before each run

//---- lowering ----
//kJitA32's profile up to a32_sel (the golden texts) and the whole of it
static jit_profile psel, pm;
static jit_target tsel, tm;
static void prof_init()
{
	psel = kJitA32Prof;
	pm = kJitA32Prof;
	for (u32 i = 0; i < psel.npipe; i++)
		if (psel.pipe[i] == &P_a32_sel)
			psel.npipe = (u8)(i + 1);
	for (u32 i = 0; i < pm.npipe; i++)
		if (pm.pipe[i] == &P_a32_legal)
			pm.npipe = (u8)i;
	tsel = kJitA32;
	tsel.prof = &psel;
	tm = kJitA32;
	tm.prof = &pm;
}
static void put_code(const u32* w, u32 n)
{
	for (u32 i = 0; i < n; i++)
		g_w32((FZ_PC & 0x01FFFFFF) + i * 4, w[i]);
	gc_ctx()->pc = FZ_PC;
}
static bool lower(const jit_target& t, const u32* w, u32 n, nfn** f)
{
	put_code(w, n);
	bool ok = jit_lower(t, FZ_PC, 0, f, err, sizeof(err));
	if (!ok)
		printf("  lower : %s\n", err);
	return ok;
}

//the emitter into a local buffer (no rt_begin : the sites are placeholders)
static rt_bld B;
static u8 code[256 * 1024];
static bool emit(nfn& f)
{
	memset(&B, 0, sizeof(B));
	cb_init(B.cb, code, sizeof(code), 0x10000000);
	B.f = &f;
	a32_emit_nosites = 1;
	bool ok = a32_emit(f, B);
	a32_emit_nosites = 0;
	if (!ok)
		printf("  emit : %s\n", f.fail ? nir_fail_msg(f) : "?");
	return ok && !B.cb.oflow;
}
static u32 word(u32 i)
{
	return cb_get32(B.cb, i * 4);
}


//---- llvm-mc ----
//the words as A32 text (llvm-mc --disassemble , one line a word : `udf` for the site placeholders) into out , false if
//there is no llvm-mc (or no popen)
static bool dis(const u32* w, u32 n, char* out, u32 cap)
{
	out[0] = 0;
#if SELT_POPEN
	const char* mc = jit_llvm_mc();
	if (!mc || !n)
		return false;
	char src[64], cmd[320];
	const char* td = getenv("TMPDIR");
	snprintf(src, sizeof(src), "%s/ngc_a32sel_XXXXXX", td && strlen(td) < 40 ? td : "/tmp");
	int fd = mkstemp(src);
	if (fd < 0)
		return false;
	bool ok = true;
	for (u32 i = 0; i < n && ok; i++)
	{
		char l[64];
		int k = snprintf(l, sizeof(l), "0x%02x 0x%02x 0x%02x 0x%02x\n", w[i] & 0xFF, (w[i] >> 8) & 0xFF, (w[i] >> 16) & 0xFF, w[i] >> 24);
		ok = write(fd, l, k) == k;
	}
	close(fd);
	snprintf(cmd, sizeof(cmd), "%s --disassemble -triple=armv7a-linux-gnueabihf -mattr=+neon,+vfp3 %s 2>&1", mc, src);
	FILE* p = ok ? popen(cmd, "r") : 0;
	u32 o = 0;
	char line[256];
	while (p && fgets(line, sizeof(line), p))
	{
		char* x = line;
		while (*x == ' ' || *x == '\t')
			x++;
		if (*x == '.' || !*x || *x == '\n')
			continue;
		for (char* t = x; *t; t++)
			if (*t == '\t')
				*t = ' ';
		u32 l = strlen(x);
		if (o + l + 1 < cap)
		{
			memcpy(out + o, x, l + 1);
			o += l;
		}
	}
	if (p)
		pclose(p);
	unlink(src);
	return p != 0;
#else
	return false;
#endif
}


//---- runs (A32 hosts) ----
//the region w/ run sites behind a trampoline : push {r4-r12 , lr} ; vpush {d8-d15} ; the frame + the return word at
//[sp , #RT_FRAME] ; r11 = mem_base ; bx the code . an exit loads pc from the word : add sp ; vpop ; pop {.. , pc}

static u64 runs;
#if SELT_RUN
static u64 rskips;
typedef void tramp_fn(const void* code, u8* base);
static u8* xmem;
#define XMEM_SIZE (256 * 1024)
static rt_bld XB;
static bool xinit()
{
	if (xmem)
		return true;
	void* p = mmap(0, XMEM_SIZE, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (p == MAP_FAILED)
		return false;
	xmem = (u8*)p;
	return true;
}
//the cpu part of the context , w/o the bookkeeping (npc , dc , the scheduler , exc_taken , ileft)
#define RUN_BYTES offsetof(gc_context, cp)
static u8 c0[RUN_BYTES], c1[RUN_BYTES], c2[RUN_BYTES];
static void ctx_take(u8* s)
{
	gc_context* x = gc_ctx();
	memcpy(s, x, RUN_BYTES);
	gc_context* t = (gc_context*)s;
	t->npc = 0;
	t->dc = 0;
	t->scyc = 0;
	t->snext = 0;
	t->exc_taken = 0;
	t->ileft = 0;
}
static void interp(u32 n)
{
	gc_context* c = gc_ctx();
	c->ileft = (u8)n;
	for (;;)
	{
		u32 op = g_fetch32(c->pc);
		c->npc = c->pc + 4;
		cpu_op_table[gisa::decode(op)](op);
		c->pc = c->npc;
		c->scyc += 1;
		if (--c->ileft == 0)
			break;
	}
}
//the words (put at FZ_PC) from the current state : interpreter vs the region run , false on a mismatch (a region the
//run sites can't take , evcalls : memory , is a skip , the interpreter doesn't run it either)
static bool run_one(const u32* w, u32 n, const char* what)
{
	if (!xinit())
		return true;
	put_code(w, n);
	gc_context* x = gc_ctx();
	x->npc = FZ_PC + 4;
	x->snext = x->scyc + 1000000;
	jit_profile p = kJitA32Prof;
	p.max_insns = (u8)n;
	jit_target t = kJitA32;
	t.prof = &p;
	nfn* f = 0;
	if (!jit_lower(t, FZ_PC, 0, &f, err, sizeof(err)))
	{
		rskips++;
		return true;
	}
	//the trampoline (13 words , the return at 9) , the region
	memset(&XB, 0, sizeof(XB));
	cb_init(XB.cb, xmem, XMEM_SIZE, (u64)(uintptr_t)xmem);
	cbuf& c = XB.cb;
	a_push(c, 0x5FF0);
	a_vpush(c, 8, 8);
	a_sub(c, A_SP, A_SP, a_imm(RT_FRAME));
	a_sub(c, A_SP, A_SP, a_imm(8));
	u32 back = (u32)(uintptr_t)xmem + 9 * 4;
	a_movw(c, A32_IP, back & 0xFFFF);
	a_movt(c, A32_IP, back >> 16);
	a_str(c, A32_IP, A_SP, RT_FRAME);
	a_mov(c, A32_BASE, a_reg(A_R1));
	a_bx(c, A_R0);
	a_add(c, A_SP, A_SP, a_imm(RT_FRAME));
	a_add(c, A_SP, A_SP, a_imm(8));
	a_vpop(c, 8, 8);
	a_pop(c, 0x9FF0);
	u32 entry = c.len;
	XB.f = f;
	a32_emit_nosites = 2;
	bool ok = a32_emit(*f, XB);
	a32_emit_nosites = 0;
	if (!ok || c.oflow)
	{
		rskips++;
		return true;
	}
	ctx_take(c0);
	static u8 full[RUN_BYTES];
	memcpy(full, x, RUN_BYTES);
	interp(n);
	ctx_take(c1);
	memcpy(x, full, RUN_BYTES);
	__builtin___clear_cache((char*)xmem, (char*)xmem + c.len);
	if (trace)
	{
		printf("  run %08X .. (%u) at %p :", w[0], n, (void*)(xmem + entry));
		for (u32 i = 0; i < c.len / 4; i++)
			printf(" %08X", cb_get32(c, i * 4));
		printf("\n");
		fflush(stdout);
	}
	((tramp_fn*)(uintptr_t)xmem)(xmem + entry, mem_base);
	runs++;
	ctx_take(c2);
	if (memcmp(c1, c2, RUN_BYTES) == 0)
		return true;
	printf("  run %s :", what);
	for (u32 i = 0; i < n; i++)
		printf(" %08X (%s)", w[i], gisa::desc(gisa::decode(w[i])).name);
	printf("\n");
	u32 shown = 0;
	for (u32 o = 0; o < RUN_BYTES && shown < 8; o += 4)
	{
		u32 a, b, s;
		memcpy(&a, c1 + o, 4);
		memcpy(&b, c2 + o, 4);
		memcpy(&s, c0 + o, 4);
		if (a != b)
		{
			printf("    ctx +%u : start %08X interp %08X jit %08X\n", o, s, a, b);
			shown++;
		}
	}
	if (show)
	{
		nir_print(*f, tbuf, sizeof(tbuf));
		printf("%s", tbuf);
	}
	return false;
}
#else
static bool run_one(const u32* w, u32 n, const char* what)
{
	return true;
}
#endif

//---- golden regions ----
static const u32 g_core[] = {
	0x38600005,//li r3 , 5
	0x38630007,//addi r3 , r3 , 7
	0x7C632214,//add r3 , r3 , r4
	0x2C030010,//cmpwi r3 , 16
	0x4182000C,//beq +12
	0x7C632B78,//mr r3 , r3 (or)
	0x48000004,//b +4
	0x38800001,//li r4 , 1
	0x4E800020,//blr
};
//sec. 22 / A.14
static const u32 g_loop[] = {
	0x80610008,//lwz r3 , 8(r1)
	0x38630001,//addi r3 , r3 , 1
	0x2C03000A,//cmpwi r3 , 10
	0x4180FFF4,//blt .-12
};
static const u32 g_carry[] = {
	0x7C642814,//addc r3 , r4 , r5
	0x7CC74114,//adde r6 , r7 , r8
	0x7D2A5810,//subfc r9 , r10 , r11
	0x7D8D7110,//subfe r12 , r13 , r14
	0x7DF00194,//addze r15 , r16
	0x7E3201D4,//addme r17 , r18
	0x22740064,//subfic r19 , r20 , 100
	0x7EB60190,//subfze r21 , r22
	0x7EF801D0,//subfme r23 , r24
	0x333AFFFF,//addic r25 , r26 , -1
	0x23631234,//subfic r27 , r3 , 0x1234
	0x7F9C0194,//addze r28 , r28
	0x4E800020,//blr
};
static const u32 g_rlw[] = {
	0x5483463E,//srwi r3 , r4 , 24
	0x54C5043E,//clrlwi r5 , r6 , 16
	0x5507103A,//slwi r7 , r8 , 2
	0x5549F0BE,//srwi r9 , r10 , 2
	0x558B2706,//rlwinm r11 , r12 , 4 , 28 , 3 (wrapping)
	0x55CD821E,//rlwinm r13 , r14 , 16 , 8 , 15
	0x5E0F883E,//rotlw r15 , r16 , r17
	0x5E72A63E,//rlwnm r18 , r19 , r20 , 24 , 31
	0x52D5442E,//rlwimi r21 , r22 , 8 , 16 , 23
	0x53172706,//rlwimi r23 , r24 , 4 , 28 , 3 (wrapping)
	0x57590042,//rlwinm r25 , r26 , 0 , 1 , 1
	0x579B610E,//rlwinm r27 , r28 , 12 , 4 , 7 (extract , wrapping source)
	0x57DD07FF,//clrlwi. r29 , r30 , 31
	0x4E800020,//blr
};
static const u32 g_shift[] = {
	0x7C83FE70,//srawi r3 , r4 , 31
	0x7CC52670,//srawi r5 , r6 , 4
	0x7D076670,//srawi r7 , r8 , 12
	0x7D495E30,//sraw r9 , r10 , r11
	0x7DAC7030,//slw r12 , r13 , r14
	0x7E0F8C30,//srw r15 , r16 , r17
	0x3A800020,//li r20 , 32
	0x7ED5A030,//slw r21 , r22 , r20
	0x3AE0003F,//li r23 , 63
	0x7F38BE30,//sraw r24 , r25 , r23
	0x3B40001F,//li r26 , 31
	0x7F9BD430,//srw r27 , r28 , r26
	0x7FDD0E71,//srawi. r29 , r30 , 1
	0x4E800020,//blr
};
static const u32 g_mul[] = {
	0x7C642896,//mulhw r3 , r4 , r5
	0x7CC74016,//mulhwu r6 , r7 , r8
	0x7D2A5DD6,//mullwo r9 , r10 , r11
	0x7D8D71D6,//mullw r12 , r13 , r14
	0x1DF0000A,//mulli r15 , r16 , 10
	0x1E320008,//mulli r17 , r18 , 8
	0x1E740007,//mulli r19 , r20 , 7
	0x1EB60009,//mulli r21 , r22 , 9
	0x1EF8FFFD,//mulli r23 , r24 , -3
	0x4E800020,//blr
};
static const u32 g_div[] = {
	0x7C642BD6,//divw r3 , r4 , r5
	0x7CC74396,//divwu r6 , r7 , r8
	0x7D2A5FD6,//divwo r9 , r10 , r11
	0x7D8D7797,//divwuo. r12 , r13 , r14
	0x4E800020,//blr
};
static const u32 g_cmp[] = {
	0x7C832000,//cmpw cr1 , r3 , r4
	0x7D053040,//cmplw cr2 , r5 , r6
	0x2D87FFFB,//cmpwi cr3 , r7 , -5
	0x2A08FFFF,//cmplwi cr4 , r8 , 0xFFFF
	0x2C090000,//cmpwi r9 , 0
	0x41890008,//bgt cr2 , .+8
};
static const u32 g_cr[] = {
	0x4C055202,//crand 0 , 5 , 10
	0x4C221B82,//cror 1 , 2 , 3
	0x4CC63182,//crclr 6
	0x4C842242,//crset 4
	0x4D0951C2,//crnand 8 , 9 , 10
	0x4D8D7042,//crnor 12 , 13 , 14
	0x4E119102,//crandc 16 , 17 , 18
	0x4E95B342,//crorc 20 , 21 , 22
	0x4C880000,//mcrf cr1 , cr2
	0x7C600026,//mfcr r3
	0x7C881120,//mtcrf 0x81 , r4
	0x7E800400,//mcrxr cr5
	0x41860008,//beq cr1 , .+8
};
static const u32 g_spr[] = {
	0x7C6802A6,//mflr r3
	0x7C8903A6,//mtctr r4
	0x7CA902A6,//mfctr r5
	0x7CC803A6,//mtlr r6
	0x7CF0E2A6,//mfspr r7 , gqr0
	0x7D10FAA6,//mfspr r8 , hid0
	0x7D30FBA6,//mtspr hid0 , r9
	0x7D4102A6,//mfxer r10
	0x7D6103A6,//mtxer r11
	0x4E800020,//blr
};
static const u32 g_rc[] = {
	0x7C642A15,//add. r3 , r4 , r5
	0x7CE64039,//and. r6 , r7 , r8
	0x7D495B79,//or. r9 , r10 , r11
	0x7D8D7051,//subf. r12 , r13 , r14
	0x7DF000D1,//neg. r15 , r16
	0x7E510775,//extsb. r17 , r18
	0x7E930035,//cntlzw. r19 , r20
	0x36B60005,//addic. r21 , r22 , 5
	0x731700F0,//andi. r23 , r24 , 0xF0
	0x77598000,//andis. r25 , r26 , 0x8000
	0x40820008,//bne .+8
};
static const u32 g_logic[] = {
	0x7C832878,//andc r3 , r4 , r5
	0x7CE64338,//orc r6 , r7 , r8
	0x7D495BB8,//nand r9 , r10 , r11
	0x7DAC70F8,//nor r12 , r13 , r14
	0x7E0F8A38,//eqv r15 , r16 , r17
	0x7E720734,//extsh r18 , r19
	0x7E9500D0,//neg r20 , r21
	0x6EF68000,//xoris r22 , r23 , 0x8000
	0x67381234,//oris r24 , r25 , 0x1234
	0x637A1234,//ori r26 , r27 , 0x1234
	0x7F9DF050,//subf r28 , r29 , r30
	0x3FE3FFFF,//addis r31 , r3 , -1
	0x4E800020,//blr
};
//the peephole : a shift whose only use is the next dp row's operand 1 folds into its shifter (r12 , r15 : the
//source dies at the shift , is the dp's operand 0)
static const u32 g_peep[] = {
	0x5483103A,//slwi r3 , r4 , 2
	0x7CA51A14,//add r5 , r5 , r3
	0x7CE61E70,//srawi r6 , r7 , 3
	0x7D064050,//subf r8 , r6 , r8
	0x5549C23E,//srwi r9 , r10 , 8
	0x7D6B4838,//and r11 , r11 , r9
	0x558C2036,//slwi r12 , r12 , 4
	0x7D8D6214,//add r12 , r13 , r12
	0x55EE083C,//slwi r14 , r15 , 1
	0x7DEF7214,//add r15 , r15 , r14
	0x5630403E,//rotlwi r16 , r17 , 8
	0x7E528278,//xor r18 , r18 , r16
	0x38600000,//li r3 , 0
	0x38C00000,//li r6 , 0
	0x39200000,//li r9 , 0
	0x39C00000,//li r14 , 0
	0x3A000000,//li r16 , 0
	0x4E800020,//blr
};
//the golden select output (gfilter) , ctrack_seed off
static const char* const h_core =
"%25 = h_br b3\n"
"%26 = h_exit #1 aux=0x8000401C gi=4\n"
"%27 = h_exit #1 aux=0x80004014 gi=4\n"
"%30 = h_gblk aux=0x80004000 gi=0\n"
"%31:i32 = a32_add %28, #12 gi=2\n"
"%33:i32 = a32_cmp %31, #16 gi=4\n"
"%34:i32 = a32_crf #2 gi=4\n"
"%35:i32 = a32_orr %34, %29 aux=0x18 gi=4\n"
"%37 = a32_bcc #0, b1, b2 gi=4\n";
static const char* const h_loop =
"%26 = h_br b3\n"
"%27 = h_exit #1 aux=0x80004000 gi=3\n"
"%28 = h_exit #1 aux=0x80004010 gi=3\n"
"%31 = h_gblk aux=0x80004000 gi=0\n"
"%32:i32 = a32_add %29, #8 gi=0\n"
"%33:i32 = a32_evcall %32 gi=0\n"
"%34:i32 = a32_add %33, #1 gi=1\n"
"%36:i32 = a32_cmp %34, #10 gi=3\n"
"%37:i32 = a32_crf #2 gi=3\n"
"%38:i32 = a32_orr %37, %30 aux=0x18 gi=3\n"
"%40 = a32_bcc #11, b1, b2 gi=3\n";
static const char* const h_carry =
"%122 = h_br b1\n"
"%139 = h_gblk aux=0x80004000 gi=0\n"
"%140:i32 = a32_adds %123, %124 gi=0\n"
"%141:i1 = a32_setcc #2 gi=0\n"
"%142:i1 = a32_cmp %141, #1 gi=1\n"
"%143:i32 = a32_adcs %125, %126 gi=1\n"
"%144:i32 = a32_subs %128, %127 gi=2\n"
"%145:i1 = a32_setcc #2 gi=2\n"
"%146:i1 = a32_cmp %145, #1 gi=3\n"
"%147:i32 = a32_sbcs %130, %129 gi=3\n"
"%148:i1 = a32_setcc #2 gi=3\n"
"%149:i1 = a32_cmp %148, #1 gi=4\n"
"%150:i32 = a32_adcs %131, #0 gi=4\n"
"%151:i1 = a32_setcc #2 gi=4\n"
"%152:i1 = a32_cmp %151, #1 gi=5\n"
"%153:i32 = a32_adcs %132, #-1 gi=5\n"
"%154:i32 = a32_rsbs %133, #100 gi=6\n"
"%155:i1 = a32_setcc #2 gi=6\n"
"%156:i1 = a32_cmp %155, #1 gi=7\n"
"%157:i32 = a32_rscs %134, #0 gi=7\n"
"%158:i1 = a32_setcc #2 gi=7\n"
"%159:i32 = a32_mvn %135 gi=8\n"
"%160:i1 = a32_cmp %158, #1 gi=8\n"
"%161:i32 = a32_adcs %159, #-1 gi=8\n"
"%162:i32 = a32_add %136, #-1 gi=9\n"
"%163:i32 = h_const aux=0x1234 gi=10\n"
"%164:i32 = a32_subs %163, %140 gi=10\n"
"%165:i1 = a32_setcc #2 gi=10\n"
"%166:i1 = a32_cmp %165, #1 gi=11\n"
"%167:i32 = a32_adcs %137, #0 gi=11\n"
"%168:i1 = a32_setcc #2 gi=11\n"
"%169:i32 = a32_bic %138, #3 gi=12\n"
"%183 = h_exit_ind %169, #5 gi=12\n";
static const char* const h_rlw =
"%142 = h_br b1\n"
"%162 = h_gblk aux=0x80004000 gi=0\n"
"%163:i32 = a32_lsr %143, #24 gi=0\n"
"%164:i32 = a32_ubfx %144 aux=0x1000 gi=1\n"
"%165:i32 = a32_lsl %145, #2 gi=2\n"
"%166:i32 = a32_lsr %146, #2 gi=3\n"
"%167:i32 = a32_ror %147, #28 gi=4\n"
"%168:i32 = a32_and %167, #-268435441 gi=4\n"
"%169:i32 = a32_ubfx %148 aux=0x800 gi=5\n"
"%170:i32 = a32_lsl %169, #16 gi=5\n"
"%171:i32 = a32_rsb %150, #32 gi=6\n"
"%172:i32 = a32_ror %149, %171 gi=6\n"
"%173:i32 = a32_rsb %152, #32 gi=7\n"
"%174:i32 = a32_ror %151, %173 gi=7\n"
"%175:i32 = a32_and %174, #255 gi=7\n"
"%176:i32 = a32_bfi %154, %153 aux=0x808 gi=8\n"
"%177:i32 = a32_ror %155, #28 gi=9\n"
"%178:i32 = a32_and %177, #-268435441 gi=9\n"
"%179:i32 = a32_and %156, #268435440 gi=9\n"
"%180:i32 = a32_orr %178, %179 gi=9\n"
"%181:i32 = h_const aux=0x40000000 gi=10\n"
"%182:i32 = a32_and %157, $0x40000000 gi=10\n"
"%183:i32 = a32_ubfx %158 aux=0x40C gi=11\n"
"%184:i32 = a32_lsl %183, #24 gi=11\n"
"%185:i32 = a32_and %159, #1 gi=12\n"
"%186:i32 = a32_bic %161, #3 gi=13\n"
"%200:i32 = a32_cmp %185, #0 gi=13\n"
"%201:i32 = a32_crf #2 gi=13\n"
"%202:i32 = a32_orr %201, %160 aux=0x18 gi=13\n"
"%204 = h_exit_ind %186, #5 gi=13\n";
static const char* const h_shift =
"%120 = h_br b1\n"
"%136 = h_gblk aux=0x80004000 gi=0\n"
"%137:i32 = a32_asr %121, #31 gi=0\n"
"%138:i32 = a32_asr %122, #4 gi=1\n"
"%139:i32 = a32_asr %123, #12 gi=2\n"
"%140:i32 = a32_and %125, #63 gi=3\n"
"%141:i32 = a32_asr %124, %140 gi=3\n"
"%142:i32 = a32_and %127, #63 gi=4\n"
"%143:i32 = a32_lsl %126, %142 gi=4\n"
"%144:i32 = a32_and %129, #63 gi=5\n"
"%145:i32 = a32_lsr %128, %144 gi=5\n"
"%146:i32 = h_const gi=7\n"
"%147:i32 = a32_asr %131, #31 gi=9\n"
"%148:i32 = a32_lsr %132, #31 gi=11\n"
"%149:i32 = a32_asr %133, #1 gi=12\n"
"%150:i1 = a32_lsr %133, #31 gi=12\n"
"%151:i32 = a32_tst %133, #1 gi=12\n"
"%152:i1 = a32_csel #0, #0, %150 gi=12\n"
"%153:i32 = a32_bic %135, #3 gi=13\n"
"%160:i32 = h_const aux=0x20 gi=13\n"
"%163:i32 = h_const aux=0x3F gi=13\n"
"%166:i32 = h_const aux=0x1F gi=13\n"
"%170:i32 = a32_cmp %149, #0 gi=13\n"
"%171:i32 = a32_crf #2 gi=13\n"
"%172:i32 = a32_orr %171, %134 aux=0x18 gi=13\n"
"%175 = h_exit_ind %153, #5 gi=13\n";
static const char* const h_mul =
"%111 = h_br b1\n"
"%127 = h_gblk aux=0x80004000 gi=0\n"
"%128:i32,i32 = a32_smull %112, %113 gi=0\n"
"%129:i32,i32 = a32_umull %114, %115 gi=1\n"
"%130:i32 = a32_mul %116, %117 gi=2\n"
"%131:i32,i32 = a32_smull %116, %117 gi=2\n"
"%132:i32 = a32_cmp %131.1, %131 aux=0x5F gi=2\n"
"%133:i1 = a32_setcc #1 gi=2\n"
"%134:i1 = a32_orr %118, %133 gi=2\n"
"%135:i32 = a32_mul %119, %120 gi=3\n"
"%136:i32 = h_const aux=0xA gi=4\n"
"%137:i32 = a32_mul %121, %136 gi=4\n"
"%138:i32 = a32_lsl %122, #3 gi=5\n"
"%139:i32 = a32_rsb %123, %123 aux=0x3 gi=6\n"
"%140:i32 = a32_add %124, %124 aux=0x3 gi=7\n"
"%141:i32 = h_const aux=0xFFFFFFFD gi=8\n"
"%142:i32 = a32_mul %125, %141 gi=8\n"
"%143:i32 = a32_bic %126, #3 gi=9\n"
"%155 = h_exit_ind %143, #5 gi=9\n";
static const char* const h_div =
"%75 = h_br b1\n"
"%86 = h_gblk aux=0x80004000 gi=0\n"
"%87:i32 = a32_evcall %76, %77 gi=0\n"
"%88:i32 = a32_evcall %78, %79 aux=0x1 gi=1\n"
"%89:i32 = a32_evcall %80, %81 aux=0x2 gi=2\n"
"%90:i1 = a32_evcall %80, %81 aux=0x3 gi=2\n"
"%91:i1 = a32_orr %82, %90 gi=2\n"
"%92:i32 = a32_evcall %83, %84 aux=0x4 gi=3\n"
"%93:i32 = a32_cmp %84, #0 gi=3\n"
"%94:i1 = a32_setcc #0 gi=3\n"
"%95:i1 = a32_orr %91, %94 gi=3\n"
"%96:i32 = a32_bic %85, #3 gi=4\n"
"%101:i32 = a32_cmp %92, #0 gi=4\n"
"%102:i32 = a32_crf #2 gi=4\n"
"%103:i32 = a32_orr %102, %95 aux=0x18 gi=4\n"
"%107 = h_exit_ind %96, #5 gi=4\n";
static const char* const h_cmp =
"%62 = h_br b3\n"
"%63 = h_exit #1 aux=0x8000401C gi=5\n"
"%64 = h_exit #1 aux=0x80004018 gi=5\n"
"%73 = h_gblk aux=0x80004000 gi=0\n"
"%74:i32 = a32_cmp %72, #0 gi=5\n"
"%75:i32 = a32_crf #2 gi=5\n"
"%76:i32 = a32_orr %75, %67 aux=0x18 gi=5\n"
"%78:i32 = a32_cmp %65, %66 gi=5\n"
"%79:i32 = a32_crf #2 gi=5\n"
"%80:i32 = a32_orr %79, %67 aux=0x18 gi=5\n"
"%82:i32 = a32_cmp %68, %69 gi=5\n"
"%83:i32 = a32_crf #3 gi=5\n"
"%84:i32 = a32_orr %83, %67 aux=0x18 gi=5\n"
"%86:i32 = a32_cmp %70, #-5 gi=5\n"
"%87:i32 = a32_crf #2 gi=5\n"
"%88:i32 = a32_orr %87, %67 aux=0x18 gi=5\n"
"%90:i32 = h_const aux=0xFFFF gi=5\n"
"%91:i32 = a32_cmp %71, %90 gi=5\n"
"%92:i32 = a32_crf #3 gi=5\n"
"%93:i32 = a32_orr %92, %67 aux=0x18 gi=5\n"
"%95:i32 = a32_cmp %68, %69 gi=5\n"
"%96 = a32_bcc #8, b1, b2 gi=5\n";
static const char* const h_cr =
"%112:cr4 = a32_crpack %111\n"
"%115:cr4 = a32_crpack %114\n"
"%118:cr4 = a32_crpack %117\n"
"%121:cr4 = a32_crpack %120\n"
"%124:cr4 = a32_crpack %123\n"
"%127:cr4 = a32_crpack %126\n"
"%130:cr4 = a32_crpack %129\n"
"%133:cr4 = a32_crpack %132\n"
"%143 = h_br b3\n"
"%144 = h_exit #1 aux=0x80004038 gi=12\n"
"%145 = h_exit #1 aux=0x80004034 gi=12\n"
"%158 = h_gblk aux=0x80004000 gi=0\n"
"%159:i1 = a32_ubfx %146 aux=0x102 gi=0\n"
"%160:i1 = a32_ubfx %147 aux=0x101 gi=0\n"
"%161:i1 = a32_and %159, %160 gi=0\n"
"%162:cr4 = a32_bfi %148, %161 aux=0x103 gi=0\n"
"%163:i1 = a32_ubfx %162 aux=0x101 gi=1\n"
"%164:i1 = a32_ubfx %162 aux=0x100 gi=1\n"
"%165:i1 = a32_orr %163, %164 gi=1\n"
"%166:cr4 = a32_bfi %162, %165 aux=0x102 gi=1\n"
"%167:i1 = a32_ubfx %147 aux=0x102 gi=4\n"
"%168:i1 = a32_ubfx %147 aux=0x101 gi=4\n"
"%169:i1 = a32_and %167, %168 gi=4\n"
"%170:i1 = a32_eor %169, #1 gi=4\n"
"%171:cr4 = a32_bfi %147, %170 aux=0x103 gi=4\n"
"%172:i1 = a32_ubfx %149 aux=0x102 gi=5\n"
"%173:i1 = a32_ubfx %149 aux=0x101 gi=5\n"
"%174:i1 = a32_orr %172, %173 gi=5\n"
"%175:i1 = a32_eor %174, #1 gi=5\n"
"%176:cr4 = a32_bfi %149, %175 aux=0x103 gi=5\n"
"%177:i1 = a32_ubfx %150 aux=0x102 gi=6\n"
"%178:i1 = a32_ubfx %150 aux=0x101 gi=6\n"
"%179:i1 = a32_bic %177, %178 gi=6\n"
"%180:cr4 = a32_bfi %150, %179 aux=0x103 gi=6\n"
"%181:i1 = a32_ubfx %151 aux=0x101 gi=7\n"
"%182:i1 = a32_eor %181, #1 gi=7\n"
"%183:i1 = a32_ubfx %151 aux=0x102 gi=7\n"
"%184:i1 = a32_orr %182, %183 gi=7\n"
"%185:cr4 = a32_bfi %151, %184 aux=0x103 gi=7\n"
"%186:i32 = a32_orr %171, %166 aux=0x4 gi=9\n"
"%187:i32 = a32_orr %171, %186 aux=0x4 gi=9\n"
"%188:i32 = a32_orr %176, %187 aux=0x4 gi=9\n"
"%189:i32 = a32_orr %180, %188 aux=0x4 gi=9\n"
"%190:i32 = a32_orr %185, %189 aux=0x4 gi=9\n"
"%191:i32 = a32_orr %152, %190 aux=0x4 gi=9\n"
"%192:i32 = a32_orr %153, %191 aux=0x4 gi=9\n"
"%193:cr4 = a32_lsr %154, #28 gi=10\n"
"%194:cr4 = a32_ubfx %154 aux=0x400 gi=10\n"
"%195:cr4 = h_const gi=11\n"
"%196:cr4 = a32_bfi %195, %155 aux=0x103 gi=11\n"
"%197:cr4 = a32_bfi %196, %156 aux=0x102 gi=11\n"
"%198:cr4 = a32_bfi %197, %157 aux=0x101 gi=11\n"
"%200:i32 = a32_crunpk %193 gi=12\n"
"%202:i32 = a32_crunpk %171 gi=12\n"
"%204:i32 = a32_crunpk %171 gi=12\n"
"%206:i32 = a32_crunpk %176 gi=12\n"
"%208:i32 = a32_crunpk %180 gi=12\n"
"%210:i32 = a32_crunpk %198 gi=12\n"
"%212:i32 = a32_crunpk %194 gi=12\n"
"%214:i1 = h_const gi=12\n"
"%216:i1 = h_const gi=12\n"
"%218:i1 = h_const gi=12\n"
"%220:cr4 = a32_tst %171, #2 gi=12\n"
"%221 = a32_bcc #1, b1, b2 gi=12\n";
static const char* const h_spr =
"%38 = h_br b1\n"
"%43 = h_gblk aux=0x80004000 gi=0\n"
"%44:i32 = a32_ldm aux=0x1380 gi=5\n"
"%51 = h_interp aux=0x7D30FBA6 gi=6\n"
"%52 = h_exit_npc #0 gi=6\n";
static const char* const h_rc =
"%116 = h_br b3\n"
"%117 = h_exit #1 aux=0x80004030 gi=10\n"
"%118 = h_exit #1 aux=0x8000402C gi=10\n"
"%134 = h_gblk aux=0x80004000 gi=0\n"
"%135:i32 = a32_add %119, %120 gi=0\n"
"%136:i32 = a32_and %121, %122 gi=1\n"
"%137:i32 = a32_orr %123, %124 gi=2\n"
"%138:i32 = a32_sub %125, %126 gi=3\n"
"%139:i32 = a32_rsb %127, #0 gi=4\n"
"%140:i32 = a32_sxtb %128 gi=5\n"
"%141:i32 = a32_clz %129 gi=6\n"
"%142:i32 = a32_adds %130, #5 gi=7\n"
"%143:i1 = a32_setcc #2 gi=7\n"
"%144:i32 = a32_and %131, #240 gi=8\n"
"%145:i32 = h_const aux=0x80000000 gi=9\n"
"%146:i32 = a32_and %132, $0x80000000 gi=9\n"
"%157:i32 = a32_cmp %146, #0 gi=10\n"
"%158:i32 = a32_crf #2 gi=10\n"
"%159:i32 = a32_orr %158, %133 aux=0x18 gi=10\n"
"%162 = a32_bcc #0, b2, b1 gi=10\n";
static const char* const h_logic =
"%133 = h_br b1\n"
"%152 = h_gblk aux=0x80004000 gi=0\n"
"%153:i32 = a32_bic %134, %135 gi=0\n"
"%154:i32 = a32_mvn %137 gi=1\n"
"%155:i32 = a32_orr %154, %136 gi=1\n"
"%156:i32 = a32_and %138, %139 gi=2\n"
"%157:i32 = a32_mvn %156 gi=2\n"
"%158:i32 = a32_orr %140, %141 gi=3\n"
"%159:i32 = a32_mvn %158 gi=3\n"
"%160:i32 = a32_eor %142, %143 gi=4\n"
"%161:i32 = a32_mvn %160 gi=4\n"
"%162:i32 = a32_sxth %144 gi=5\n"
"%163:i32 = a32_rsb %145, #0 gi=6\n"
"%164:i32 = h_const aux=0x80000000 gi=7\n"
"%165:i32 = a32_eor %146, $0x80000000 gi=7\n"
"%166:i32 = h_const aux=0x12340000 gi=8\n"
"%167:i32 = a32_orr %147, %166 gi=8\n"
"%168:i32 = h_const aux=0x1234 gi=9\n"
"%169:i32 = a32_orr %148, %168 gi=9\n"
"%170:i32 = a32_sub %149, %150 gi=10\n"
"%171:i32 = a32_add %153, #-65536 gi=11\n"
"%172:i32 = a32_bic %151, #3 gi=12\n"
"%185 = h_exit_ind %172, #5 gi=12\n";
static const char* const h_peep =
"%107 = h_br b1\n"
"%120 = h_gblk aux=0x80004000 gi=0\n"
"%121:i32 = a32_lsl %108, #2 gi=0\n"
"%122:i32 = a32_add %109, %121 gi=1\n"
"%123:i32 = a32_asr %110, #3 gi=2\n"
"%124:i1 = a32_lsr %110, #31 gi=2\n"
"%125:i32 = a32_tst %110, #7 gi=2\n"
"%126:i1 = a32_csel #0, #0, %124 gi=2\n"
"%127:i32 = a32_sub %111, %123 gi=3\n"
"%128:i32 = a32_lsr %112, #8 gi=4\n"
"%129:i32 = a32_and %113, %128 gi=5\n"
"%130:i32 = a32_lsl %114, #4 gi=6\n"
"%131:i32 = a32_add %115, %130 gi=7\n"
"%132:i32 = a32_lsl %116, #1 gi=8\n"
"%133:i32 = a32_add %116, %132 gi=9\n"
"%134:i32 = a32_ror %117, #24 gi=10\n"
"%135:i32 = a32_eor %118, %134 gi=11\n"
"%136:i32 = a32_bic %119, #3 gi=17\n"
"%137:i32 = h_const gi=17\n"
"%140:i32 = h_const gi=17\n"
"%143:i32 = h_const gi=17\n"
"%147:i32 = h_const gi=17\n"
"%150:i32 = h_const gi=17\n"
"%154 = h_exit_ind %136, #5 gi=17\n";
struct gsnip
{
	const char* name;
	const u32* w;
	u32 n;
	const char* hir;//the H region after a32_sel (gfilter)
};
#define GS(n, h) { #n, g_##n, sizeof(g_##n) / 4, h }
static const gsnip gsnips[] = {
	GS(core, h_core),
	GS(loop, h_loop),
	GS(carry, h_carry),
	GS(rlw, h_rlw),
	GS(shift, h_shift),
	GS(mul, h_mul),
	GS(div, h_div),
	GS(cmp, h_cmp),
	GS(cr, h_cr),
	GS(spr, h_spr),
	GS(rc, h_rc),
	GS(logic, h_logic),
	GS(peep, h_peep),
};
#define NGS (sizeof(gsnips) / sizeof(gsnips[0]))

//the golden form of a region : its select output (nir_print) w/o the header , the gi lines and the context moves
//(h_ldctx / h_stctx : the lifters' , kept as they are) , one line a node
static bool has(const char* s, u32 l, const char* w)
{
	u32 n = strlen(w);
	for (u32 i = 0; i + n <= l; i++)
		if (memcmp(s + i, w, n) == 0)
			return true;
	return false;
}
static void gfilter(const char* in, char* out, u32 cap)
{
	u32 o = 0;
	while (*in)
	{
		const char* e = strchr(in, '\n');
		u32 l = e ? (u32)(e - in) + 1 : (u32)strlen(in);
		bool keep = strncmp(in, "  %", 3) == 0 && !has(in, l, "h_ldctx") && !has(in, l, "h_stctx");
		if (keep && o + l + 1 < cap)
		{
			memcpy(out + o, in + 2, l - 2);
			o += l - 2;
		}
		in += l;
	}
	out[o] = 0;
}

static char dbuf[64 * 1024];
static void t_golden()
{
	u32 tg = 0, tw = 0, tev = 0;
	for (u32 i = 0; i < NGS; i++)
	{
		const gsnip& g = gsnips[i];
		nfn* f = 0;
		bool ok = lower(tsel, g.w, g.n, &f);
		CHECK(ok);
		if (!ok)
			continue;
		nir_print(*f, tbuf, sizeof(tbuf));
		static char gbuf[16 * 1024];
		gfilter(tbuf, gbuf, sizeof(gbuf));
		bool v = nir_validate(*f, err, sizeof(err));
		if (!v)
			printf("  %s : select output : %s\n", g.name, err);
		CHECK(v);
		if (show)
		{
			nfn* m = 0;
			lower(tm, g.w, g.n, &m);
			static char mbuf[64 * 1024];
			nir_print(*m, mbuf, sizeof(mbuf));
			printf("==== %s mir\n%s", g.name, mbuf);
			lower(tsel, g.w, g.n, &f);
			nir_print(*f, tbuf, sizeof(tbuf));
			printf("==== %s hir\n%s", g.name, tbuf);
			printf("==== %s golden\n%s", g.name, gbuf);
		}
		else if (!g.hir || strcmp(gbuf, g.hir) != 0)
		{
			printf("  %s : the H region differs from the golden one :\n%s", g.name, gbuf);
			CHECK(false);
		}
		//the whole pipeline , the validators , the bytes
		u64 ev = a32_st.evcalls;
		ok = lower(kJitA32, g.w, g.n, &f);
		CHECK(ok);
		if (!ok)
			continue;
		v = nir_validate(*f, err, sizeof(err)) && ra_validate(*f, kA32, err, sizeof(err));
		if (!v)
			printf("  %s : after ra : %s\n", g.name, err);
		CHECK(v);
		ok = emit(*f);
		CHECK(ok);
		u32 nw = B.cb.len / 4;
		tg += g.n;
		tw += nw;
		tev += (u32)(a32_st.evcalls - ev);
		if (show)
		{
			nir_print(*f, tbuf, sizeof(tbuf));
			printf("==== %s ra\n%s", g.name, tbuf);
			static u32 ws[16384];
			for (u32 k = 0; k < nw; k++)
				ws[k] = word(k);
			dis(ws, nw, dbuf, sizeof(dbuf));
			printf("==== %s body (%u words)\n", g.name, nw);
			for (u32 k = 0; k < nw; k++)
				printf("%08X ", ws[k]);
			printf("\n%s", dbuf);
		}
	}
	printf("  golden : %u guest insns , %u host words (sites placeholders , the preheaders , the exits) , %.2f a guest insn , %u evcalls\n", tg, tw, (double)tw / tg, tev);
}

//---- rows ----
//H text after ra (hr=) through a32_peep (peep set) and a32_emit : the words before the exit's placeholder against the
//bytes llvm-mc gave for the text (and , where llvm-mc is installed , the text assembled again)
struct rcase
{
	const char* name;
	u32 peep;//1 : a32_peep runs , 2 : and fuses a pair
	const char* h;
	const char* hex;
	const char* text;//" ; " between insns
};
static const rcase rcases[] = {
	{ "add", 0,
	  "  %0:i32 = h_ldctx r3 hr=r1\n"
	  "  %1:i32 = h_ldctx r4 hr=r2\n"
	  "  %2:i32 = a32_add %0^, %1^ hr=r0\n"
	  "  %3:i32 = h_stctx r5, %2^\n"
	  "  %4 = h_exit #0\n",
	  "E59B1210 E59B2214 E0810002 E58B0218",
	  "ldr r1, [r11, #528] ; ldr r2, [r11, #532] ; add r0, r1, r2 ; str r0, [r11, #536]" },
	{ "add -4", 0,
	  "  %0:i32 = h_ldctx r3 hr=r1\n"
	  "  %1:i32 = a32_add %0^, #-4 hr=r0\n"
	  "  %2:i32 = h_stctx r5, %1^\n"
	  "  %3 = h_exit #0\n",
	  "E59B1210 E2410004 E58B0218",
	  "ldr r1, [r11, #528] ; sub r0, r1, #4 ; str r0, [r11, #536]" },
	{ "sub -4", 0,
	  "  %0:i32 = h_ldctx r3 hr=r1\n"
	  "  %1:i32 = a32_sub %0^, #-4 hr=r0\n"
	  "  %2:i32 = h_stctx r5, %1^\n"
	  "  %3 = h_exit #0\n",
	  "E59B1210 E2810004 E58B0218",
	  "ldr r1, [r11, #528] ; add r0, r1, #4 ; str r0, [r11, #536]" },
	{ "rsb", 0,
	  "  %0:i32 = h_ldctx r3 hr=r1\n"
	  "  %1:i32 = a32_rsb %0^, #32 hr=r0\n"
	  "  %2:i32 = h_stctx r5, %1^\n"
	  "  %3 = h_exit #0\n",
	  "E59B1210 E2610020 E58B0218",
	  "ldr r1, [r11, #528] ; rsb r0, r1, #32 ; str r0, [r11, #536]" },
	{ "and ~k", 0,
	  "  %0:i32 = h_ldctx r3 hr=r1\n"
	  "  %1:i32 = a32_and %0^, #-256 hr=r0\n"
	  "  %2:i32 = h_stctx r5, %1^\n"
	  "  %3 = h_exit #0\n",
	  "E59B1210 E3C100FF E58B0218",
	  "ldr r1, [r11, #528] ; bic r0, r1, #255 ; str r0, [r11, #536]" },
	{ "and pool", 0,
	  "  %0:i32 = h_ldctx r3 hr=r1\n"
	  "  %1:i32 = a32_and %0^, #-268435441 hr=r0\n"
	  "  %2:i32 = h_stctx r5, %1^\n"
	  "  %3 = h_exit #0\n",
	  "E59B1210 E20102FF E58B0218",
	  "ldr r1, [r11, #528] ; and r0, r1, #-268435441 ; str r0, [r11, #536]" },
	{ "adds -8", 0,
	  "  %0:i32 = h_ldctx r3 hr=r1\n"
	  "  %1:i32 = a32_adds %0^, #-8 hr=r0\n"
	  "  %2:i32 = h_stctx r5, %1^\n"
	  "  %3 = h_exit #0\n",
	  "E59B1210 E2510008 E58B0218",
	  "ldr r1, [r11, #528] ; subs r0, r1, #8 ; str r0, [r11, #536]" },
	{ "adcs -1", 0,
	  "  %0:i32 = h_ldctx r3 hr=r1\n"
	  "  %1:i32 = a32_adcs %0^, #-1 hr=r0\n"
	  "  %2:i32 = h_stctx r5, %1^\n"
	  "  %3 = h_exit #0\n",
	  "E59B1210 E2D10000 E58B0218",
	  "ldr r1, [r11, #528] ; sbcs r0, r1, #0 ; str r0, [r11, #536]" },
	{ "sbcs ~k", 0,
	  "  %0:i32 = h_ldctx r3 hr=r1\n"
	  "  %1:i32 = a32_sbcs %0^, #-17 hr=r0\n"
	  "  %2:i32 = h_stctx r5, %1^\n"
	  "  %3 = h_exit #0\n",
	  "E59B1210 E2B10010 E58B0218",
	  "ldr r1, [r11, #528] ; adcs r0, r1, #16 ; str r0, [r11, #536]" },
	{ "rscs 0", 0,
	  "  %0:i32 = h_ldctx r3 hr=r1\n"
	  "  %1:i32 = a32_rscs %0^, #0 hr=r0\n"
	  "  %2:i32 = h_stctx r5, %1^\n"
	  "  %3 = h_exit #0\n",
	  "E59B1210 E2F10000 E58B0218",
	  "ldr r1, [r11, #528] ; rscs r0, r1, #0 ; str r0, [r11, #536]" },
	{ "orr lsl", 0,
	  "  %0:i32 = h_ldctx r3 hr=r1\n"
	  "  %1:i32 = h_ldctx r4 hr=r2\n"
	  "  %2:i32 = a32_orr %1^, %0^ aux=0x4 hr=r0\n"
	  "  %3:i32 = h_stctx r5, %2^\n"
	  "  %4 = h_exit #0\n",
	  "E59B1210 E59B2214 E1820201 E58B0218",
	  "ldr r1, [r11, #528] ; ldr r2, [r11, #532] ; orr r0, r2, r1, lsl #4 ; str r0, [r11, #536]" },
	{ "add lsl", 0,
	  "  %0:i32 = h_ldctx r3 hr=r1\n"
	  "  %1:i32 = h_ldctx r4 hr=r2\n"
	  "  %2:i32 = a32_add %0, %0^ aux=0x3 hr=r0\n"
	  "  %3:i32 = h_stctx r5, %2^\n"
	  "  %4 = h_exit #0\n",
	  "E59B1210 E59B2214 E0810181 E58B0218",
	  "ldr r1, [r11, #528] ; ldr r2, [r11, #532] ; add r0, r1, r1, lsl #3 ; str r0, [r11, #536]" },
	{ "mvn", 0,
	  "  %0:i32 = h_ldctx r3 hr=r1\n"
	  "  %1:i32 = a32_mvn %0^ hr=r0\n"
	  "  %2:i32 = h_stctx r5, %1^\n"
	  "  %3 = h_exit #0\n",
	  "E59B1210 E1E00001 E58B0218",
	  "ldr r1, [r11, #528] ; mvn r0, r1 ; str r0, [r11, #536]" },
	{ "lsl r", 0,
	  "  %0:i32 = h_ldctx r3 hr=r1\n"
	  "  %1:i32 = h_ldctx r4 hr=r2\n"
	  "  %2:i32 = a32_lsl %0^, %1^ hr=r0\n"
	  "  %3:i32 = h_stctx r5, %2^\n"
	  "  %4 = h_exit #0\n",
	  "E59B1210 E59B2214 E1A00211 E58B0218",
	  "ldr r1, [r11, #528] ; ldr r2, [r11, #532] ; lsl r0, r1, r2 ; str r0, [r11, #536]" },
	{ "asr 3", 0,
	  "  %0:i32 = h_ldctx r3 hr=r1\n"
	  "  %1:i32 = a32_asr %0^, #3 hr=r0\n"
	  "  %2:i32 = h_stctx r5, %1^\n"
	  "  %3 = h_exit #0\n",
	  "E59B1210 E1A001C1 E58B0218",
	  "ldr r1, [r11, #528] ; asr r0, r1, #3 ; str r0, [r11, #536]" },
	{ "ror 24", 0,
	  "  %0:i32 = h_ldctx r3 hr=r1\n"
	  "  %1:i32 = a32_ror %0^, #24 hr=r0\n"
	  "  %2:i32 = h_stctx r5, %1^\n"
	  "  %3 = h_exit #0\n",
	  "E59B1210 E1A00C61 E58B0218",
	  "ldr r1, [r11, #528] ; ror r0, r1, #24 ; str r0, [r11, #536]" },
	{ "lsls 4", 0,
	  "  %0:i32 = h_ldctx r3 hr=r1\n"
	  "  %1:i32 = a32_lsls %0^, #4 hr=r0\n"
	  "  %2:i32 = h_stctx r5, %1^\n"
	  "  %3 = h_exit #0\n",
	  "E59B1210 E1B00201 E58B0218",
	  "ldr r1, [r11, #528] ; lsls r0, r1, #4 ; str r0, [r11, #536]" },
	{ "mul", 0,
	  "  %0:i32 = h_ldctx r3 hr=r1\n"
	  "  %1:i32 = h_ldctx r4 hr=r2\n"
	  "  %2:i32 = a32_mul %0^, %1^ hr=r0\n"
	  "  %3:i32 = h_stctx r5, %2^\n"
	  "  %4 = h_exit #0\n",
	  "E59B1210 E59B2214 E0000291 E58B0218",
	  "ldr r1, [r11, #528] ; ldr r2, [r11, #532] ; mul r0, r1, r2 ; str r0, [r11, #536]" },
	{ "smull", 0,
	  "  %0:i32 = h_ldctx r3 hr=r1\n"
	  "  %1:i32 = h_ldctx r4 hr=r2\n"
	  "  %2:i32,i32 = a32_smull %0^, %1^ hr=r0,r3\n"
	  "  %3:i32 = h_stctx r5, %2.1^\n"
	  "  %4:i32 = h_stctx r6, %2^\n"
	  "  %5 = h_exit #0\n",
	  "E59B1210 E59B2214 E0C30291 E58B3218 E58B021C",
	  "ldr r1, [r11, #528] ; ldr r2, [r11, #532] ; smull r0, r3, r1, r2 ; str r3, [r11, #536] ; str r0, [r11, #540]" },
	{ "umull", 0,
	  "  %0:i32 = h_ldctx r3 hr=r1\n"
	  "  %1:i32 = h_ldctx r4 hr=r2\n"
	  "  %2:i32,i32 = a32_umull %0^, %1^ hr=r3,r0\n"
	  "  %3:i32 = h_stctx r5, %2.1^\n"
	  "  %4:i32 = h_stctx r6, %2^\n"
	  "  %5 = h_exit #0\n",
	  "E59B1210 E59B2214 E0803291 E58B0218 E58B321C",
	  "ldr r1, [r11, #528] ; ldr r2, [r11, #532] ; umull r3, r0, r1, r2 ; str r0, [r11, #536] ; str r3, [r11, #540]" },
	{ "clz", 0,
	  "  %0:i32 = h_ldctx r3 hr=r1\n"
	  "  %1:i32 = a32_clz %0^ hr=r0\n"
	  "  %2:i32 = h_stctx r5, %1^\n"
	  "  %3 = h_exit #0\n",
	  "E59B1210 E16F0F11 E58B0218",
	  "ldr r1, [r11, #528] ; clz r0, r1 ; str r0, [r11, #536]" },
	{ "sxtb", 0,
	  "  %0:i32 = h_ldctx r3 hr=r1\n"
	  "  %1:i32 = a32_sxtb %0^ hr=r0\n"
	  "  %2:i32 = h_stctx r5, %1^\n"
	  "  %3 = h_exit #0\n",
	  "E59B1210 E6AF0071 E58B0218",
	  "ldr r1, [r11, #528] ; sxtb r0, r1 ; str r0, [r11, #536]" },
	{ "sxth", 0,
	  "  %0:i32 = h_ldctx r3 hr=r1\n"
	  "  %1:i32 = a32_sxth %0^ hr=r0\n"
	  "  %2:i32 = h_stctx r5, %1^\n"
	  "  %3 = h_exit #0\n",
	  "E59B1210 E6BF0071 E58B0218",
	  "ldr r1, [r11, #528] ; sxth r0, r1 ; str r0, [r11, #536]" },
	{ "uxtb", 0,
	  "  %0:i32 = h_ldctx r3 hr=r1\n"
	  "  %1:i32 = a32_uxtb %0^ hr=r0\n"
	  "  %2:i32 = h_stctx r5, %1^\n"
	  "  %3 = h_exit #0\n",
	  "E59B1210 E6EF0071 E58B0218",
	  "ldr r1, [r11, #528] ; uxtb r0, r1 ; str r0, [r11, #536]" },
	{ "uxth", 0,
	  "  %0:i32 = h_ldctx r3 hr=r1\n"
	  "  %1:i32 = a32_uxth %0^ hr=r0\n"
	  "  %2:i32 = h_stctx r5, %1^\n"
	  "  %3 = h_exit #0\n",
	  "E59B1210 E6FF0071 E58B0218",
	  "ldr r1, [r11, #528] ; uxth r0, r1 ; str r0, [r11, #536]" },
	{ "ubfx", 0,
	  "  %0:i32 = h_ldctx r3 hr=r1\n"
	  "  %1:i32 = a32_ubfx %0^ aux=0x40C hr=r0\n"
	  "  %2:i32 = h_stctx r5, %1^\n"
	  "  %3 = h_exit #0\n",
	  "E59B1210 E7E30651 E58B0218",
	  "ldr r1, [r11, #528] ; ubfx r0, r1, #12, #4 ; str r0, [r11, #536]" },
	{ "bfi", 0,
	  "  %0:i32 = h_ldctx r3 hr=r1\n"
	  "  %1:i32 = h_ldctx r4 hr=r2\n"
	  "  %2:i32 = a32_bfi %0^, %1^ aux=0x808 hr=r1\n"
	  "  %3:i32 = h_stctx r5, %2^\n"
	  "  %4 = h_exit #0\n",
	  "E59B1210 E59B2214 E7CF1412 E58B1218",
	  "ldr r1, [r11, #528] ; ldr r2, [r11, #532] ; bfi r1, r2, #8, #8 ; str r1, [r11, #536]" },
	{ "setcc", 0,
	  "  %0:i32 = h_ldctx r3 hr=r1\n"
	  "  %1:i32 = h_ldctx r4 hr=r2\n"
	  "  %2:i32 = a32_cmp %0^, %1^\n"
	  "  %3:i1 = a32_setcc #2 hr=r0\n"
	  "  %4:i1 = h_stctx ca, %3^\n"
	  "  %5 = h_exit #0\n",
	  "E59B1210 E59B2214 E1510002 E3A00000 23A00001 E5CB02A6",
	  "ldr r1, [r11, #528] ; ldr r2, [r11, #532] ; cmp r1, r2 ; mov r0, #0 ; movhs r0, #1 ; strb r0, [r11, #678]" },
	{ "csel 0", 0,
	  "  %0:i32 = h_ldctx r3 hr=r1\n"
	  "  %1:i32 = h_ldctx r4 hr=r2\n"
	  "  %2:i32 = a32_tst %0, #1\n"
	  "  %3:i32 = a32_csel #0, #0, %1^ hr=r2\n"
	  "  %4:i32 = h_stctx r5, %3^\n"
	  "  %5:i32 = h_stctx r6, %0^\n"
	  "  %6 = h_exit #0\n",
	  "E59B1210 E59B2214 E3110001 03A02000 E58B2218 E58B121C",
	  "ldr r1, [r11, #528] ; ldr r2, [r11, #532] ; tst r1, #1 ; moveq r2, #0 ; str r2, [r11, #536] ; str r1, [r11, #540]" },
	{ "csel r", 0,
	  "  %0:i32 = h_ldctx r3 hr=r1\n"
	  "  %1:i32 = h_ldctx r4 hr=r2\n"
	  "  %2:i32 = a32_cmp %0, #0\n"
	  "  %3:i32 = a32_csel #1, %0^, %1^ hr=r2\n"
	  "  %4:i32 = h_stctx r5, %3^\n"
	  "  %5 = h_exit #0\n",
	  "E59B1210 E59B2214 E3510000 11A02001 E58B2218",
	  "ldr r1, [r11, #528] ; ldr r2, [r11, #532] ; cmp r1, #0 ; movne r2, r1 ; str r2, [r11, #536]" },
	{ "csel ~k", 0,
	  "  %0:i32 = h_ldctx r3 hr=r1\n"
	  "  %1:i32 = h_ldctx r4 hr=r2\n"
	  "  %2:i32 = a32_cmp %0^, #0\n"
	  "  %3:i32 = a32_csel #11, #-2, %1^ hr=r2\n"
	  "  %4:i32 = h_stctx r5, %3^\n"
	  "  %5 = h_exit #0\n",
	  "E59B1210 E59B2214 E3510000 B3E02001 E58B2218",
	  "ldr r1, [r11, #528] ; ldr r2, [r11, #532] ; cmp r1, #0 ; mvnlt r2, #1 ; str r2, [r11, #536]" },
	{ "crf 2", 0,
	  "  %0:i32 = h_ldctx r3 hr=r1\n"
	  "  %1:i32 = h_ldctx r4 hr=r2\n"
	  "  %2:i32 = a32_cmp %0^, %1^\n"
	  "  %3:i32 = a32_crf #2 hr=r0\n"
	  "  %4:i32 = h_stctx cr1, %3^\n"
	  "  %5 = h_exit #0\n",
	  "E59B1210 E59B2214 E1510002 B3A00001 C3A00C01 03A00801 E58B0288",
	  "ldr r1, [r11, #528] ; ldr r2, [r11, #532] ; cmp r1, r2 ; movlt r0, #1 ; movgt r0, #256 ; moveq r0, #65536 ; str r0, [r11, #648]" },
	{ "crf 3", 0,
	  "  %0:i32 = h_ldctx r3 hr=r1\n"
	  "  %1:i32 = h_ldctx r4 hr=r2\n"
	  "  %2:i32 = a32_cmp %0^, %1^\n"
	  "  %3:i32 = a32_crf #3 hr=r0\n"
	  "  %4:i32 = h_stctx cr1, %3^\n"
	  "  %5 = h_exit #0\n",
	  "E59B1210 E59B2214 E1510002 33A00001 83A00C01 03A00801 E58B0288",
	  "ldr r1, [r11, #528] ; ldr r2, [r11, #532] ; cmp r1, r2 ; movlo r0, #1 ; movhi r0, #256 ; moveq r0, #65536 ; str r0, [r11, #648]" },
	{ "crf 0", 0,
	  "  %0:i32 = h_ldctx r3 hr=r1\n"
	  "  %1:i32 = h_ldctx r4 hr=r2\n"
	  "  %2:i32 = a32_cmp %0^, %1^\n"
	  "  %3:i32 = a32_crf #0 hr=r0\n"
	  "  %4:i32 = h_stctx cr1, %3^\n"
	  "  %5 = h_exit #0\n",
	  "E59B1210 E59B2214 E1510002 B3A00008 C3A00004 03A00002 E58B0288",
	  "ldr r1, [r11, #528] ; ldr r2, [r11, #532] ; cmp r1, r2 ; movlt r0, #8 ; movgt r0, #4 ; moveq r0, #2 ; str r0, [r11, #648]" },
	{ "crf 1", 0,
	  "  %0:i32 = h_ldctx r3 hr=r1\n"
	  "  %1:i32 = h_ldctx r4 hr=r2\n"
	  "  %2:i32 = a32_cmp %0^, %1^\n"
	  "  %3:i32 = a32_crf #1 hr=r0\n"
	  "  %4:i32 = h_stctx cr1, %3^\n"
	  "  %5 = h_exit #0\n",
	  "E59B1210 E59B2214 E1510002 33A00008 83A00004 03A00002 E58B0288",
	  "ldr r1, [r11, #528] ; ldr r2, [r11, #532] ; cmp r1, r2 ; movlo r0, #8 ; movhi r0, #4 ; moveq r0, #2 ; str r0, [r11, #648]" },
	{ "crf 6", 0,
	  "  %0:i32 = h_ldctx r3 hr=r1\n"
	  "  %1:i32 = h_ldctx r4 hr=r2\n"
	  "  %2:i32 = a32_cmp %0^, %1^\n"
	  "  %3:i32 = a32_crf #6 hr=r0\n"
	  "  %4:i32 = h_stctx cr1, %3^\n"
	  "  %5 = h_exit #0\n",
	  "E59B1210 E59B2214 E1510002 C3A00001 B3A00C01 03A00801 E58B0288",
	  "ldr r1, [r11, #528] ; ldr r2, [r11, #532] ; cmp r1, r2 ; movgt r0, #1 ; movlt r0, #256 ; moveq r0, #65536 ; str r0, [r11, #648]" },
	{ "crpack", 0,
	  "  %0:i32 = h_ldctx cr2 hr=r1\n"
	  "  %1:cr4 = a32_crpack %0^ hr=r0\n"
	  "  %2:i32 = a32_crunpk %1^ hr=r3\n"
	  "  %3:i32 = h_stctx cr1, %2^\n"
	  "  %4 = h_exit #0\n",
	  "E59B128C E300C201 E340C804 E0000C91 E1A00C20 E300C201 E340C804 E0030C90 E1A031A3 E300C101 E340C101 E003300C E58B3288",
	  "ldr r1, [r11, #652] ; movw r12, #513 ; movt r12, #2052 ; mul r0, r1, r12 ; lsr r0, r0, #24 ; movw r12, #513 ; movt r12, #2052 ; mul r3, r0, r12 ; lsr r3, r3, #3 ; movw r12, #257 ; movt r12, #257 ; and r3, r3, r12 ; str r3, [r11, #648]" },
	{ "crpack ip", 0,
	  "  %0:i32 = h_ldctx cr2 hr=r12\n"
	  "  %1:cr4 = a32_crpack %0^ hr=r0\n"
	  "  %2:i32 = a32_crunpk %1^ hr=r12\n"
	  "  %3:i32 = h_stctx cr1, %2^\n"
	  "  %4 = h_exit #0\n",
	  "E59BC28C E3000201 E3400804 E000009C E1A00C20 E300C201 E340C804 E00C0C90 E1A0C1AC E300C101 E340C101 E00CC00C E58BC288",
	  "ldr r12, [r11, #652] ; movw r0, #513 ; movt r0, #2052 ; mul r0, r12, r0 ; lsr r0, r0, #24 ; movw r12, #513 ; movt r12, #2052 ; mul r12, r0, r12 ; lsr r12, r12, #3 ; movw r12, #257 ; movt r12, #257 ; and r12, r12, r12 ; str r12, [r11, #648]" },
	{ "ldm far", 0,
	  "  %0:i32 = a32_ldm aux=0x1380 hr=r0\n"
	  "  %1:i32 = h_stctx r5, %0^\n"
	  "  %2 = h_exit #0\n",
	  "E28B0A01 E5900380 E58B0218",
	  "add r0, r11, #4096 ; ldr r0, [r0, #896] ; str r0, [r11, #536]" },
	{ "ldm", 0,
	  "  %0:i32 = a32_ldm aux=0x2C8 hr=r0\n"
	  "  %1:i32 = h_stctx r5, %0^\n"
	  "  %2 = h_exit #0\n",
	  "E59B02C8 E58B0218",
	  "ldr r0, [r11, #712] ; str r0, [r11, #536]" },
	{ "stm", 0,
	  "  %0:i32 = h_ldctx r3 hr=r1\n"
	  "  %1 = a32_stm %0^ aux=0x2CC\n"
	  "  %2 = h_exit #0\n",
	  "E59B1210 E58B12CC",
	  "ldr r1, [r11, #528] ; str r1, [r11, #716]" },
	{ "const", 0,
	  "  %0:i32 = h_const aux=0x12345678 hr=r0\n"
	  "  %1:i32 = h_const aux=0xFFFFFFFD hr=r1\n"
	  "  %2:i32 = h_const aux=0xFF00 hr=r2\n"
	  "  %3:i32 = h_stctx r5, %0^\n"
	  "  %4:i32 = h_stctx r6, %1^\n"
	  "  %5:i32 = h_stctx r7, %2^\n"
	  "  %6 = h_exit #0\n",
	  "E3050678 E3410234 E3E01002 E3A02CFF E58B0218 E58B121C E58B2220",
	  "movw r0, #22136 ; movt r0, #4660 ; mvn r1, #2 ; mov r2, #65280 ; str r0, [r11, #536] ; str r1, [r11, #540] ; str r2, [r11, #544]" },
	{ "copy byte", 0,
	  "  %0:i1 = h_ldctx so hr=r1\n"
	  "  %1:i1 = h_copy %0^ hr=lr\n"
	  "  %2:i1 = h_stctx ca, %1^\n"
	  "  %3 = h_exit #0\n",
	  "E5DB12A4 E1A0E001 E5CBE2A6",
	  "ldrb r1, [r11, #676] ; mov lr, r1 ; strb lr, [r11, #678]" },
	{ "spill", 0,
	  "  %0:i32 = h_ldctx r3 hr=r1\n"
	  "  %1:i32 = h_spill #3, %0\n"
	  "  %2:i32 = h_fill #3 hr=r0\n"
	  "  %3:i32 = h_stctx r5, %2^\n"
	  "  %4:i32 = h_stctx r6, %0^\n"
	  "  %5 = h_exit #0\n",
	  "E59B1210 E58D1018 E59D0018 E58B0218 E58B121C",
	  "ldr r1, [r11, #528] ; str r1, [sp, #24] ; ldr r0, [sp, #24] ; str r0, [r11, #536] ; str r1, [r11, #540]" },
	{ "peep add", 2,
	  "  %0:i32 = h_ldctx r3 hr=r1\n"
	  "  %1:i32 = h_ldctx r4 hr=r2\n"
	  "  %2:i32 = a32_lsl %1^, #3 hr=r2\n"
	  "  %3:i32 = a32_add %0^, %2^ hr=r0\n"
	  "  %4:i32 = h_stctx r5, %3^\n"
	  "  %5 = h_exit #0\n",
	  "E59B1210 E59B2214 E0810182 E58B0218",
	  "ldr r1, [r11, #528] ; ldr r2, [r11, #532] ; add r0, r1, r2, lsl #3 ; str r0, [r11, #536]" },
	{ "peep sub lsr", 2,
	  "  %0:i32 = h_ldctx r3 hr=r1\n"
	  "  %1:i32 = h_ldctx r4 hr=r2\n"
	  "  %2:i32 = a32_lsr %1^, #8 hr=r3\n"
	  "  %3:i32 = a32_sub %0^, %2^ hr=r0\n"
	  "  %4:i32 = h_stctx r5, %3^\n"
	  "  %5 = h_exit #0\n",
	  "E59B1210 E59B2214 E0410422 E58B0218",
	  "ldr r1, [r11, #528] ; ldr r2, [r11, #532] ; sub r0, r1, r2, lsr #8 ; str r0, [r11, #536]" },
	{ "peep cmp", 2,
	  "  %0:i32 = h_ldctx r3 hr=r1\n"
	  "  %1:i32 = h_ldctx r4 hr=r2\n"
	  "  %2:i32 = a32_asr %1^, #31 hr=r2\n"
	  "  %3:i32 = a32_cmp %0^, %2^\n"
	  "  %4:i1 = a32_setcc #1 hr=r0\n"
	  "  %5:i1 = h_stctx ov, %4^\n"
	  "  %6 = h_exit #0\n",
	  "E59B1210 E59B2214 E1510FC2 E3A00000 13A00001 E5CB02A5",
	  "ldr r1, [r11, #528] ; ldr r2, [r11, #532] ; cmp r1, r2, asr #31 ; mov r0, #0 ; movne r0, #1 ; strb r0, [r11, #677]" },
	{ "peep same", 2,
	  "  %0:i32 = h_ldctx r3 hr=r1\n"
	  "  %1:i32 = h_ldctx r4 hr=r2\n"
	  "  %2:i32 = a32_ror %1^, #4 hr=r1\n"
	  "  %3:i32 = a32_eor %0^, %2^ hr=r1\n"
	  "  %4:i32 = h_stctx r5, %3^\n"
	  "  %5 = h_exit #0\n",
	  "E59B1210 E59B2214 E0211262 E58B1218",
	  "ldr r1, [r11, #528] ; ldr r2, [r11, #532] ; eor r1, r1, r2, ror #4 ; str r1, [r11, #536]" },
	{ "peep live", 1,
	  "  %0:i32 = h_ldctx r3 hr=r1\n"
	  "  %1:i32 = h_ldctx r4 hr=r2\n"
	  "  %2:i32 = a32_lsl %1^, #3 hr=r2\n"
	  "  %3:i32 = a32_add %0^, %2 hr=r0\n"
	  "  %4:i32 = h_stctx r5, %3^\n"
	  "  %5:i32 = h_stctx r6, %2^\n"
	  "  %6 = h_exit #0\n",
	  "E59B1210 E59B2214 E1A02182 E0810002 E58B0218 E58B221C",
	  "ldr r1, [r11, #528] ; ldr r2, [r11, #532] ; lsl r2, r2, #3 ; add r0, r1, r2 ; str r0, [r11, #536] ; str r2, [r11, #540]" },
	{ "peep op0", 1,
	  "  %0:i32 = h_ldctx r3 hr=r1\n"
	  "  %1:i32 = h_ldctx r4 hr=r2\n"
	  "  %2:i32 = a32_lsl %1^, #3 hr=r2\n"
	  "  %3:i32 = a32_sub %2^, %0^ hr=r0\n"
	  "  %4:i32 = h_stctx r5, %3^\n"
	  "  %5 = h_exit #0\n",
	  "E59B1210 E59B2214 E1A02182 E0420001 E58B0218",
	  "ldr r1, [r11, #528] ; ldr r2, [r11, #532] ; lsl r2, r2, #3 ; sub r0, r2, r1 ; str r0, [r11, #536]" },
	{ "peep aux", 1,
	  "  %0:i32 = h_ldctx r3 hr=r1\n"
	  "  %1:i32 = h_ldctx r4 hr=r2\n"
	  "  %2:i32 = a32_lsl %1^, #3 hr=r2\n"
	  "  %3:i32 = a32_orr %0^, %2^ aux=0x4 hr=r0\n"
	  "  %4:i32 = h_stctx r5, %3^\n"
	  "  %5 = h_exit #0\n",
	  "E59B1210 E59B2214 E1A02182 E1810202 E58B0218",
	  "ldr r1, [r11, #528] ; ldr r2, [r11, #532] ; lsl r2, r2, #3 ; orr r0, r1, r2, lsl #4 ; str r0, [r11, #536]" },
	{ "peep reg", 1,
	  "  %0:i32 = h_ldctx r3 hr=r1\n"
	  "  %1:i32 = h_ldctx r4 hr=r2\n"
	  "  %2:i32 = a32_lsl %1, %0^ hr=r3\n"
	  "  %3:i32 = a32_add %1^, %2^ hr=r0\n"
	  "  %4:i32 = h_stctx r5, %3^\n"
	  "  %5 = h_exit #0\n",
	  "E59B1210 E59B2214 E1A03112 E0820003 E58B0218",
	  "ldr r1, [r11, #528] ; ldr r2, [r11, #532] ; lsl r3, r2, r1 ; add r0, r2, r3 ; str r0, [r11, #536]" },
};
#define NRCASES (sizeof(rcases) / sizeof(rcases[0]))

//llvm-mc's words for the text (one insn a line) , their count (0 : no llvm-mc)
static u32 mc_asm(const char* text, u32* w, u32 cap)
{
#if SELT_POPEN
	const char* mc = jit_llvm_mc();
	if (!mc)
		return 0;
	char src[64], cmd[320];
	const char* td = getenv("TMPDIR");
	snprintf(src, sizeof(src), "%s/ngc_a32sel_XXXXXX", td && strlen(td) < 40 ? td : "/tmp");
	int fd = mkstemp(src);
	if (fd < 0)
		return 0;
	bool ok = true;
	for (const char* t = text; *t && ok; t++)
	{
		char ch = *t == ';' ? '\n' : *t;
		ok = write(fd, &ch, 1) == 1;
	}
	ok = ok && write(fd, "\n", 1) == 1;
	close(fd);
	snprintf(cmd, sizeof(cmd), "%s --triple=armv7a-linux-gnueabihf -mattr=+neon,+vfp3 --show-encoding %s 2>&1", mc, src);
	FILE* p = ok ? popen(cmd, "r") : 0;
	u32 k = 0;
	char line[512];
	while (p && fgets(line, sizeof(line), p))
	{
		const char* e = strstr(line, "encoding: [");
		if (!e)
			continue;
		u32 v = 0, n = 0;
		for (const char* q = e + 11; *q && *q != ']' && n < 4;)
		{
			if (q[0] == '0' && q[1] == 'x')
				v |= (u32)strtoul(q, (char**)&q, 16) << (8 * n++);
			else
				q++;
		}
		if (k < cap)
			w[k] = v;
		k++;
	}
	if (p)
		pclose(p);
	unlink(src);
	return k;
#else
	return 0;
#endif
}

static nir_arena* ar;
static void t_rows()
{
	if (!ar)
		ar = nir_arena_new();
	u32 noracle = 0;
	for (u32 i = 0; i < NRCASES; i++)
	{
		const rcase& r = rcases[i];
		static char txt[4096];
		snprintf(txt, sizeof(txt), "rgn @80003100 mtag=0x0000 props=0x182 host=a32 nspill=4\nb0 @80003100 succ=-,-\n%s", r.h);
		static nfn F;
		nfn_init(F, ar);
		if (!nir_parse(F, txt, err, sizeof(err)))
		{
			printf("  row %s : parse : %s\n", r.name, err);
			CHECK(false);
			continue;
		}
		cfg_build(F);
		F.hd = &kA32;
		u64 p0 = a32_st.peep;
		if (r.peep)
			P_a32_peep.run(F, kJitA32Prof);
		bool ok = emit(F);
		CHECK(ok);
		if (!ok)
			continue;
		u32 want[32], n = 0;
		for (const char* h = r.hex; *h && n < 32;)
		{
			want[n++] = (u32)strtoul(h, (char**)&h, 16);
			while (*h == ' ')
				h++;
		}
		//the words , the exit's placeholder last
		u32 nw = B.cb.len / 4;
		bool same = nw == n + 1 && word(n) == (0xE7F0A5F0u | 2);
		for (u32 k = 0; k < n && same; k++)
			same = word(k) == want[k];
		if (!same)
		{
			printf("  row %s : want %s (%s) , got", r.name, r.hex, r.text);
			for (u32 k = 0; k < nw; k++)
				printf(" %08X", word(k));
			printf("\n");
			CHECK(false);
		}
		//2 : one pair fused
		if (r.peep)
			CHECK(a32_st.peep - p0 == (r.peep == 2 ? 1u : 0u));
		u32 mw[32];
		u32 m = mc_asm(r.text, mw, 32);
		if (m)
		{
			noracle++;
			bool eq = m == n;
			for (u32 k = 0; k < n && eq; k++)
				eq = mw[k] == want[k];
			if (!eq)
				printf("  row %s : llvm-mc gives other words for %s\n", r.name, r.text);
			CHECK(eq);
		}
	}
	if (noracle)
		printf("  rows : %u , %u checked by llvm-mc\n", (u32)NRCASES, noracle);
}

//---- legal ----
//an i64 value has no class on A32 : a32_legal fails the region (the cpu_jit fallback interprets it) , i32 passes
static void t_legal()
{
	if (!ar)
		ar = nir_arena_new();
	static const char* const txt[2] = {
		"rgn @80003100 mtag=0x0000 props=0x2 host=a32\nb0 @80003100 succ=-,-\n  %0:i32 = ld_slot r3\n  %1:i32 = const aux=0x5\n  %2:i32 = add %0, %1\n  %3:i32 = st_slot r4, %2\n  %4 = exit #0\n",
		"rgn @80003100 mtag=0x0000 props=0x2 host=a32\nb0 @80003100 succ=-,-\n  %0:i32 = ld_slot r3\n  %1:i64 = const aux=0x5\n  %2 = exit #0\n",
	};
	for (u32 i = 0; i < 2; i++)
	{
		static nfn F;
		nfn_init(F, ar);
		bool ok = nir_parse(F, txt[i], err, sizeof(err));
		if (!ok)
			printf("  legal %u : parse : %s\n", i, err);
		CHECK(ok);
		if (!ok)
			continue;
		cfg_build(F);
		P_a32_legal.run(F, kJitA32Prof);
		CHECK(F.fail == (i == 1));
		if (i == 1 && F.fail)
			CHECK(strstr(nir_fail_msg(F), "i64") != 0);
	}
}

//---- every op ----
static u8 runok[gisa::GOP_COUNT];//ran w/o evcalls (A32 hosts) , the sequences' ops
//the cost of an op class : one insn regions' words over the region of a nop (ori 0 , 0 , 0) , evcall'd ones
enum
{
	OC_ALU,
	OC_ROT,
	OC_MUL,
	OC_CMP,
	OC_CR,
	OC_SPR,
	OC_BR,
	OC_MEM,
	OC_FP,
	OC_N
};
static const char* const oc_name[OC_N] = { "alu", "rotate / shift", "mul / div", "compare", "cr / xer", "spr", "branch", "memory", "fp / ps" };
static u32 oc_of(u32 g)
{
	const gisa::op_desc& d = gisa::desc(g);
	const char* n = d.name;
	if ((d.flags & (gisa::F_LOAD | gisa::F_STORE | gisa::F_CACHE)) || d.mem)
		return OC_MEM;
	if (d.flags & gisa::F_BRANCH)
		return OC_BR;
	if (n[0] == 'f' || strncmp(n, "ps", 2) == 0 || strncmp(n, "mtfs", 4) == 0 || strncmp(n, "mffs", 4) == 0 || strcmp(n, "mcrfs") == 0)
		return OC_FP;
	if (strncmp(n, "cmp", 3) == 0)
		return OC_CMP;
	if (strncmp(n, "cr", 2) == 0 || strcmp(n, "mcrf") == 0 || strcmp(n, "mfcr") == 0 || strcmp(n, "mtcrf") == 0 || strcmp(n, "mcrxr") == 0)
		return OC_CR;
	if (strncmp(n, "mf", 2) == 0 || strncmp(n, "mt", 2) == 0)
		return OC_SPR;
	if (strncmp(n, "rlw", 3) == 0 || strncmp(n, "sr", 2) == 0 || strncmp(n, "sl", 2) == 0)
		return OC_ROT;
	if (strncmp(n, "mul", 3) == 0 || strncmp(n, "div", 3) == 0)
		return OC_MUL;
	return OC_ALU;
}
static u64 oc_n[OC_N], oc_w[OC_N], oc_ev[OC_N], oc_in[OC_N];
static bool has_op(const nfn& f, u32 op)
{
	for (u32 i = 0; i < f.nseq; i++)
		if (f.n[f.seq[i]].op == op)
			return true;
	return false;
}
//random words of every fz_safe op , one insn regions : lowered to H (no row missing) , ra , the validators , emitted ;
//on A32 hosts run against the interpreter from random states
static void t_sweep()
{
	u32 nfail = 0, nk = 0;
	static const u32 nop = 0x60000000;
	nfn* f0 = 0;
	u32 base = 0;
	if (lower(kJitA32, &nop, 1, &f0) && emit(*f0))
		base = B.cb.len / 4;
	CHECK(base != 0);
	for (u32 g = 0; g < gisa::GOP_COUNT; g++)
	{
		if (!fz_safe(g))
			continue;
		for (u32 it = 0; it < 32; it++)
		{
			u32 w = fz_word(g);
			if (!w)
				continue;
			fz_state();
			nfn* f = 0;
			u64 ev = a32_st.evcalls;
			bool ok = lower(kJitA32, &w, 1, &f);
			if (ok)
				ok = nir_validate(*f, err, sizeof(err)) && ra_validate(*f, kA32, err, sizeof(err));
			if (ok)
				ok = emit(*f);
			nk++;
			if (ok)
			{
				u32 k = oc_of(g), nw = B.cb.len / 4;
				oc_n[k]++;
				oc_w[k] += nw > base ? nw - base : 0;
				oc_ev[k] += a32_st.evcalls != ev;
				oc_in[k] += has_op(*f, OP_h_interp);
			}
			if (!ok)
			{
				if (nfail++ < 8)
					printf("  sweep %08X (%s) : %s\n", w, gisa::desc(g).name, err);
				continue;
			}
			u64 r0 = runs;
			if (!run_one(&w, 1, "sweep"))
				nfail++;
			else if (runs != r0)
				runok[g] = 1;
		}
	}
	printf("  sweep : %u words , %u failed\n", nk, nfail);
	if (show)
		for (u32 k = 0; k < OC_N; k++)
			if (oc_n[k])
				printf("  %-16s %5llu words : %.2f host insns over a nop's region , %3.0f%% evcall , %3.0f%% interp\n", oc_name[k], (unsigned long long)oc_n[k], (double)oc_w[k] / oc_n[k], 100.0 * oc_ev[k] / oc_n[k], 100.0 * oc_in[k] / oc_n[k]);
	CHECK(nfail == 0);
}

#if SELT_RUN
//---- sequences (A32 hosts) ----
//straight line runs of the ops that ran alone (no branches , no block enders) , the register operands from r3 .. r8 so
//values chain : carries , flags , cr fields and the peephole across insns
static u32 seq_word(u32 g)
{
	u32 w = fz_word(g);
	if (!w)
		return 0;
	const gisa::op_desc& d = gisa::desc(g);
	for (u32 i = 0; i < d.nopr; i++)
	{
		u32 k = d.opr[i].kind;
		if (k != gisa::K_rD && k != gisa::K_rS && k != gisa::K_rA && k != gisa::K_rA0 && k != gisa::K_rB)
			continue;
		u32 lo = d.opr[i].lo;
		w = (w & ~(31u << lo)) | ((3 + fz_rnd() % 6) << lo);
	}
	return gisa::decode(w) == g ? w : 0;
}
static void t_seq()
{
	static u16 ops[gisa::GOP_COUNT];
	u32 nops = 0;
	for (u32 g = 0; g < gisa::GOP_COUNT; g++)
	{
		const gisa::op_desc& d = gisa::desc(g);
		if (runok[g] && !(d.flags & (gisa::F_BRANCH | gisa::F_ENDBLK)) && g != gisa::GOP_mtspr)
			ops[nops++] = (u16)g;
	}
	if (show)
	{
		printf("  ops that didn't run (evcall , interp) :");
		for (u32 g = 0; g < gisa::GOP_COUNT; g++)
			if (fz_safe(g) && !runok[g])
				printf(" %s", gisa::desc(g).name);
		printf("\n");
	}
	if (!nops)
		return;
	u32 bad = 0, n0 = (u32)runs;
	for (u32 it = 0; it < 4000; it++)
	{
		u32 w[12], n = 0, len = 2 + it % 10;
		while (n < len)
		{
			u32 v = seq_word(ops[fz_rnd() % nops]);
			if (v)
				w[n++] = v;
		}
		fz_state();
		if (!run_one(w, n, "seq") && bad++ > 8)
			break;
	}
	printf("  seq : %u ops , %u runs , %u mismatches\n", nops, (u32)runs - n0, bad);
	CHECK(bad == 0);
}
//the golden snippets that run straight through (no memory , the branch last) from random states
static void t_grun()
{
	static const char* const names[] = { "carry", "rlw", "shift", "mul", "cmp", "cr", "rc", "logic", "peep" };
	u32 bad = 0, n0 = (u32)runs;
	for (u32 i = 0; i < NGS; i++)
		for (u32 k = 0; k < sizeof(names) / sizeof(names[0]); k++)
			if (strcmp(gsnips[i].name, names[k]) == 0)
				for (u32 it = 0; it < 256; it++)
				{
					fz_state();
					if (!run_one(gsnips[i].w, gsnips[i].n, gsnips[i].name))
						bad++;
				}
	printf("  golden runs : %u , %u mismatches\n", (u32)runs - n0, bad);
	CHECK(bad == 0);
	CHECK(runs - n0 == 256 * 9);
}
#endif

//---- the translated fuzz (jit_fuzz.h , c.jit) ----
//on the A32 host w/ a runtime (rt module : NGC_JIT_A32_RT) the differential fuzz runs the translated code ; else
//skipped . edge values in the registers : 6 bit shift counts , carries , the overflow / sign cases , aliasing
static void tw_edge(u32 gop, u32* w, u32 it)
{
	static const u32 edge[] = { 0, 1, 2, 31, 32, 33, 63, 64, 0x7FFFFFFF, 0x80000000, 0x80000001, 0xFFFFFFFF, 0xFFFFFFFE, 0xFFFF, 0x8000, 0xFF, 0x80 };
	gc_context* c = gc_ctx();
	const gisa::op_desc& d = gisa::desc(gop);
	bool mem = (d.flags & (gisa::F_LOAD | gisa::F_STORE | gisa::F_CACHE)) || d.mem;
	u32 n = mem ? 0 : fz_rnd() % 6;
	for (u32 i = 0; i < n; i++)
		c->gpr[fz_rnd() % 27] = edge[fz_rnd() % (sizeof(edge) / 4)];
	if (!mem && (fz_rnd() & 3) == 0)
	{
		u32 x = *w, k = (x >> 21) & 31;
		if (fz_rnd() & 1)
			x = (x & ~(31u << 16)) | (k << 16);
		else
			x = (x & ~(31u << 11)) | (k << 11);
		if (gisa::decode(x) == gop)
			*w = x;
	}
	if (fz_rnd() & 1)
		c->xer.ca = fz_rnd() & 1;
	if ((fz_rnd() & 7) == 0)
		c->xer.so = 1;
}
static void t_fuzz()
{
	if (jit_host().hd != &kA32)
	{
		printf("  not the A32 host , the jit fuzz is skipped\n");
		return;
	}
	bool mine = !rt_ready();
	if (mine && !rt_init())
	{
		printf("  no runtime here , the jit fuzz is skipped\n");
		return;
	}
	fz_cfg c;
	fz_default(c);
	c.nprof = 1;
	c.prof[0] = &kIrint;
	c.jit = true;
	c.verbose = 0;
	c.tweak = tw_edge;
	c.iters = 60;
	u64 r0 = fz_jit_runs, s0 = fz_jit_skips;
	u32 bad = fz_ops(fz_safe, c);
	CHECK(bad == 0);
	using namespace gisa;
	static const u32 ops[] = { GOP_addi, GOP_addis, GOP_mulli, GOP_addic, GOP_addic_dot, GOP_subfic, GOP_ori, GOP_xoris, GOP_andi_dot, GOP_cmp, GOP_cmpi, GOP_cmpl, GOP_cmpli, GOP_addx, GOP_subfx, GOP_addcx, GOP_subfcx, GOP_addex, GOP_addzex, GOP_addmex, GOP_subfex, GOP_subfzex, GOP_subfmex, GOP_negx, GOP_mullwx, GOP_mulhwx, GOP_mulhwux, GOP_divwx, GOP_divwux, GOP_andx, GOP_orx, GOP_xorx, GOP_andcx, GOP_orcx, GOP_nandx, GOP_norx, GOP_eqvx, GOP_slwx, GOP_srwx, GOP_srawx, GOP_srawix, GOP_cntlzwx, GOP_extsbx, GOP_extshx, GOP_rlwinmx, GOP_rlwnmx, GOP_rlwimix, GOP_crand, GOP_cror, GOP_crxor, GOP_crnand, GOP_crnor, GOP_creqv, GOP_crandc, GOP_crorc, GOP_mcrf, GOP_mfcr, GOP_mtcrf, GOP_mcrxr, GOP_lwz, GOP_stw, GOP_lbzu, GOP_sth, GOP_lha, GOP_stbu };
	c.iters = 120;
	for (u32 len = 2; len <= 32; len *= 2)
		bad += fz_seq(ops, sizeof(ops) / 4, len, c);
	CHECK(bad == 0);
	static const u32 ch[] = { GOP_addcx, GOP_addex, GOP_addzex, GOP_addmex, GOP_subfcx, GOP_subfex, GOP_subfzex, GOP_subfmex, GOP_addic, GOP_subfic, GOP_srawix, GOP_srawx, GOP_cmpl, GOP_cmp };
	CHECK(fz_seq(ch, sizeof(ch) / 4, 16, c) == 0);
	u64 nr = fz_jit_runs - r0, ns = fz_jit_skips - s0;
	printf("  fuzz : %llu jit runs , %llu skipped\n", (unsigned long long)nr, (unsigned long long)ns);
	printf("  a32 : %llu M nodes selected , %llu evcalls , %llu fused , %llu blocks , %llu insns\n", (unsigned long long)a32_st.sel_nodes, (unsigned long long)a32_st.evcalls, (unsigned long long)a32_st.peep, (unsigned long long)a32_st.blocks, (unsigned long long)a32_st.insns);
	//every region compiles (a validator / select refusal is a failure , not lost coverage)
	CHECK(nr > 0 && ns == 0);
	if (mine)
		rt_term();
}

static int t_sel()
{
	fails = 0;
	jit_init();
	prof_init();
	const char* e = getenv("NGC_A32_SEL_SHOW");
	show = e && *e && *e != '0';
	e = getenv("NGC_A32_SEL_TRACE");
	trace = e && *e && *e != '0';
	t_rows();
	t_legal();
	ctrack_seed = false;
	t_golden();
	t_sweep();
#if SELT_RUN
	t_seq();
	t_grun();
#endif
	ctrack_seed = true;
	t_fuzz();
#if SELT_RUN
	printf("  runs %llu , skipped %llu\n", (unsigned long long)runs, (unsigned long long)rskips);
#endif
	return fails;
}
UNIT_TEST(jit_a32_sel, t_sel);
