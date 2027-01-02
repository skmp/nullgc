//AOT code under the emulator's own loop (docs/dynarec/AOT-FILE.md 4 6 7) : small programs , their functions linked in memory and armed at
//the entry pc , the jit beside it . the interpreter does the same first : registers , memory , pipe and (w/o interrupts) time
#include "unit.h"
#if NGC_AOT
#include "gc/gc.h"
#include "gc/cpu_if.h"
#include "gc/gc_config.h"
#include "gc/gc_context.h"
#include "gc/sched.h"
#include "gc/mem/gmem.h"
#include "gc/mem/mem.h"
#include "gc/mem/gpipe.h"
#include "gc/pi/pi.h"
#include "gc/gekko/gekko_int.h"
#include "gc/gekko/mtag.h"
#include "gc/gekko/timer.h"
#include "gc/jit/jit.h"
#include "gc/jit/passes.h"
#include "gc/jit/rt.h"
#include "gc/aot/aot.h"
#include "gc/aot/aot_file.h"
#include "gc/aot/aot_nat.h"
#include "gc/aot/aot_opt.h"
#include "gc/gx/gx_cp.h"
#include "gc/pe/pe.h"
#include "gx_util.h"
#include <sys/mman.h>
#include <setjmp.h>
#include <atomic>
#include <algorithm>
#include <thread>
#undef spr

#if NGC_JIT_HOST && NGC_JIT_A32
static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d : %s\n",__FILE__,__LINE__,#c); } } while(0)

#define P0 0x80004000u
#define DATA 0x80100000u
#define STACK 0x80200000u
#define FIFO 0x00600000u
#define FIFO_SZ 0x4000u
#define OUT DATA//what a program leaves
#define PA(a) ((a)&0x01FFFFFF)
#define DI(op, d, a, i) ((u32)(op) << 26 | (u32)(d) << 21 | (u32)(a) << 16 | ((i)&0xFFFF))
#define DAB(d, a, b, xo) (31u << 26 | (u32)(d) << 21 | (u32)(a) << 16 | (u32)(b) << 11 | (xo) << 1)
#define LI(d, i) DI(14, d, 0, i)
#define LIS(d, i) DI(15, d, 0, i)
#define ADDI(d, a, i) DI(14, d, a, i)
#define ORI(a, s, i) DI(24, s, a, i)
#define LWZ(d, a, i) DI(32, d, a, i)
#define LBZ(d, a, i) DI(34, d, a, i)
#define LHZ(d, a, i) DI(40, d, a, i)
#define LHA(d, a, i) DI(42, d, a, i)
#define STW(s, a, i) DI(36, s, a, i)
#define STWU(s, a, i) DI(37, s, a, i)
#define STB(s, a, i) DI(38, s, a, i)
#define STH(s, a, i) DI(44, s, a, i)
#define LFS(d, a, i) DI(48, d, a, i)
#define LFD(d, a, i) DI(50, d, a, i)
#define STFS(s, a, i) DI(52, s, a, i)
#define STFD(s, a, i) DI(54, s, a, i)
#define FADDS(d, a, b) (59u << 26 | (u32)(d) << 21 | (u32)(a) << 16 | (u32)(b) << 11 | 21 << 1)
#define ADD(d, a, b) DAB(d, a, b, 266)
#define XOR(a, s, b) DAB(s, a, b, 316)
#define CMPWI(a, i) DI(11, 0, a, i)
#define MFLR(d) (0x7C0802A6u | (u32)(d) << 21)
#define MTLR(d) (0x7C0803A6u | (u32)(d) << 21)
#define MTCTR(d) (0x7C0903A6u | (u32)(d) << 21)
#define MFMSR(d) (0x7C0000A6u | (u32)(d) << 21)
#define MTMSR(d) (0x7C000124u | (u32)(d) << 21)
#define SPR(n) (((n)&31) << 16 | ((n) >> 5) << 11)
#define MFSPR(d, n) (0x7C0002A6u | (u32)(d) << 21 | SPR(n))
#define MTSPR(n, d) (0x7C0003A6u | (u32)(d) << 21 | SPR(n))
#define ICBI(a, b) DAB(0, a, b, 982)
#define ISYNC 0x4C00012Cu
#define RFI 0x4C000064u
#define SC 0x44000002u
#define BLR 0x4E800020u
#define BCTRL 0x4E800421u
#define BSELF 0x48000000u

static u32 pc_;
static void w(u32 x)
{
	g_w32(PA(pc_), x);
	pc_ += 4;
}
static void la(u32 d, u32 a)
{
	w(LIS(d, a >> 16));
	w(ORI(d, d, a));
}
static void bl(u32 to)
{
	w(0x48000001 | ((to - pc_) & 0x3FFFFFC));
}
static void bdnz(u32 to)
{
	w(0x42000000 | ((to - pc_) & 0xFFFC));
}
static void bne(u32 to)
{
	w(0x40820000 | ((to - pc_) & 0xFFFC));
}
static void pro()
{
	w(STWU(1, 1, -32));
	w(MFLR(0));
	w(STW(0, 1, 36));
	w(STW(31, 1, 28));
	w(STW(30, 1, 24));
}
static void epi()
{
	w(LWZ(0, 1, 36));
	w(LWZ(31, 1, 28));
	w(LWZ(30, 1, 24));
	w(ADDI(1, 1, 32));
	w(MTLR(0));
	w(BLR);
}
#define END 0x80003F00u//.. , nobody's : the dispatcher ends there

struct res
{
	u32 gpr[32], out[64];
	u64 fpr[32];
	u64 scyc;
	u32 pc, fill, bursts, wptr;
	u8 rest[GP_BURST];
	u8 fifo[FIFO_SZ];
};
struct pgm
{
	const char* name;
	void (*make)();//at P0 , the entry first . returns w/ pc_ behind the code
	const u32* left;//a function that isn't in the module
	bool irq;//the time isn't the interpreter's
	bool jit;//as the jit does it : the interpreter raises
	const char* cfg;//the config's lines , %X is acc_ . 0 none
};
static u32 acc_;//the access they are about
static bool bad_cfg;
static u32 hi_;//the code's end
static void begin(const pgm& p)
{
	gc_reset(P0);
	for (u32 i = 0; i < 0x1000; i += 4)
		g_w32(PA(DATA) + i, 0);
	for (u32 i = 0; i < FIFO_SZ; i += 4)
		g_w32(FIFO + i, 0);
	WriteMem32(0xCC00300C, FIFO);
	WriteMem32(0xCC003010, FIFO + FIFO_SZ - 32);
	WriteMem32(0xCC003014, FIFO);
	//the vectors : back
	for (u32 v = 0x100; v < 0x1800; v += 0x100)
	{
		pc_ = 0x80000000 + v;
		w(RFI);
	}
	pc_ = END;
	w(BSELF);
	pc_ = P0;
	p.make();
	hi_ = pc_;
	gc_context* c = gc_ctx();
	for (u32 i = 2; i < 32; i++)
		c->gpr[i] = 0x10203040u * i + 0x55;
	c->gpr[1] = STACK;
	c->spr_lr = P0;
	c->msr = MSR_IR | MSR_DR | MSR_ME | MSR_RI;
	mtag_update();
}
static void end(res& s)
{
	gc_context* c = gc_ctx();
	gp_settle();
	memset(&s, 0, sizeof(s));
	memcpy(s.gpr, c->gpr, sizeof(s.gpr));
	for (u32 i = 0; i < 32; i++)
		memcpy(&s.fpr[i], &c->fpr[i].ps0, 8);
	for (u32 i = 0; i < 64; i++)
		s.out[i] = g_r32(PA(OUT) + 4 * i);
	s.scyc = c->scyc;
	s.pc = c->pc;
	s.fill = c->gp_fill;
	s.bursts = c->gp_bursts;
	s.wptr = c->pi.fifo_wptr;
	if (s.fill < GP_BURST)
		memcpy(s.rest, gp_ptr(c, 0, s.fill), s.fill);
	g_copy_out(s.fifo, FIFO, sizeof(s.fifo));
	const u32 at = (s.wptr & PI_FIFO_ADDR) - FIFO;
	for (u32 i = at; i < at + GP_BURST && i < FIFO_SZ; i++)
		s.fifo[i] = 0;
}
//the program's functions as a module . (an_free , aot_prog_free)
static nir_arena* ar;
static char err[512];
static u8* code_;
#define NCODE (1u << 20)
static bool build(const pgm& t, an_mod& m)
{
	aot_config c;
	aot_prog p;
	aot_config_init(c);
	if (t.cfg)
	{
		char s[128];
		snprintf(s, sizeof(s), t.cfg, acc_, acc_);
		if (!aot_config_parse(c, s, err, sizeof(err)))
		{
			aot_config_free(c);
			bad_cfg = true;
			return false;
		}
	}
	aot_prog_init(p, &c);
	aot_sect& s = av_add(p.sect);
	s.addr = P0;
	s.size = hi_ - P0;
	s.kind = AX_TEXT;
	p.entry = P0;
	p.mtag = (gc_ctx()->mtag & ~MT_QID) | MT_FP;
	aot_find(p);
	aot_graph(p);
	if (const u32 k = t.left ? aot_fn_at(p, *t.left) : AOT_NONE; k != AOT_NONE)
		p.fn[k].fl |= AFN_LEFT;
	aot_prove(p);
	an_init(m, code_, NCODE, (u64)(uintptr_t)code_);
	bad_cfg = p.cfg_bad;
	bool ok = p.nbase != 0 && !bad_cfg;
	//(the entry first : the module's)
	for (u32 k = 0; k < 2 && ok; k++)
		for (u32 i = 0; i < p.nbase && ok; i++)
		{
			bool no = (p.fn[i].pc == P0) != !k;
			no |= t.left && p.fn[i].pc == *t.left;
			for (u32 v = 0; v < p.fn[i].nv && ok && !no; v++)
			{
				nfn f;
				f.ar = ar;
				ok = aot_ir(f, p, i, v, AIR_AFTER, err, sizeof(err)) && aot_ir_final(f, err, sizeof(err), 0);
				if (ok && !an_add(m, f, v))
				{
					snprintf(err, sizeof(err), "the encoder: %s", nir_fail_msg(f));
					ok = false;
				}
			}
		}
	ok = ok && an_sides(m, p, AIR_AFTER, AOT_NONE, err, sizeof(err));
	ok = ok && an_link(m, P0, (hi_ - P0) / 4);
	if (ok)
		an_known(m, p);
	if (!ok)
		printf("  %s : %s\n", t.name, err);
	aot_prog_free(p);
	aot_config_free(c);
	return ok;
}
static bool diff(const char* name, const res& a, const res& b, bool irq)
{
	u32 n = 0;
	const auto no = [&](const char* what, u32 i, u64 x, u64 y) {
		if (n++ < 8)
			printf("  %s : %s %u : %llX , the interpreter's %llX\n", name, what, i, (unsigned long long)y, (unsigned long long)x);
	};
	for (u32 i = 0; i < 32; i++)
	{
		if (a.gpr[i] != b.gpr[i])
			no("r", i, a.gpr[i], b.gpr[i]);
		if (a.fpr[i] != b.fpr[i])
			no("f", i, a.fpr[i], b.fpr[i]);
	}
	for (u32 i = 0; i < 64; i++)
		if (a.out[i] != b.out[i])
			no("word", i, a.out[i], b.out[i]);
	if (a.pc != b.pc)
		no("pc", 0, a.pc, b.pc);
	if (!irq && a.scyc != b.scyc)
		no("cycles", 0, a.scyc, b.scyc);
	if (a.fill != b.fill || a.bursts != b.bursts || a.wptr != b.wptr || memcmp(a.rest, b.rest, sizeof(a.rest)) || memcmp(a.fifo, b.fifo, sizeof(a.fifo)))
		no("the pipe", a.fill, a.bursts, b.bursts);
	return n != 0;
}
static u64 in_[2], first_[2];//.. , side entries that weren't loaded yet
static an_mod m_;
static u64 most_ = 4000000;//cycles
static void (*seen_)();//.. what is asked in front of aot_say , 0 nothing
static u32 resets_;//.. the emulator is reset that often , each time it runs once more
//by the interpreter , then as AOT code . said : what aot_say answered
static bool go(const pgm& p, res* got = 0, bool* said = 0)
{
	static res a, b;
	bool ok = true;
	cpu_if* const old = cpu;
	cpu = p.jit ? GetJit() : GetInterpreter();
	begin(p);
	gc_set_test_mode(true, most_);
	cpu->run();
	end(a);
	//(the jit alone)
	cpu = GetJit();
	begin(p);
	cpu->run();
	end(b);
	ok = !diff("the jit", a, b, p.irq);
	an_mod& m = m_;
	m = {};
	//(from place to place by itself , then by the dispatcher)
	for (u32 k = 0; k < 2 && ok; k++)
	{
		an_free(m);
		begin(p);
		ok = build(p, m) && an_start(m, err, sizeof(err));
		if (!ok)
		{
			printf("  %s : %s\n", p.name, err);
			break;
		}
		an_on = !k;
		cpu->run();
		for (u32 i = 0; i < resets_; i++)
		{
			begin(p);
			cpu->run();
		}
		end(b);
		if (seen_)
			seen_();
		const bool r = aot_say();
		if (said)
			*said = r;
		else
			ok = r && !diff(p.name, a, b, p.irq);
		in_[k] = aot_n.in[0] + aot_n.in[1];
		first_[k] = aot_n.pfirst;
	}
	an_on = true;
	gc_set_test_mode(false, 0);
	an_free(m);
	if (got)
		*got = b;
	cpu = old;
	gc_reset(P0);
	return ok;
}

//---- the programs ----
//counts to 200 w/ a leaf called each round , and a loop
static u32 leaf_, mid_, fp_;
static void leaf()//r3 = r3 * 2 + 7
{
	leaf_ = pc_;
	w(ADD(3, 3, 3));
	w(ADDI(3, 3, 7));
	w(BLR);
}
static void mid()//r3 rounds
{
	mid_ = pc_;
	pro();
	w(DAB(3, 31, 3, 444));//mr r31 , r3
	w(LI(30, 1));
	const u32 top = pc_;
	w(DAB(30, 3, 30, 444));
	bl(leaf_);
	w(XOR(30, 3, 31));
	w(ADDI(31, 31, -1));
	w(CMPWI(31, 0));
	bne(top);
	w(DAB(30, 3, 30, 444));
	epi();
}
//main , whose callees come behind it : made twice , for their addresses
static void twice(void (*body)(), void (*rest)())
{
	const u32 at = pc_;
	for (u32 i = 0; i < 2; i++)
	{
		pc_ = at;
		body();
		w(BSELF | ((END - pc_) & 0x3FFFFFC));
		rest();
	}
}
static void m_calls()
{
	twice([] {
		w(LI(3, 200));
		bl(mid_);
		la(4, OUT);
		w(STW(3, 4, 0));
		w(LI(3, 11));
		bl(mid_);
		la(4, OUT);
		w(STW(3, 4, 4)); }, [] { leaf(); mid(); });
}

//a thread that begins w/o floats : msr[fp] is off , the first float raises , the handler at 800 puts it on . the decrementer all the time
static void ee_on(u32 more = 0)
{
	w(MFMSR(5));
	w(ORI(5, 5, 0x8000 | more));
	w(MTMSR(5));
}
//a handler that counts how often it ran , at a
static void counts(u32 a)
{
	w(MTSPR(272, 5));
	w(MTSPR(273, 6));
	la(5, a);
	w(LWZ(6, 5, 0));
	w(ADDI(6, 6, 1));
	w(STW(6, 5, 0));
	w(MFSPR(6, 273));
	w(MFSPR(5, 272));
	w(RFI);
}
static void vectors(bool lazy)
{
	const u32 at = pc_;
	pc_ = 0x80000800;
	w(MTSPR(272, 5));
	w(MFSPR(5, 27));
	w(ORI(5, 5, 0x2000));
	w(MTSPR(27, 5));
	w(MFSPR(5, 272));
	counts(OUT + 0x80);
	pc_ = 0x80000900;
	w(MTSPR(272, 5));
	w(LI(5, 61));
	w(MTSPR(22, 5));
	if (lazy)
	{
		//(another thread's turn : its floats are off again)
		w(MFSPR(5, 27));
		w(21u << 26 | 5u << 21 | 5u << 16 | 19 << 6 | 17 << 1);//rlwinm r5 , r5 , 0 , 19 , 17
		w(MTSPR(27, 5));
	}
	w(MFSPR(5, 272));
	w(RFI);
	pc_ = at;
}
static void flt()//f1 = r3 rounds of f1 + f2 , a float in the middle of it
{
	fp_ = pc_;
	pro();
	w(DAB(3, 31, 3, 444));
	w(LI(30, 0));
	const u32 top = pc_;
	w(ADDI(30, 30, 3));
	w(DAB(30, 3, 30, 444));
	bl(leaf_);
	la(4, OUT + 0x40);
	w(LFS(2, 4, 0));
	w(FADDS(1, 1, 2));
	w(ADDI(31, 31, -1));
	w(CMPWI(31, 0));
	bne(top);
	epi();
}
static bool lazy_;
static void m_thread()
{
	vectors(lazy_);
	twice([] {
		la(4, OUT + 0x40);
		la(5, 0x3FC00000);
		w(STW(5, 4, 0));
		w(LI(5, 50));
		w(MTSPR(22, 5));
		ee_on();
		w(LI(3, 300));
		bl(mid_);
		la(4, OUT);
		w(STW(3, 4, 0));
		w(LI(3, 40));
		bl(fp_);
		la(4, OUT);
		w(STFS(1, 4, 4));
		w(LI(3, 100));
		bl(mid_);
		la(4, OUT);
		w(STW(3, 4, 8));
		w(MFMSR(5));
		w(21u << 26 | 5u << 21 | 5u << 16 | 17 << 6 | 15 << 1);//ee off
		w(MTMSR(5)); }, [] { leaf(); mid(); flt(); });
}

//a function by a pointer , here and not here , w/ calls into the module from out there
static void m_ptr()
{
	twice([] {
		la(4, leaf_);
		w(MTCTR(4));
		w(LI(3, 5));
		w(BCTRL);
		la(4, OUT);
		w(STW(3, 4, 0));
		la(4, mid_);
		w(MTCTR(4));
		w(LI(3, 9));
		w(BCTRL);
		la(4, OUT);
		w(STW(3, 4, 4)); }, [] { leaf(); mid(); });
}

//accesses that aren't ram , by pointers out of memory : a register's of the pi , the pipe's , the last word of ram , a run of the pipe
//w/ a device read in it , words from a device to the pipe (at once : before any of them is written , so not ones the pipe changes)
static void deep(u32 to)
{
	pro();
	w(ADDI(3, 3, 1));
	bl(to);
	w(ADDI(3, 3, 1));
	epi();
}
static u32 d_[4];
static void dev()
{
	d_[0] = pc_;
	//r3 = *(p + 4) + r3 , p the pi's
	la(4, OUT + 0x40);
	w(LWZ(4, 4, 0));
	w(LWZ(5, 4, 12));
	w(ADD(3, 3, 5));
	w(LHZ(5, 4, 14));
	w(ADD(3, 3, 5));
	w(LHA(5, 4, 12));
	w(XOR(3, 3, 5));
	w(LBZ(5, 4, 13));
	w(ADD(3, 3, 5));
	w(STW(3, 4, 16));
	w(LWZ(5, 4, 16));
	w(ADD(3, 3, 5));
	w(LWZ(6, 4, 16));
	w(LI(5, -64));
	w(STW(5, 4, 16));
	w(LHA(5, 4, 18));
	w(STW(6, 4, 16));
	w(ADD(3, 3, 5));
	w(BLR);
	for (u32 i = 1; i < 4; i++)
	{
		const u32 at = pc_;
		deep(d_[i - 1]);
		d_[i] = at;
	}
}
static u32 run_, cpy_, six_;
static void run()//r3 rounds : a run of the pipe , a device's word read in the middle
{
	run_ = pc_;
	w(MTCTR(3));
	la(4, OUT + 0x40);
	w(LWZ(6, 4, 0));//the pi's
	w(LIS(7, 0xCC01));
	const u32 top = pc_;
	w(STB(8, 7, -0x8000));
	w(STW(3, 7, -0x8000));
	w(LWZ(8, 6, 12));
	w(STW(8, 7, -0x8000));
	w(STH(3, 7, -0x8000));
	w(ADDI(3, 3, 13));
	w(LWZ(9, 6, 20));
	w(STW(9, 7, -0x8000));
	bdnz(top);
	w(BLR);
}
static void cpy()//r3 rounds : words from r4 to the pipe
{
	cpy_ = pc_;
	w(MTCTR(3));
	w(LIS(7, 0xCC01));
	const u32 top = pc_;
	for (u32 i = 0; i < 6; i++)
	{
		w(LWZ(8, 4, 4 * i));
		w(STW(8, 7, -0x8000));
	}
	bdnz(top);
	w(BLR);
}
static void six()//six words at once , its caller's frame a device
{
	six_ = pc_;
	w(LIS(7, 0xCC01));
	for (u32 i = 0; i < 6; i++)
	{
		w(LWZ(8, 1, 4 * i));
		w(STW(8, 7, -0x8000));
	}
	w(BLR);
}
static void m_dev()
{
	twice([] {
		la(4, OUT + 0x40);
		la(5, 0xCC003000);
		w(STW(5, 4, 0));
		la(5, 0x817FFFFC);
		w(STW(5, 4, 4));
		//(words the pipe doesn't change : the video's timing)
		la(5, 0xCC002004);
		w(STW(5, 4, 8));
		for (u32 i = 0; i < 6; i++)
		{
			w(LI(6, 0x11 * (i + 1)));
			w(STW(6, 5, 4 * i));
		}
		w(LI(3, 1));
		bl(d_[3]);
		la(4, OUT);
		w(STW(3, 4, 0));
		//the last word of ram , a float too
		la(5, OUT + 0x40);
		w(LWZ(6, 5, 4));
		w(STW(3, 6, 0));
		w(LHZ(7, 6, 2));
		w(STW(7, 4, 4));
		w(LI(3, 21));
		bl(run_);
		w(LI(3, 5));
		la(4, DATA + 0x100);
		bl(cpy_);
		w(LI(3, 3));
		la(4, OUT + 0x40);
		w(LWZ(4, 4, 8));//(no variant for a known one)
		bl(cpy_);
		la(4, OUT + 0x40);
		w(ADDI(14, 1, 0));
		w(LWZ(1, 4, 8));
		bl(six_);
		w(ADDI(1, 14, 0)); }, [] { dev(); run(); cpy(); six(); });
}

//floats at addresses that aren't a multiple of 4 , off pointers nobody knows : the host's vldr and vstr fault there (qemu's don't)
static u32 unal_;
static void m_unal()
{
	twice([] {
		w(MFMSR(5));
		w(ORI(5, 5, MSR_FP));
		w(MTMSR(5));
		la(4, OUT + 0x40);
		la(5, DATA + 0x202);
		w(STW(5, 4, 0));
		la(6, 0x3FF55555);
		for (u32 i = 0; i < 8; i++)
			w(STW(6, 5, 4 * i - 2));
		w(LI(3, 3));
		bl(unal_); }, [] {
		unal_ = pc_;
		w(MTCTR(3));
		la(4, OUT + 0x40);
		w(LWZ(5, 4, 0));
		const u32 top = pc_;
		w(LFS(1, 5, 0));
		w(LFS(2, 5, 4));
		w(LFD(3, 5, 8));
		w(FADDS(1, 1, 2));
		w(STFS(1, 5, 16));
		w(STFD(3, 5, 24));
		w(STFS(2, 4, 4));
		w(STFD(3, 4, 8));
		w(LWZ(6, 5, 16));
		w(STW(6, 4, 16));
		w(LWZ(6, 5, 28));
		w(STW(6, 4, 20));
		w(ADDI(5, 5, 1));
		bdnz(top);
		w(BLR); });
}

//elements by a list that ends where ram does : the numbers further on aren't there , 0 for the pld and nobody else sees it
static u32 ah_, ahby_;
static void m_ahead()
{
	twice([] {
		for (u32 i = 0; i < 12; i++)
		{
			la(5, 0x81800000 - ahby_ * 12 + ahby_ * i);
			w(LI(6, (i * 5) & 7));
			w(ahby_ == 2 ? STH(6, 5, 0) : ahby_ == 4 ? STW(6, 5, 0)
			                                         : STB(6, 5, 0));
			la(5, DATA + 0x400 + 40 * i);
			w(STW(5, 5, 0));
			w(STW(6, 5, 36));
		}
		for (u32 i = 0; i < 2; i++)
		{
			w(LI(3, 12));
			la(4, 0x81800000 - ahby_ * 12);
			la(5, DATA + 0x400);
			bl(ah_);
			la(4, OUT + 0x40 + 8 * i);
			w(STW(10, 4, 0));
			w(STW(11, 4, 4));
		} }, [] {
		ah_ = pc_;
		w(MTCTR(3));
		w(LI(10, 0));
		w(LI(11, 0));
		const u32 top = pc_;
		w(ahby_ == 2 ? LHA(6, 4, 0) : ahby_ == 4 ? LWZ(6, 4, 0)
		                                         : LBZ(6, 4, 0));
		w(DI(7, 6, 6, 40));
		w(ADD(7, 5, 6));
		w(LWZ(8, 7, 0));
		w(LWZ(9, 7, 36));
		w(ADD(10, 10, 8));
		w(XOR(11, 11, 9));
		w(ADDI(4, 4, ahby_));
		w(16u << 26 | 16u << 21 | ((top - pc_) & 0xFFFC));//bdnz
		w(BLR); });
}
//pointers that go down , host pointers w/ --fp fast : ram , a device's words (the video's timing) , ram's other view , ram again , as far
//as its first word . where a fault or a stub says it went is told by the pointer
static u32 dn_;
static void m_down()
{
	twice([] {
		static const u32 at[] = { DATA + 0x210, 0xCC002010, 0xC0000000 | (DATA + 0x210), DATA + 0x230, 0x80000010 };
		for (u32 i = 0; i < 16; i++)
		{
			la(5, DATA + 0x200 + 4 * i);
			w(LI(6, 0x101 * (i + 1)));
			w(STW(6, 5, 0));
		}
		for (u32 i = 0; i < 5; i++)
		{
			la(4, OUT + 0x40);
			la(5, at[i]);
			w(STW(5, 4, 0));
			w(LI(3, 5));
			la(9, OUT + 0x60 + 0x18 * i);
			bl(dn_);
		} }, [] {
		dn_ = pc_;
		w(MTCTR(3));
		w(LWZ(5, 4, 0));
		w(LI(7, 0));
		const u32 top = pc_;
		w(LWZ(6, 5, 0));
		w(LHZ(8, 5, 6));
		w(ADD(7, 7, 6));
		w(XOR(7, 7, 8));
		w(STW(7, 9, 16));
		w(ADDI(9, 9, -4));
		w(ADDI(5, 5, -4));
		bdnz(top);
		w(STW(5, 4, 4));
		w(BLR); });
}

//its own code : the same words again and an icbi , then others . a device is read right behind it , nobody has looked at the time yet
static bool change_;
static u32 poke_;
static void poke()//r3 = the leaf's code
{
	poke_ = pc_;
	la(4, OUT + 0x40);
	w(LWZ(6, 4, 0));
	w(LWZ(5, 3, 4));
	if (change_)
		w(ADDI(5, 5, 1));
	w(STW(5, 3, 4));
	w(DAB(0, 0, 3, 54));//dcbst
	w(ICBI(0, 3));
	w(ISYNC);
	w(LWZ(5, 6, 12));
	w(STW(5, 4, 4));
	w(BLR);
}
static void m_code()
{
	twice([] {
		la(4, OUT + 0x40);
		la(5, 0xCC003000);
		w(STW(5, 4, 0));
		w(LI(3, 5));
		bl(leaf_);
		la(3, leaf_);
		bl(poke_);
		bl(leaf_);
		la(4, OUT);
		w(STW(3, 4, 0)); }, [] { leaf(); poke(); });
}

//a copy for r3 = 5 , left in its loop , goes on in the generic function : there r12 is r11 , and only a branch the copy doesn't have
//reads that one
static void m_vary()
{
	twice([] {
		w(LI(5, 61));
		w(MTSPR(22, 5));
		ee_on();
		for (u32 i = 0; i < 6; i++)
		{
			w(LI(3, i & 1 ? 5 : 6));
			w(LI(4, 100 + 7 * i));
			bl(acc_);
			la(4, OUT);
			w(STW(3, 4, 4 * i));
		} }, [] {
		acc_ = pc_;
		w(XOR(11, 4, 3));
		w(ADDI(12, 11, 0));
		w(LI(10, 0));
		w(LI(9, 400));
		w(MTCTR(9));
		const u32 top = pc_;
		w(ADD(10, 10, 12));
		w(XOR(10, 10, 4));
		bdnz(top);
		w(CMPWI(3, 5));
		w(0x41820008);//beq
		w(ADD(10, 10, 11));
		w(ADDI(3, 10, 0));
		w(LI(11, 0));
		w(BLR); });
	const u32 at = pc_;
	vectors(false);
	pc_ = at;
}

//waits for the fifth turn of the decrementer in a loop of its own , then a system call
//each bit of a word by its own test : rlwinm. , beq . the masks are numbers , whatever bits they have
static u32 bits_;
static void m_bits()
{
	twice([] {
		static const u32 v[] = { 0xFFFFFFFF, 0x00060000, 0x00020000, 0x00040000, 0xFFF9FFFF, 0x12345678, 0 };
		for (u32 i = 0; i < 7; i++)
		{
			la(4, OUT + 0x80);
			la(3, v[i]);
			w(STW(3, 4, 0));
			bl(bits_);
			la(4, OUT + 4 * i);
			w(STW(3, 4, 0));
		} }, [] {
		bits_ = pc_;
		la(4, OUT + 0x80);
		w(LWZ(5, 4, 0));
		w(LI(3, 0));
		for (u32 k = 0; k < 32; k++)
		{
			w(21u << 26 | 5 << 21 | 0 << 16 | k << 6 | k << 1 | 1);//rlwinm. r0 , r5 , 0 , k , k
			w(0x41820008);
			w(k < 16 ? DI(25, 3, 3, 0x8000u >> k) : ORI(3, 3, 0x80000000u >> k));
		}
		w(BLR); });
}
//two registers that are the same one way round and 0 and k_ the other : two values behind it
static u32 k_, same_;
static void m_same()
{
	twice([] {
		for (u32 i = 0; i < 2; i++)
		{
			w(LI(3, i));
			bl(same_);
			la(4, OUT + 8 * i);
			w(STW(5, 4, 0));
			w(STW(6, 4, 4));
		} }, [] {
		same_ = pc_;
		la(4, OUT + 0x80);
		w(LWZ(7, 4, 0));
		w(ADDI(7, 7, 0x111));
		w(CMPWI(3, 0));
		w(0x41820010);
		w(LI(5, 0));
		w(LIS(6, k_ >> 16));
		w(0x4800000C);
		w(DAB(7, 5, 7, 444));
		w(DAB(7, 6, 7, 444));
		w(STW(5, 4, 4));
		w(STW(6, 4, 8));
		w(BLR); });
}
//divided by 0 , -0x80000000 by -1
static u32 div_;
static void m_div()
{
	twice([] {
		static const u32 v[][2] = { { 1234, 0 }, { 0, 0 }, { 0x80000000, 0 }, { 0x80000000, 0xFFFFFFFF }, { 0xFFFFFFF0, 3 } };
		for (u32 i = 0; i < 5; i++)
		{
			la(3, v[i][0]);
			la(4, v[i][1]);
			bl(div_);
			la(7, OUT + 8 * i);
			w(STW(5, 7, 0));
			w(STW(6, 7, 4));
		} }, [] {
		div_ = pc_;
		w(DAB(5, 3, 4, 459));
		w(DAB(6, 3, 4, 491));
		w(BLR); });
}

//code that isn't in the program , as a module from a disc : it calls a function w/ what nobody in the program passes , reads what nobody
//there reads , and leaves a pointer to it . mod_ : an insn more it has , at modat_
static u32 give_, sub_, ptrs_, mod_, modat_ = 0x80300000;
static void m_module()
{
	twice([] {
		la(6, modat_);
		la(4, OUT + 0x40);
		w(STW(6, 4, 0));
		w(LI(6, 0));
		w(STW(6, 4, 4));
		la(3, OUT);
		w(LI(5, 0x11));
		w(LI(8, 0x22));
		bl(give_);
		bl(ptrs_);
		la(4, OUT + 0x40);
		w(LWZ(5, 4, 0));
		w(MTCTR(5));
		w(BCTRL);
		bl(ptrs_);
		bl(ptrs_);
		//(the same once more : what its callers pass is built in there)
		la(3, OUT + 0x30);
		w(LI(5, 0x11));
		w(LI(8, 0x22));
		bl(give_);
		la(4, OUT + 0x20);
		w(LI(3, 5));
		w(STW(3, 4, 0)); }, [] {
		sub_ = pc_;
		la(6, OUT + 0x48);
		w(LWZ(7, 6, 0));
		w(ADDI(7, 7, 1));
		w(STW(7, 6, 0));
		w(ADDI(9, 5, 3));
		w(BLR);
		give_ = pc_;
		pro();
		w(DAB(3, 31, 3, 444));
		w(STW(5, 31, 0));
		w(STW(8, 31, 4));
		bl(sub_);
		w(ADDI(3, 8, 7));
		epi();
		ptrs_ = pc_;
		pro();
		la(4, OUT + 0x40);
		w(LWZ(30, 4, 4));
		w(CMPWI(30, 0));
		w(0x41820018);
		w(MTCTR(30));
		w(ADDI(3, 4, -0x28));
		w(LI(5, 0x55));
		w(LI(8, 0x66));
		w(BCTRL);
		epi(); });
	const u32 at = pc_;
	pc_ = modat_;
	pro();
	if (mod_)
		w(mod_);
	w(LI(31, 0x77));
	la(3, OUT + 8);
	w(LI(5, 0x33));
	w(LI(8, 0x44));
	bl(give_);
	la(4, OUT + 0x10);
	w(STW(3, 4, 0));
	w(STW(9, 4, 4));
	w(STW(31, 4, 0x14));
	la(3, give_);
	w(STW(3, 4, 0x34));
	epi();
	pc_ = at;
}

static u32 wait_;
static void m_idle()
{
	twice([] {
		w(LI(5, 2000));
		w(MTSPR(22, 5));
		ee_on();
		bl(wait_);
		w(LI(3, 4));
		w(SC);
		bl(leaf_);
		w(SC);
		la(4, OUT);
		w(STW(3, 4, 0)); }, [] {
		leaf();
		wait_ = pc_;
		la(4, OUT + 0x40);
		const u32 top = pc_;
		w(LWZ(5, 4, 0));
		w(CMPWI(5, 0));
		w(0x41820000 | ((top - pc_) & 0xFFFC));
		w(BLR); });
	const u32 at = pc_;
	pc_ = 0x80000900;
	w(MTSPR(272, 5));
	w(MTSPR(273, 6));
	w(LI(5, 2000));
	w(MTSPR(22, 5));
	la(5, OUT + 0x40);
	w(LWZ(6, 5, 4));
	w(ADDI(6, 6, 1));
	w(STW(6, 5, 4));
	w(0x2F860005);//cmpwi cr7 , r6 , 5
	w(0x409E0010);
	w(STW(6, 5, 0));
	w(LIS(5, 0x7FFF));
	w(MTSPR(22, 5));
	//(a function of the module's , in the handler : the jit's)
	w(MFMSR(5));
	w(ORI(5, 5, MSR_IR | MSR_DR | MSR_RI));
	w(MTMSR(5));
	la(5, leaf_);
	w(MTCTR(5));
	w(MFLR(5));
	w(ADDI(6, 3, 0));
	w(BCTRL);
	w(MTLR(5));
	w(ADDI(3, 6, 0));
	w(MFSPR(6, 273));
	w(MFSPR(5, 272));
	w(RFI);
	pc_ = 0x80000C00;
	counts(OUT + 0x84);
	pc_ = at;
}
#endif

#if NGC_JIT_HOST && NGC_JIT_A32
static void t_go()
{
	res r;
	bool said;

	//all of it in one go but for places nobody has gone to yet , the clock the interpreter's
	const pgm calls = { "calls", m_calls, 0, false, false };
	CHECK(go(calls) && in_[0] == first_[0] && first_[0] == first_[1] && in_[1] == 3 && !aot_n.jc[AOJ_REST] && aot_n.cyc > 1000);
	//.. each side entry compared w/ the file as it comes , and at the end
	gc_cfg.aot_check = true;
	CHECK(go(calls) && first_[1]);
	gc_cfg.aot_check = false;
	//a reset : ram is another one , it waits for its entry pc again
	resets_ = 2;
	CHECK(go(calls) && first_[1] && in_[1] == 9 && !aot_n.jc[AOJ_REST]);
	resets_ = 0;
	//no room for one : the end , said , nobody else runs it
	gc_cfg.aot_side_room = 32;
	CHECK(go(calls, &r, &said) && !said && !first_[0] && !first_[1] && !aot_n.jc[AOJ_REST]);
	gc_cfg.aot_side_room = 0;
	//a function that isn't there : the jit's , each time , and back behind it
	const pgm holes = { "holes", m_calls, &leaf_, false, false };
	CHECK(go(holes) && aot_n.out[AOL_CALL] >= 2 && aot_n.jc[AOJ_FP] >= 3 * 211);
	//(msr[fp] is off : a pointer goes by the dispatcher)
	const pgm ptr = { "pointers", m_ptr, 0, false, false }, ptrno = { "pointers to nobody", m_ptr, &leaf_, false, false };
	CHECK(go(ptr) && in_[0] < in_[1] && aot_n.out[AOL_PTR]);
	CHECK(go(ptrno) && aot_n.out[AOL_PTR] && aot_n.out[AOL_CALL]);

	//floats off : what has none runs , the rest from its first float on
	const pgm thr = { "thread", m_thread, 0, true, false };
	lazy_ = false;
	CHECK(go(thr, &r) && r.out[0x20] == 1 && aot_n.nofp && !aot_n.fpon && aot_n.jn[AOJ_HANDLER]);
	//.. switched off again and again
	lazy_ = true;
	CHECK(go(thr, &r) && r.out[0x20] > 1 && aot_n.nofp);
	//.. taken as on : no handler is asked . (float is off for the interpreter's run : it asks once a turn)
	gc_cfg.aot_fp_on = true;
	const bool ok = go(thr, &r, &said);
	gc_cfg.aot_fp_on = false;
	CHECK(ok && said && aot_n.fpon && aot_n.jn[AOJ_HANDLER]);

	const pgm devs = { "devices", m_dev, 0, false, false };
	CHECK(go(devs) && aot_n.faults && aot_n.faults + aot_n.met > 20);
	//.. by host pointers , six words at once
	jit_fp_fast = true;
	const pgm unal = { "unaligned", m_unal, 0, false, true };
	CHECK(go(unal) && aot_n.cyc);
	cb_n[0] = 0;
	CHECK(go(devs) && aot_n.faults && aot_n.faults + aot_n.met > 20 && cb_n[0]);
	const pgm down = { "down", m_down, 0, false, false };
	sh_n.hdown = 0;
	CHECK(go(down) && sh_n.hdown && aot_n.faults && aot_n.faults + aot_n.met > 10);
	//(a fault , once : the code is changed there , and it is still the file's)
	gc_cfg.aot_check = true;
	for (const u32 by : { 1u, 2u, 4u })
	{
		ahby_ = by;
		ah_n[0] = 0;
		const pgm p = { "a list at ram's end", m_ahead, 0, false, false };
		CHECK(go(p) && ah_n[0] && aot_n.faults == 1 && !aot_n.met);
		printf("  a list at ram's end , numbers of %u : %u asked for , %llu faults\n", by, ah_n[0], (unsigned long long)aot_n.faults);
		const pgm q = { "a list , no ahead", m_ahead, 0, false, false, "nopass ahead\n" };
		CHECK(go(q) && !aot_n.faults);
	}
	gc_cfg.aot_check = false;
	jit_fp_fast = false;

	const pgm wait = { "idle", m_idle, 0, true, false };
	CHECK(go(wait, &r) && r.out[0x21] == 2 && r.out[0x11] == 5 && aot_n.out[AOL_TIME] && aot_n.in[0] + aot_n.in[1] < 10 && aot_n.cyc < 4000);

	const pgm vary = { "a copy left", m_vary, 0, true, false, "fn %X variant r3=5\n" };
	CHECK(go(vary) && aot_n.out[AOL_TIME]);

	const pgm bits = { "bits", m_bits, 0, false, false }, div = { "divides", m_div, 0, false, false };
	CHECK(go(bits, &r) && r.out[1] == 0x00060000 && r.out[5] == 0x12345678);
	for (k_ = 0x10000; k_ <= 0x80000; k_ *= 2)
	{
		const pgm p = { "the same", m_same, 0, false, false };
		CHECK(go(p, &r) && r.out[3] == k_ && !r.out[2]);
	}
	CHECK(go(div, &r) && !r.out[0] && r.out[5] == 0xFFFFFFFF);

	//other code than the program's : right , and said . once it runs nobody gets into what is made for the program's calls
	const pgm mod = { "a module", m_module, 0, false, false }, open = { "a module , no code_complete", m_module, 0, false, false, "noassume code_complete\n" };
	mod_ = 0;
	CHECK(go(mod, &r) && r.out[2] == 0x33 && r.out[6] == 0x55 && aot_n.oshut && aot_n.ocyc && aot_n.cyc);
	CHECK(go(open) && !aot_n.oshut);
	CHECK(go(calls) && !aot_n.oshut);
	//(--aot-check : the table but for what was closed is the file's ; closed once more behind a reset)
	gc_cfg.aot_check = true;
	resets_ = 2;
	CHECK(go(mod, &r) && r.out[2] == 0x33 && aot_n.oshut);
	resets_ = 0;
	gc_cfg.aot_check = false;
	//.. that writes what only the program is said to : the end . right above the vectors it is other code too
	static const u32 wr[] = { LI(13, 1), LI(2, 1), MTSPR(913, 5) }, ats[] = { 0x80001800, 0x80002000, 0x80300000 };
	const pgm obs = { "a module , as_observed", m_module, 0, false, false, "assume as_observed\n" };
	for (const u32 a : ats)
	{
		modat_ = a;
		CHECK(go(mod, &r) && r.out[2] == 0x33 && r.out[6] == 0x55 && aot_n.oshut);
		for (const u32 x : wr)
		{
			mod_ = x;
			CHECK(go(mod, &r, &said) && !said && r.out[8] != 5);
			CHECK(go(open, &r) && r.out[8] == 5);
		}
		mod_ = 0;
		CHECK(go(obs, &r, &said) && !said);
	}

	const pgm code = { "code", m_code, 0, false, false };
	change_ = false;
	CHECK(go(code) && aot_n.faults);
	change_ = true;
	CHECK(go(code, &r, &said) && !said && r.pc != 0);
	change_ = false;
}

//---- the config's access lines ----
#define RAM_A (DATA + 0x200)
#define RAM_B (DATA + 0x210)
#define HW_A 0xCC002004u//(vi.htr0 , vi.vto : they hold what is written)
#define HW_B 0xCC00200Cu
#define PIPE 0xCC008000u
static const struct xins
{
	const char* n;
	u32 w;//its pointer is r4 , its value r3 , f3 or r30 r31
	bool st, pipe, one, fp;//may go to the pipe , has one address
} kIns[] = {
	{ "lwz", LWZ(3, 4, 0), false, false, true, false },
	{ "lhz", LHZ(3, 4, 0), false, false, true, false },
	{ "lha", LHA(3, 4, 0), false, false, true, false },
	{ "lbz", LBZ(3, 4, 0), false, false, true, false },
	{ "lwzu", DI(33, 3, 4, 0), false, false, true, false },
	{ "lwzx", DAB(3, 0, 4, 23), false, false, true, false },
	{ "lmw", DI(46, 30, 4, 0), false, false, false, false },
	{ "stw", STW(3, 4, 0), true, true, true, false },
	{ "sth", STH(3, 4, 0), true, true, true, false },
	{ "stb", STB(3, 4, 0), true, true, true, false },
	{ "stwu", STWU(3, 4, 0), true, true, true, false },
	{ "stwx", DAB(3, 0, 4, 151), true, true, true, false },
	{ "stmw", DI(47, 30, 4, 0), true, false, false, false },
	{ "lfs", LFS(3, 4, 0), false, false, true, true },
	{ "lfd", LFD(3, 4, 0), false, false, true, true },
	{ "psq_l", DI(56, 3, 4, 0), false, false, true, true },
	{ "lfsx", DAB(3, 4, 9, 535), false, false, true, true },
	{ "lfdx", DAB(3, 4, 9, 599), false, false, true, true },
	{ "lfsu", DI(49, 3, 4, 0), false, false, true, true },
	{ "stfsx", DAB(3, 4, 9, 663), true, true, true, true },
	{ "stfs", STFS(3, 4, 0), true, true, true, true },
	{ "stfd", STFD(3, 4, 0), true, false, true, true },
	{ "psq_st", DI(60, 3, 4, 0), true, true, true, true },
	{ "lwz r4", LWZ(4, 4, 0), false, false, true, false },
	{ "lha r4", LHA(4, 4, 0), false, false, true, false },
	{ "lbzu", DI(35, 3, 4, 0), false, false, true, false },
	{ "lhau", DI(43, 3, 4, 0), false, false, true, false },
	{ "lhax", DAB(3, 4, 9, 343), false, false, true, false },
	{ "lwzux", DAB(3, 4, 9, 55), false, false, true, false },
	{ "lbzux", DAB(3, 4, 9, 119), false, false, true, false },
	{ "stbu", DI(39, 3, 4, 0), true, true, true, false },
	{ "sthu", DI(45, 3, 4, 0), true, true, true, false },
	{ "sthx", DAB(3, 4, 9, 407), true, true, true, false },
	{ "stwux", DAB(3, 4, 9, 183), true, true, true, false },
	{ "stbux", DAB(3, 4, 9, 247), true, true, true, false },
	{ "lfdu", DI(51, 3, 4, 0), false, false, true, true },
	{ "lfsux", DAB(3, 4, 9, 567), false, false, true, true },
	{ "stfsu", DI(53, 3, 4, 0), true, true, true, true },
	{ "stfdu", DI(55, 3, 4, 0), true, false, true, true },
	{ "stfdx", DAB(3, 4, 9, 727), true, false, true, true },
};
static const xins* ins_;
static u32 ptr_[4];
//four rounds , their pointers out of memory
static void m_access()
{
	g_w32(PA(DATA) + 0x110, 0);
	for (u32 i = 0; i < 4; i++)
	{
		g_w32(PA(DATA) + 0x100 + 4 * i, ptr_[i]);
		//(as a float each , a pair of them a double that is one)
		g_w32(PA(RAM_A) + 4 * i, i & 1 ? 0x40000000 : 0x3FC01234 + 0x87654 * i);
		g_w32(PA(RAM_B) + 4 * i, i & 1 ? 0x60000000 : 0xC0008100 + 0x10111 * i);
		WriteMem32(HW_A + 4 * i, i & 1 ? 0x40000000 : 0x3F6A0055);
	}
	twice([] {
		if (ins_->fp)
			ee_on(MSR_FP);
		la(5, DATA + 0x100);
		la(8, OUT);
		w(LI(6, 4));
		w(LWZ(9, 5, 16));
		la(7, RAM_A);
		if (ins_->fp)
			w(LFS(3, 7, 0));
		const u32 top = pc_;
		w(LWZ(4, 5, 0));
		w(ADD(3, 3, 6));
		w(ADD(30, 30, 6));
		acc_ = pc_;
		w(ins_->w);
		w(STW(3, 8, 0));
		w(STW(4, 8, 4));
		w(STW(30, 8, 8));
		w(STW(31, 8, 12));
		if (ins_->fp)
			w(DI(60, 3, 8, 16));//psq_st f3 , 16(r8)
		w(ADDI(8, 8, 32));
		w(ADDI(5, 5, 4));
		w(ADDI(6, 6, -1));
		w(CMPWI(6, 0));
		bne(top);
		//what the stores left
		for (u32 a : { RAM_A, RAM_B, HW_A, HW_B })
		{
			la(4, a);
			w(LWZ(3, 4, 0));
			w(STW(3, 8, 0));
			w(LWZ(3, 4, 4));
			w(STW(3, 8, 4));
			w(ADDI(8, 8, 8));
		} }, [] {});
}
static bool acc_go(const char* what, u32 a, u32 b)
{
	static char cfg[128];
	snprintf(cfg, sizeof(cfg), "%s%s", what ? what : "", !strncmp(ins_->n, "psq", 3) ? "\ngqr 0 = 0" : "");
	for (u32 i = 0; i < 4; i++)
		ptr_[i] = i & 1 ? b : a;
	//(--fp fast rounds as the jit does it)
	const pgm p = { ins_->n, m_access, 0, false, jit_fp_fast, cfg };
	const bool ok = go(p);
	if (!ok)
		printf("  %s : %s\n", ins_->n, cfg);
	return ok;
}
//.. which has to stop . what it says is about the access
static jmp_buf out_;
static char told_[300];
template<typename T>
static void told_by(const T& run)
{
	aot_wrong_fn = [](const char* t) {
		snprintf(told_, sizeof(told_), "%s", t);
		longjmp(out_, 1);
	};
	const cpu_if* const old = cpu;
	told_[0] = 0;
	if (!setjmp(out_))
		run();
	else
	{
		//(as go does it)
		an_on = true;
		gc_set_test_mode(false, 0);
		an_free(m_);
		cpu = (cpu_if*)old;
		gc_reset(P0);
	}
	aot_wrong_fn = 0;
}
static bool acc_stops(const char* cfg, u32 a, u32 b)
{
	told_by([&] { acc_go(cfg, a, b); });
	char at[40];
	snprintf(at, sizeof(at), cfg, acc_);
	return strstr(told_, at) != 0;
}
//four singles by one , w/ what is between the loads and the stores done one after the other : two at once , in ram (aot_pairs.cpp)
static void m_pairs()
{
	g_w32(PA(DATA) + 0x100, ptr_[0]);
	for (u32 i = 0; i < 4; i++)
	{
		g_w32(PA(RAM_A) + 4 * i, 0x3FC01234 + 0x87654 * i);
		WriteMem32(HW_A + 4 * i, 0x3F6A0055 + 0x10000 * i);
	}
	g_w32(PA(DATA) + 0x140, 0x40400000);
	twice([] {
		ee_on(MSR_FP);
		la(5, DATA + 0x100);
		la(4, OUT);
		w(LWZ(3, 5, 0));
		w(LFS(0, 5, 0x40));
		bl(leaf_); }, [] {
		leaf_ = pc_;
		for (u32 i = 1; i < 5; i++)
		{
			w(LFS(i, 3, 4 * i - 4));
			w(59u << 26 | i << 21 | i << 16 | 25 << 1);//fmuls fN , fN , f0
			w(STFS(i, 4, 4 * i - 4));
		}
		//(nobody wants them)
		for (u32 i = 1; i < 5; i++)
			w(4u << 26 | i << 21 | 72 << 1);//ps_mr fN , f0
		w(BLR); });
}
static void t_moved()
{
	static char cfg[128];
	const pgm p = { "pairs", m_pairs, 0, false, true, cfg };
	jit_fp_fast = true;
	ptr_[0] = RAM_A;
	cfg[0] = 0;
	pr_n = {};
	CHECK(go(p) && pr_n.load && pr_n.store && !aot_n.faults);
	//a device : each time it stops there is the line that is missing , until none is
	ptr_[0] = HW_A;
	u32 n = 0;
	bool ok = false;
	for (; n < 5; n++)
	{
		ok = false;
		told_by([&] { ok = go(p); });
		const char* const l = strstr(told_, "the config needs : ");
		if (!l)
			break;
		printf("  pairs : %s", l);
		snprintf(cfg + strlen(cfg), sizeof(cfg) - strlen(cfg), "%s", l + 19);
	}
	CHECK(ok && n);
	jit_fp_fast = false;
}
//a word loaded twice , both wanted in a loop behind it
static u32 twin_ = RAM_A;
static void m_twin()
{
	g_w32(PA(DATA) + 0x100, twin_);
	twice([] {
		la(5, DATA + 0x100);
		la(8, OUT);
		w(LWZ(4, 5, 0));
		w(LI(6, 4));
		acc_ = pc_;
		w(LWZ(9, 4, 0));
		w(LWZ(10, 4, 0));
		const u32 top = pc_;
		w(ADD(3, 3, 9));
		w(STW(3, 8, 0));
		w(ADD(3, 3, 3));
		w(ADD(3, 3, 10));
		w(STW(3, 8, 4));
		w(ADDI(6, 6, -1));
		w(CMPWI(6, 0));
		bne(top); }, [] {});
}
//.. a line for one of them alone : what was made one because of it stops where it isn't so , whichever it is for
static void t_one()
{
	static char cfg[96];
	const pgm p = { "one of two", m_twin, 0, false, false, cfg };
	for (u32 k = 0; k < 2; k++)
	{
		twin_ = RAM_A;
		cfg[0] = 0;
		begin(p);
		snprintf(cfg, sizeof(cfg), "access %08X ram", acc_ + 4 * k);
		CHECK(go(p) && !aot_n.faults);
		twin_ = HW_A;
		told_by([&] { go(p); });
		printf("  %s : %s", cfg, told_[0] ? told_ : "nothing said\n");
		CHECK(strstr(told_, "access"));
	}
	twin_ = RAM_A;
}
//six words to the pipe , a word of somebody else read among them : at once , those in another order
static void m_among()
{
	g_w32(PA(DATA) + 0x100, ptr_[0]);
	g_w32(PA(DATA) + 0x104, RAM_B);
	twice([] {
		la(5, DATA + 0x100);
		w(LWZ(4, 5, 0));
		w(LWZ(6, 5, 4));
		bl(cpy_);
		la(8, OUT);
		w(STW(3, 8, 0)); }, [] {
		cpy_ = pc_;
		w(LIS(7, 0xCC01));
		w(STW(3, 7, -0x8000));
		acc_ = pc_;
		for (u32 i = 0; i < 6; i++)
		{
			w(LWZ(8, 4, 4 * i));
			w(STW(8, 7, -0x8000));
			if (i == 2)
				w(LWZ(3, 6, 0));
		}
		w(BLR); });
}
static void t_among()
{
	static char cfg[96];
	const pgm p = { "somebody among them", m_among, 0, false, true, cfg };
	jit_fp_fast = true;
	ptr_[0] = RAM_A;
	cfg[0] = 0;
	begin(p);
	snprintf(cfg, sizeof(cfg), "access %08X-%08X ram", acc_, acc_ + 48);
	memset(cb_n, 0, sizeof(cb_n));
	CHECK(go(p) && !aot_n.faults && cb_n[0]);
	ptr_[0] = HW_A;
	told_by([&] { go(p); });
	printf("  %s : %s", cfg, told_[0] ? told_ : "nothing said\n");
	CHECK(strstr(told_, "access"));
	jit_fp_fast = false;
}
static u32 took_;//ways in that take the first for the second
static void first(an_pt* q, u32 n)
{
	for (u32 i = 0; i < n; i++)
		for (u32 j = 0; j < q[i].x.n; j++)
			if (an_exp& e = q[i].x[j]; e.op == ANX_SLOT && e.s == s_gpr(10))
				e.s = s_gpr(9), took_++;
}
static void t_access()
{
	most_ = 4000;
	t_moved();
	t_one();
	t_among();
	gc_cfg.aot_check = true;
	//a device has another word each time : the second isn't the first . in ram it is
	for (const char* what : { "mixed", "mmio", "ram" })
	{
		begin({ "twin", m_twin, 0, false, false, 0 });
		static char c[64];
		snprintf(c, sizeof(c), "access %08X-%08X %s", acc_, acc_ + 4, what);
		for (u32 k = 0; k < 2; k++)
		{
			took_ = 0;
			an_turn = k ? first : 0;
			an_mod m = {};
			const bool ok = build({ "twin", m_twin, 0, false, false, c }, m);
			CHECK(ok == (!k || *what == 'r') && !bad_cfg);
			CHECK(!k || *what == 'r' || (took_ && strstr(err, "another value than there is")));
			an_free(m);
		}
		an_turn = 0;
	}
	for (u32 fast = 0; fast < 2; fast++)
		for (const xins& x : kIns)
		{
			jit_fp_fast = fast != 0;
			ins_ = &x;
			//(--fp exact : a psq is the interpreter's)
			if (!fast && !strncmp(x.n, "psq", 3))
				continue;
			//(once , for acc_)
			CHECK(acc_go(0, RAM_A, RAM_B) && !aot_n.faults);
			//(a fault once , by its stub from then on . one that is there twice : each of them)
			CHECK(acc_go(0, HW_A, RAM_B) && aot_n.faults && aot_n.faults + aot_n.met >= 2);
			CHECK(acc_go(0, HW_A, HW_B) && aot_n.met >= 2);
			//(a double too : by its stub)
			if (x.pipe || (x.st && x.one))
				CHECK(acc_go(0, PIPE, RAM_B) && acc_go(0, HW_B, PIPE) && acc_go(0, RAM_A, PIPE) && aot_n.faults);
			CHECK(acc_go("access %X ram", RAM_A, RAM_B) && !aot_n.faults);
			CHECK(acc_go("access %X mixed", RAM_A, HW_B) && !aot_n.faults);
			CHECK(acc_go("access %X mixed", RAM_A | 0x40000000, HW_A) && !aot_n.faults);
			CHECK(acc_go("access %X mmio", HW_A, HW_B) && !aot_n.faults);
			CHECK(acc_stops("access %X ram", RAM_A, HW_A));
			CHECK(acc_stops("access %X mmio", HW_A, RAM_A));
			if (!x.one)
				continue;
			CHECK(acc_go("access %X mmio vi.htr0", HW_A, HW_A) && !aot_n.faults);
			CHECK(acc_go("access %X mmio CC00200C", HW_B, HW_B) && !aot_n.faults);
			CHECK(acc_stops("access %X mmio vi.htr0", HW_A, HW_B));
			CHECK(acc_stops("access %X mmio vi.htr0", HW_A, RAM_B));
			if (!x.pipe)
				continue;
			CHECK(acc_go("access %X mixed", RAM_A, PIPE) && !aot_n.faults);
			CHECK(acc_go("access %X mmio", HW_B, PIPE) && !aot_n.faults);
			CHECK(acc_go("access %X mmio pipe", PIPE, PIPE) && !aot_n.faults);
			CHECK(acc_stops("access %X mmio pipe", PIPE, HW_A));
		}
	jit_fp_fast = false;
	//lines that are wrong before anything runs
	ins_ = &kIns[0];
	const auto no = [](const char* cfg) {
		const pgm p = { "a bad line", m_access, 0, false, false, cfg };
		begin(p);
		an_mod m = {};
		const bool ok = build(p, m);
		an_free(m);
		return !ok && bad_cfg;
	};
	CHECK(!no("access %X ram") && !no("access 80004000-%X mixed"));
	//(a psq whose gqr nobody knows is the interpreter's , stfiwx always)
	static const xins si = { "stfiwx", DAB(3, 4, 9, 983), true, true, true, true };
	for (const xins* x : { &kIns[15], &si })
	{
		ins_ = x;
		begin({ x->n, m_access, 0, false, false, 0 });
		for (const char* cfg : { "access %X ram", "access %X mmio", "access %X mixed" })
		{
			an_mod m = {};
			CHECK(build({ x->n, m_access, 0, false, false, cfg }, m) == !strcmp(cfg, "access %X mixed") && !bad_cfg);
			an_free(m);
		}
	}
	ins_ = &kIns[0];
	CHECK(no("access %X") && no("access %X rom") && no("access %X ram pi.intsr") && no("access %X mmio pi.nothing") && no("access %X mmio 80001000"));
	CHECK(no("access %X ram\naccess %X mixed") && no("access 80004000-%X ram\naccess %X-80005000 mixed"));
	CHECK(no("access 80004000 ram") && no("access 80004000-80004008 ram") && no("access 80100000 mixed"));
	//(a load from a known place)
	const auto of = [&](const char* what) {
		char t[64];
		snprintf(t, sizeof(t), "access %08X %s", acc_ + 48, what);
		return no(t);
	};
	CHECK(of("mmio") && of("mmio pi.intsr") && !of("ram") && !of("mixed"));
	static const xins z[] = { { "dcbz", DAB(0, 0, 4, 1014), true, false, true, false }, { "dcbst", DAB(0, 0, 4, 54), true, false, true, false }, { "lwbrx", DAB(3, 0, 4, 534), false, false, true, false }, { "lwarx", DAB(3, 0, 4, 20), false, false, true, false } };
	for (const xins& x : z)
	{
		ins_ = &x;
		acc_ = 0;
		no("access 80004000 ram");
		CHECK(no("access %X mixed") && no("access %X ram") && no("access %X mmio"));
	}
	ins_ = &kIns[6];
	CHECK(no("access %X mmio pi.intsr"));
	gc_cfg.aot_check = false;
	most_ = 4000000;
}

//---- side entries whose accesses aren't ram ---- each comes on its first use , its accesses are patched there afterwards , the next one is
//copied and joined to it then . the leaf isn't in the module : each round comes back in the middle , no place is joined .
//(a side block goes straight at what r1 , r2 and r13 point at , by C at the rest)
static u32 mt_, mt_b_;
static void m_meet()
{
	//(what is loaded from , what is stored to , by round)
	const u32 t[8] = { 0xCC006804, RAM_A, 0xCC006808, RAM_B, PIPE, 0xCC006804, RAM_A, 0xCC006808 };
	for (u32 i = 0; i < 8; i++)
		g_w32(PA(DATA) + 0x100 + 4 * i, t[i]);
	g_w32(PA(RAM_A), 0x01020304);
	g_w32(PA(RAM_B), 0x50607080);
	WriteMem32(0xCC006804, 0x00123440);
	WriteMem32(0xCC006808, 0x00004320);
	twice([] {
		w(LI(3, 14));
		bl(mt_);
		la(4, OUT);
		w(STW(3, 4, 0)); }, [] {
		leaf();
		mt_ = pc_;
		pro();
		w(DAB(3, 31, 3, 444));
		w(LI(30, 0));
		const u32 top = pc_;
		w(DAB(30, 3, 30, 444));
		bl(leaf_);
		w(21u << 26 | 31u << 21 | 6u << 16 | 2 << 11 | 28 << 6 | 29 << 1);//rlwinm r6 , r31 , 2 , 28 , 29
		la(4, DATA + 0x100);
		w(ADD(4, 4, 6));
		w(LWZ(13, 4, 0));
		w(LWZ(2, 4, 16));
		w(LWZ(9, 13, 0));
		w(XOR(30, 3, 9));
		//(over a compare)
		w(CMPWI(31, 8));
		w(STW(30, 2, 0));
		w(LHZ(9, 13, 2));
		w(0x40810000 | ((mt_b_ - pc_) & 0xFFFC));//ble
		const u32 on = pc_;
		w(ADD(30, 30, 9));
		w(ADDI(31, 31, -1));
		w(CMPWI(31, 0));
		bne(top);
		w(DAB(30, 3, 30, 444));
		epi();
		//from round 8 on
		mt_b_ = pc_;
		la(4, DATA + 0x100);
		w(LWZ(13, 4, 8));
		w(LWZ(2, 4, 16));
		w(LWZ(9, 13, 0));
		w(STB(9, 2, 0));
		w(STW(31, 13, -4));
		w(STH(30, 2, 0));
		w(0x48000000 | ((on - pc_) & 0x3FFFFFC)); });
}
//the words of pieces that are branches to stubs : how many , in how many pieces , one patched in front of a later piece's coming ; what is
//asked by their address is about the guest's access . plant_ : one of them goes elsewhere
static u32 pw_, pw_in_, pw_early_, pw_bad_, sites_, used_, joined_, plant_;
static void meet_seen()
{
	const aot_pcs& s = *aot_pieces();
	const u8* const p = aot_image();
	const auto word = [](const u8* q) {
		u32 v;
		memcpy(&v, q, 4);
		return v;
	};
	pw_ = pw_in_ = pw_early_ = pw_bad_ = 0;
	sites_ = (u32)aot_n.faults;
	used_ = s.end - s.lo;
	joined_ = s.fixed;
	const u32 sb = (s.hi + 63) & ~63u;
	for (u32 i = 0; i < s.n; i++)
	{
		const u32 k = s.ord[i], a = s.m->wait[k].at, z = (k + 1 < s.m->nwait ? s.m->wait[k + 1].at : s.m->info->image) - a, n0 = pw_;
		for (u32 o = 0; o < z; o += 4)
		{
			const u32 q = s.to[k] + o, x = word(p + q), to = q + 8 + ((x & 0xFFFFFF) ^ 0x800000) * 4 - 0x2000000;
			if (x >> 24 != 0xEA || to < sb)
				continue;
			pw_++;
			const u32 is = word(s.m->code + a + o);
			const aot_flt_at* const f = aot_fault_at((uintptr_t)p + q);
			const bool ok = is >> 24 != 0xEA && to < sb + (aot_met_max + 1) * 256 && !(to & 63) && f && f->gpc > mt_ && f->gpc < hi_ && aot_image_at((uintptr_t)p + q) == a + o && aot_pcs_now(s, a + o) == q;
			pw_bad_ += !ok;
			if (pw_ == plant_)
			{
				const u32 bad = x + 64;//(the next stub)
				memcpy((void*)(p + q), &bad, 4);
			}
		}
		pw_in_ += pw_ != n0;
		pw_early_ += pw_ != n0 && i + 1 < s.n;
	}
}
static void t_meet()
{
	res r;
	bool said;
	const pgm p = { "met in side entries", m_meet, &leaf_, false, false };
	an_nojoin = true;
	gc_cfg.aot_check = true;
	seen_ = meet_seen;
	CHECK(go(p, &r) && r.fill + 32 * r.bursts && aot_n.met && aot_n.pfirst >= 2 && !aot_n.jc[AOJ_REST]);
	CHECK(pw_ >= 5 && pw_in_ >= 2 && pw_early_ && joined_ && !pw_bad_);
	const u32 sites = sites_, used = used_, n = pw_;
	printf("  aot_meet : %u accesses patched , %u of them in %u pieces , %u bytes of pieces\n", sites, pw_, pw_in_, used);
	//every one by C , counted
	gc_cfg.aot_count = "/dev/null";
	CHECK(go(p) && pw_ == n && aot_n.met);
	gc_cfg.aot_count = 0;
	//both areas as big as what is used : full to the last byte
	const u32 max = aot_met_max;
	aot_met_max = sites;
	gc_cfg.aot_side_room = used;
	CHECK(go(p) && sites_ == sites && used_ == used && pw_ == n);
	//a word less : the last side entry doesn't come , what was patched so far stands
	gc_cfg.aot_side_room = used - 4;
	CHECK(go(p, &r, &said) && !said && sites_ && used_ < used && !pw_bad_ && !aot_n.jc[AOJ_REST]);
	//a stub less : said for the guest's access , whose instruction is as it was
	gc_cfg.aot_side_room = used;
	aot_met_max = sites - 1;
	told_by([&] { go(p); });
	u32 at = 0;
	const char* const l = strstr(told_, "no room for one more : access ");
	CHECK(l && sscanf(l + 30, "%X mixed", &at) == 1 && at > mt_ && at < hi_);
	aot_met_max = max;
	gc_cfg.aot_side_room = 0;
	//a branch that goes to another's stub
	for (u32 i = 1; i <= n; i += n - 1)
	{
		plant_ = i;
		CHECK(go(p, &r, &said) && !said);
	}
	plant_ = 0;
	seen_ = 0;
	gc_cfg.aot_check = false;
	an_nojoin = false;
	CHECK(go(p));
}

static int t_aot_with(void (*what)())
{
	fails = 0;
	const bool fast0 = jit_fp_fast, val0 = jit_debug.validate, board0 = jit_board, il0 = gc_cfg.gx_inline;
	const u8 fm0 = rt_fm_on;
	const gc_context keep = *gc_ctx();
	cpu_if* const jt = GetJit();
	const bool own = cpu != jt;
	if (own && !jt->init())
	{
		CHECK(false);
		return fails;
	}
	jit_board = true;
	jit_fp_fast = false;
	jit_debug.validate = true;
	gc_cfg.gx_inline = false;
	ar = nir_arena_new();
	void* const mp = mmap(0, NCODE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	verify(mp != MAP_FAILED);
	code_ = (u8*)mp;
	what();
	CHECK(!aot_act);
	munmap(mp, NCODE);
	nir_arena_free(ar);
	gc_cfg.gx_inline = il0;
	jit_debug.validate = val0;
	jit_fp_fast = fast0;
	jit_board = board0;
	if (own)
		jt->term();
	rt_fm_on = fm0;
	*gc_ctx() = keep;
	mtag_update();
	return fails;
}
//---- the slice's end by the stub alone (ANT_TIME) ----
#define SL_HASH (DATA + 0x300)
#define SL_LEFT (DATA + 0x304)
static u32 lp_;
static bool ee_;//interrupts are on
static bool fence_;//.. draw dones
static void lp()//a loop in a function that keeps its lr where it is
{
	lp_ = pc_;
	w(LI(9, 400));
	w(MTCTR(9));
	const u32 top = pc_;
	w(ADD(10, 10, 3));
	w(XOR(10, 10, 9));
	w(ADDI(9, 9, 7));
	bdnz(top);
	w(XOR(3, 3, 10));
	w(BLR);
}
static u32 wide_;
static void wide()//as many registers as there are and the time , round and round
{
	wide_ = pc_;
	pro();
	for (u32 i = 5; i < 26; i++)
		if (i != 13)
			w(ADDI(i, 3, 77 * i));
	w(LI(31, 300));
	const u32 top = pc_;
	for (u32 i = 5; i < 25; i++)
		if (i != 13 && i != 12)
			w(i & 1 ? ADD(i, i, i + 1) : XOR(i, i, i + 1));
	w(0x7C0002E6u | 12u << 21 | SPR(268));
	w(ADD(25, 25, 5));
	w(XOR(25, 25, 12));
	w(ADDI(31, 31, -1));
	w(CMPWI(31, 0));
	bne(top);
	for (u32 i = 5; i < 26; i++)
		if (i != 13)
			w(ADD(3, 3, i));
	epi();
}
//for ever . the decrementer's handler : where it was and what time it was , into a hash , the external one's : how often , when , and the
//interrupt is taken back
static void m_slices()
{
	const u32 at = pc_;
	const auto hash = [](u32 v) {
		w(v);
		w(ADD(6, 6, 6));
		w(XOR(6, 6, 7));
	};
	pc_ = 0x80000900;
	w(MTSPR(272, 5));
	w(MTSPR(273, 6));
	w(MTSPR(274, 7));
	w(LI(5, 3001));
	w(MTSPR(22, 5));
	la(5, SL_HASH);
	w(LWZ(6, 5, 0));
	hash(MFSPR(7, 26));
	hash(0x7C0002E6u | 7u << 21 | SPR(268));
	hash(DAB(31, 7, 31, 444));
	w(STW(6, 5, 0));
	w(MFSPR(7, 274));
	w(MFSPR(6, 273));
	w(MFSPR(5, 272));
	w(RFI);
	pc_ = 0x80000500;
	w(MTSPR(272, 5));
	w(MTSPR(273, 6));
	la(5, SL_LEFT);
	w(LWZ(6, 5, 0));
	w(ADDI(6, 6, 1));
	w(STW(6, 5, 0));
	w(0x7C0002E6u | 6u << 21 | SPR(268));
	w(STW(6, 5, 4));
	la(5, 0xCC003000);
	w(LI(6, PI_INT_HSP));
	w(STW(6, 5, 0));
	w(MFSPR(6, 273));
	w(MFSPR(5, 272));
	w(RFI);
	pc_ = at;
	twice([] {
		la(4, OUT + 0x40);
		la(5, 0x3FC00000);
		w(STW(5, 4, 0));
		la(4, 0xCC003000);
		w(LI(5, PI_INT_HSP));
		w(STW(5, 4, 4));
		w(LI(5, 2999));
		w(MTSPR(22, 5));
		if (ee_)
			ee_on(MSR_FP);
		w(LI(3, 1));
		const u32 top = pc_;
		bl(lp_);
		w(LI(3, 90));
		bl(mid_);
		la(4, OUT);
		w(STW(3, 4, 0));
		w(LI(3, 30));
		bl(fp_);
		la(4, OUT);
		w(STFS(1, 4, 4));
		w(LWZ(3, 4, 8));
		bl(wide_);
		la(4, OUT);
		w(STW(3, 4, 8));
		w(0x48000000 | ((top - pc_) & 0x3FFFFFC)); }, [] { leaf(); mid(); flt(); lp(); wide(); });
}
//the same w/ the pipe : a few commands , many , one , each w/ time behind it . done_ : a draw done , then it waits for what its interrupt's
//handler leaves : in a loop of its own w/ the pipe's writes in the same function , or in one that calls (neither is one the jit skips)
#define RG_N (OUT + 0x60)//commands , 24 bits
#define RG_FLAG (OUT + 0x64)
#define RG_DONE (OUT + 0x68)
#define RG_AT (OUT + 0x6C)//the time base when the last draw done was written
static u32 many_, done_, done2_;

static void cmd()//r3 : reg e8 | how many
{
	w(STB(7, 8, 0));
	w(STW(3, 8, 0));
	w(ADDI(3, 3, 1));
}
static void many()//r4 of them
{
	many_ = pc_;
	la(8, 0xCC008000);
	w(LI(7, 0x61));
	w(MTCTR(4));
	const u32 top = pc_;
	cmd();
	bdnz(top);
	w(BLR);
}
static void done_w()
{
	la(8, 0xCC008000);
	la(6, RG_FLAG);
	w(LI(7, 0));
	w(STW(7, 6, 0));
	w(LI(7, 0x61));
	la(9, 0x45000002);
	w(STB(7, 8, 0));
	w(STW(9, 8, 0));
	w(LI(7, 0));
	for (u32 i = 0; i < 8; i++)
		w(STW(7, 8, 0));
	w(0x7C0002E6u | 7u << 21 | SPR(268));
	w(STW(7, 6, RG_AT - RG_FLAG));
}
static void done()
{
	done_ = pc_;
	done_w();
	w(LI(9, 0));
	const u32 top = pc_;
	w(ADDI(9, 9, 1));
	w(LWZ(7, 6, 0));
	w(CMPWI(7, 0));
	w(0x41820000 | ((top - pc_) & 0xFFFC));
	w(BLR);
	done2_ = pc_;
	pro();
	done_w();
	const u32 top2 = pc_;
	w(LI(3, 1));
	bl(leaf_);
	la(6, RG_FLAG);
	w(LWZ(7, 6, 0));
	w(CMPWI(7, 0));
	w(0x41820000 | ((top2 - pc_) & 0xFFFC));
	epi();
}
static void m_ring()
{
	const u32 at = pc_;
	pc_ = 0x80000500;
	w(MTSPR(272, 5));
	w(MTSPR(273, 6));
	w(MTSPR(274, 7));
	w(0x7C000026u | 7u << 21);//mfcr
	w(MTSPR(275, 7));
	la(5, 0xCC003000);
	w(LWZ(6, 5, 0));
	w(DI(28, 6, 6, PI_INT_PE_FINISH));
	w(0x41820000 | 7 * 4);
	w(LIS(5, 0xCC00));
	w(LI(6, PE_ISR_FINISH | PE_ISR_FINISH_EN));
	w(STH(6, 5, 0x1000 + PE_ISR));
	la(5, RG_FLAG);
	w(STW(6, 5, 0));
	la(5, 0xCC003000);
	w(LWZ(6, 5, 0));
	w(DI(28, 6, 6, PI_INT_HSP));
	w(0x41820000 | 12 * 4);
	la(5, SL_LEFT);
	w(LWZ(6, 5, 0));
	w(ADDI(6, 6, 1));
	w(STW(6, 5, 0));
	w(0x7C0002E6u | 6u << 21 | SPR(268));
	w(STW(6, 5, 4));
	la(5, 0xCC003000);
	w(LI(6, PI_INT_HSP));
	w(STW(6, 5, 0));
	w(MFSPR(7, 275));
	w(0x7C0FF120u | 7u << 21);//mtcrf ff
	w(MFSPR(7, 274));
	w(MFSPR(6, 273));
	w(MFSPR(5, 272));
	w(RFI);
	pc_ = at;
	twice([] {
		la(4, 0xCC003000);
		w(LI(5, PI_INT_HSP | PI_INT_PE_FINISH));
		w(STW(5, 4, 4));
		w(LIS(4, 0xCC00));
		w(LI(5, PE_ISR_FINISH_EN));
		w(STH(5, 4, 0x1000 + PE_ISR));
		ee_on(MSR_FP);
		w(LI(3, 1));
		la(4, SL_HASH);
		w(STW(3, 4, 0));
		const u32 top = pc_;
		static const u16 k[] = { 3, 200, 1, 60, 7, 13 };
		for (u32 i = 0; i < 6; i++)
		{
			la(5, RG_N);
			w(LWZ(3, 5, 0));
			w(0x64000000 | 3u << 21 | 3u << 16 | 0xE800);//oris
			w(LI(4, k[i]));
			bl(many_);
			w(0x5400023Eu | 3u << 21 | 3u << 16);//clrlwi r3 , r3 , 8
			la(5, RG_N);
			w(STW(3, 5, 0));
			for (u32 j = 0; j < i; j++)
				bl(lp_);
			if (i & 1)
			{
				w(LI(3, 40 * i));
				bl(mid_);
			}
			if (fence_ && i % 3 == 2)
			{
				bl(i == 2 ? done_ : done2_);
				la(5, RG_DONE);
				w(LWZ(3, 5, 0));
				w(ADDI(3, 3, 1));
				w(STW(3, 5, 0));
			}
		}
		w(0x48000000 | ((top - pc_) & 0x3FFFFFC)); }, [] { leaf(); mid(); lp(); many(); done(); });
}
//events of the host's , each at an odd distance from the last : when they came
static u32 ev_n_, ev_hash_, ev_late_, ev_busy_, ev_kept_;
static void ev_cb(u32 param, u32 late)
{
	ev_n_++;
	ev_hash_ = ev_hash_ * 31 + (u32)sched_now();
	ev_late_ = std::max(ev_late_, late);
	if (ev_n_ == ev_busy_)
		an_busy();
	//(the guest has waited for a draw done for some slices : it's no longer in the ring w/ nobody told , whenever the gx thread gets to it)
	const gc_context* const c = gc_ctx();
	if (fence_ && !g_r32(PA(RG_FLAG)) && (u32)sched_now() - (g_r32(PA(RG_AT)) - (u32)c->tb_ofs) * TB_DIV > 3 * CPU_SLICE_RELAXED && gp_in_ring(c))
		ev_kept_ += (s32)(c->gp_fill - GP_RING - c->gp_wptr) >= GP_BURST;
	sched_in(7001 + ev_n_ * 2477 % 90001, ev_cb, param);
}
struct slres
{
	res r;
	u32 hash, n, evs, late, quick, pipe;
	u64 c;
};
static void sl_begin(const pgm& p, bool quick, u64 most)
{
	//(--gx-wait : all of them by C , there's no gx thread here)
	gc_cfg.gx_wait = !quick;
	begin(p);
	if (p.make == m_ring)
	{
		gxt_fifo(FIFO, FIFO_SZ);
		WriteMem32(0xCC000028, FIFO_SZ << 16);
	}
	g_w32(PA(SL_HASH), 0);
	g_w32(PA(SL_LEFT), 0);
	g_w32(PA(RG_FLAG), 1);
	gc_ctx()->msr |= MSR_FP;
	mtag_update();
	if (ee_)
		an_idle();
	gc_set_test_mode(true, most);
	an_st.time = 0;
	memset(an_st.why, 0, sizeof(an_st.why));
}
static void sl_run(const pgm& p, bool quick, u64 most, slres& s)
{
	sl_begin(p, quick, most);
	ev_n_ = ev_hash_ = ev_late_ = 0;
	sched_in(5003, ev_cb, 0);
	cpu->run();
	s.quick = gc_ctx()->AN_SLICES;
	s.c = an_st.time;
	s.pipe = (u32)an_st.why[ANLW_PIPE];
	end(s.r);
	s.hash = g_r32(PA(SL_HASH));
	s.n = ev_n_;
	s.evs = ev_hash_;
	s.late = ev_late_;
}
//a sched_break about where a slice ends , and at its last cycle too : the decrementer made negative , a hot reset by PI_RESET . the first
//loop has it near the second slice's end , pad_ insns in front of it move it on
static u32 near_, pad_;
static bool hot_;
static void spin(u32 n)
{
	la(9, n);
	w(MTCTR(9));
	const u32 top = pc_;
	w(ADD(3, 3, 9));
	w(XOR(3, 3, 9));
	bdnz(top);
}
static void brk()
{
	fp_ = pc_;
	pro();
	la(8, hot_ ? 0xCC003024 : 0);
	w(LI(10, hot_ ? 0 : -1));
	spin(near_);
	for (u32 i = 0; i < pad_; i++)
		w(i & 1 ? ADDI(3, 3, 5) : XOR(3, 3, 9));
	w(hot_ ? STW(10, 8, 0) : MTSPR(22, 10));
	for (u32 i = 0; i < 5; i++)
		w(XOR(3, 3, 9));
	spin(40000);
	epi();
}
//the decrementer's handler : when it came the first time
static void m_brk()
{
	const u32 at = pc_;
	pc_ = 0x80000900;
	w(MTSPR(272, 5));
	w(MTSPR(273, 6));
	la(5, SL_HASH);
	w(0x7C0002E6u | 6u << 21 | SPR(268));
	w(STW(6, 5, 0));
	w(LIS(6, 0x7FFF));
	w(MTSPR(22, 6));
	w(MFSPR(6, 273));
	w(MFSPR(5, 272));
	w(RFI);
	pc_ = at;
	twice([] {
		w(LIS(5, 0x7FFF));
		w(MTSPR(22, 5));
		ee_on(MSR_FP);
		bl(fp_);
		w(0x48000000); }, [] { brk(); });
}
static void t_breaks()
{
	const pgm p = { "breaks", m_brk, 0, true, false };
	an_mod& m = m_;
	for (u32 t = 0; t < 2; t++)
	{
		u32 bad = 0, runs = 0;
		u64 lo = ~(u64)0, hi = 0;
		hot_ = t;
		for (near_ = 10904; near_ < 10920; near_ += 3)
			for (pad_ = 0; pad_ < 24; pad_++)
			{
				m = {};
				begin(p);
				const bool ok = build(p, m) && an_start(m, err, sizeof(err));
				CHECK(ok);
				if (ok)
				{
					u32 tb[2];
					u64 cyc[2];
					for (u32 q = 0; q < 2; q++)
					{
						sl_begin(p, q, 150000);
						cpu->run();
						tb[q] = g_r32(PA(SL_HASH));
						cyc[q] = gc_ctx()->scyc;
						CHECK(hot_ ? cyc[q] < 100000 || q : tb[q] || q);
					}
					runs++;
					lo = std::min(lo, cyc[0]);
					hi = std::max(hi, cyc[0]);
					if ((tb[0] != tb[1] || cyc[0] != cyc[1]) && bad++ < 4)
						printf("  breaks %s %u %u : time base %X %X , over at %llu %llu\n", hot_ ? "reset" : "dec", near_, pad_, tb[0], tb[1], (unsigned long long)cyc[0], (unsigned long long)cyc[1]);
				}
				gc_set_test_mode(false, 0);
				an_free(m);
			}
		printf("  aot_slice : %s about a slice's end , %u runs , %u bad\n", hot_ ? "a hot reset" : "the decrementer", runs, bad);
		CHECK(!bad);
		//(it was on both sides of the end)
		CHECK(!t || (lo < 2 * CPU_SLICE_RELAXED && hi > 2 * CPU_SLICE_RELAXED + 30));
	}
}
//another thread : an interrupt or a stop about where a slice ends , many times
static std::atomic<u32> th_late_, th_most_, th_lost_, th_busy_, th_slow_, th_off_;
static u32 sl_now()
{
	return __atomic_load_n((u32*)&gc_ctx()->scyc, __ATOMIC_ACQUIRE);
}
//ns this thread didn't run since it started : somebody else had the core , or a lock
static u64 sl_off()
{
	timespec w, c;
	clock_gettime(CLOCK_THREAD_CPUTIME_ID, &c);
	clock_gettime(CLOCK_MONOTONIC, &w);
	return (w.tv_sec - c.tv_sec) * 1000000000ull + w.tv_nsec - c.tv_nsec;
}
static void sl_wait(u32& seed)
{
	seed = seed * 1103515245 + 12345;
	const u32 s = sl_now();
	for (u32 i = 0; i < 1u << 28 && sl_now() == s && *cpu->cpu_running; i++)
		;
	for (volatile u32 i = (seed >> 16) % 3000; i; i = i - 1)
		;
}
static void sl_seen(u32 at, u32 from)//how long it took , from : the last slice's start when it was said
{
	const u32 d = at - from;
	if ((s32)d > (s32)th_most_)
		th_most_ = d;
	//(the slice may have ended just before that was said , and one block is charged at once)
	if ((s32)d > 2 * CPU_SLICE_RELAXED + 256)
		th_late_++;
}
static void sl_thread(u32 seed, u32 irqs, u32* stop)
{
	pi_irq_thread_async();
	while (irqs && !g_r32(PA(SL_HASH)))
		std::this_thread::yield();
	for (u32 i = 0; i < irqs; i++)
	{
		sl_wait(seed);
		const u32 n = g_r32(PA(SL_LEFT));
		pi_irq_raise(PI_INT_HSP);
		const u32 from = sl_now();
		u32 k = 0;
		while (__atomic_load_n(&gc_ctx()->pi.intsr, __ATOMIC_ACQUIRE) & PI_INT_HSP && k < 1u << 30 && *cpu->cpu_running)
			k++;
		if (g_r32(PA(SL_LEFT)) != n + 1)
			th_lost_++;
		else
			sl_seen((u32)((g_r32(PA(SL_LEFT) + 4) - (u32)gc_ctx()->tb_ofs) * TB_DIV), from);
		//an_busy : C looks at the slice's end too , not at the next event . this thread sees it late if it didn't run meanwhile (a busy machine) :
		//that one says nothing
		sl_wait(seed);
		const u64 off = sl_off();
		an_busy();
		const u32 said = sl_now();
		for (k = 0; !__atomic_load_n(&gc_ctx()->AN_QUIET, __ATOMIC_ACQUIRE) && k < 1u << 30 && *cpu->cpu_running; k++)
			;
		const bool slow = (s32)(sl_now() - said) > 2 * CPU_SLICE_RELAXED + 256;
		if (slow && sl_off() - off > 10000)
		{
			th_off_++;
			continue;
		}
		th_busy_++;
		th_slow_ += slow;
	}
	//(some slices by then)
	for (u32 i = 0; i < 8; i++)
		sl_wait(seed);
	gc_stop();
	*stop = sl_now();
}
static void t_others(const pgm& p, u32 irqs)
{
	const char* e = getenv("NGC_SL_N");
	const u32 runs = e ? atoi(e) : 60;
	u32 quick = 0;
	th_busy_ = th_slow_ = th_off_ = 0;
	//(more of them if this thread had no core at the right time in most)
	u32 i = 0;
	for (; i < runs || (irqs && th_busy_ < 20 && i < runs * 5); i++)
	{
		sl_begin(p, true, 1u << 30);
		u32 stop = 0;
		std::thread t(sl_thread, i * 77 + 1, irqs, &stop);
		cpu->run();
		t.join();
		quick += gc_ctx()->AN_SLICES;
		sl_seen((u32)gc_ctx()->scyc, stop);
	}
	printf("  aot_slice : %s : %u stops , %u interrupts of another thread : %u lost , %u late , the longest %u cycles ; an_busy %u times , %u seen late (%u more while this thread didn't run) ; %u slices by the stub\n", p.name, i, i * irqs, (u32)th_lost_, (u32)th_late_, (u32)th_most_, (u32)th_busy_, (u32)th_slow_, (u32)th_off_, quick);
	CHECK(!th_lost_ && !th_late_ && quick && th_slow_ * 20 <= th_busy_ && (!irqs || th_busy_ >= 20));
}
//what the gx thread got : all of it , in the end
static bool got()
{
	const u32 n = g_r32(PA(RG_N));
	gxt_flush();
	const bool ok = n > (fence_ ? 0u : 1000u) && (gx_bp.bp[0xE8] & 0xFFFFFF) == ((n - 1) & 0xFFFFFF) && !gxt_cp_dist() && gxt_cp_rptr() == gxt_cp_wptr();
	if (!ok)
		printf("  ring : %u commands , the last to arrive %06X , %u bytes left\n", n, gx_bp.bp[0xE8], gxt_cp_dist());
	return ok;
}
//bursts in the ring at a slice's end
static void t_ring()
{
	const pgm p = { "ring", m_ring, 0, true, false };
	const cpu_if* const old = cpu;
	const bool wait = gc_cfg.gx_wait, rel = gc_cfg.gx_relaxed;
	gc_cfg.gx_relaxed = true;
	cpu = GetJit();
	an_mod& m = m_;
	ee_ = true;
	ev_busy_ = 0;
	for (fence_ = false;; fence_ = true)
	{
		m = {};
		begin(p);
		const bool ok = build(p, m) && an_start(m, err, sizeof(err));
		CHECK(ok);
		if (ok)
		{
			static slres a, b;
			u32 quick = 0, all = 0, pb = 0, rounds = 0;
			ev_kept_ = 0;
			for (u32 i = 0; i < 16; i++)
			{
				const u64 most = 6000000 + i * 4099;
				sl_run(p, false, most, a);
				CHECK(!a.quick && got());
				sl_run(p, true, most, b);
				CHECK(got());
				//(w/ fences the interrupts come when the gx thread is there)
				if (!fence_)
					CHECK(!diff("ring", a.r, b.r, false) && a.n == b.n && a.evs == b.evs && a.late == b.late && a.c == b.c + b.quick);
				else
				{
					const u32 n = b.r.out[(RG_DONE - OUT) / 4];
					rounds += n;
				}
				quick += b.quick;
				all += (u32)(b.c + b.quick);
				pb += b.pipe;
			}
			printf("  aot_slice : ring%s : %u of %u looks by the stub , %u to C for the pipe , %u draw dones , %u kept\n", fence_ ? " and fences" : "", quick, all, pb, rounds, ev_kept_);
			CHECK(quick * 4 > all && pb < rounds + all / 4 && !ev_kept_ && !rounds == !fence_);
			t_others(p, 20);
		}
		gc_set_test_mode(false, 0);
		an_free(m);
		if (fence_)
			break;
	}
	gc_cfg.gx_wait = wait;
	gc_cfg.gx_relaxed = rel;
	cpu = (cpu_if*)old;
	gc_reset(P0);
}
static void t_slices()
{
	const pgm p = { "slices", m_slices, 0, true, false };
	const cpu_if* const old = cpu;
	const bool wait = gc_cfg.gx_wait, rel = gc_cfg.gx_relaxed;
	gc_cfg.gx_relaxed = true;
	cpu = GetJit();
	an_mod& m = m_;
	for (ee_ = false;; ee_ = true)
	{
		m = {};
		begin(p);
		const bool ok = build(p, m) && an_start(m, err, sizeof(err));
		CHECK(ok);
		if (ok)
		{
			//the same w/ the stub's way as w/o : where the interrupts were taken , when the events came , where --max-cycles ends
			static slres a, b;
			u32 bad = 0, quick = 0, all = 0;
			for (u32 i = 0; i < 24; i++)
			{
				const u64 most = 3000000 + i * 4099;
				ev_busy_ = ee_ && i & 1 ? 20 : 0;
				sl_run(p, false, most, a);
				sl_run(p, true, most, b);
				CHECK(!a.quick);
				const bool same = !diff("slices", a.r, b.r, false) && (a.hash != 0) == ee_ && a.hash == b.hash && a.n == b.n && a.evs == b.evs && a.late == b.late && a.c == b.c + b.quick;
				if (!same && bad++ < 4)
					printf("  slices %u : cycle %llu %llu , hash %X %X , %u %u events %X %X late %u %u , %llu looks , %llu + %u\n", i, (unsigned long long)a.r.scyc, (unsigned long long)b.r.scyc, a.hash, b.hash, a.n, b.n, a.evs, b.evs, a.late, b.late, (unsigned long long)a.c, (unsigned long long)b.c, b.quick);
				CHECK(b.quick > 100);
				quick += b.quick;
				all += (u32)a.c;
			}
			printf("  aot_slice : %u of %u looks that were due by the stub , %u bad\n", quick, all, bad);
			CHECK(!bad);
			t_others(p, ee_ ? 20 : 0);
		}
		gc_set_test_mode(false, 0);
		an_free(m);
		if (ee_)
			break;
	}
	t_breaks();
	gc_cfg.gx_wait = wait;
	gc_cfg.gx_relaxed = rel;
	cpu = (cpu_if*)old;
	gc_reset(P0);
}

#endif
static int t_aot_go()
{
#if NGC_JIT_HOST && NGC_JIT_A32
	return t_aot_with(t_go);
#else
	return 0;
#endif
}
UNIT_TEST(aot_go, t_aot_go);
static int t_aot_access()
{
#if NGC_JIT_HOST && NGC_JIT_A32
	return t_aot_with(t_access);
#else
	return 0;
#endif
}
UNIT_TEST(aot_access, t_aot_access);
static int t_aot_meet()
{
#if NGC_JIT_HOST && NGC_JIT_A32
	return t_aot_with(t_meet);
#else
	return 0;
#endif
}
UNIT_TEST(aot_meet, t_aot_meet);
static int t_aot_slice()
{
#if NGC_JIT_HOST && NGC_JIT_A32
	return t_aot_with(t_slices) + t_aot_with(t_ring);
#else
	return 0;
#endif
}
UNIT_TEST(aot_slice, t_aot_slice);
#endif
