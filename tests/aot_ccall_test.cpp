//what native code calls C for (docs/dynarec/AOT-FILE.md 3) : the table is like the ops it is for ; on arm each guest insn by itself in a
//function , at every place in its block , against the interpreter : registers , context , ram , the cycle it is left at . then the clock's
//insns , divides , mtmsr's ways , each cause it has to call C for
#include "unit.h"
#if NGC_AOT
#include "gc/aot/aot_nat.h"
#include "gc/cp/cp.h"
#include "gc/gc.h"
#include "gc/gc_config.h"
#include "gc/gc_context.h"
#include "gc/gekko/cpu_ops.h"
#include "gc/gekko/gisa.h"
#include "gc/gekko/mtag.h"
#include "gc/gekko/timer.h"
#include "gc/host/audio_out.h"
#include "gc/jit/jit.h"
#include "gc/jit/rt.h"
#include "gc/mem/gmem.h"
#include "gc/mem/gpipe.h"
#include "gc/sched.h"
#include "platform/plat.h"
#undef spr
#undef lr
#undef ctr
#include <sys/mman.h>

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d : %s\n",__FILE__,__LINE__,#c); } } while(0)

//---- the table ----
static void t_table()
{
	static const struct
	{
		const char* n;
		u32 op, c, na;
	} ev[] = {
#define AN_CFN(n, c)
#define AN_CEV(o, c, n, x) { "aotc_" #o, OP_##o, ACC_##c, n },
#define AN_CFP(o, c) { "ev_" #o, OP_##o, ACC_##c, ~0u },
#define AN_CINT(o)
#include "gc/aot/aot_cfn.def"
#undef AN_CFN
	};
	for (const auto& e : ev)
	{
		const an_cfn* k = an_cfn_find(e.n);
		const u32 fl = kOps[e.op].fl;
		CHECK(k && k->cls == e.c && (e.na == ~0u || kOps[e.op].na == e.na));
		//(what sees the time or may leave is given both , the rest says so little)
		CHECK((e.c == ACC_T) == ((fl & (OF_TIME | OF_CALL | OF_TRAP | OF_EXIT)) != 0));
		CHECK((e.c == ACC_P) == ((fl & OF_PURE) != 0));
	}
	for (u32 g = 0; g < gisa::GOP_COUNT; g++)
		CHECK(!strncmp(an_cfns[ACF_aotc_int_twi + g].name, "aotc_int_", 9) && an_cfns[ACF_aotc_int_twi + g].cls == ACC_T);
	CHECK(ACF_aotc_int_none == ACF_aotc_int_twi + gisa::GOP_INVALID && an_cfns[ACF_aotc_int_twi + gisa::GOP_mtmsr].fn == an_cfn_find("aotc_int_mtmsr")->fn);
	u32 twice = 0;
	for (u32 i = 0; i < ACF_COUNT; i++)
		twice += an_cfn_find(an_cfns[i].name) != &an_cfns[i];
	CHECK(!twice && !an_cfn_find("aotc_"));
}

//---- native code's look at the time does what cpu_events does : --audio-stretch's pump too , when it is due ----
static u32 n_look;
static u64 p_time()
{
	n_look++;
	return 1000000;
}
static void p_sink(const s16*, u32, u32)
{
}
static u32 p_level()
{
	return 1000;
}
static void t_pump()
{
	const bool str = gc_cfg.audio_stretch;
	gc_reset(0x80003100);
	gc_cfg.audio_stretch = true;
	audio_time = p_time;
	audio_sink_set(p_sink, 0, p_level, 288);
	CHECK(!audio_pump_at);
	an_time();
	CHECK(n_look == 1 && audio_pump_at > sched_now() && audio_pump_at != ~0ull);
	an_time();
	CHECK(n_look == 1);
	audio_sink_set(0);
	an_time();
	CHECK(n_look == 1);
	audio_time = plat_time_us;
	gc_cfg.audio_stretch = str;
	gc_reset(0x80003100);
}

#if NGC_JIT_A32
//---- one function , native and by the interpreter ----
#define DAB(po, d, a, b, xo) ((u32)(po) << 26 | (d) << 21 | (a) << 16 | (b) << 11 | (xo) << 1)
#define DI(po, d, a, i) ((u32)(po) << 26 | (d) << 21 | (a) << 16 | ((i)&0xFFFF))
#define P_CODE 0x80300000
#define P_STOP 0x80380000
#define W_LO 0x001F7000//where the registers point , and the sum of two of them
#define W_N 0x00012000
#define W_HI 0x003FF000
static u32 seed;
static u32 rnd(u32 n)
{
	seed = seed * 1664525 + 1013904223;
	return (seed >> 8) % n;
}
static char err[512];
static nir_arena* ar;
static u8* xmem;
#define XMEM (1 << 18)
static gc_context c0, c1;
static u8 ram0[2][W_N], ram1[2][W_N];
static u32 left_, ran_, refused_;
static bool look()
{
	return true;
}
static u8* win(u32 k)
{
	return gptr(k ? W_HI : W_LO, W_N);
}
static bool make(an_mod& m, const u32* w, u32 n, u32 assume)
{
	aot_config cf;
	aot_prog p;
	for (u32 i = 0; i < n; i++)
		g_w32((P_CODE & 0x01FFFFFF) + 4 * i, w[i]);
	aot_config_init(cf);
	cf.assume = (cf.assume & ~(u32)AA_DIV_DEFINED) | assume;
	aot_prog_init(p, &cf);
	aot_sect& s = av_add(p.sect);
	s.addr = P_CODE;
	s.size = 4 * n;
	s.kind = AX_TEXT;
	p.entry = P_CODE;
	p.mtag = gc_ctx()->mtag & ~MT_QID;
	p.want = ss_all();
	aot_find(p);
	aot_graph(p);
	aot_prove(p);
	an_init(m, xmem, XMEM, (u64)(uintptr_t)xmem);
	nfn f;
	f.ar = ar;
	err[0] = 0;
	const bool ok = p.fn.n == 1 && aot_ir(f, p, 0, 0, AIR_AFTER, err, sizeof(err)) && aot_ir_final(f, err, sizeof(err), aot_cur.nopass) && (an_add(m, f, 0) || (snprintf(err, sizeof(err), "%s", nir_fail_msg(f)), false)) && an_link(m, P_CODE, n);
	__builtin___clear_cache((char*)xmem, (char*)xmem + m.c.len);
	aot_prog_free(p);
	aot_config_free(cf);
	return ok;
}
static void step()
{
	gc_context* c = gc_ctx();
	const u32 x = g_r32(c->pc & 0x01FFFFFF);
	c->npc = c->pc + 4;
	cpu_op_table[gisa::decode(x)](x);
	c->pc = c->npc;
	c->scyc++;
}
//the words that aren't the guest's
static void same_words(gc_context& c)
{
	c.dc = 0;
	c.snext = 0;
	c.exc_taken = c.ileft = 0;
	c.npc = 0;
	for (u32 i = 2; i < 71; i++)
		if (i < 8 || i >= 32)
			c.spr[i] = 0;
	memset((void*)&c.gx, 0, sizeof(c.gx));
}
static u32 diff(const char* what, u32 w)
{
	static gc_context a, b;
	a = c1;
	b = *gc_ctx();
	same_words(a);
	same_words(b);
	const u8 *x = (const u8*)&a, *y = (const u8*)&b;
	u32 at = 0;
	while (at < sizeof(a) && x[at] == y[at])
		at++;
	u32 m = 0;
	for (u32 k = 0; k < 2; k++)
		m += memcmp(ram1[k], win(k), W_N) != 0;
	if (at == sizeof(a) && !m)
		return 0;
	if (fails < 12)
		printf("  %s %08X : cycle %llu pc %08X msr %X , the interpreter %llu %08X %X ; context +%X is %02X , %02X ; ram %u\n", what, w, (unsigned long long)c1.scyc, c1.pc, c1.msr, (unsigned long long)b.scyc, b.pc, b.msr, at, at < sizeof(a) ? x[at] : 0, at < sizeof(a) ? y[at] : 0, m);
	return 1;
}
//from the context as it is . twice : it stays there for the next one
static bool both(an_mod& m, const char* what, u32 w)
{
	gc_context* c = gc_ctx();
	c0 = *c;
	for (u32 k = 0; k < 2; k++)
		memcpy(ram0[k], win(k), W_N);
	const bool in = an_run(m);
	CHECK(in);
	c1 = *c;
	for (u32 k = 0; k < 2; k++)
	{
		memcpy(ram1[k], win(k), W_N);
		memcpy(win(k), ram0[k], W_N);
	}
	*c = c0;
	mtag_gqr_changed();
	mtag_update();
	while (in && c->scyc < c1.scyc)
		step();
	const u32 d = in ? diff(what, w) : 1;
	ran_++;
	left_ += c1.pc != P_STOP;
	*c = c0;
	mtag_gqr_changed();
	mtag_update();
	for (u32 k = 0; k < 2; k++)
		memcpy(win(k), ram0[k], W_N);
	return !d;
}
//registers point into the window , floats are what the fp ops find hard too
static void start(u32 cyc)
{
	gc_context* c = gc_ctx();
	static const u64 fs[] = { 0, 0x8000000000000000ull, 0x3FF0000000000000ull, 0xBFF8000000000000ull, 0x7FF0000000000000ull, 0x7FF8000000000000ull, 0x7FF4000000000000ull, 0x3800000000000000ull, 0x0000000000000123ull, 0x47EFFFFFE0000000ull, 0x4059000000000001ull, 0x41DFFFFFFFC00000ull };
	for (u32 r = 0; r < 32; r++)
	{
		c->gpr[r] = 0x80200000 + rnd(0x1000);
		const u64 a = fs[rnd(12)], b = rnd(3) ? a : fs[rnd(12)];
		memcpy(&c->fpr[r].ps0, &a, 8);
		memcpy(&c->fpr[r].ps1, &b, 8);
	}
	c->spr_lr = P_STOP;
	c->spr_ctr = rnd(3);
	c->pc = c->npc = P_CODE;
	c->scyc = cyc;
	c->snext = 1ull << 60;
	c->tb_ofs = (u64)rnd(1 << 20) << 20 | (rnd(2) ? 0xFFFFFFF0u : rnd(1 << 20));
	c->dec_base = rnd(1 << 24);
	c->dec_tick = cyc / 24;
	c->resv_valid = (u8)rnd(2);
	c->resv_addr = (c->gpr[3 + rnd(29)] & 0x01FFFFE0);
}
//k insns before it , q behind it
static u32 around(u32* w, u32 op, u32 k, u32 q)
{
	u32 n = 0;
	for (u32 i = 0; i < k; i++)
		w[n++] = DI(14, 15 + i, 15 + i, i + 1);
	w[n++] = op;
	for (u32 i = 0; i < q; i++)
		w[n++] = DI(14, 22 + i, 22 + i, i + 1);
	w[n++] = 0x4E800020;
	return n;
}
static u32 bad_of(u32 op, const char* what, u32 k, u32 q, u32 cyc, void (*set)() = 0)
{
	u32 w[16];
	an_mod m;
	start(cyc);
	if (set)
		set();
	mtag_gqr_changed();
	mtag_update();
	const bool ok = make(m, w, around(w, op, k, q), 0);
	refused_ += !ok;
	if (!ok && refused_ < 4)
		printf("  %s %08X : %s\n", what, op, err);
	const u32 bad = ok ? !both(m, what, op) : 0;
	an_free(m);
	return bad;
}
static void words()
{
	for (u32 r = 0; r < 32; r++)
		gc_ctx()->gpr[r] &= ~3u;
}
static void t_insns(bool fast)
{
	using namespace gisa;
	jit_fp_fast = fast;
	mtag_update();
	u32 bad = 0;
	left_ = ran_ = refused_ = 0;
	for (u32 g = 0; g < GOP_COUNT; g++)
	{
		if ((desc(g).flags & F_BRANCH) && g != GOP_sc && g != GOP_rfi)
			continue;
		for (u32 i = 0, tr = 0; i < 8 && tr < 400; tr++)
		{
			u32 w = dt.mk[g].key | ((rnd(1 << 16) << 16 | rnd(1 << 16)) & ~dt.mk[g].mask);
			//(r0-r2 aren't what the others are to an analyser)
			const u32 d = w >> 21 & 31, a = w >> 16 & 31, b = w >> 11 & 31;
			if (decode(w) != g || (g != GOP_mtspr && g != GOP_mfspr && (d < 3 || a < 3 || b < 3)))
				continue;
			const defuse x = ud(g, w);
			if (fast && (x.use.fps0 | x.use.fps1 | x.def.fps0 | x.def.fps1 | (desc(g).flags & (F_FPU | F_FPSCR))))
				break;
			//(a load w/ update into its own base isn't an insn)
			if (d == a && (desc(g).nopr > 1) && strchr(cpu_op_name[g], 'u') && cpu_op_name[g][0] == 'l')
				continue;
			//(--fp fast has no alignment exceptions : A32.md)
			const bool wd = fast && (g == GOP_lmw || g == GOP_stmw);
			if (wd && ((w & 3) || (a > 14 && a < 18)))
				continue;
			i++;
			bad += bad_of(w, cpu_op_name[g], i & 3, i >> 2 & 1, 1000 + i, wd ? words : 0);
		}
	}
	printf("  aot_ccall : insns , fp %s : %u runs , %u left early , %u refused , %u bad\n", fast ? "fast" : "exact", ran_, left_, refused_, bad);
	CHECK(!bad && ran_ > (fast ? 400u : 1000u) && left_ > 20 && !refused_);
}
//---- a float the context has as an f32 yet (aot_late.h) ---- before each insn that reads it by the interpreter
static void t_late()
{
	using namespace gisa;
	gc_context* c = gc_ctx();
	u32 bad = 0, n = 0;
	for (u32 g = 0; g < GOP_COUNT; g++)
	{
		u32 w[3] = { DI(48, 4, 3, 0x100), dt.mk[g].key | (0x00842100 & ~dt.mk[g].mask), 0x4E800020 };//(all of its fields 4)
		const defuse x = ud(g, w[1]);
		if (decode(w[1]) != g || !((x.use.fps0 | x.use.fps1) >> 4 & 1))
			continue;
		an_mod m;
		start(1000);
		c->gpr[3] = 0x80200000;
		c->gpr[4] = 0x80200200;
		g_w32(0x00200100, 0x40490FDB);
		CHECK(make(m, w, 3, 0));
		bool in = false;
		for (u32 i = 0; i < m.relo.n; i++)
			in |= m.relo[i].kind == AFR_CALL && m.relo[i].v == ACF_aotc_int_twi + g;
		if (in)
		{
			n++;
			bad += !both(m, cpu_op_name[g], w[1]);
		}
		an_free(m);
	}
	printf("  aot_ccall : %u insns read a late float , %u bad\n", n, bad);
	CHECK(!bad && n);
}
//---- the time ----
static void t_time()
{
	u32 bad = 0;
	left_ = ran_ = refused_ = 0;
	//(a tick is 12 cycles : one of them more or less shows at some of 12 places)
	for (u32 cyc = 0; cyc < 12; cyc++)
		for (u32 k = 0; k < 4; k++)
		{
			bad += bad_of(DAB(31, 7, 12, 8, 371), "mftb", k, k & 1, 5000 + cyc);//(tbr 268)
			bad += bad_of(DAB(31, 7, 13, 8, 371), "mftbu", k, k & 1, 5000 + cyc);
			bad += bad_of(DAB(31, 7, 22, 0, 339), "mfdec", k, k & 1, 5000 + cyc);
		}
	//written , then read
	static const u16 wr[] = { 22, 284, 285 };//dec tbl tbu
	for (u32 i = 0; i < 36; i++)
		for (u32 k = 0; k < 3; k++)
		{
			const u32 x = wr[i % 3];
			const u32 w[] = { DAB(31, 8, x & 31, x >> 5, 467), DI(14, 15, 15, 1), DAB(31, 7, 22, 0, 339), DAB(31, 9, 12, 8, 371), DAB(31, 10, 13, 8, 371), 0x4E800020 };
			an_mod m;
			start(5000 + i / 3);
			gc_ctx()->gpr[8] = k ? rnd(1 << 30) << 2 : 0xFFFFFFFF;
			const bool ok = make(m, w, 6, 0);
			CHECK(ok);
			bad += ok && !both(m, "written", x);
			an_free(m);
		}
	//by the context's words : far on , back , at a carry
	gc_context* c = gc_ctx();
	static const u64 at[] = { 7, 0x7FFFFFFFull, 0x80000001ull, 0x17FFFFFFFull, 0x123456789ABull, 0x1234567, 0xFFFFFFFFFFull, 3 };
	for (u32 i = 0; i < 64; i++)
	{
		c->scyc = at[i & 7] + rnd(100);
		c->snext = c->scyc + rnd(1000) * (rnd(2) ? 1 : 1u << 21);
		c->tb_ofs = i & 8 ? 0x5FFFFFFFFull - tb_ticks() + rnd(3) : rnd(1 << 30);
		const s32 dc = aot_clk_out(0);
		const u32 y = rnd(4) ? rnd(300) : rnd(1u << 30);
		c->scyc += y;
		const u32 q = (u32)(((u64)(c->AN_TCYC - (u32)(dc - (s32)y)) * 0xAAAAAAABu) >> 35);
		const u64 tb = ((u64)(&c->AN_TTB)[1] << 32 | (&c->AN_TTB)[0]) + q;
		bad += tb != tb_read() || c->AN_TDEC - q != dec_read();
	}
	printf("  aot_ccall : the time : %u runs , %u refused , %u bad\n", ran_, refused_, bad);
	CHECK(!bad && !refused_);
}
//---- divides ----
static u32 da, db;
static void t_div()
{
	static const u32 v[] = { 0, 1, 2, 3, 7, 10, 0xFFFF, 0x10000, 0x55555555, 0x7FFFFFFE, 0x7FFFFFFF, 0x80000000, 0x80000001, 0xFFFFFFFE, 0xFFFFFFFF, 0xFFFF0001 };
	gc_context* c = gc_ctx();
	u32 bad = 0, n = 0;
	for (u32 way = 0; way < 4; way++)
	{
		//divw divwu , w/ div_defined and without
		const u32 op = DAB(31, 7, 5, 6, way & 1 ? 459 : 491);
		u32 w[16];
		an_mod m;
		start(1000);
		if (!make(m, w, around(w, op, 1, 1), way & 2 ? (u32)AA_DIV_DEFINED : 0u))
		{
			CHECK(!"made");
			printf("  %s\n", err);
			an_free(m);
			continue;
		}
		CHECK(!m.relo.n || m.relo[0].at > m.fn[0].at + m.fn[0].len);
		for (u32 i = 0; i < 1256; i++)
		{
			da = i < 256 ? v[i & 15] : rnd(1 << 16) << 16 | rnd(1 << 16);
			db = i < 256 ? v[i >> 4] : (rnd(1 << 16) << 16 | rnd(1 << 16)) >> rnd(31);
			if ((way & 2) && (!db || (!(way & 1) && da == 0x80000000 && db == ~0u)))
				continue;
			start(1000);
			c->gpr[5] = da;
			c->gpr[6] = db;
			c0 = *c;
			if (!an_run(m))
				CHECK(!"in");
			const u32 is = c->gpr[7];
			*c = c0;
			while (c->pc != P_STOP)
				step();
			n++;
			if (is != c->gpr[7] && !bad++)
				printf("  way %u : %08X / %08X is %08X , the interpreter's %08X\n", way, da, db, is, c->gpr[7]);
		}
		an_free(m);
	}
	printf("  aot_ccall : %u divides , %u bad\n", n, bad);
	CHECK(!bad);
}
//---- mtmsr ---- : exc_taken is 0 behind C , nobody else writes it
static void t_msr()
{
	gc_context* c = gc_ctx();
	static const struct
	{
		const char* n;
		u32 msr, xor_, c;
	} t[] = {
		{ "the same", 0, 0, 0 },
		{ "ee off", 0x8000, 0x8000, 0 },
		{ "ee on , nothing there", 0, 0x8000, 0 },
		{ "another thread has something", 0, 0x8000, 1 },
		{ "the decrementer", 0, 0x8000, 1 },
		{ "a device", 0, 0x8000, 1 },
		{ "a device that is masked", 0, 0x8000, 0 },
		{ "bursts nobody knows of", 0, 0x8000, 1 },
		{ "half a burst in the ring", 0, 0x8000, 0 },
		{ "me too", 0, 0x9000, 1 },
		{ "pow", 0, 0x48000, 1 },
	};
	u32 w[16], bad = 0;
	an_mod m;
	start(1000);
	const bool ok = make(m, w, around(w, DAB(31, 5, 0, 0, 146), 2, 1), 0);
	CHECK(ok);
	for (u32 i = 0; i < sizeof(t) / sizeof(t[0]) && ok; i++)
	{
		start(1000);
		c->msr = (c->msr & ~0x8000u) | t[i].msr;
		mtag_update();
		c->gpr[5] = c->msr ^ t[i].xor_;
		c->exc_pending = i == 4;
		c->pi.intsr = i == 5 || i == 6 ? 0x4000 >> 6 : 0x10000;
		c->pi.intmr = i == 5 ? 0x100 : 0x80;
		c->AN_QUIET = i != 3;
		c->gp_fill = 0;
		c->gp_lim = GP_BURST;
		if (i == 7 || i == 8)
		{
			c->gp_wptr = 0x1000;
			c->gp_fill = GP_RING + 0x1000 + (i == 7 ? 32 : 31);
			c->gp_lim = GP_RING + 0x2000;
		}
		c->exc_taken = 1;
		c0 = *c;
		CHECK(an_run(m));
		const u32 cc = !c->exc_taken;
		const u64 y = c->scyc, nx = c->snext;
		c1 = *c;
		*c = c0;
		mtag_update();
		while (c->scyc < y)
			step();
		//(an interrupt that waits stops both)
		const bool good = cc == t[i].c && c->pc == c1.pc && c->msr == c1.msr && c->gpr[16] == c1.gpr[16] && c->gpr[22] == c1.gpr[22] && (c->snext == c0.snext) == (nx == c0.snext) && (i != 5 || nx != c0.snext);
		if (!good && !bad++)
			printf("  mtmsr , %s : C %u , pc %08X msr %X next %llX , the interpreter %08X %X %llX\n", t[i].n, cc, c1.pc, c1.msr, (unsigned long long)nx, c->pc, c->msr, (unsigned long long)c->snext);
	}
	an_free(m);
	CHECK(!bad);
}
//---- devices , the pipe ---- a word whose address is known
static void t_mmio()
{
	static const u16 rd[] = { 0x202C, 0x202E, 0x2000, 0x3000, 0x3004, 0x3014, 0x4010, 0x5004, 0x5008, 0x500A, 0x5036, 0x6C00, 0x6C08, 0x6434, 0x6800, 0x6000, 0x000C, 0x100E };
	static const u16 wr[] = { 0x2030, 0x3004, 0x4000, 0x6C04, 0x8000 };
	u32 bad = 0;
	left_ = ran_ = refused_ = 0;
	for (u32 i = 0; i < 3 * (sizeof(rd) + sizeof(wr)) / 2; i++)
	{
		const u32 z = i % 3, j = i / 3, nr = sizeof(rd) / 2;
		const bool st = j >= nr;
		const u32 o = st ? wr[j - nr] : rd[j];
		static const u8 op[2][3] = { { 32, 40, 34 }, { 36, 44, 38 } };
		if (o & (3 >> z) & 3)
			continue;
		//(lis r3 , 0xCC01 in front : the address is the insn's)
		u32 w[16], n = 0;
		an_mod m;
		start(20000 + 977 * i);
		mtag_update();
		w[n++] = DI(15, 3, 0, o < 0x8000 ? 0xCC00 : 0xCC01);
		n += around(w + n, DI(op[st][z], 5, 3, o), i & 3, 1);
		if (!make(m, w, n, 0))
		{
			printf("  %04X : %s\n", o, err);
			refused_++;
		}
		else
			bad += !both(m, st ? "st" : "ld", o);
		an_free(m);
	}
	printf("  aot_ccall : devices : %u runs , %u bad\n", ran_, bad);
	CHECK(!bad && !refused_);
}
//---- bursts ---- in the ring none goes to C : there's an udf in its place
static void ring(bool link, const u32* w, u32 n)
{
	gc_context* c = gc_ctx();
	gc_cfg.gx_relaxed = true;
	gc_cfg.gx_inline = false;
	gc_reset(P_CODE);
	for (u32 i = 0; i < n; i++)
		g_w32((P_CODE & 0x01FFFFFF) + 4 * i, w[i]);
	start(1000);
	c->pi.fifo_base = 0x00200000;
	c->pi.fifo_end = 0x0020FFE0;
	c->pi.fifo_wptr = 0x00200400;
	gx_shared& g = c->gx;
	g.base = g.rptr = g.xrd = 0x00200000;
	g.end = 0x0020FFE0;
	g.size = 0x10000;
	g.wptr = 0x00200400;
	g.dist = 0x400;
	g.hiwm = 0xF000;
	//(nobody reads it)
	g.cr = link ? CP_CR_LINK : 0;
	c->gpr[5] = 0x01020304;
	c->spr_ctr = 40;
	mtag_gqr_changed();
	mtag_update();
}
static void t_bursts()
{
	const bool rx = gc_cfg.gx_relaxed, il = gc_cfg.gx_inline;
	gc_context* c = gc_ctx();
	u32 bad = 0;
	for (u32 way = 0; way < 4; way++)
	{
		//linked or not (the usual case is only linked) , words a turn
		const bool link = way < 3;
		const u32 k = way == 1 ? 8 : way == 2 ? 13
		                                      : 3;
		u32 w[40], n = 0;
		w[n++] = DI(15, 3, 0, 0xCC01);
		const u32 top = n;
		for (u32 i = 0; i < k; i++)
		{
			w[n++] = DI(36, 5, 3, 0x8000);
			w[n++] = DI(14, 5, 5, 0x101);
		}
		w[n] = DI(16, 16, 0, (u32)(-4 * (s32)(n - top)));//bdnz
		n++;
		w[n++] = 0x4E800020;
		ring(link, w, n);
		an_mod m;
		if (!make(m, w, n, 0))
		{
			printf("  %s\n", err);
			CHECK(!"made");
			an_free(m);
			continue;
		}
		u32 to = 0;
		for (u32 i = m.fn[0].at; i < m.fn[0].at + m.fn[0].len; i += 4)
		{
			const u32 x = cb_get32(m.c, i);
			to += (x & 0x0F000000) == 0x0B000000 && i + 8 + (u32)((s32)(x << 8) >> 6) == m.stub[ANT_GPB];
		}
		CHECK(to);
		if (link)
		{
			cb_put32(m.c, m.stub[ANT_KEEP] - 4, 0xE7F000F0);
			__builtin___clear_cache((char*)xmem, (char*)xmem + m.c.len);
		}
		static u8 b[2][0x3000];
		u32 st[2][8];
		for (u32 i = 0; i < 2; i++)
		{
			ring(link, w, n);
			memset(gptr(0x00200000, 0x3000), 0, 0x3000);
			//(C sends the first one and sees how far the ring goes)
			c->gp_fill = GP_BURST;
			memset(c->gp_buf, 0x5A, GP_BURST);
			gp_burst();
			CHECK(gp_in_ring(c));
			if (i)
				while (c->pc != P_STOP)
					step();
			else
				CHECK(an_run(m));
			gp_settle();
			const u32 v[8] = { (u32)c->scyc, c->pi.fifo_wptr, c->gx.wptr, c->gx.dist, c->gp_bursts, c->gp_fill, c->gpr[5], c->pc };
			memcpy(st[i], v, sizeof(v));
			memcpy(b[i], gptr(0x00200000, 0x3000), 0x3000);
		}
		const bool good = !memcmp(st[0], st[1], sizeof(st[0])) && !memcmp(b[0], b[1], sizeof(b[0])) && st[0][4] == 1 + 40 * 4 * k / 32;
		if (!good && !bad++)
			for (u32 i = 0; i < 8; i++)
				printf("  bursts , way %u : %u is %08X , the interpreter's %08X\n", way, i, st[0][i], st[1][i]);
		an_free(m);
	}
	printf("  aot_ccall : bursts in the ring , %u bad\n", bad);
	CHECK(!bad);
	gc_cfg.gx_relaxed = rx;
	gc_cfg.gx_inline = il;
	gc_reset(P_CODE);
}
#endif

static int t_aot_ccall()
{
	fails = 0;
	t_table();
	t_pump();
#if NGC_JIT_A32
	const gc_context keep = *gc_ctx();
	const bool fast = jit_fp_fast, val = jit_debug.validate, board = jit_board;
	const u8 fm = rt_fm_on;
	bool (*const t0)() = an_time;
	an_time = look;
	jit_debug.validate = true;
	jit_board = true;
	rt_fm_on = 1;
	seed = 12345;
	gc_ctx()->fpscr = 0;
	gc_ctx()->msr = 0x2032;
	mtag_update();
	xmem = (u8*)mmap(0, XMEM, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	verify(xmem != MAP_FAILED);
	ar = nir_arena_new();
	t_insns(false);
	t_insns(true);
	t_late();
	t_time();
	t_div();
	t_msr();
	t_mmio();
	t_bursts();
	nir_arena_free(ar);
	munmap(xmem, XMEM);
	an_time = t0;
	jit_fp_fast = fast;
	jit_debug.validate = val;
	jit_board = board;
	rt_fm_on = fm;
	*gc_ctx() = keep;
	mtag_gqr_changed();
	mtag_update();
#endif
	return fails;
}
UNIT_TEST(aot_ccall, t_aot_ccall);
#endif
