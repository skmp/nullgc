//whole functions as ir against the interpreter : random programs (aot_fuzz.h) , each run several ways . NGC_AF_N=<n>
//programs of each kind , NGC_AF_SEED=<n> only that one (its ir printed w/ NGC_JIT_DUMP)
#include "unit.h"
#if NGC_AOT
#include "aot_fuzz.h"
#include "gc/aot/aot_opt.h"
#include "jit_fuzz.h"
#include "gc/gc_config.h"
#include "gc/gc_context.h"
#include "gc/mem/gpipe.h"
#include "gc/gekko/mtag.h"
#include "gc/jit/passes.h"
#include "gc/jit/rt.h"

static int t_aot_fuzz()
{
	int fails = 0;
	const gc_context keep = *gc_ctx();
	const bool fast0 = jit_fp_fast, val0 = jit_debug.validate, board0 = jit_board;
	const u8 fm0 = rt_fm_on;
	const bool il = gc_cfg.gx_inline, rx = gc_cfg.gx_relaxed;
	gc_cfg.gx_inline = false;
	gc_cfg.gx_relaxed = true;
	gp_far = 0;
	jit_board = true;
	rt_fm_on = 1;
	jit_debug_env();
	jit_debug.validate = true;
	af_init();
	static const char *const kn[] = { "int", "fp exact", "fp fast", "pipe", "int hle", "", "fp fast hle", "pipe hle" };
	static const u32 ways[] = { 0, AW_COMPACT | AW_FINAL, AW_MIX, AW_EVENT, AW_SUMS, AW_SUMS | AW_LR | AW_COMPACT, AW_SUMS | AW_FINAL, AW_SUMS | AW_EVENT, AW_SUMS | AW_MIX, AW_OSSA, AW_SUMS | AW_OSSA, AW_SUMS | AW_OSSA | AW_EVENT, AW_PROMOTE, AW_PROMOTE | AW_EVENT, AW_SUMS | AW_PROMOTE, AW_SUMS | AW_PROMOTE | AW_EVENT, AW_SUMS | AW_PROMOTE | AW_MIX };
	const u32 nw = sizeof(ways) / sizeof(ways[0]);
	const char *en = getenv("NGC_AF_N"), *es = getenv("NGC_AF_SEED"), *ek = getenv("NGC_AF_KIND");
	const u32 n = en ? (u32)atoi(en) : 60;
	const char *eb = getenv("NGC_AF_BASE");//the first one , less 1
	const u32 from = eb ? (u32)atoi(eb) : 0;
	for (u32 k = 0; k < sizeof(kn) / sizeof(kn[0]); k++)
	{
		if (!kn[k][0])
			continue;
		if (ek && k != (u32)atoi(ek))
			continue;
		memset(&af_st, 0, sizeof(af_st));
		memset(&sh_n, 0, sizeof(sh_n));
		memset(&uw_n, 0, sizeof(uw_n));
		memset(&pr_n, 0, sizeof(pr_n));
		memset(nt_n, 0, sizeof(nt_n));
		u32 shp[7] = { 0, 0, 0, 0, 0, 0, 0 };//programs w/ each of its
		u32 bad = 0, runs = 0, insns = 0, saves[4] = { 0, 0, 0, 0 }, gone[4] = { 0, 0, 0, 0 };
		for (u32 i = es ? (u32)atoi(es) : 1 + from, e = es ? i : from + n; i <= e; i++)
		{
			af_prog a;
			gc_ctx()->fpscr = 0;
			gc_ctx()->msr |= 0x2000;
			fz_state();
			gc_ctx()->fpscr = 0;
			mtag_update();
			af_leaf(i / 3 % 2 == 0);
			af_gen(a, k, i);
			af_leaf(false);
			insns += a.ncode;
			for (u32 j = 0; j < nw; j++)
			{
				if (ways[j] == AW_SUMS)
					af_sums(a);
				if (a.wild && (ways[j] & AW_SUMS))
					continue;
				const u32 r = af_run(a, ways[j], bad < 6);
				runs++;
				if (r && bad++ < 6)
					printf("  aot_fuzz : program %u (%s) , way %X\n", i, kn[k], ways[j]);
			}
			//the analyser's summaries : the defaults , and w/ more or fewer assumptions
			static const u32 as[] = { AA_DEFAULT | AA_PS1_SINGLE, AA_DEFAULT | AA_PS1_SINGLE | AA_LOCAL_BOUNDS, AA_DEFAULT & ~(u32)AA_STACK_PRIVATE, AA_DEFAULT & ~(u32)AA_CONTEXT_PRIVATE };
			static const u32 ow[] = { AW_SUMS | AW_PROMOTE, AW_SUMS | AW_PROMOTE | AW_EVENT, AW_SUMS, AW_SUMS | AW_FINAL, AW_SUMS | AW_EVENT, AW_SUMS | AW_MIX, AW_SUMS | AW_OSSA, AW_SUMS | AW_OSSA | AW_EVENT, AW_SUMS | AW_LR | AW_EVENT };
			for (u32 q = 0; q < 4; q++)
			{
				if (a.wild && (as[q] & AA_LOCAL_BOUNDS))
					continue;
				af_own(a, as[q]);
				runs++;
				if (af_junk(a, bad < 6) && bad++ < 6)
					printf("  aot_fuzz : program %u (%s) , junk , own summaries , assumed %X , nopass %llX\n", i, kn[k], as[q], (unsigned long long)a.c.nopass);
				for (u32 s = 0; s < a.p.sv.n; s++)
				{
					saves[q] += !(a.p.sv[s].fl & ASV_LD) && a.p.sv[s].r < 32;
					gone[q] += (a.p.sv[s].fl & (ASV_LD | ASV_GONE)) == ASV_GONE;
				}
				for (u32 j = 0; j < (q < 2 ? 9u : 1u); j++)
				{
					const u32 r = af_run(a, ow[j], bad < 6);
					runs++;
					if (r && bad++ < 6)
						printf("  aot_fuzz : program %u (%s) , way %X , own summaries , assumed %X , nopass %llX\n", i, kn[k], ow[j], as[q], (unsigned long long)a.c.nopass);
				}
			}
			af_free(a);
			static aot_share_stats s0;
			for (u32 q = 0; q < 7; q++)
				shp[q] += (&sh_n.val)[q] != (i == 1 + from || es ? 0 : (&s0.val)[q]);
			s0 = sh_n;
		}
		printf("  aot_fuzz %s : %u programs , %u insns , %u runs , %u bad ; %llu functions made (%llu insns at most , %llu too big for a32) , %llu insns run , %llu calls in ir , %llu left , %llu events ; %llu psq , %llu by interp ; %llu the interpreter's too\n", kn[k], n, insns, runs, bad, (unsigned long long)af_st.irfn, (unsigned long long)af_st.maxg, (unsigned long long)af_st.big, (unsigned long long)af_st.insns, (unsigned long long)af_st.calls, (unsigned long long)af_st.left, (unsigned long long)af_st.events, (unsigned long long)af_st.psq, (unsigned long long)af_st.psqi, (unsigned long long)af_st.same);
		printf("  aot_fuzz %s : %llu runs w/o an end ; saves gone : %u of %u ; w/ local_bounds %u of %u ; w/o stack_private %u of %u , w/o context_private %u of %u\n", kn[k], (unsigned long long)af_st.lost, gone[0], saves[0], gone[1], saves[1], gone[2], saves[2], gone[3], saves[3]);
		printf("  aot_fuzz %s : %llu functions w/ constants at entry , %llu variants , %llu calls of one ; %llu arguments and %llu results w/ a place\n", kn[k], (unsigned long long)af_st.consts, (unsigned long long)af_st.vars, (unsigned long long)af_st.vcalls, (unsigned long long)af_st.cin, (unsigned long long)af_st.cout);
		printf("  aot_fuzz %s : calls that may go anywhere %llu , lean copies %llu , calls inlined %llu\n", kn[k], (unsigned long long)af_st.open, (unsigned long long)af_st.lean, (unsigned long long)af_st.inl);
		printf("  aot_fuzz %s : guest saves the host's : %llu in %llu functions of %llu programs , %llu w/o an lr but for that\n", kn[k], (unsigned long long)af_st.hss, (unsigned long long)af_st.hsf, (unsigned long long)af_st.hsp, (unsigned long long)af_st.hsl);
		printf("  aot_fuzz %s : junk in %llu slots nobody reads at %llu calls , %llu of varargs functions , %llu fields of some bits\n", kn[k], (unsigned long long)af_st.jfills, (unsigned long long)af_st.jcalls, (unsigned long long)af_st.jva, (unsigned long long)af_st.jbits);
		if (k & AF_HLE)
			printf("  aot_fuzz %s : %llu calls done here , %llu left to the function's own code\n", kn[k], (unsigned long long)af_st.hle, (unsigned long long)af_st.hleno);
		const bool pipe = (k & 3) == AF_PIPE;
		if (pipe)
			printf("  aot_fuzz %s : %llu functions w/ the position in a value , %llu over event heads , %u bytes too far ; %u loops note their numbers\n", kn[k], (unsigned long long)af_st.piped, (unsigned long long)af_st.held, gp_far, nt_n[NTW_OK]);
		printf("  aot_fuzz %s : programs w/ shared values %u , loads %u , tests for ram %u , values before a loop %u , i * m stepped %u , pointers stepped %u , over blocks %u ; %u loops that go down\n", kn[k], shp[0], shp[1], shp[2], shp[3], shp[4], shp[5], shp[6], sh_n.hdown);
		printf("  aot_fuzz %s : %u loops w/ %u tests in front of them , %u copies\n", kn[k], uw_n.loops, uw_n.tests, uw_n.copies);
		if ((k & 3) == AF_FAST)
			printf("  aot_fuzz %s : of two singles %u loads , %u ops , %u stores , %u loads of the same ; %llu runs not compared , a nan's sign\n", kn[k], pr_n.load, pr_n.op, pr_n.store, pr_n.again, (unsigned long long)af_st.fpd);
		//(there was something to test : asked of a whole run , a few programs may have none)
		const bool some = (!(k & AF_HLE) || (af_st.hle && af_st.hleno)) && (!pipe || (af_st.piped && af_st.held && nt_n[NTW_OK])) && uw_n.loops && uw_n.copies > uw_n.loops && shp[0] && shp[1] && shp[2] && shp[3] && shp[4] && (k == AF_FPX || (shp[5] && shp[6] && sh_n.hdown)) && af_st.vars && af_st.vcalls && af_st.consts && af_st.cin && af_st.cout && gone[0] && gone[1] && af_st.hss && af_st.hsl && af_st.inl && af_st.jfills && af_st.jbits && ((k & 3) != AF_FAST || (pr_n.load && pr_n.op && pr_n.store));
		fails += (!es && n >= 60 && !some) || bad || gone[2] || gone[3] || rmk_bad || gp_far;
	}
	af_term();
	jit_fp_fast = fast0;
	jit_debug.validate = val0;
	jit_board = board0;
	rt_fm_on = fm0;
	gc_cfg.gx_inline = il;
	gc_cfg.gx_relaxed = rx;
	*gc_ctx() = keep;
	mtag_gqr_changed();
	mtag_update();
	return fails;
}
UNIT_TEST(aot_fuzz, t_aot_fuzz);
#endif
