//fastmem (rt.h fastmem , src/gc/jit/rt_fault.cpp , a32_sel_mem.cpp , a32_emit_mem.cpp , docs/dynarec/A32.md A.17) .
//every host : select picks the fm rows w/ rt_fm_on and no HINT_SLOWMEM (the evcall otherwise) , ra keeps flags and
//d registers in place across them and their operands off ip . A32 w/ the window : guest code on --cpu jit vs the
//interpreter (ram at every size , mmio , the gather pipe , the guard , flags across a faulting load) , the resume
//through s_fmslow w/ flags , d regs and lr intact , a fault outside translated code still kills the process
#include "unit.h"
#include "gc/gc.h"
#include "gc/cpu_if.h"
#include "gc/gc_context.h"
#include "gc/mem/gmem.h"
#include "gc/mem/mem.h"
#include "gc/gekko/gisa.h"
#include "gc/gekko/bits.h"
#include "gc/gekko/mtag.h"
#include "gc/jit/lift.h"
#include "gc/jit/jit.h"
#include "gc/jit/jit_hint.h"
#include "gc/jit/nir.h"
#include "gc/jit/hreg.h"
#include "gc/jit/ra.h"
#include "gc/jit/a32.h"
#include "gc/jit/a32_enc.h"
#include "gc/jit/rt.h"
#include "gc/jit/cpu_jit.h"
#include "gc/jit/region.h"
#if NGC_JIT_A32
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d : %s\n",__FILE__,__LINE__,#c); } } while(0)

static u32 e_d(u32 p, u32 dd, u32 a, s32 imm)
{
	return (p << 26) | (dd << 21) | (a << 16) | ((u32)imm & 0xFFFF);
}
#define ADDI(dd, a, i) e_d(14, dd, a, i)
#define LWZ(dd, a, i) e_d(32, dd, a, i)
#define LBZ(dd, a, i) e_d(34, dd, a, i)
#define LHZ(dd, a, i) e_d(40, dd, a, i)
#define LHA(dd, a, i) e_d(42, dd, a, i)
#define STW(s, a, i) e_d(36, s, a, i)
#define STB(s, a, i) e_d(38, s, a, i)
#define STH(s, a, i) e_d(44, s, a, i)
#define LFS(d, a, i) e_d(48, d, a, i)
#define LFD(d, a, i) e_d(50, d, a, i)
#define STFS(d, a, i) e_d(52, d, a, i)
#define STFD(d, a, i) e_d(54, d, a, i)
#define PSQ_L(d, a, i) e_d(56, d, a, i)
#define PSQ_ST(d, a, i) e_d(60, d, a, i)
#define CMPW(a, b) ((31u << 26) | ((a) << 16) | ((b) << 11))
#define BEQ(disp) ((16u << 26) | (12u << 21) | (2u << 16) | ((u32)(disp) & 0xFFFC))
#define BDNZ(disp) ((16u << 26) | (16u << 21) | ((u32)(disp) & 0xFFFC))
#define MTCTR(s) (0x7C0903A6u | ((s) << 21))
#define I_B_SELF 0x48000000u
#define P0 0x80003100u
#define DATA 0x80010000u

static nir_arena* ar;
static char err[256];

//---- select : the fm rows , the hint ----
static u32 count_ops(const nfn& f, u32 op)
{
	u32 n = 0;
	for (u32 i = 0; i < f.nseq; i++)
		n += f.n[f.seq[i]].op == op;
	return n;
}
//a full hint table : a bump still sticks (rt_c_fmslow retires on it)
static void t_hint_full()
{
	u32 bad = 0;
	hint_clear();
	for (u32 i = 0; i < 20000; i++)
	{
		u32 pc = P0 + 0x100000 + 4 * i, k = i % 3 ? HINT_FPX : HINT_SLOWMEM;
		bad += hint_bump(pc, k) != 1 || !hint_has(pc, k);
	}
	CHECK(bad == 0);
	hint_clear();
}
static void t_sel()
{
	static const u32 w[] = { LWZ(3, 4, 0), STW(3, 4, 4), LHZ(5, 4, 8), LHA(6, 4, 10), LBZ(7, 4, 12), STH(5, 4, 14), STB(7, 4, 16), I_B_SELF };
	const u32 n = sizeof(w) / sizeof(w[0]);
	for (u32 i = 0; i < n; i++)
		g_w32((P0 & 0x01FFFFFF) + 4 * i, w[i]);
	u8 fm0 = rt_fm_on;
	hint_clear();
	for (u32 pass = 0; pass < 3; pass++)
	{
		//0 : no fastmem , 1 : every access an fm row , 2 : the lwz (and only it) hinted
		rt_fm_on = pass != 0;
		if (pass == 2)
			CHECK(hint_bump(P0, HINT_SLOWMEM) == 1 && hint_has(P0, HINT_SLOWMEM) && !hint_has(P0 + 4, HINT_SLOWMEM));
		nfn* f = 0;
		bool ok = jit_lower(kJitA32, P0, RF_STOPB, &f, err, sizeof(err));
		CHECK(ok);
		if (!ok)
		{
			printf("  sel : %s\n", err);
			continue;
		}
		u32 fl = count_ops(*f, OP_a32_fld32), fs = count_ops(*f, OP_a32_fst32), fh = count_ops(*f, OP_a32_fld16), fhs = count_ops(*f, OP_a32_fld16s);
		u32 fb = count_ops(*f, OP_a32_fld8), sh = count_ops(*f, OP_a32_fst16), sb = count_ops(*f, OP_a32_fst8), ev = count_ops(*f, OP_a32_evcall) + count_ops(*f, OP_a32_evcallv);
		if (pass == 0)
			CHECK(fl + fs + fh + fhs + fb + sh + sb == 0 && ev == 7);
		else if (pass == 1)
			CHECK(fl == 1 && fs == 1 && fh == 1 && fhs == 1 && fb == 1 && sh == 1 && sb == 1 && ev == 0);
		else
			CHECK(fl == 0 && fs == 1 && fh == 1 && ev == 1);
		//ea / value never in ip (HF_SCR) , the result neither
		for (u32 i = 0; i < f->nseq; i++)
		{
			const irn& x = f->n[f->seq[i]];
			if (x.op < OP_a32_fld8 || x.op > OP_a32_fst32)
				continue;
			for (u32 k = 0; k < 2; k++)
				if (okind(x.a[k]) == K_VAL)
					CHECK(hr_reg(f->hreg[val_id(x.a[k])][val_res(x.a[k])]) != A_R12);
			if (kOps[x.op].nr)
				CHECK(hr_reg(f->hreg[f->seq[i]][0]) != A_R12);
		}
	}
	hint_clear();
	rt_fm_on = fm0;
}

//---- ra : flags and d registers live across an fm row (no call clobbers) , operands off r12 under pressure ----
static bool parse_ra(nfn& f, const char* t)
{
	nfn_init(f, ar);
	if (!nir_parse(f, t, err, sizeof(err)))
	{
		printf("  parse: %s\n", err);
		return false;
	}
	cfg_build(f);
	f.hd = &kA32;
	if (!ra_run(f, kA32))
	{
		printf("  ra: %s\n", nir_fail_msg(f));
		return false;
	}
	cfg_build(f);
	if (!nir_validate(f, err, sizeof(err)) || !ra_validate(f, kA32, err, sizeof(err)))
	{
		printf("  validate: %s\n", err);
		return false;
	}
	return true;
}
static void t_ra()
{
	static nfn f;
	//cmp , a load , the flags read after it ; an f64 in a caller saved d register across it
	static const char* live =
	"rgn @80003100 mtag=0x0000 props=0x82 host=a32\n"
	"b0 @80003100 succ=-,-\n"
	"  %0:i32 = h_ldctx r3\n"
	"  %1:i32 = h_ldctx r4\n"
	"  %2:f64 = h_ldctx f3.0\n"
	"  %3:i32 = a32_cmp %0, %1\n"
	"  %4:i32 = a32_fld32 %1\n"
	"  %5 = a32_fst16 %0, %4\n"
	"  %6:i32 = a32_setcc #0, %0\n"
	"  %7:i32 = h_stctx r5, %6\n"
	"  %8:i32 = h_stctx r6, %4\n"
	"  %9:f64 = h_stctx f4.0, %2\n"
	"  %10 = h_exit #0\n";
	CHECK(parse_ra(f, live));
	u32 nmove = count_ops(f, OP_h_spill) + count_ops(f, OP_h_fill) + count_ops(f, OP_h_copy);
	CHECK(nmove == 0);
	//the f64 stays where its load put it : nothing moved it around the rows
	for (u32 i = 0; i < f.nseq; i++)
		if (f.n[f.seq[i]].op == OP_h_ldctx && f.n[f.seq[i]].ty == T_F64)
			CHECK(hr_cls(f.hreg[f.seq[i]][0]) == A32C_D);
	//the rows don't write the flags (the setcc reads the cmp's) , a call does
	CHECK(!(hopi(OP_a32_fld32).hf & (HF_WF | HF_CALL)) && !(hopi(OP_a32_fst16).hf & (HF_WF | HF_CALL)) && (hopi(OP_a32_evcall).hf & HF_WF));
	//the same w/ an evcall : the f64 has to be in d8-d15 (or move)
	static const char* call =
	"rgn @80003100 mtag=0x0000 props=0x82 host=a32\n"
	"b0 @80003100 succ=-,-\n"
	"  %0:i32 = h_ldctx r3\n"
	"  %1:i32 = h_ldctx r4\n"
	"  %2:f64 = h_ldctx f3.0\n"
	"  %3:i32 = a32_evcall %1\n"
	"  %4:i32 = h_stctx r6, %3\n"
	"  %5:f64 = h_stctx f4.0, %2\n"
	"  %6 = h_exit #0\n";
	static nfn g;
	CHECK(parse_ra(g, call));
	u32 gm = count_ops(g, OP_h_spill) + count_ops(g, OP_h_fill) + count_ops(g, OP_h_copy);
	for (u32 i = 0; i < g.nseq; i++)
		if (g.n[g.seq[i]].op == OP_h_ldctx && g.n[g.seq[i]].ty == T_F64)
			CHECK(gm || (hr_reg(g.hreg[g.seq[i]][0]) >= 8 && hr_reg(g.hreg[g.seq[i]][0]) < 16));
	//12 allocatable gprs , 11 values live across a store : its operands never get r12 (spills / fills instead)
	static char txt[4096];
	u32 o = snprintf(txt, sizeof(txt), "rgn @80003100 mtag=0x0000 props=0x82 host=a32\nb0 @80003100 succ=-,-\n");
	for (u32 i = 0; i < 13; i++)
		o += snprintf(txt + o, sizeof(txt) - o, "  %%%u:i32 = h_ldctx r%u\n", i, i + 3);
	o += snprintf(txt + o, sizeof(txt) - o, "  %%13 = a32_fst32 %%11, %%12\n");
	for (u32 i = 0; i < 11; i++)
		o += snprintf(txt + o, sizeof(txt) - o, "  %%%u:i32 = h_stctx r%u, %%%u\n", 14 + i, i + 3, i);
	snprintf(txt + o, sizeof(txt) - o, "  %%25 = h_exit #0\n");
	CHECK(parse_ra(f, txt));
	for (u32 i = 0; i < f.nseq; i++)
	{
		const irn& x = f.n[f.seq[i]];
		if (x.op == OP_a32_fst32)
			CHECK(hr_reg(f.hreg[val_id(x.a[0])][val_res(x.a[0])]) != A_R12 && hr_reg(f.hreg[val_id(x.a[1])][val_res(x.a[1])]) != A_R12);
	}
}

#if NGC_JIT_HOST && NGC_JIT_A32
//---- A32 : guest code on --cpu jit vs the interpreter ----
static u32 pa(u32 ea)
{
	return ea & 0x01FFFFFF;
}
struct runst
{
	u32 gpr[32];
	u32 cr[8];
	u32 pc, gp_fill, gp_bursts;
	u8 gp_buf[GP_BUF_SIZE];
	u8 data[0x200];//DATA + 0x100 ..
	u8 fifo[0x80];
};
static void snap(runst& s)
{
	gc_context* c = gc_ctx();
	memcpy(s.gpr, c->gpr, sizeof(s.gpr));
	memcpy(s.cr, c->cr, sizeof(s.cr));
	s.pc = c->pc;
	s.gp_fill = c->gp_fill;
	s.gp_bursts = c->gp_bursts;
	//(what is behind gp_fill is left from the last burst : not state)
	memcpy(s.gp_buf, c->gp_buf, GP_BUF_SIZE);
	if (s.gp_fill < GP_BUF_SIZE)
		memset(s.gp_buf + s.gp_fill, 0, GP_BUF_SIZE - s.gp_fill);
	g_copy_out(s.data, pa(DATA) + 0x100, sizeof(s.data));
	g_copy_out(s.fifo, 0x400000, sizeof(s.fifo));
}
//runs code at P0 to its 'b .' on core (twice w/ again : the second run w/o a reset , blocks and hints stay) , r5 =
//DATA , [DATA] = base , r6 / r7 given . the pi fifo at 0x400000 (the gather pipe's bursts)
static void prog(cpu_if* core, const u32* w, u32 n, u32 base, u32 r6, u32 r7, runst& s, bool again = false, bool fp = false)
{
	cpu_if* old = cpu;
	cpu = core;
	gc_reset(P0);
	for (u32 i = 0; i < n; i++)
		g_w32(pa(P0) + 4 * i, w[i]);
	g_w32(pa(DATA), base);
	for (u32 i = 0; i < 0x200; i += 4)
		g_w32(pa(DATA) + 0x100 + i, 0x01020304u * (i + 1));
	for (u32 i = 0; i < 0x80; i += 4)
		g_w32(0x400000 + i, 0);
	WriteMem32(0xCC00300C, 0x00400000);
	WriteMem32(0xCC003010, 0x00400060);
	WriteMem32(0xCC003014, 0x00400000);
	gc_context* c = gc_ctx();
	c->gpr[5] = DATA;
	c->gpr[6] = r6;
	c->gpr[7] = r7;
	if (fp)
	{
		//paired singles on , gqr0 = floats
		c->msr |= MSR_FP;
		c->spr_hid2 |= HID2_LSQE | HID2_PSE;
		mtag_update();
	}
	gc_set_test_mode(true, 200000);
	cpu->run();
	if (again)
	{
		c->pc = c->npc = P0;
		c->gpr[5] = DATA;
		c->gpr[6] = r6;
		c->gpr[7] = r7;
		cpu->run();
	}
	gc_set_test_mode(false, 0);
	snap(s);
	cpu = old;
	gc_reset(P0);
}
static bool same(const char* what, const runst& a, const runst& b)
{
	bool ok = memcmp(&a, &b, sizeof(a)) == 0;
	if (!ok)
	{
		printf("  %s : jit differs from the interpreter\n", what);
		for (u32 i = 0; i < 32; i++)
			if (a.gpr[i] != b.gpr[i])
				printf("    r%u %08X %08X\n", i, a.gpr[i], b.gpr[i]);
		if (memcmp(a.cr, b.cr, sizeof(a.cr)))
			printf("    cr differs\n");
		if (a.pc != b.pc || a.gp_fill != b.gp_fill || a.gp_bursts != b.gp_bursts)
			printf("    pc %08X %08X gp_fill %u %u bursts %u %u\n", a.pc, b.pc, a.gp_fill, b.gp_fill, a.gp_bursts, b.gp_bursts);
		if (memcmp(a.gp_buf, b.gp_buf, GP_BUF_SIZE) || memcmp(a.data, b.data, sizeof(a.data)) || memcmp(a.fifo, b.fifo, sizeof(a.fifo)))
		{
			printf("    gp_buf / data / fifo differ\n");
			for (u32 i = 0; i < sizeof(a.fifo); i++)
				if (a.fifo[i] != b.fifo[i])
				{
					printf("    fifo + %02X : %02X %02X\n", i, a.fifo[i], b.fifo[i]);
					break;
				}
			for (u32 i = 0; i < sizeof(a.data); i++)
				if (a.data[i] != b.data[i])
				{
					printf("    data + %02X : %02X %02X\n", i, a.data[i], b.data[i]);
					break;
				}
		}
	}
	return ok;
}
struct fmcase
{
	const char* name;
	const u32* w;
	u32 n, base, r6, r7;
	u8 faults;//the jit run faults (not ram)
	u8 fp;//--cpu jit w/ --fp fast (a32_sel_fp.cpp fmld ..)
};
static const u32 c_ram[] = { LWZ(4, 5, 0), STW(6, 4, 0), STH(6, 4, 6), STB(6, 4, 9), STW(6, 4, 13), LWZ(8, 4, 0), LHZ(9, 4, 6), LHA(10, 4, 6), LBZ(11, 4, 9), LWZ(12, 4, 13), LHZ(14, 4, 15), LHA(15, 4, 13), LBZ(16, 4, 0x1FF), STH(6, 4, 0x1FE), LHA(17, 4, 0x1FE), I_B_SELF };
static const u32 c_mmio[] = { LWZ(4, 5, 0), LHZ(3, 4, 0), LWZ(8, 4, 0x1004), LHA(9, 4, 2), LBZ(10, 4, 0x1007), I_B_SELF };
static const u32 c_gp[] = { LWZ(4, 5, 0), ADDI(6, 0, 16), MTCTR(6), STW(7, 4, 0), ADDI(7, 7, 0x111), BDNZ(-8), I_B_SELF };
static const u32 c_flags[] = { LWZ(4, 5, 0), CMPW(6, 7), LWZ(3, 4, 0), BEQ(8), ADDI(8, 0, 1), ADDI(9, 0, 1), I_B_SELF };
static const u32 c_one[] = { LWZ(4, 5, 0), LWZ(3, 4, 0), LHZ(8, 4, 2), STW(6, 4, 0), LBZ(9, 4, 3), I_B_SELF };
//single , double , pair : out to base and back , then next to where they came from
static const u32 c_fp[] = { LWZ(4, 5, 0), LFS(1, 5, 0x100), LFD(2, 5, 0x108), PSQ_L(3, 5, 0x110), STFS(1, 4, 0), STFD(2, 4, 8), PSQ_ST(3, 4, 16), LFS(4, 4, 0), LFD(5, 4, 8), PSQ_L(6, 4, 16), STFS(4, 5, 0x140), STFD(5, 5, 0x148), PSQ_ST(6, 5, 0x150), PSQ_ST(3, 5, 0x158), STFS(3, 5, 0x160), I_B_SELF };
static const u32 c_fpgp[] = { LWZ(4, 5, 0), LFS(1, 5, 0x100), LFD(2, 5, 0x108), PSQ_L(3, 5, 0x110), ADDI(6, 0, 8), MTCTR(6), STFS(1, 4, 0), PSQ_ST(3, 4, 0), STFD(2, 4, 0), BDNZ(-12), I_B_SELF };
#define NW(a) (u32)(sizeof(a) / sizeof(a[0]))
static const fmcase fcases[] = {
	{ "ram , all sizes , unaligned , signed", c_ram, NW(c_ram), DATA + 0x100, 0x89ABCDEF, 0, 0 },
	{ "ram , cached / uncached / physical", c_ram, NW(c_ram), 0xC0010100, 0x7654FEDC, 0, 0 },
	{ "ram , physical", c_ram, NW(c_ram), 0x00010100, 0x80018002, 0, 0 },
	{ "vi / pi registers", c_mmio, NW(c_mmio), 0xCC002000, 0, 0, 1 },
	{ "gather pipe , 16 stw in a loop", c_gp, NW(c_gp), 0xCC008000, 0, 0x01234567, 1 },
	{ "flags across a faulting load , eq", c_flags, NW(c_flags), 0xCC003004, 5, 5, 1 },
	{ "flags across a faulting load , ne", c_flags, NW(c_flags), 0xCC003004, 5, 6, 1 },
	{ "the guard : 0x7FFFFFFE , 4 bytes", c_one, NW(c_one), 0x7FFFFFFE, 0x11223344, 0, 1 },
	{ "physical 0x0C000000 (cp)", c_one, NW(c_one), 0x0C000000, 0x11223344, 0, 1 },
	{ "ram top , crossing", c_one, NW(c_one), 0x81800000 - 2, 0x55667788, 0, 1 },
	{ "segment 1 , unmapped", c_one, NW(c_one), 0x90000000, 0x55667788, 0, 1 },
	{ "fp fast , ram", c_fp, NW(c_fp), DATA + 0x180, 0, 0, 0, 1 },
	{ "fp fast , ram , physical", c_fp, NW(c_fp), 0x00010180, 0, 0, 0, 1 },
	{ "fp fast , ram , uncached", c_fp, NW(c_fp), 0xC0010180, 0, 0, 0, 1 },
	{ "fp fast , segment 1 , unmapped", c_fp, NW(c_fp), 0x90000000, 0, 0, 1, 1 },
	{ "fp fast , physical 0x0C000000 (cp)", c_fp, NW(c_fp), 0x0C000000, 0, 0, 1, 1 },
	{ "fp fast , gather pipe", c_fpgp, NW(c_fpgp), 0xCC008000, 0, 0, 1, 1 },
};

static void t_run()
{
	cpu_if* jt = GetJit();
	bool own = cpu != jt;
	if (own && !jt->init())
	{
		CHECK(false);
		return;
	}
	CHECK(rt_fm_on || getenv("NGC_JIT_FORCECHECK"));
	if (!rt_fm_on)
	{
		printf("  fm : no fastmem (NGC_JIT_FORCECHECK) , the runs compare the check form\n");
	}
	for (u32 k = 0; k < sizeof(fcases) / sizeof(fcases[0]); k++)
	{
		const fmcase& x = fcases[k];
		static runst a, b;
		memset(&a, 0, sizeof(a));
		memset(&b, 0, sizeof(b));
		//0xC ram : the 2 gb window's unmapped half
		bool xf = x.faults || ((x.base & 0x40000000) && gmem_window_size() >= 0x80000000u);
		prog(GetInterpreter(), x.w, x.n, x.base, x.r6, x.r7, a, false, x.fp);
		u64 f0 = rt_st.fm_faults, e0 = rt_st.fm_emitted;
		jit_fp_fast = x.fp;
		prog(jt, x.w, x.n, x.base, x.r6, x.r7, b, false, x.fp);
		jit_fp_fast = false;
		u64 d1 = rt_st.fm_faults - f0;
		CHECK(same(x.name, a, b));
		if (rt_fm_on)
		{
			CHECK(rt_st.fm_emitted > e0);
			CHECK((d1 != 0) == xf);
		}
		//twice w/o a reset in between : the faulting sites got hinted , their blocks retired , the second run is the
		//check form there (no new faults)
		if (xf && rt_fm_on)
		{
			static runst a2, b2;
			memset(&a2, 0, sizeof(a2));
			memset(&b2, 0, sizeof(b2));
			prog(GetInterpreter(), x.w, x.n, x.base, x.r6, x.r7, a2, true, x.fp);
			u64 r0 = rt_st.retired, s0 = rt_st.fm_sites, f1 = rt_st.fm_faults;
			jit_fp_fast = x.fp;
			prog(jt, x.w, x.n, x.base, x.r6, x.r7, b2, true, x.fp);
			jit_fp_fast = false;
			CHECK(same(x.name, a2, b2));
			CHECK(rt_st.retired > r0 && rt_st.fm_sites > s0 && rt_st.fm_faults - f1 == d1);
		}
	}
	if (own)
		jt->term();
}

//---- A32 : hand emitted , the resume keeps flags , d8 / d20 , lr , the other gprs ----
static rt_bld bld;
static nfn F;
static void t_resume()
{
	if (!rt_init())
	{
		CHECK(false);
		return;
	}
	CHECK(rt.s_fmslow != 0);
	u8 fm0 = rt_fm_on;
	for (u32 eq = 0; eq < 2; eq++)
	{
		static const u32 w[] = { LHZ(3, 4, 0), I_B_SELF };
		nfn_init(F, ar);
		F.pc0 = P0;
		F.mtag = gc_ctx()->mtag;
		for (u32 i = 0; i < 2; i++)
		{
			g_w32(pa(P0) + 4 * i, w[i]);
			F.g[i].gpc = P0 + 4 * i;
			F.g[i].word = w[i];
			F.g[i].gop = (u16)gisa::decode(w[i]);
			F.g[i].ofs = (u8)i;
		}
		F.ng = 2;
		rt_flush();
		CHECK(rt_begin(bld, F, 0));
		cbuf& c = bld.cb;
		rt_a32_gblk(bld, P0, 2, NIR_NOSMAP);
		//r4 = the vi's first register , values in r0-r9 , lr , d8 , d20 , the flags of a compare
		a_movk(c, A_R4, 0xCC002000);
		for (u32 r = 0; r < 10; r++)
			if (r != 4)
				a_movk(c, r, 0x1000 + r);
		a_movk(c, A_LR, 0xABCD1234);
		a_vmov_drr(c, 8, A_R1, A_R2);
		a_vmov_drr(c, 20, A_R2, A_R3);
		a_cmp(c, A_R5, a_reg(eq ? A_R5 : A_R8));
		//the fm row : bic ip , r4 ; sub ip , r11 , ip ; ldrh r6 , [ip , #2]
		a_bic(c, A32_IP, A_R4, a_imm(gmem_ea_mask()));
		a_sub(c, A32_IP, A32_BASE, a_reg(A32_IP));
		rt_a32_fmsite(bld, OP_ld16, 0, T_I32, 0, 2, A_R4, A_R6, 2, true);
		a_ldrh(c, A_R6, A32_IP, 2);
		//moveq r7 , #77 ; the rest to the context
		a_mov(c, A_R7, a_imm(77), AC_EQ);
		static const u8 keep[] = { A_R0, A_R1, A_R2, A_R3, A_R4, A_R5, A_R6, A_R7, A_R8, A_R9, A_LR };
		for (u32 i = 0; i < sizeof(keep); i++)
			a_str(c, keep[i], A32_BASE, CTX_OFS(gpr) + 4 * (10 + i));
		a_vmov_rrd(c, A_R0, A_R1, 8);
		a_str(c, A_R0, A32_BASE, CTX_OFS(gpr) + 4 * 21);
		a_str(c, A_R1, A32_BASE, CTX_OFS(gpr) + 4 * 22);
		a_vmov_rrd(c, A_R0, A_R1, 20);
		a_str(c, A_R0, A32_BASE, CTX_OFS(gpr) + 4 * 23);
		a_str(c, A_R1, A32_BASE, CTX_OFS(gpr) + 4 * 24);
		rt_a32_exit(bld, EK_FIXED, P0 + 4, 1);
		jblock* j = rt_end(bld);
		CHECK(j && j->nfm == 1);
		if (!j)
			break;
		gc_context* x = gc_ctx();
		x->pc = x->npc = P0;
		x->scyc = 1000;
		x->snext = 100000;
		u16 want = ReadMem16(0xCC002000);
		u64 f0 = rt_st.fm_faults;
		u32 ek;
		CHECK(rt_step(&ek) == RT_DONE && x->pc == P0 + 4);
		CHECK(rt_st.fm_faults == f0 + 1 && j->dead && hint_has(P0, HINT_SLOWMEM));
		for (u32 r = 0; r < 10; r++)
			CHECK(x->gpr[10 + r] == (r == 4 ? 0xCC002000u : r == 6   ? (u32)want
			                                                : r == 7 ? (eq ? 77u : 0x1007u)
			                                                         : 0x1000 + r));
		CHECK(x->gpr[20] == 0xABCD1234);
		CHECK(x->gpr[21] == 0x1001 && x->gpr[22] == 0x1002 && x->gpr[23] == 0x1002 && x->gpr[24] == 0x1003);
		//time : the block charged 2 , the exit refunds the 'b .'
		CHECK(x->scyc == 1001);
		hint_clear();
	}
	rt_flush();
	rt_fm_on = fm0;
	rt_term();
}

//---- A32 : a fault outside translated code still kills (the handler chains to the default action) ----
static void t_kill()
{
	if (!rt_init())
	{
		CHECK(false);
		return;
	}
	fflush(stdout);
	pid_t p = fork();
	if (p == 0)
	{
		//the window's mmio part : PROT_NONE
		volatile u32* q = (volatile u32*)(void*)(mem_base - 0x0C000000);
		u32 v = *q;
		_exit((int)(v & 1) + 3);
	}
	int st = 0;
	CHECK(p > 0 && waitpid(p, &st, 0) == p);
	CHECK(WIFSIGNALED(st) && WTERMSIG(st) == SIGSEGV);
	rt_term();
}
#endif

static int t_fm()
{
	fails = 0;
	if (!ar)
		ar = nir_arena_new();
	t_hint_full();
	t_sel();
	t_ra();
#if NGC_JIT_HOST && NGC_JIT_A32
	if (gmem_window_size() >= 0x40000000u)
	{
		t_resume();
		t_kill();
		t_run();
	}
	else
		printf("  fm : no 1 gb window , the A32 runs skipped\n");
#else
	printf("  fm : not an A32 host , the runs skipped\n");
#endif
	return fails;
}
UNIT_TEST(jit_fm, t_fm);
