//differential op fuzz harness (see jit_fuzz.h)
//no regs.h here : its register name macros would hit the gc_context member names the compare uses
#include "jit_fuzz.h"
#include "gc/gc_context.h"
#include "gc/mem/gmem.h"
#include "gc/gekko/spr.h"
//spr numbers only
#undef spr
#include "gc/gekko/cpu_ops.h"
#include "gc/gekko/mtag.h"
#include "gc/jit/region.h"
#include "gc/jit/irint.h"
#include "gc/jit/jit_hint.h"
#include "gc/jit/jit.h"
#include "gc/jit/rt.h"
#include <cfenv>

u64 fz_jit_runs, fz_jit_skips;

static u32 rs = 1;
u32 fz_seed(u32 s)
{
	u32 was = rs;
	rs = s;
	return was;
}
u32 fz_rnd()
{
	u32 x = rs;
	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	return rs = x;
}

void fz_default(fz_cfg& c)
{
	memset(&c, 0, sizeof(c));
	c.iters = 200;
	c.seed = 1;
	c.prof[0] = &kIrintNoOpt;
	c.prof[1] = &kIrint;
	c.nprof = 2;
	c.verbose = 1;
	c.max_report = 4;
}

//---- state ----
static const u32 e32[] = { 0, 1, 2, 3, 0xFFFFFFFF, 0xFFFFFFFE, 0x80000000, 0x7FFFFFFF, 0x80000001, 0xFFFF, 0x8000, 0x7FFF, 0xFFFF8000, 0x10000, 31, 32, 33, 63, 64 };
static u32 r32()
{
	switch (fz_rnd() & 3)
	{
	case 0:
		return e32[fz_rnd() % (sizeof(e32) / 4)];
	case 1:
		return fz_rnd() & 0xFF;
	}
	return fz_rnd();
}
static const u64 ef[] = { 0, 0x8000000000000000ull, 0x3FF0000000000000ull, 0xBFF0000000000000ull, 0x7FF0000000000000ull, 0xFFF0000000000000ull, 0x7FF8000000000000ull, 0x7FF4000000000000ull, 0xFFFC000000000001ull, 1, 0x800FFFFFFFFFFFFFull, 0x3810000000000000ull, 0x36A0000000000000ull, 0x47EFFFFFE0000000ull, 0x47F0000000000000ull, 0x4330000000000000ull, 0x41E0000000000000ull, 0xC1E0000000000000ull };
static u64 rf64()
{
	u64 v = ((u64)fz_rnd() << 32) | fz_rnd();
	switch (fz_rnd() % 4)
	{
	case 0:
		return ef[fz_rnd() % (sizeof(ef) / 8)];
	case 1:
		//f32 representable
		v &= ~0x1FFFFFFFull;
		break;
	}
	//exponent near 1
	u64 e = 1023 - 40 + fz_rnd() % 80;
	return (v & 0x800FFFFFFFFFFFFFull) | (e << 52);
}

static void fz_fpscr_host(u32 v)
{
	static const int rm[4] = { FE_TONEAREST, FE_TOWARDZERO, FE_UPWARD, FE_DOWNWARD };
	fesetround(rm[v & FPSCR_RN]);
}

void fz_state()
{
	gc_context* c = gc_ctx();
	for (u32 i = 0; i < 32; i++)
	{
		c->gpr[i] = r32();
		u64 a = rf64(), b = rf64();
		memcpy(&c->fpr[i].ps0, &a, 8);
		memcpy(&c->fpr[i].ps1, &b, 8);
	}
	for (u32 i = 0; i < 8; i++)
	{
		u32 v = fz_rnd();
		c->cr[i].bit0 = v & 1;
		c->cr[i].bit1 = (v >> 1) & 1;
		c->cr[i].bit2 = (v >> 2) & 1;
		c->cr[i].bit3 = (v >> 3) & 1;
	}
	u32 x = fz_rnd();
	c->xer.so = x & 1;
	c->xer.ov = (x >> 1) & 1;
	c->xer.ca = (x >> 2) & 1;
	c->xer.byte_count = (x >> 3) & 0x7F;
	c->spr_lr = r32();
	c->spr_ctr = (fz_rnd() & 1) ? fz_rnd() & 0xF : r32();
	c->spr_srr0 = r32();
	c->spr_srr1 = r32();
	for (u32 i = 0; i < 8; i++)
		c->spr_gqr[i] = fz_rnd() & 0x3F073F07;
	for (u32 i = 0; i < 4; i++)
		c->spr[SPR_SPRG0 + i] = r32();
	c->spr_hid2 = HID2_LSQE | HID2_WPE | HID2_PSE;
	c->msr = MSR_FP | MSR_IR | MSR_DR | MSR_RI | MSR_ME;
	//status bits random , enables mostly off (the mode the dynarec compiles fp code for)
	u32 f = fz_rnd() & 0xFFF7FF03;
	if (fz_rnd() & 3)
		f &= ~(FPSCR_VE | FPSCR_OE | FPSCR_UE | FPSCR_ZE | FPSCR_XE | FPSCR_NI);
	else
		f |= fz_rnd() & 0xFC;
	c->fpscr = f;
	fz_fpscr_host(f);
	c->resv_valid = fz_rnd() & 1;
	c->resv_addr = FZ_WIN + (fz_rnd() & 0x1FFE0);
	mtag_gqr_changed();
	mtag_update();
	u8* w = gptr(FZ_WIN & 0x01FFFFFF, FZ_WIN_SIZE);
	for (u32 i = 0; i < FZ_WIN_SIZE; i += 4)
	{
		u32 v = fz_rnd();
		memcpy(w + i, &v, 4);
	}
}

//---- snapshots ----
#define CPU_BYTES offsetof(gc_context, cp)
struct snap
{
	u8 ctx[CPU_BYTES];
	u8 win[FZ_WIN_SIZE];
};
static snap s0, s1, s2;
static void take(snap& s)
{
	memcpy(s.ctx, gc_ctx(), CPU_BYTES);
	memcpy(s.win, gptr(FZ_WIN & 0x01FFFFFF, FZ_WIN_SIZE), FZ_WIN_SIZE);
}
static void put(const snap& s)
{
	memcpy(gc_ctx(), s.ctx, CPU_BYTES);
	memcpy(gptr(FZ_WIN & 0x01FFFFFF, FZ_WIN_SIZE), s.win, FZ_WIN_SIZE);
	fz_fpscr_host(gc_ctx()->fpscr);
}

//named fields for the diff , in context order
struct cfield
{
	const char* name;
	u32 ofs, size, n;
};
#define CF(f, cnt) { #f, (u32)offsetof(gc_context, f), (u32)(sizeof(((gc_context*)0)->f) / (cnt)), cnt }
static const cfield cfields[] = {
	CF(fpr, 32), CF(fpden, 2), CF(gpr, 32), CF(cr, 8), CF(xer, 1), CF(pc, 1), CF(npc, 1), CF(msr, 1), CF(fpscr, 1), CF(cnt, 1), CF(exc_pending, 1), CF(resv_addr, 1), CF(resv_valid, 1), CF(spr_lr, 1), CF(spr_ctr, 1), CF(spr_srr0, 1), CF(spr_srr1, 1), CF(spr_gqr, 8), CF(spr_hid2, 1), CF(spr_wpar, 1), CF(scyc, 1), CF(snext, 1), CF(mtag, 1), CF(sr, 16), CF(tb_ofs, 1), CF(dec_tick, 1), CF(dec_base, 1), CF(gp_fill, 1), CF(gp_bursts, 1), CF(gp_buf, 1), CF(spr, 1024)
	//not compared : dc , exc_taken , ileft (bookkeeping , the interpreter and irint keep them differently)
};

static u64 fval(const u8* p, u32 size)
{
	u64 v = 0;
	memcpy(&v, p, size > 8 ? 8 : size);
	return v;
}

static bool no_fpscr;//fz_cfg.nofpscr
//prints the differences , returns their count
static u32 diff(const snap& a, const snap& b, bool print)
{
	u32 n = 0;
	for (u32 i = 0; i < sizeof(cfields) / sizeof(cfields[0]); i++)
	{
		const cfield& f = cfields[i];
		if (no_fpscr && (f.ofs == offsetof(gc_context, fpscr) || f.ofs == offsetof(gc_context, fpden)))
			continue;
		for (u32 k = 0; k < f.n; k++)
		{
			u32 o = f.ofs + k * f.size;
			if (memcmp(a.ctx + o, b.ctx + o, f.size) == 0)
				continue;
			if (print && n < 8)
				printf("    %s[%u] : interp %llX , irint %llX\n", f.name, k, (unsigned long long)fval(a.ctx + o, f.size), (unsigned long long)fval(b.ctx + o, f.size));
			n++;
		}
	}
	for (u32 i = 0; i < FZ_WIN_SIZE; i += 4)
	{
		if (memcmp(a.win + i, b.win + i, 4) == 0)
			continue;
		if (print && n < 8)
			printf("    ram window +0x%X differs\n", i);
		n++;
	}
	return n;
}

//---- the runs ----
//the interpreter's block loop (gekko_int.cpp) for one block of at most n insns
static void run_interp(u32 n)
{
	gc_context* c = gc_ctx();
	c->ileft = n;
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

static nir_arena* far;
static irx* fx;
static nfn F;
static bool run_irint(const jit_profile& p0, u32 n, char* err, u32 errcap)
{
	if (!far)
	{
		far = nir_arena_new();
		fx = irx_new();
	}
	jit_profile p = p0;
	p.max_insns = (u8)n;
	F.ar = far;
	rgn_form(F, gc_ctx()->pc, p, 0);
	if (!pm_run(F, p, err, errcap))
		return false;
	cfg_build(F);
	irint_run(*fx, F);
	return true;
}

//lift + lower + translated code , one region of n insns at ctx.pc (FZ_PC , its words new every time : rt_inval)
static bool run_jit(u32 n, char* err, u32 errcap)
{
	if (!rt_ready())
	{
		snprintf(err, errcap, "rt: not ready");
		return false;
	}
	const jit_target& t0 = jit_host();
	jit_profile p = *t0.prof;
	p.max_insns = (u8)n;
	jit_target t = t0;
	t.prof = &p;
	gc_context* x = gc_ctx();
	rt_inval(x->pc & 0x1FFFFFFF, n * 4);
	//all cases share FZ_PC : w/o this the fp rows are off after FPX_MAXFAIL fallbacks
	hint_clear();
	if (!jit_compile(t, x->pc, 0, err, errcap))
		return false;
	u32 ek = 0;
	u32 why = rt_step(&ek);
	if (why != RT_DONE && why != RT_EXIT)
	{
		snprintf(err, errcap, "rt_step: %u", why);
		return false;
	}
	return true;
}

//the ir after every pass for this start state
static void show_ir(const jit_profile& p0, u32 n)
{
	jit_dbg o = jit_debug;
	snprintf(jit_debug.dump, sizeof(jit_debug.dump), "all");
	char err[256];
	jit_profile p = p0;
	p.max_insns = (u8)n;
	F.ar = far;
	rgn_form(F, gc_ctx()->pc, p, 0);
	pm_run(F, p, err, sizeof(err));
	jit_debug = o;
}

struct fz_run
{
	u32 bad, reported;
};

//one start state (s0 , code at FZ_PC) , n insns , every profile
static void one(const fz_cfg& c, fz_run& r, const u32* words, u32 n)
{
	gc_context* x = gc_ctx();
	x->pc = FZ_PC;
	x->npc = FZ_PC + 4;
	x->snext = x->scyc + 1000000;
	take(s0);
	run_interp(n);
	take(s1);
	for (u32 i = 0; i < c.nprof; i++)
	{
		put(s0);
		char err[256];
		bool ok = run_irint(*c.prof[i], n, err, sizeof(err));
		take(s2);
		u32 d = ok ? diff(s1, s2, false) : 1;
		if (!d)
			continue;
		r.bad++;
		if (r.reported++ >= c.max_report)
			continue;
		printf("  fz %s :", c.prof[i]->name);
		for (u32 k = 0; k < n; k++)
			printf(" %08X (%s)", words[k], gisa::desc(gisa::decode(words[k])).name);
		printf("\n");
		if (!ok)
			printf("    compile failed: %s\n", err);
		else
			diff(s1, s2, true);
		if (c.verbose >= 2 && r.reported == 1)
		{
			put(s0);
			show_ir(*c.prof[i], n);
		}
	}
	if (c.jit)
	{
		put(s0);
		char err[256];
		if (!run_jit(n, err, sizeof(err)))
			fz_jit_skips++;
		else
		{
			fz_jit_runs++;
			take(s2);
			if (diff(s1, s2, false))
			{
				r.bad++;
				if (r.reported++ < c.max_report)
				{
					printf("  fz jit :");
					for (u32 k = 0; k < n; k++)
						printf(" %08X (%s)", words[k], gisa::desc(gisa::decode(words[k])).name);
					printf("\n");
					diff(s1, s2, true);
				}
			}
		}
	}
	put(s0);
}

//---- words ----
static const u16 spr_safe[] = { SPR_XER, SPR_LR, SPR_CTR, SPR_SRR0, SPR_SRR1, SPR_SPRG0, SPR_SPRG1, SPR_SPRG2, SPR_SPRG3, SPR_GQR0, SPR_GQR0 + 1, SPR_GQR0 + 2, SPR_GQR0 + 3, SPR_GQR0 + 4, SPR_GQR0 + 5, SPR_GQR0 + 6, SPR_GQR0 + 7, SPR_HID2, SPR_DAR, SPR_DSISR };

static u32 set_fld(u32 w, u32 lo, u32 width, u32 v)
{
	u32 m = ((1u << width) - 1) << lo;
	return (w & ~m) | ((v << lo) & m);
}

u32 fz_word(u32 gop)
{
	const gisa::op_desc& d = gisa::desc(gop);
	for (u32 t = 0; t < 64; t++)
	{
		u32 w = d.key | (fz_rnd() & ~d.mask);
		if (gop == gisa::GOP_mtspr || gop == gisa::GOP_mfspr)
		{
			u32 n = spr_safe[fz_rnd() % (sizeof(spr_safe) / 2)];
			w = set_fld(w, 16, 5, n & 0x1F);
			w = set_fld(w, 11, 5, n >> 5);
		}
		else if (gop == gisa::GOP_mftb)
		{
			u32 n = (fz_rnd() & 1) ? SPR_TBRU : SPR_TBRL;
			w = set_fld(w, 16, 5, n & 0x1F);
			w = set_fld(w, 11, 5, n >> 5);
		}
		if (gisa::decode(w) == gop)
			return w;
	}
	return 0;
}

static u32 opr_lo(const gisa::op_desc& d, u32 kind)
{
	for (u32 i = 0; i < d.nopr; i++)
		if (d.opr[i].kind == kind)
			return d.opr[i].lo;
	return 0xFF;
}

//memory ops : rA (never 0) into the window , rB small and not rA
static u32 mem_regs(u32 gop, u32 w)
{
	const gisa::op_desc& d = gisa::desc(gop);
	if (!(d.flags & (gisa::F_LOAD | gisa::F_STORE | gisa::F_CACHE)) && !d.mem)
		return w;
	u32 la = opr_lo(d, gisa::K_rA0);
	if (la == 0xFF)
		la = opr_lo(d, gisa::K_rA);
	u32 lb = opr_lo(d, gisa::K_rB);
	if (la == 0xFF)
		return w;
	u32 ra = (w >> la) & 31;
	if (ra == 0)
		ra = 1 + fz_rnd() % 31;
	w = set_fld(w, la, 5, ra);
	gc_ctx()->gpr[ra] = FZ_WIN + 0x10000 + (fz_rnd() & 0x7FFC) + ((fz_rnd() & 7) == 0 ? fz_rnd() & 3 : 0);
	if (lb != 0xFF)
	{
		u32 rb = (w >> lb) & 31;
		if (rb == ra)
			rb = (ra + 1 + fz_rnd() % 30) % 32;
		w = set_fld(w, lb, 5, rb);
		if (rb != ra)
			gc_ctx()->gpr[rb] = fz_rnd() & 0x1FC;
	}
	return w;
}

bool fz_safe(u32 gop)
{
	//dcbz_l : locked cache ram (outside the window) when hid2[lce]
	return gop != gisa::GOP_dcbz_l && gop != gisa::GOP_INVALID;
}

static void put_words(const u32* w, u32 n)
{
	for (u32 i = 0; i < n; i++)
		g_w32((FZ_PC & 0x01FFFFFF) + i * 4, w[i]);
	//past the block : 'b .' (an exit target if anything runs on)
	g_w32((FZ_PC & 0x01FFFFFF) + n * 4, 0x48000000);
}

u32 fz_op(u32 gop, const fz_cfg& c)
{
	no_fpscr = c.nofpscr;
	rs = c.seed * 2654435761u + gop * 40503u + 1;
	fz_run r = { 0, 0 };
	jit_dbg o = jit_debug;
	jit_debug.validate = true;
	for (u32 it = 0; it < c.iters; it++)
	{
		fz_state();
		u32 w = fz_word(gop);
		if (!w)
			break;
		w = mem_regs(gop, w);
		if (c.tweak)
			c.tweak(gop, &w, it);
		if (gisa::decode(w) != gop)
			continue;
		put_words(&w, 1);
		one(c, r, &w, 1);
	}
	jit_debug = o;
	if (c.verbose && r.bad)
		printf("  fz %s : %u mismatches\n", gisa::desc(gop).name, r.bad);
	return r.bad;
}

u32 fz_ops(bool (*want)(u32 gop), const fz_cfg& c)
{
	u32 bad = 0;
	for (u32 g = 0; g < gisa::GOP_COUNT; g++)
		if (want ? want(g) : fz_safe(g))
			bad += fz_op(g, c);
	return bad;
}

//sequence word : operands r0-r26 (or the pool) , memory bases r28-r31 , index r27
static u32 seq_word(u32 gop, u32 pool)
{
	u32 w = fz_word(gop);
	if (!w)
		return 0;
	const gisa::op_desc& d = gisa::desc(gop);
	bool mem = (d.flags & (gisa::F_LOAD | gisa::F_STORE | gisa::F_CACHE)) || d.mem;
	for (u32 i = 0; i < d.nopr; i++)
	{
		u32 k = d.opr[i].kind;
		if (k != gisa::K_rD && k != gisa::K_rS && k != gisa::K_rA && k != gisa::K_rA0 && k != gisa::K_rB)
			continue;
		u32 v = pool ? 3 + fz_rnd() % pool : fz_rnd() % 27;
		if (mem && (k == gisa::K_rA || k == gisa::K_rA0))
			v = 28 + fz_rnd() % 4;
		else if (mem && k == gisa::K_rB)
			v = 27;
		w = set_fld(w, d.opr[i].lo, 5, v);
	}
	return gisa::decode(w) == gop ? w : 0;
}

u32 fz_seq(const u32* ops, u32 nops, u32 len, const fz_cfg& c)
{
	no_fpscr = c.nofpscr;
	rs = c.seed * 2654435761u + len * 97u + 7;
	fz_run r = { 0, 0 };
	jit_dbg o = jit_debug;
	jit_debug.validate = true;
	static u32 w[NIR_MAXG];
	if (len > 255)
		len = 255;
	for (u32 it = 0; it < c.iters; it++)
	{
		fz_state();
		gc_context* x = gc_ctx();
		for (u32 i = 28; i < 32; i++)
			x->gpr[i] = FZ_WIN + 0x10000 + (fz_rnd() & 0x7FF0);
		x->gpr[27] = fz_rnd() & 0xFC;
		u32 n = 0;
		for (u32 t = 0; n < len && t < len * 4; t++)
		{
			u32 g = ops[fz_rnd() % nops];
			const gisa::op_desc& d = gisa::desc(g);
			if ((d.flags & gisa::F_BRANCH) || (d.mem & (gisa::MF_MULTI | gisa::MF_STR)))
				continue;
			u32 v = seq_word(g, c.pool);
			if (!v)
				continue;
			if (c.tweak)
				c.tweak(g, &v, it);
			if (gisa::decode(v) == g)
				w[n++] = v;
		}
		if (!n)
			continue;
		put_words(w, n);
		one(c, r, w, n);
	}
	jit_debug = o;
	if (c.verbose && r.bad)
		printf("  fz seq of %u : %u mismatches\n", len, r.bad);
	return r.bad;
}

u32 fz_fixed(const u32* w, u32 n, void (*set)(u32 it), const fz_cfg& c)
{
	no_fpscr = c.nofpscr;
	rs = c.seed * 2654435761u + n * 131u + 3;
	fz_run r = { 0, 0 };
	jit_dbg o = jit_debug;
	jit_debug.validate = true;
	for (u32 it = 0; it < c.iters; it++)
	{
		fz_state();
		if (set)
			set(it);
		put_words(w, n);
		one(c, r, w, n);
	}
	jit_debug = o;
	return r.bad;
}

bool fz_exec(const u32* w, u32 n, bool jit)
{
	jit_dbg o = jit_debug;
	jit_debug.validate = true;
	put_words(w, n);
	gc_context* x = gc_ctx();
	x->pc = FZ_PC;
	x->npc = FZ_PC + 4;
	x->snext = x->scyc + 1000000;
	mtag_update();
	char err[256] = "";
	bool ok = jit ? run_jit(n, err, sizeof(err)) : run_irint(kIrint, n, err, sizeof(err));
	if (!ok)
		printf("  fz_exec : %s\n", err);
	jit_debug = o;
	return ok;
}
