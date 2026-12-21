//dynarec tree prep (P0) : events at guest block boundaries , cr pack/unpack , hot sprs , mode tag ,
//code invalidation hooks (icbi , hid0[icfi] , gmem_dirty)
#include "unit.h"
#include "gc/gc.h"
#include "gc/cpu_if.h"
#include "gc/sched.h"
#include "gc/gekko/cpu_ops_common.h"
#include "gc/gekko/mtag.h"

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d : %s\n",__FILE__,__LINE__,#c); } } while(0)

#define I_ADDI_R3_1 0x38630001
#define I_ADDI_R3_100 0x38630064
#define I_B_SELF 0x48000000

//---- block boundary event rule ----
static u32 ev_pc, ev_r3, ev_n;
static u64 ev_cyc;
static void ev_cb(u32 param, u32 late)
{
	ev_pc = pc;
	ev_r3 = gpr[3];
	ev_cyc = sched_now();
	ev_n++;
}
//code at 0x80003100 (and 0x700) , one event at cycle 'at' , runs to 'b .'
static void run_prog(const u32* code, u32 n, const u32* vec, u32 nv, u64 at, bool exact)
{
	gc_reset(0x80003100);
	for (u32 i = 0; i < n; i++)
		g_w32(0x3100 + i * 4, code[i]);
	for (u32 i = 0; i < nv; i++)
		g_w32(0x700 + i * 4, vec[i]);
	gpr[3] = 0;
	ev_pc = ev_r3 = ev_n = 0;
	ev_cyc = 0;
	sched_add(sched_now() + at, ev_cb, 0);
	gc_set_exact_events(exact);
	gc_set_test_mode(true, 100000);
	cpu->run();
	gc_set_test_mode(false, 0);
	gc_set_halt_on_invalid(false);
	gc_set_exact_events(false);
}

static void t_blocks()
{
	static u32 code[128];
	//100 adds : the first block is GISA_BLK_CAP of them , the event (due at 10) waits for its end
	for (u32 i = 0; i < 100; i++)
		code[i] = I_ADDI_R3_1;
	code[100] = I_B_SELF;
	run_prog(code, 101, 0, 0, 10, false);
	CHECK(ev_n == 1 && ev_pc == 0x80003100 + GISA_BLK_CAP * 4 && ev_r3 == GISA_BLK_CAP && ev_cyc == GISA_BLK_CAP);
	CHECK(gpr[3] == 100);
	//--cpu-exact-events : right after the 10th
	run_prog(code, 101, 0, 0, 10, true);
	CHECK(ev_n == 1 && ev_pc == 0x80003100 + 10 * 4 && ev_r3 == 10 && ev_cyc == 10);

	//a branch ends the block , taken or not
	for (u32 i = 0; i < 5; i++)
		code[i] = I_ADDI_R3_1;
	code[5] = 0x48000004;//b +4
	for (u32 i = 6; i < 60; i++)
		code[i] = I_ADDI_R3_1;
	code[60] = I_B_SELF;
	run_prog(code, 61, 0, 0, 3, false);
	CHECK(ev_n == 1 && ev_pc == 0x80003118 && ev_r3 == 5 && ev_cyc == 6);
	code[5] = 0x41820008;//beq +8 , cr0.eq is 0 , not taken
	run_prog(code, 61, 0, 0, 3, false);
	CHECK(ev_n == 1 && ev_pc == 0x80003118 && ev_r3 == 5 && ev_cyc == 6);
	//mtlr doesn't end one , mtspr gqr does
	code[5] = 0x7c6803a6;
	run_prog(code, 61, 0, 0, 3, false);
	CHECK(ev_n == 1 && ev_pc == 0x800031F0 && ev_cyc == 60);
	code[5] = 0x7c72e3a6;
	run_prog(code, 61, 0, 0, 3, false);
	CHECK(ev_n == 1 && ev_pc == 0x80003118 && ev_cyc == 6);

	//an exception ends it : tw 31 traps to 0x700
	static const u32 vec[] = { I_ADDI_R3_100, I_ADDI_R3_100, I_B_SELF };
	code[0] = I_ADDI_R3_1;
	code[1] = I_ADDI_R3_1;
	code[2] = 0x7fe00008;
	code[3] = I_B_SELF;
	run_prog(code, 4, vec, 3, 1, false);
	CHECK(ev_n == 1 && ev_pc == 0x700 && ev_r3 == 2 && ev_cyc == 3);
	CHECK(gpr[3] == 202 && SRR0 == 0x80003108);
	gc_reset(0x80003100);
}

//---- cr pack/unpack ----
static u32 rng_s = 0x63727063;
static u32 rng()
{
	u32 x = rng_s;
	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	return rng_s = x;
}
static void t_cr()
{
	for (u32 v = 0; v < 16; v++)
	{
		CHECK(cr_pack(cr_unpack(v)) == v);
		cr_set_field(3, v | 0xF0);
		CHECK(cr[3].bit0 == ((v >> 3) & 1) && cr[3].bit1 == ((v >> 2) & 1) && cr[3].bit2 == ((v >> 1) & 1) && cr[3].bit3 == (v & 1));
		CHECK(cr_get_field(3) == v);
	}
	u32 bad = 0;
	for (u32 k = 0; k < 10000; k++)
	{
		u32 v = rng();
		set_cr(v);
		for (u32 i = 0; i < 32; i++)
			bad += cr_bit(i) != ((v >> (31 - i)) & 1);
		bad += get_cr() != v;
	}
	CHECK(bad == 0);
	set_cr(0);
}

//---- hot sprs ----
static void t_spr()
{
	gc_context* c = gc_ctx();
	CHECK(spr_ref(SPR_LR) == &c->spr_lr && spr_ref(SPR_CTR) == &c->spr_ctr);
	CHECK(spr_ref(SPR_GQR0 + 5) == &c->spr_gqr[5] && spr_ref(SPR_HID2) == &c->spr_hid2);
	CHECK(spr_ref(SPR_SPRG0) == &spr[SPR_SPRG0]);
	//mtspr/mfspr go through it
	gpr[3] = 0x12345678;
	cpu_op_table[gisa::GOP_mtspr](0x7c6803a6);//mtlr r3
	CHECK(lr == 0x12345678 && c->spr_lr == 0x12345678);
	cpu_op_table[gisa::GOP_mfspr](0x7c8802a6);//mflr r4
	CHECK(gpr[4] == 0x12345678);
	lr = 0x80000100;
#if !HOST_BIG_ENDIAN
	CHECK(CTX_OFS(spr_gqr) + 28 < 4096 && CTX_OFS(spr_wpar) < 4096 && CTX_OFS(snext) < 4096);
#endif
}

//---- mode tag ----
static void t_mtag()
{
	gc_context* c = gc_ctx();
	msr = MSR_FP | MSR_IR | MSR_DR;
	HID2 = HID2_PSE | HID2_LSQE;
	for (u32 i = 0; i < 8; i++)
		GQR(i) = 0;
	fpscr_write(0);
	mtag_reset();
	u32 t = c->mtag;
	CHECK(t == (MT_FP | MT_IR | MT_DR | MT_PSE | MT_LSQE | MT_FPX0 | (1 << MT_QID_SHIFT)));
	msr_write(MSR_IR | MSR_DR);
	CHECK(!(c->mtag & MT_FP));
	msr_write(MSR_FP | MSR_IR | MSR_DR | MSR_PR);
	CHECK((c->mtag & (MT_FP | MT_PR)) == (MT_FP | MT_PR));
	msr = MSR_FP | MSR_IR | MSR_DR;
	fpscr_write(FPSCR_ZE);
	CHECK(!(c->mtag & MT_FPX0));
	fpscr_write(FPSCR_NI);
	CHECK(!(c->mtag & MT_FPX0));
	//---- fp ----
	fpscr_write(1);//rn = toward zero
	CHECK(!(c->mtag & MT_FPX0));
	fpscr_write(0);
	CHECK(c->mtag & MT_FPX0);
	//gqr sets are interned
	gpr[3] = 0x00040004;
	cpu_op_table[gisa::GOP_mtspr](0x7c72e3a6);//mtspr gqr2 , r3
	CHECK((c->mtag >> MT_QID_SHIFT) == 2 && mtag_qid_gqrs(2) && mtag_qid_gqrs(2)[2] == 0x00040004);
	gpr[3] = 0;
	cpu_op_table[gisa::GOP_mtspr](0x7c72e3a6);
	CHECK((c->mtag >> MT_QID_SHIFT) == 1);
	gpr[3] = HID2_PSE | HID2_LCE;
	cpu_op_table[gisa::GOP_mtspr](0x7c78e3a6);//mtspr hid2 , r3
	CHECK((c->mtag & (MT_PSE | MT_LSQE | MT_LCE)) == (MT_PSE | MT_LCE));
	//an exception clears msr[fp] , sets exc_taken
	c->exc_taken = 0;
	raise_exception(EXC_PROGRAM, pc, SRR1_PROG_TRAP);
	CHECK(c->exc_taken == 1 && !(c->mtag & MT_FP));
	CHECK(mtag_qid_gqrs(0) == 0 && mtag_qid_gqrs(200) == 0);
	gc_reset(0x80003100);
}

//---- invalidation ----
static u32 inv_pa, inv_len, inv_n, flush_n;
static void f_inval(u32 pa, u32 len)
{
	inv_pa = pa;
	inv_len = len;
	inv_n++;
}
static void f_flush()
{
	flush_n++;
}
static void t_inval()
{
	cpu_if fake = *cpu;
	fake.inval = f_inval;
	fake.flush = f_flush;
	cpu_if* old = cpu;
	cpu = &fake;
	inv_n = flush_n = 0;
	msr = MSR_IR | MSR_DR;
	//icbi 0,r3 : the line's pa
	gpr[3] = 0x80001234;
	cpu_op_table[gisa::GOP_icbi](0x7c001fac);
	CHECK(inv_n == 1 && inv_pa == 0x1220 && inv_len == 32);
	gpr[3] = 0xE0000000;//not ram
	cpu_op_table[gisa::GOP_icbi](0x7c001fac);
	CHECK(inv_n == 1);
	//hid0 w/ icfi flushes , w/o it doesn't
	gpr[3] = HID0_ICE;
	cpu_op_table[gisa::GOP_mtspr](0x7c70fba6);
	CHECK(flush_n == 0 && HID0 == HID0_ICE);
	gpr[3] = HID0_ICE | HID0_ICFI;
	cpu_op_table[gisa::GOP_mtspr](0x7c70fba6);
	CHECK(flush_n == 1);
	cpu = old;

	//dma into a code page
	u8 buf[16] = { 0 };
	CHECK(!gmem_dirty_pending());
	gmem_code_mark(0x10000, 0x1000);
	g_fill(0x20000, 0, 32);
	CHECK(!gmem_dirty_pending());
	g_copy_in(0x10800, buf, 16);
	CHECK(gmem_dirty_pending());
	inv_n = 0;
	CHECK(gmem_dirty_drain(f_inval) == 1 && inv_n == 1 && inv_pa == 0x10000 && inv_len == 0x1000);
	CHECK(!gmem_dirty_pending() && gmem_dirty_drain(f_inval) == 0);
	//a range over two code pages , clipped at the end of ram
	gmem_code_mark(RAM_SIZE - 0x1000, 0x10000);
	g_fill(0x10ff0, 0, 0x20);
	g_fill(RAM_SIZE - 0x20, 0, 0x20);
	inv_n = 0;
	CHECK(gmem_dirty_drain(f_inval) == 2 && inv_n == 2 && inv_pa == RAM_SIZE - 0x1000);
	//a gather pipe burst into a code page (the fifo is ram written w/o a cpu store to it)
	gmem_code_mark(0x400000, 0x1000);
	WriteMem32(0xCC00300C, 0x00400000);
	WriteMem32(0xCC003010, 0x00400020);
	WriteMem32(0xCC003014, 0x00400000);
	for (u32 i = 0; i < 8; i++)
		WriteMem32(0xCC008000, i);
	inv_n = 0;
	CHECK(g_r32(0x400004) == 1 && gmem_dirty_drain(f_inval) == 1 && inv_n == 1 && inv_pa == 0x400000);
	gmem_code_clear();
	g_copy_in(0x10800, buf, 16);
	CHECK(!gmem_dirty_pending());
	gc_reset(0x80003100);
}

//the handler table ends the block (ileft = 1) for exactly the ops gisa::ends_block names , random words of every op
static void t_endb_table()
{
	static const u32 sprs[] = { 1, 8, 9, 22, 26, 27, 272, 284, 285, 912, 915, 919, 920, 921, 1008 };
	u32 bad = 0, ends = 0, runs = 0;
	for (u32 id = 0; id < gisa::GOP_COUNT; id++)
	{
		const gisa::op_desc& o = gisa::desc(id);
		for (u32 k = 0; k < 32; k++)
		{
			u32 w = (rng() & ~o.mask) | o.key;
			if (id == gisa::GOP_mtspr || id == gisa::GOP_mfspr)
			{
				u32 n = sprs[rng() % 15];
				w = (w & ~(0x3FFu << 11)) | ((n & 0x1F) << 16) | ((n >> 5) << 11);
			}
			if (gisa::decode(w) != id)
				continue;
			msr = MSR_FP | MSR_IR | MSR_DR | MSR_RI | MSR_ME;
			HID2 = HID2_PSE | HID2_LSQE | HID2_WPE;
			fpscr_write(0);
			mtag_update();
			for (u32 i = 0; i < 32; i++)
				gpr[i] = 0x80100000 + (rng() & 0x3FFC);
			pc = 0x80003100;
			npc = 0x80003104;
			gc_ctx()->exc_taken = 0;
			gc_ctx()->ileft = 2;
			cpu_op_table[id](w);
			if (gc_ctx()->exc_taken)
				continue;
			runs++;
			bool e = gisa::ends_block(id, w);
			ends += e;
			bad += (gc_ctx()->ileft == 1) != e;
		}
	}
	printf("endb table : %u runs , %u block ends , %u mismatches\n", runs, ends, bad);
	CHECK(bad == 0 && ends > 100 && runs > 4000);
	gc_reset(0x80003100);
}

static int jit_prep_tests()
{
	fails = 0;
	t_cr();
	t_spr();
	t_mtag();
	t_inval();
	t_blocks();
	t_endb_table();
	return fails;
}
UNIT_TEST(jit_prep, jit_prep_tests);
