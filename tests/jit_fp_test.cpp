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
static void tw_vals(u32 gop, u32* word, bool mem)
{
	//a dot product's end : a = b , half of the time
	if ((gop == gisa::GOP_ps_sum0 || gop == gisa::GOP_ps_sum1) && (fz_rnd() & 1))
		*word = (*word & ~0xF800u) | ((*word >> 5) & 0xF800);
	gc_context* c = gc_ctx();
	bool in = gop == gisa::GOP_fctiwx || gop == gisa::GOP_fctiwzx;
	for (u32 i = 0; i < 64; i++)
	{
		s32 k = (s32)(fz_rnd() & 0xFFF) - 2048;
		f64 v = in ? (k ? k : 1) : k / 4.0;
		memcpy((i & 1) ? &c->fpr[i >> 1].ps1 : &c->fpr[i >> 1].ps0, &v, 8);
	}
	//no nans , big ones , in what lfs / psq_l read
	for (u32 a = FZ_WIN & 0x1FFFFFFF; mem && a < (FZ_WIN & 0x1FFFFFFF) + FZ_WIN_SIZE; a += 4)
		g_w32(a, g_r32(a) & 0xBFFFFFFF);
	c->fpden[0] = c->fpden[1] = 0;
	c->fpscr &= ~(FPSCR_RN | FPSCR_VE | FPSCR_OE | FPSCR_UE | FPSCR_ZE | FPSCR_XE);
	fesetround(FE_TONEAREST);
	if (!(gisa::desc(gop).flags & (gisa::F_LOAD | gisa::F_STORE)))
		*word &= ~1u;
	else
	{
		//aligned : the interpreter takes the exception fast leaves out (t_unal has the others)
		for (u32 i = 0; i < 32; i++)
			c->gpr[i] &= ~3u;
		if ((*word >> 26) != 31 && (*word >> 26) != 4)
			*word &= ~3u;
	}
	//(255 gqr sets are known by the mode tag , w/ the table full psq is the interpreter's)
	mtag_reset();
}
static void tw_fast(u32 gop, u32* word, u32 it)
{
	tw_vals(gop, word, true);
}
//the same , what memory holds in 2^-7 .. 1 : products of a few of them are no denormals
static u32 seq_it;
static void tw_seq(u32 gop, u32* word, u32 it)
{
	//(the window once per state , not per insn)
	bool first = it != seq_it;
	seq_it = it;
	tw_vals(gop, word, first);
	for (u32 a = FZ_WIN & 0x1FFFFFFF; first && a < (FZ_WIN & 0x1FFFFFFF) + FZ_WIN_SIZE; a += 4)
		g_w32(a, (g_r32(a) & 0x83FFFFFF) | 0x3C000000);
}
static f64& fpv(u32 i, u32 l)
{
	return *(f64*)(l ? &gc_ctx()->fpr[i].ps1 : &gc_ctx()->fpr[i].ps0);
}
static u32 iform(u32 op, u32 d, u32 a, u32 i)
{
	return (op << 26) | (d << 21) | (a << 16) | (i & 0xFFFF);
}
#define FA (FZ_WIN + 0x8000)
//an int's double the compilers' way : 0x43300000 : i ^ 80000000 stored , lfd , - 2^52 + 2^31 w/ fsubs
static void set_i2f(u32 it)
{
	tw_fast(gisa::GOP_faddsx, &it, 0);
	gc_ctx()->gpr[28] = FA;
	gc_ctx()->gpr[5] = 0x43300000;
	fpv(2, 0) = 4503601774854144.0;
}
static u32 t_i2f(const fz_cfg& c)
{
	const u32 w[] = {
		0x6CC78000,//xoris r7 , r6 , 8000
		iform(36, 7, 28, 12),//stw r7 , 12(r28)
		iform(36, 5, 28, 8),//stw r5 , 8(r28)
		iform(50, 1, 28, 8),//lfd f1 , 8(r28)
		0xEC011028,//fsubs f0 , f1 , f2
		0xEC600032,//fmuls f3 , f0 , f0
		iform(52, 3, 28, 16),//stfs f3 , 16(r28)
		iform(36, 6, 28, 8),//stw r6 , 8(r28)
		iform(36, 5, 28, 12),//stw r5 , 12(r28)
		iform(50, 4, 28, 8),//lfd f4 , 8(r28)
		iform(48, 0, 28, 16),//lfs f0 , 16(r28) (f0's ps1 : the hw's is of the cut operands , fast has ps0's)
	};
	return fz_fixed(w, sizeof(w) / 4, set_i2f, c);
}
//any alignment works , no exception
static u32 t_unal(bool jit)
{
	u32 bad = 0;
	gc_context* x = gc_ctx();
	for (u32 o = 0; o < 4; o++)
	{
		fz_state();
		u32 it = 0;
		tw_fast(gisa::GOP_faddsx, &it, 0);
		x->spr_gqr[0] = 0;
		mtag_reset();
		x->gpr[3] = FA + o;
		x->gpr[4] = FA + 0x100 + o;
		f64 d = 1234.5678901, s = -2.75, p0 = 0.5, p1 = 1e10f;
		u64 db;
		memcpy(&db, &d, 8);
		for (u32 i = 0; i < 8; i++)
			g_w8((FA & 0x1FFFFFFF) + o + i, (u8)(db >> (56 - i * 8)));
		f32 v[3] = { (f32)s, (f32)p0, (f32)p1 };
		for (u32 i = 0; i < 12; i++)
		{
			u32 b;
			memcpy(&b, &v[i >> 2], 4);
			g_w8((FA & 0x1FFFFFFF) + o + 8 + i, (u8)(b >> (24 - (i & 3) * 8)));
		}
		const u32 w[] = {
			iform(50, 1, 3, 0),//lfd
			iform(48, 2, 3, 8),//lfs
			iform(56, 3, 3, 12),//psq_l
			iform(54, 1, 4, 0),//stfd
			iform(52, 2, 4, 8),//stfs
			iform(60, 3, 4, 12),//psq_st
			iform(46, 30, 3, 0),//lmw r30
			iform(47, 30, 4, 20),//stmw r30
		};
		if (!fz_exec(w, sizeof(w) / 4, jit))
			return bad + 1;
		bool ok = x->pc == FZ_PC + sizeof(w) && fpv(1, 0) == d && fpv(2, 0) == s && fpv(2, 1) == s && fpv(3, 0) == p0 && fpv(3, 1) == p1;
		ok &= x->gpr[30] == (u32)(db >> 32) && x->gpr[31] == (u32)db;
		for (u32 i = 0; i < 28; i++)
			ok &= g_r8((FA & 0x1FFFFFFF) + 0x100 + o + i) == g_r8((FA & 0x1FFFFFFF) + o + i % 20);
		if (!ok)
		{
			printf("  jit_fp unaligned%s + %u : wrong (pc %08X , srr0 %08X)\n", jit ? " , jit" : "", o, x->pc, x->spr_srr0);
			bad++;
		}
	}
	return bad;
}
//the edges (nans , inf , denormals , doubles) through every op : it only has to come out at the next insn
static u32 t_edges(bool jit)
{
	u32 bad = 0;
	for (u32 g = 0; g < gisa::GOP_COUNT; g++)
	{
		const gisa::op_desc& d = gisa::desc(g);
		if (!lift_table.f[g] || !(d.flags & gisa::F_FPU) || (d.flags & (gisa::F_LOAD | gisa::F_STORE)))
			continue;
		for (u32 it = 0; it < 24; it++)
		{
			fz_state();
			u32 w = fz_word(g);
			if (!w)
				break;
			tw_fp(g, &w, it);
			gc_ctx()->fpscr &= ~(FPSCR_VE | FPSCR_OE | FPSCR_UE | FPSCR_ZE | FPSCR_XE);
			w &= ~1u;
			if (gisa::decode(w) != g)
				continue;
			if (!fz_exec(&w, 1, jit) || gc_ctx()->pc != FZ_PC + 4)
			{
				if (!bad)
					printf("  jit_fp edges : %08X (%s) pc %08X\n", w, d.name, gc_ctx()->pc);
				bad++;
			}
		}
	}
	return bad;
}
static bool fast_op(u32 g)
{
	using namespace gisa;
	//estimates : not the hw's
	return lift_table.f[g] && (desc(g).flags & F_FPU) && g != GOP_fresx && g != GOP_frsqrtex && g != GOP_ps_res && g != GOP_ps_rsqrte;
}
//--fp safe , fast
static u32 fast_run(fz_cfg c, u32 tier)
{
	c.tweak = tw_fast;
	c.nofpscr = true;
	c.iters = 40;
	jit_fp_set(tier);
	u32 bad = 0, n = 0;
	for (u32 g = 0; g < gisa::GOP_COUNT; g++)
		if (fast_op(g) && (!getenv("NGC_FP_ONLY") || !strcmp(getenv("NGC_FP_ONLY"), gisa::desc(g).name)))
		{
			u32 b = fz_op(g, c);
			if (b)
				printf("  jit_fp %s : %s %u mismatches\n", jit_fp_name(), gisa::desc(g).name, b);
			bad += b;
			n++;
		}
	//values crossing insns , all of them singles : every op here rounds once , to the same f32
	using namespace gisa;
	static const u32 ops[] = { GOP_faddsx, GOP_fsubsx, GOP_fmulsx, GOP_frspx, GOP_ps_add, GOP_ps_sub, GOP_ps_mul, GOP_ps_muls0, GOP_ps_muls1, GOP_ps_sum0, GOP_ps_sum1, GOP_ps_merge00, GOP_ps_merge01, GOP_ps_merge10, GOP_ps_merge11, GOP_ps_neg, GOP_ps_abs, GOP_ps_mr, GOP_ps_sel, GOP_fselx, GOP_fmrx, GOP_fnegx, GOP_fabsx, GOP_fnabsx, GOP_fcmpu, GOP_fcmpo, GOP_ps_cmpo0, GOP_ps_cmpu1, GOP_lfs, GOP_stfs, GOP_stfd, GOP_lfsu, GOP_lfsx, GOP_stfsx, GOP_stfdx, GOP_psq_st };
	if (!getenv("NGC_FP_ONLY"))
	{
		c.tweak = tw_seq;
		c.iters = c.jit ? 400 : 150;
		u32 b = 0;
		for (u32 len = 2; len <= 16; len *= 2)
		{
			seq_it = 0xFFFFFFFF;
			b += fz_seq(ops, sizeof(ops) / 4, len, c);
		}
		c.iters = 40;
		u32 i = t_i2f(c), u = t_unal(false), e = t_edges(false);
		if (c.jit)
		{
			u += t_unal(true);
			e += t_edges(true);
		}
		printf("  jit_fp %s%s : sequences %u , int to float %u , unaligned %u , edges %u bad\n", jit_fp_name(), c.jit ? " , jit" : "", b, i, u, e);
		bad += b + i + u + e;
	}
	printf("  jit_fp %s%s : %u ops , %u mismatches\n", jit_fp_name(), c.jit ? " , jit" : "", n, bad);
	jit_fp_set(FP_EXACT);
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
	bad += fast_run(c, FP_SAFE);
	bad += fast_run(c, FP_FAST);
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
		jb += fast_run(c, FP_SAFE);
		jb += fast_run(c, FP_FAST);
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
