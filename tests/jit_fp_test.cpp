//lift_fp module : the fp / ps lifters (src/gc/jit/lift_fp.cpp , ops_fp.def) against the interpreter , fz_op per
//lifted op w/ the fpr values steered to the edges of the fast paths : mostly single values , +-0 , denormals (marked
//or not) , nan snan inf , the exponents around the single range , halfway tails , fpscr xx set / clear , rn 0 / != 0
#include "unit.h"
#include "jit_fuzz.h"
#include "gc/gc.h"
#include "gc/gc_context.h"
#include "gc/mem/gmem.h"
#include "gc/gekko/mtag.h"
#include "gc/gekko/bits.h"
#include "gc/jit/lift.h"
#include "gc/jit/jit.h"
#include "gc/jit/rt.h"
#include "gc/jit/jit_hint.h"
#include "gc/jit/a32.h"
#include <fenv.h>

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d : %s\n",__FILE__,__LINE__,#c); } } while(0)

//an f64 at an edge , or a random single
static u64 edge()
{
	static const u32 ex[] = { 0, 1, 874, 896, 897, 898, 1023, 1149, 1150, 1151, 0x7FE, 0x7FF };
	u64 m = ((u64)fz_rnd() << 32 | fz_rnd()) & 0xFFFFFFFFFFFFFull;
	u64 s = (u64)(fz_rnd() & 1) << 63;
	switch (fz_rnd() & 15)
	{
	case 0:
		return s;
	case 1:
		return s | ((u64)ex[fz_rnd() % 12] << 52) | m;
	case 2:
		return s | ((u64)ex[fz_rnd() % 12] << 52) | (m & ~0x1FFFFFFFull);
	case 3:
		//halfway tail
		return s | ((u64)(1000 + (fz_rnd() & 63)) << 52) | (m & ~0x1FFFFFFFull) | 0x10000000;
	case 4:
		return s | ((u64)(1023 + (fz_rnd() % 40)) << 52) | (m & 0xFFFFFE0000000ull);
	default: {
		//a single , mostly near 1
		u32 e = (fz_rnd() & 3) ? 1000 + (fz_rnd() % 48) : 898 + (fz_rnd() % 252);
		return s | ((u64)e << 52) | (m & ~0x1FFFFFFFull);
	}
	}
}

static void tw_fp(u32 gop, u32* word, u32 it)
{
	gc_context* c = gc_ctx();
	for (u32 i = 0; i < 32; i++)
	{
		u64 a = edge(), b = (fz_rnd() & 3) ? edge() : a;
		if ((fz_rnd() & 7) == 0)
			b = a & ~0x1FFFFFFFull;
		memcpy(&c->fpr[i].ps0, &a, 8);
		memcpy(&c->fpr[i].ps1, &b, 8);
	}
	c->fpden[0] = fz_rnd();
	c->fpden[1] = fz_rnd();
	u32 f = c->fpscr;
	if (fz_rnd() & 1)
		f &= ~(FPSCR_FX | FPSCR_XX);
	else
		f |= FPSCR_XX;
	if (fz_rnd() & 1)
		f &= ~FPSCR_RN;
	//ni on and off w/ native code (no enables) half of the time
	if (fz_rnd() & 1)
		f &= ~(FPSCR_VE | FPSCR_OE | FPSCR_UE | FPSCR_ZE | FPSCR_XE);
	f = (fz_rnd() & 1) ? f | FPSCR_NI : f & ~FPSCR_NI;
	c->fpscr = f;
	//the host rounds as fpscr[rn] says (fpscr_sync_host)
	static const int rm[4] = { FE_TONEAREST, FE_TOWARDZERO, FE_UPWARD, FE_DOWNWARD };
	fesetround(rm[f & FPSCR_RN]);
	//no Rc mostly (Rc = 1 : interp)
	if (gisa::desc(gop).flags & gisa::F_FPU && !(gisa::desc(gop).flags & (gisa::F_LOAD | gisa::F_STORE)) && (fz_rnd() & 3))
		*word &= ~1u;
	mtag_update();
}

//--fp fast : values where one rounding or two make no difference (small , 2 bits of fraction ; ints for fctiw : no -0) ,
//so the interpreter's results , without the fpscr's
static void tw_fast(u32 gop, u32* word, u32 it)
{
	gc_context* c = gc_ctx();
	bool in = gop == gisa::GOP_fctiwx || gop == gisa::GOP_fctiwzx;
	for (u32 i = 0; i < 64; i++)
	{
		s32 k = (s32)(fz_rnd() & 0xFFF) - 2048;
		f64 v = in ? (k ? k : 1) : k / 4.0;
		memcpy((i & 1) ? &c->fpr[i >> 1].ps1 : &c->fpr[i >> 1].ps0, &v, 8);
	}
	//no nans , big ones , in what lfs / psq_l read
	for (u32 a = FZ_WIN & 0x1FFFFFFF; a < (FZ_WIN & 0x1FFFFFFF) + FZ_WIN_SIZE; a += 4)
		g_w32(a, g_r32(a) & 0xBFFFFFFF);
	c->fpden[0] = c->fpden[1] = 0;
	c->fpscr &= ~(FPSCR_RN | FPSCR_VE | FPSCR_OE | FPSCR_UE | FPSCR_ZE | FPSCR_XE);
	fesetround(FE_TONEAREST);
	if (!(gisa::desc(gop).flags & (gisa::F_LOAD | gisa::F_STORE)))
		*word &= ~1u;
	mtag_update();
}
static bool fast_op(u32 g)
{
	using namespace gisa;
	//estimates : not the hw's
	return lift_table.f[g] && (desc(g).flags & F_FPU) && g != GOP_fresx && g != GOP_frsqrtex && g != GOP_ps_res && g != GOP_ps_rsqrte;
}
static u32 fast_run(fz_cfg c)
{
	c.tweak = tw_fast;
	c.nofpscr = true;
	c.iters = 40;
	jit_fp_fast = true;
	u32 bad = 0, n = 0;
	for (u32 g = 0; g < gisa::GOP_COUNT; g++)
		if (fast_op(g) && (!getenv("NGC_FP_ONLY") || !strcmp(getenv("NGC_FP_ONLY"), gisa::desc(g).name)))
		{
			u32 b = fz_op(g, c);
			if (b)
				printf("  jit_fp fast : %s %u mismatches\n", gisa::desc(g).name, b);
			bad += b;
			n++;
		}
	jit_fp_fast = false;
	printf("  jit_fp fast%s : %u ops , %u mismatches\n", c.jit ? " , jit" : "", n, bad);
	return bad;
}

//NGC_FP_ONLY=<name> : that op only (and verbose)
static const char* only;
static bool mine(u32 g)
{
	const gisa::op_desc& o = gisa::desc(g);
	return lift_table.f[g] && (o.flags & gisa::F_FPU) && (!only || !strcmp(only, o.name));
}

static int t_jit_fp()
{
	fails = 0;
	gc_reset(0x80003100);
	lift_init();
	fz_cfg c;
	fz_default(c);
	c.iters = 400;
	c.tweak = tw_fp;
	c.verbose = 0;
	only = getenv("NGC_FP_ONLY");
	if (only)
	{
		c.verbose = 2;
		jit_debug_env();
	}
	u32 bad = 0, n = 0;
	for (u32 g = 0; g < gisa::GOP_COUNT; g++)
		if (mine(g))
		{
			u32 b = fz_op(g, c);
			if (b)
				printf("  jit_fp : %s %u mismatches\n", gisa::desc(g).name, b);
			bad += b;
			n++;
		}
	printf("  jit_fp : %u ops , %u mismatches\n", n, bad);
	CHECK(n >= 60 || only);
	CHECK(bad == 0);
	//sequences : values cross insns
	using namespace gisa;
	static const u32 ops[] = { GOP_faddsx, GOP_fsubsx, GOP_fmulsx, GOP_fmaddsx, GOP_fnmsubsx, GOP_frspx, GOP_ps_add, GOP_ps_mul, GOP_ps_madd, GOP_ps_muls0, GOP_ps_madds1, GOP_ps_sum0, GOP_ps_sum1, GOP_ps_merge01, GOP_ps_merge10, GOP_ps_neg, GOP_fmrx, GOP_fnegx, GOP_faddx, GOP_fmulx, GOP_fcmpu, GOP_ps_cmpo0, GOP_fctiwzx, GOP_lfs, GOP_stfs, GOP_lfd, GOP_stfd, GOP_lfsu, GOP_stfdx };
	c.iters = 100;
	for (u32 len = 2; len <= 16; len *= 2)
		bad += fz_seq(ops, sizeof(ops) / 4, len, c);
	CHECK(bad == 0);
	bad += fast_run(c);
	CHECK(bad == 0);
	//the jit (A32 hosts w/ a runtime)
	bool a32 = jit_host().hd == &kA32;
	bool own = a32 && !rt_ready();
	if (a32 && (rt_ready() || rt_init()))
	{
		u64 r0 = fz_jit_runs, s0 = fz_jit_skips;
		c.nprof = 1;
		c.prof[0] = &kIrint;
		c.jit = true;
		c.iters = getenv("NGC_FP_ITERS") ? atoi(getenv("NGC_FP_ITERS")) : 150;
		u32 jb = 0;
		for (u32 g = 0; g < gisa::GOP_COUNT; g++)
			if (mine(g))
				jb += fz_op(g, c);
		for (u32 len = 2; len <= 16; len *= 2)
			jb += fz_seq(ops, sizeof(ops) / 4, len, c);
		jb += fast_run(c);
		printf("  jit_fp jit : %llu runs , %llu skipped , %u mismatches\n", (unsigned long long)(fz_jit_runs - r0), (unsigned long long)(fz_jit_skips - s0), jb);
		CHECK(jb == 0);
		CHECK(fz_jit_skips == s0);
		if (own)
			rt_term();
	}
	printf("  jit_fp : %u HINT_FPX sites\n", hint_count(HINT_FPX));
	gc_reset(0x80003100);
	return fails;
}
UNIT_TEST(jit_fp, t_jit_fp);
