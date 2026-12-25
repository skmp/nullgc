//the A32 memory pass (src/gc/jit/a32_opt_mem.cpp) : gather pipe runs , host pointers , alignment checks once .
//every host : what the pass makes of guest blocks (validated after every pass) . A32 w/ the window : every run length and
//size at every fill , random loops of pipe writes w/ ram , mmio and unknown bases in between , --cpu jit w/ relaxed gx
//sync vs the interpreter : registers , ram , the fifo's bytes , the pipe's rest , the pointers a program reads back
#include "unit.h"
#include "gc/gc.h"
#include "gc/gc_config.h"
#include "gc/cpu_if.h"
#include "gc/gc_context.h"
#include "gc/mem/gmem.h"
#include "gc/mem/gpipe.h"
#include "gc/mem/mem.h"
#include "gc/pi/pi.h"
#include "gc/jit/jit.h"
#include "gc/jit/jit_hint.h"
#include "gc/jit/a32.h"
#include "gc/jit/rt.h"
#include "gc/jit/cpu_jit.h"
#include "gc/jit/region.h"

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d : %s\n",__FILE__,__LINE__,#c); } } while(0)

static u32 e_d(u32 p, u32 dd, u32 a, s32 imm)
{
	return (p << 26) | (dd << 21) | (a << 16) | ((u32)imm & 0xFFFF);
}
#define ADDI(dd, a, i) e_d(14, dd, a, i)
#define LWZ(dd, a, i) e_d(32, dd, a, i)
#define LWZU(dd, a, i) e_d(33, dd, a, i)
#define LBZ(dd, a, i) e_d(34, dd, a, i)
#define LHZ(dd, a, i) e_d(40, dd, a, i)
#define LHA(dd, a, i) e_d(42, dd, a, i)
#define STW(s, a, i) e_d(36, s, a, i)
#define STB(s, a, i) e_d(38, s, a, i)
#define STH(s, a, i) e_d(44, s, a, i)
#define LFS(fr, a, i) e_d(48, fr, a, i)
#define STFS(fr, a, i) e_d(52, fr, a, i)
#define STFD(fr, a, i) e_d(54, fr, a, i)
#define BDNZ(disp) ((16u << 26) | (16u << 21) | ((u32)(disp) & 0xFFFC))
#define MTCTR(s) (0x7C0903A6u | ((s) << 21))
#define XOR(a, s, b) (0x7C000278u | ((s) << 21) | ((a) << 16) | ((b) << 11))
#define ADD(d, a, b) (0x7C000214u | ((d) << 21) | ((a) << 16) | ((b) << 11))
#define MTMSR(s) (0x7C000124u | ((s) << 21))
#define I_B_SELF 0x48000000u
#define P0 0x80003100u
#define DATA 0x80010000u
#define TAB 0x80012000u
#define FIFO 0x00400000u
#define FIFO_SZ 0x400u
#define GP 0xCC008000u

static u32 pa(u32 ea)
{
	return ea & 0x01FFFFFF;
}

//---- every host : the rows ----
static u32 count_ops(const nfn& f, u32 op)
{
	u32 n = 0;
	for (u32 i = 0; i < f.nseq; i++)
		n += f.n[f.seq[i]].op == op;
	return n;
}
static nfn* low(const u32* w, u32 n, u32 gp)
{
	for (u32 i = 0; i < n; i++)
	{
		g_w32(pa(P0) + 4 * i, w[i]);
		if (gp >> i & 1)
		{
			hint_bump(P0 + 4 * i, HINT_GP);
			hint_bump(P0 + 4 * i, HINT_SLOWMEM);
		}
	}
	nfn* f = 0;
	char err[256];
	gc_ctx()->msr |= 0x2000;
	if (!jit_lower(kJitA32, P0, 0, &f, err, sizeof(err)))
	{
		printf("  %s\n", err);
		return 0;
	}
	return f;
}
static void t_rows()
{
	u8 fm0 = rt_fm_on, hp0 = a32_mem_hp;
	bool rx = gc_cfg.gx_relaxed, vd = jit_debug.validate;
	gc_reset(P0);//the tests before leave their msr / hid2
	rt_fm_on = 1;
	jit_debug.validate = true;
	gc_cfg.gx_relaxed = true;
	a32_mem_hp = 1;
	//3 writes , a load and an unrelated store between them
	static const u32 a[] = { STW(3, 4, 0), LWZ(7, 5, 0), STB(6, 4, 0), STW(7, 8, 0), STH(7, 4, 0), I_B_SELF };
	hint_clear();
	nfn* f = low(a, 6, 0x15);
	CHECK(f != 0);
	if (f)
	{
		CHECK(count_ops(*f, OP_a32_gptst) == 1 && count_ops(*f, OP_a32_gpopen) == 1 && count_ops(*f, OP_a32_gpclose) == 1);
		CHECK(count_ops(*f, OP_a32_gpp32) == 1 && count_ops(*f, OP_a32_gpp16) == 1 && count_ops(*f, OP_a32_gpp8) == 1);
		CHECK(count_ops(*f, OP_a32_fld32) == 1 && count_ops(*f, OP_a32_fst32) == 1 && count_ops(*f, OP_a32_hptr) == 0);
	}
	//strict : a write at a time
	gc_cfg.gx_relaxed = false;
	hint_clear();
	f = low(a, 6, 0x15);
	CHECK(f && count_ops(*f, OP_a32_gptst) == 0 && count_ops(*f, OP_a32_gst32) == 1);
	gc_cfg.gx_relaxed = true;
	//20 words : past GP_RUN_MAX , two runs
	u32 b[21];
	for (u32 i = 0; i < 20; i++)
		b[i] = STW(3, 4, 0);
	b[20] = I_B_SELF;
	hint_clear();
	f = low(b, 21, 0xFFFFF);
	CHECK(f && count_ops(*f, OP_a32_gptst) == 2 && count_ops(*f, OP_a32_gpp32) == 20);
	//a struct : one pointer , the lowest ea's , the halfword out of ldrh's reach on its own
	static const u32 c[] = { LWZ(6, 5, 8), LBZ(7, 5, 3), LHZ(8, 5, 4), STW(6, 5, 0x700), LHZ(9, 5, 0x704), I_B_SELF };
	hint_clear();
	f = low(c, 6, 0);
	CHECK(f && count_ops(*f, OP_a32_hptr) == 1 && count_ops(*f, OP_a32_hld32) == 1 && count_ops(*f, OP_a32_hld8) == 1 && count_ops(*f, OP_a32_hld16) == 1 && count_ops(*f, OP_a32_hst32) == 1 && count_ops(*f, OP_a32_fld16) == 1);
	//globals : a pointer for all of them
	static const u32 g[] = { 0x3CA08016, STW(6, 5, 0x700), STFS(1, 5, 0x704), LWZ(7, 5, 0x710), STFS(2, 5, 0x708), I_B_SELF };
	hint_clear();
	f = low(g, 6, 0);
	CHECK(f && count_ops(*f, OP_a32_hptr) == 1 && count_ops(*f, OP_a32_hst32) == 3 && count_ops(*f, OP_a32_hld32) == 1);
	a32_mem_hp = 0;
	hint_clear();
	f = low(c, 6, 0);
	CHECK(f && count_ops(*f, OP_a32_hptr) == 0);
	a32_mem_hp = 1;
	//floats : one alignment check for the pipe's base , one for the struct's
	static const u32 e[] = { LFS(1, 5, 0), LFS(2, 5, 4), LFS(3, 5, 8), STFS(1, 4, 0), STFS(2, 4, 0), STFS(3, 4, 0), I_B_SELF };
	hint_clear();
	f = low(e, 7, 0x38);
	CHECK(f && count_ops(*f, OP_a32_al4) + count_ops(*f, OP_a32_al4g) <= 2 && count_ops(*f, OP_a32_gptst) == 1);
	//singles that only go to the pipe : ldr , str . the last one is f1's value after the block , it stays an f32
	static const u32 h[] = { LFS(1, 5, 0), STFS(1, 4, 0), LFS(1, 5, 4), STFS(1, 4, 0), LFS(1, 5, 8), STFS(1, 4, 0), I_B_SELF };
	const bool ff = jit_fp_fast;
	jit_fp_fast = true;
	hint_clear();
	u64 c0 = a32_mst.copies;
	f = low(h, 7, 0x2A);
	CHECK(f && a32_mst.copies == c0 + 2 && count_ops(*f, OP_a32_fsbits) + count_ops(*f, OP_a32_gppf32) == 1 && count_ops(*f, OP_a32_hld32) == 3 && count_ops(*f, OP_a32_gpp32) + count_ops(*f, OP_a32_gppf32) == 3);
	jit_fp_fast = ff;
	hint_clear();
	rt_fm_on = fm0;
	a32_mem_hp = hp0;
	gc_cfg.gx_relaxed = rx;
	jit_debug.validate = vd;
}

#if NGC_JIT_HOST && NGC_JIT_A32
//---- A32 : guest loops , the jit vs the interpreter ----
struct runst
{
	u32 gpr[32];
	u64 fpr[32];
	u32 pc, fill, bursts, wptr, exc;
	u8 rest[GP_BURST];
	u8 data[0x1000];
	u8 fifo[FIFO_SZ];
};
static void prog(cpu_if* core, const u32* w, u32 n, const u32* tab, u32 nt, u32 fill, runst& s)
{
	cpu_if* old = cpu;
	cpu = core;
	gc_reset(P0);
	for (u32 i = 0; i < n; i++)
		g_w32(pa(P0) + 4 * i, w[i]);
	for (u32 i = 0; i < 0x1000; i += 4)
		g_w32(pa(DATA) + i, 0x3E000000u + (i * 0x01234567u & 0x03FFFFFF));
	for (u32 i = 0; i < nt; i++)
		g_w32(pa(TAB) + 4 * i, tab[i]);
	for (u32 i = 0; i < FIFO_SZ; i += 4)
		g_w32(FIFO + i, 0);
	WriteMem32(0xCC00300C, FIFO);
	WriteMem32(0xCC003010, FIFO + FIFO_SZ - 32);
	WriteMem32(0xCC003014, FIFO);
	for (u32 i = 0; i < fill; i++)
		WriteMem8(GP, 0xA0 + i);
	gc_context* c = gc_ctx();
	for (u32 i = 0; i < 32; i++)
		c->gpr[i] = 0x10203040u * i + 0x55;
	c->gpr[4] = GP;
	c->gpr[5] = DATA + 0x800;
	c->gpr[3] = DATA + 0x100;
	c->gpr[29] = TAB - 4;
	c->gpr[31] = 0x2000;
	gc_set_test_mode(true, 100000);
	cpu->run();
	gc_set_test_mode(false, 0);
	gp_settle();
	memset(&s, 0, sizeof(s));
	memcpy(s.gpr, c->gpr, sizeof(s.gpr));
	for (u32 i = 0; i < 8; i++)
		memcpy(&s.fpr[i], &c->fpr[i].ps0, 8);
	s.pc = c->pc;
	s.fill = c->gp_fill;
	s.bursts = c->gp_bursts;
	s.wptr = c->pi.fifo_wptr;
	if (s.fill < GP_BURST)
		memcpy(s.rest, gp_ptr(c, 0, s.fill), s.fill);
	g_copy_out(s.data, pa(DATA), sizeof(s.data));
	g_copy_out(s.fifo, FIFO, sizeof(s.fifo));
	//(past the wptr : what isn't a full burst yet can be there already , gpipe.h)
	u32 at = (s.wptr & PI_FIFO_ADDR) - FIFO;
	for (u32 i = at; i < at + GP_BURST && i < FIFO_SZ; i++)
		s.fifo[i] = 0;
	cpu = old;
	gc_reset(P0);
}
static bool cmp(const char* what, u32 k, const u32* w, u32 n, const u32* tab, u32 nt, u32 fill)
{
	static runst a, b;
	prog(GetInterpreter(), w, n, tab, nt, fill, a);
	prog(GetJit(), w, n, tab, nt, fill, b);
	if (!memcmp(&a, &b, sizeof(a)))
		return true;
	printf("  %s %u : jit differs (fill %u %u , bursts %u %u , wptr %08X %08X , pc %08X %08X)\n", what, k, a.fill, b.fill, a.bursts, b.bursts, a.wptr, b.wptr, a.pc, b.pc);
	for (u32 i = 0; i < 32; i++)
		if (a.gpr[i] != b.gpr[i])
			printf("    r%u %08X %08X\n", i, a.gpr[i], b.gpr[i]);
	for (u32 i = 0; i < FIFO_SZ; i++)
		if (a.fifo[i] != b.fifo[i])
		{
			printf("    fifo + %X : %02X %02X\n", i, a.fifo[i], b.fifo[i]);
			break;
		}
	for (u32 i = 0; i < n; i++)
		printf("%s%08X", i & 7 ? " " : "\n    ", w[i]);
	printf("\n");
	return false;
}
static u32 rs;
static u32 rnd(u32 n)
{
	rs = rs * 1664525 + 1013904223;
	return (rs >> 8) % n;
}
//n bytes of size sz a pass , 40 passes (faults , hints , then the batched code) , every fill
static void t_sizes()
{
	u32 bad = 0;
	for (u32 sz = 1; sz <= 8; sz *= 2)
		for (u32 n = 1; n <= 20; n++)
		{
			u32 w[32], k = 0;
			w[k++] = MTMSR(31);
			w[k++] = ADDI(6, 0, 40);
			w[k++] = MTCTR(6);
			w[k++] = LFS(1, 5, 0);
			for (u32 i = 0; i < n; i++)
			{
				u32 r = 7 + i % 20;
				if (sz == 8)
					w[k++] = STFD(1, 4, 0);
				else
					w[k++] = e_d(sz == 1 ? 38 : sz == 2 ? 44
					                                    : 36,
					             r, 4, 0);
			}
			w[k++] = ADDI(7, 7, 0x111);
			w[k] = BDNZ(-4 * (s32)(k - 4));
			k++;
			w[k++] = I_B_SELF;
			bad += !cmp("size", sz * 100 + n, w, k, 0, 0, rnd(32));
		}
	CHECK(bad == 0);
}
static void t_random(u32 seeds)
{
	u32 bad = 0;
	u64 r0 = a32_mst.runs, h0 = a32_mst.hacc;
	for (u32 s = 0; s < seeds && bad < 3; s++)
	{
		rs = s * 0x9E3779B1u + 7;
		static const u32 lb[] = { DATA + 0x200, DATA + 0x300, 0xCC003000, DATA + 0x204, 0x00010220 };
		static const u32 sb[] = { DATA + 0x400, GP - 0x14, DATA + 0x410, 0xC0010420, GP - 0x14 };
		u32 tab[3 * 64];
		u32 miss = rnd(4) == 0, quiet = rnd(3);
		for (u32 i = 0; i < 64; i++)
		{
			tab[3 * i] = miss && rnd(8) == 0 ? DATA + 0x500 : GP;
			//the bases change after a while : the first fault is in the middle of a batched run
			tab[3 * i + 1] = i < 12 || quiet ? DATA + 0x200 : lb[rnd(5)];
			tab[3 * i + 2] = i < 12 || quiet ? DATA + 0x400 : sb[rnd(5)];
		}
		u32 w[160], k = 0;
		w[k++] = MTMSR(31);
		w[k++] = ADDI(6, 0, 60);
		w[k++] = MTCTR(6);
		u32 top = k;
		w[k++] = LWZU(4, 29, 4);
		w[k++] = LWZU(27, 29, 4);
		w[k++] = LWZU(28, 29, 4);
		u32 len = 4 + rnd(44);
		for (u32 i = 0; i < len; i++)
		{
			u32 v = 7 + rnd(16), d = 7 + rnd(16), o = rnd(64) * 4;
			switch (rnd(16))
			{
			case 0:
			case 1:
			case 2:
				w[k++] = STW(v, 4, 0);
				break;
			case 3:
				w[k++] = STH(v, 4, rnd(2) * 2);
				break;
			case 4:
				w[k++] = STB(v, 4, 0);
				break;
			case 5:
			case 6:
				w[k++] = STFS(rnd(8), 4, rnd(4) ? 0 : 4);
				break;
			case 7:
				w[k++] = STFD(rnd(8), 4, 0);
				break;
			case 8:
				w[k++] = rnd(2) ? LFS(rnd(8), 5, (s32)o) : LFS(rnd(8), 3, (s32)o);
				//(copied , to the pipe or ram too)
				for (u32 c = jit_fp_fast ? rnd(3) : 0; c--;)
					w[k] = STFS(w[k - 1] >> 21 & 31, rnd(4) ? 4 : 5, 0), k++;
				break;
			case 9:
				w[k++] = rnd(2) ? LWZ(d, 5, (s32)o - 64) : LHA(d, 5, (s32)o + 2);
				break;
			case 10:
				w[k++] = rnd(2) ? STW(v, 3, (s32)o + 1) : STH(v, 3, (s32)o);
				break;
			case 11:
				w[k++] = rnd(2) ? LBZ(d, 3, (s32)o + 3) : STB(v, 5, (s32)o + 1);
				break;
			case 12:
				w[k++] = LWZ(d, 27, 0x14);
				break;
			case 13:
				w[k++] = rnd(2) ? STW(v, 28, 0x14) : STB(v, 28, 0x14);
				break;
			case 14:
				w[k++] = rnd(2) ? ADD(d, v, d) : XOR(d, v, d);
				break;
			case 15:
				w[k++] = LWZU(d, 3, 4);
				break;
			}
		}
		w[k++] = ADDI(3, 3, 4);
		w[k] = BDNZ(-4 * (s32)(k - top));
		k++;
		w[k++] = I_B_SELF;
		bad += !cmp("random", s, w, k, tab, 3 * 64, rnd(32));
	}
	CHECK(bad == 0);
	printf("  a32_mem : %u loops , %llu runs , %llu accesses off a pointer\n", seeds, (unsigned long long)(a32_mst.runs - r0), (unsigned long long)(a32_mst.hacc - h0));
	CHECK(a32_mst.runs > r0 && a32_mst.hacc > h0);
}
//the bases at the edges of the segments : a group's pointer near the window's ends (not over into 0x4 : unmapped , but a
//pointer can't tell it from 0xC , hp_ea)
static void t_edges()
{
	static const u32 base[] = { 0x80000000, 0x7FFFFFF8, 0xFFFFFFF0, 0x817FFFF0, 0xC17FFFF0, 0xBFFFFFF0, 0xE0000000, 0xCC003000, 0x0C003000 };
	u32 bad = 0;
	for (u32 i = 0; i < sizeof(base) / sizeof(base[0]); i++)
	{
		const u32 w[] = { LWZU(6, 29, 4), LWZ(7, 6, 0x10), LWZ(8, 6, 0x14), LBZ(9, 6, 0x0C), LHZ(10, 6, 0x0E), LWZ(11, 6, -8), I_B_SELF };
		bad += !cmp("edge", i, w, sizeof(w) / 4, base + i, 1, 0);
	}
	CHECK(bad == 0);
}
//a store in the middle of a run that hits the pipe for the first time , at every fill : in the ring the run goes on writing
//where the burst it completes would be . w/ more of them , and w/ a slow load (the pi's wptr) behind them
static void t_midpipe()
{
	u32 bad = 0;
	const u32 R = DATA + 0x400;
	static const u32 sb[] = { R, R, R, R, R, R, GP, R, GP, GP };
	for (u32 v = 0; v < 6; v++)
		for (u32 fill = 0; fill < 32; fill++)
			for (u32 pre = 1; pre < 5; pre++)
			{
				u32 w[48], k = 0;
				w[k++] = MTMSR(31);
				w[k++] = ADDI(6, 0, 10);
				w[k++] = MTCTR(6);
				u32 top = k;
				w[k++] = LWZU(28, 29, 4);
				for (u32 i = 0; i < pre; i++)
					w[k++] = STW(7 + i, 4, 0);
				//1 , 2 , 9 stores , bytes and halves too , or doubles
				const u32 n = v == 0 ? 1 : v == 1 ? 2
				                                  : 9;
				for (u32 i = 0; i < n; i++)
				{
					w[k++] = v == 5 ? STFD(1, 28, 0) : v == 3 && i % 3 ? (i % 3 == 1 ? STB(20 - i, 28, 0) : STH(20 - i, 28, 0))
					                                                   : STW(20 - i, 28, 0);
					if (v >= 2 && i % 3 == 1)
						w[k++] = STW(7 + i, 4, 0);
				}
				if (v == 4)
					w[k++] = LWZ(27, 28, 0x20);
				for (u32 i = 0; i < 4; i++)
					w[k++] = STW(12 + i, 4, 0);
				w[k] = BDNZ(-4 * (s32)(k - top));
				k++;
				w[k++] = I_B_SELF;
				bad += !cmp("midpipe", v * 10000 + fill * 100 + pre, w, k, sb, 10, fill);
			}
	printf("  a32_mem : midpipe , %u of 768 bad\n", bad);
	CHECK(bad == 0);
}
static void t_run()
{
	cpu_if* jt = GetJit();
	bool own = cpu != jt;
	if (own && !jt->init())
	{
		CHECK(false);
		return;
	}
	bool rx = gc_cfg.gx_relaxed, il = gc_cfg.gx_inline;
	u8 hp0 = a32_mem_hp;
	gc_cfg.gx_inline = false;
	a32_mem_hp = 1;
	const char* e = getenv("NGC_A32_MEM_SEEDS");
	u32 n = e ? (u32)atoi(e) : 300;
	for (u32 m = 0; m < 2; m++)
	{
		gc_cfg.gx_relaxed = m == 0;
		if (m == 0)
		{
			t_midpipe();
			t_sizes();
			t_random(n);
			//singles in s registers , the copied ones in gprs
			const bool ff = jit_fp_fast;
			const u64 c0 = a32_mst.copies;
			jit_fp_fast = true;
			t_random(n);
			jit_fp_fast = ff;
			CHECK(a32_mst.copies > c0);
			printf("  a32_mem : %llu singles copied in gprs\n", (unsigned long long)(a32_mst.copies - c0));
		}
		t_edges();
	}
	gc_cfg.gx_relaxed = rx;
	gc_cfg.gx_inline = il;
	a32_mem_hp = hp0;
	if (own)
		jt->term();
}
#endif

static int t_a32_mem()
{
	fails = 0;
	jit_debug_env();
	t_rows();
#if NGC_JIT_HOST && NGC_JIT_A32
	if (gmem_window_size() >= 0x40000000u && !(getenv("NGC_JIT_FORCECHECK") && *getenv("NGC_JIT_FORCECHECK") != '0'))
		t_run();
	else
		printf("  a32_mem : no fastmem , the runs skipped\n");
#else
	printf("  a32_mem : not an A32 host , the runs skipped\n");
#endif
	return fails;
}
UNIT_TEST(jit_a32_mem, t_a32_mem);
