//nullGC --analyze , --aot-build : the stages in order
#include "aot.h"
#include "aot_file.h"
#include "aot_sha.h"
#include "gc/gc.h"
#include "gc/gc_config.h"
#include "gc/jit/passes.h"
#include <time.h>

bool aot_only_arg(const char* s, u32* lo, u32* hi)
{
	char* e;
	unsigned long long a = strtoull(s, &e, 16), b = a;
	if (e == s)
		return false;
	if (*e == '-')
	{
		const char* q = e + 1;
		b = strtoull(q, &e, 16);
		if (e == q)
			return false;
	}
	*lo = (u32)a;
	*hi = (u32)b;
	return !*e && a && b >= a && b <= 0xFFFFFFFFull;
}

void (*aot_step)(const char* what);
//progress : seconds since the start , what comes next
static double t_0;
static double now()
{
	timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (double)t.tv_sec + (double)t.tv_nsec * 1e-9;
}
static void step(const char* what)
{
	printf("aot: %6.2f s  %s\n", now() - t_0, what);
	fflush(stdout);
}
//mb the process has in memory , at most so far . 0 : the os doesn't say
static double rss(bool most)
{
	double v = 0;
#ifdef __linux__
	FILE* f = fopen("/proc/self/status", "rb");
	char l[256];
	const char* n = most ? "VmHWM:" : "VmRSS:";
	while (f && fgets(l, sizeof(l), f))
		if (strncmp(l, n, 6) == 0)
			v = atof(l + 6) / 1024;
	if (f)
		fclose(f);
#endif
	return v;
}
static double tables(const aot_prog& p)
{
	u64 n = 0;
#define T(v) n += (u64)p.v.cap * sizeof(p.v[0])
	T(sect), T(fn), T(blk), T(site), T(jt), T(tgt), T(csite), T(order), T(resume), T(known), T(var), T(acc), T(acl), T(sv), T(pw), T(gst), T(nm), T(nms);
#undef T
	return (double)n / (1 << 20);
}

static int run(const aot_args& a, aot_config& c, aot_prog& p, aot_text& ct)
{
	char err[1024], found[4300], h[65];
	const char* cfg = a.config;
	aot_id id;
	if (!aot_identify(a.dol, a.disc, id, err, sizeof(err)))
	{
		printf("aot: %s\n", err);
		return AOX_IMAGE;
	}
	if (a.build)
	{
		if (!cfg && aot_config_find(id, a.dol ? a.dol : a.disc, a.build, found, sizeof(found)))
			cfg = found;
		printf("aot: %s : config %s\n", id.game, cfg ? cfg : "none");
	}
	if (cfg && !aot_config_file(c, cfg, err, sizeof(err)))
	{
		printf("aot: %s: %s\n", cfg, err);
		return 2;
	}
	if (a.build && !cfg)
		aot_text_make(ct, "", 0);
	else if (a.build && !aot_text_load(ct, cfg))
	{
		printf("aot: can't read %s\n", cfg);
		return 2;
	}
	aot_hex(id.dol, 32, h);
	if (strncmp(h, c.dol, strlen(c.dol)))
	{
		printf("aot: %s: it is for dol %s , this one is %s\n", cfg, c.dol, h);
		return 2;
	}
	if (a.build)
		aot_types(c.vert.n);
	const double m0 = rss(false);
	step("load");
	if (!aot_load(p, a.dol, a.disc, err, sizeof(err)))
	{
		printf("aot: %s\n", err);
		return AOX_IMAGE;
	}
	const double m1 = rss(false);
	if (a.elf)
	{
		if (aot_elf(p, a.elf, err, sizeof(err)))
			printf("aot: %s : %u names\n", a.elf, p.nm.n);
		else
			printf("aot: %s : no names : %s\n", a.elf, err);
	}
	step("functions");
	aot_find(p);
	for (u32 i = 0; i < c.left.n; i++)
	{
		const u32 k = aot_fn_at(p, c.left[i]);
		if (k == AOT_NONE)
		{
			printf("aot: %s: left %08X : no function starts there\n", cfg, c.left[i]);
			return 2;
		}
		p.fn[k].fl |= AFN_LEFT;
	}
	aot_graph(p);
	aot_prove(p);
	if (p.cfg_bad)
	{
		printf("aot: %s: stopped : lines of it are wrong\n", cfg);
		return 2;
	}
	if (a.build)
	{
		const int rv = aot_build(p, a, id, ct);
		step("done");
		if (const double m = rss(true); m > 0)
			printf("aot: memory : %.0f mb at most\n", m);
		return rv;
	}
	u32 n = 0;
	for (u32 i = 0; i < p.nbase; i++)
		if (!a.only_lo || (p.fn[i].pc >= a.only_lo && p.fn[i].pc <= a.only_hi))
		{
			p.fn[i].fl |= AFN_ONLY;
			n++;
		}
	if (!n)
	{
		printf("aot: no function starts at %08X-%08X\n", a.only_lo, a.only_hi);
		return 2;
	}
	char s[64];
	snprintf(s, sizeof(s), "ir of %u functions of %u", n, p.nbase);
	step(s);
	static aot_tot t;
	bool ok = aot_write(p, a.out, !a.nojit, t, err, sizeof(err));
	step("report");
	ok = ok && aot_report(p, a.out, t, a.crossings, err, sizeof(err));
	av_free(t.skip);
	//(nobody is to take it for the program)
	if (!ok || t.bad)
	{
		char f[4096];
		remove(a.out);
		snprintf(f, sizeof(f), "%s.cost", a.out);
		remove(f);
	}
	if (!ok)
	{
		printf("aot: %s\n", err);
		return 2;
	}
	if (t.bad)
	{
		printf("aot: stopped : %u refused , %s.sum has them\n", t.bad, a.out);
		return 3;
	}
	const double m2 = rss(true);
	step("done");
	printf("aot: memory : %.1f mb at most = %.1f the emulator's own + %.1f loading (guest ram) + %.1f the analysis (its tables %.1f)\n", m2, m0, m1 - m0, m2 - m1, tables(p));
	return 0;
}
void aot_options(const aot_args& a)
{
	jit_fp_set(a.fp);
	jit_cycle_full = a.cycles_full;
	jit_irq_regs = a.irq_keep;
	gc_cfg.gx_relaxed = !a.gx_strict;
}
int aot_main(const aot_args& a)
{
	//nothing runs : the plainest set up of the rest
	gc_cfg.gx_backend = "null";
	gc_cfg.gx_inline = true;//(no thread ; aot_board_config says what the code is for)
	gc_cfg.disc_file = a.dol ? 0 : a.disc;
	gc_cfg.dol_file = a.dol;
	gc_set_cpu_core(GC_CPU_INTERPRETER);
	int rv = 2;
	if (gc_init())
	{
		gc_reset(0x80003100);
		aot_board_config();
		aot_options(a);
		//(always w/ the validators)
		jit_debug_env();
		jit_debug.validate = true;
		t_0 = now();
		aot_step = step;
		static aot_config c;
		static aot_prog p;
		aot_config_init(c);
		aot_prog_init(p, &c);
		aot_text ct = {};
		rv = run(a, c, p, ct);
		aot_text_free(ct);
		aot_step = 0;
		aot_prog_free(p);
		aot_config_free(c);
	}
	gc_cfg.gx_inline = true;
	gc_term();
	return rv;
}
