//ngc_unit runner , ngc_unit [--cpu interp|irint|jit] [--part K/N] [name..] runs all or the named tests (on that cpu core)
//(--part : each N-th of them from the K-th on , parts 1 .. N together are all of them , each once)
#include "unit.h"
#include "gc/gc.h"
#include "gc/gc_config.h"
#ifdef __GLIBC__
#include <malloc.h>
#endif

static unit_test* unit_list;
unit_test::unit_test(const char* n, unit_test_fn* f)
{
	name = n;
	fn = f;
	next = unit_list;
	unit_list = this;
}

static bool wanted(const char* name, int argc, char** argv)
{
	if (argc < 1)
		return true;
	for (int i = 0; i < argc; i++)
		if (strcmp(argv[i], name) == 0)
			return true;
	return false;
}

int main(int argc, char** argv)
{
	//fails stay visible if a later check crashes
	setvbuf(stdout, 0, _IONBF, 0);
#ifdef __GLIBC__
	//what is large goes back at once , not into the heap's holes : all tests in one 32-bit process w/ the 2 gb window
	mallopt(M_MMAP_THRESHOLD, 256 << 10);
#endif

	u32 core = GC_CPU_INTERPRETER;
	argc--;
	argv++;
	if (argc >= 2 && strcmp(argv[0], "--cpu") == 0)
	{
		if (strcmp(argv[1], "irint") == 0)
			core = GC_CPU_IRINT;
		else if (strcmp(argv[1], "jit") == 0 && gc_jit_available())
			core = GC_CPU_JIT;
		else if (strcmp(argv[1], "interp") != 0)
		{
			printf("ngc_unit: no cpu core '%s'\nusage: ngc_unit [--cpu interp|irint|jit] [test..] (jit : x86-64 and armv7 (A32) hosts)\n", argv[1]);
			return 1;
		}
		argc -= 2;
		argv += 2;
	}

	u32 part = 1, parts = 1;
	if (argc >= 1 && strcmp(argv[0], "--part") == 0)
	{
		char end;
		if (argc < 2 || sscanf(argv[1], "%u/%u%c", &part, &parts, &end) != 2 || part < 1 || part > parts)
		{
			printf("ngc_unit: --part K/N , K from 1 to N\n");
			return 1;
		}
		argc -= 2;
		argv += 2;
	}

	gc_config_init(&gc_cfg);
	gc_set_cpu_core(core);
	if (!gc_init())
	{
		printf("ngc_unit: gc_init failed\n");
		return 1;
	}
	gc_reset(0x80003100);

	int fails = 0, ran = 0;
	u32 n = 0;
	for (unit_test* t = unit_list; t; t = t->next)
	{
		if (!wanted(t->name, argc, argv))
			continue;
		if (n++ % parts != part - 1)
			continue;
		printf("== %s\n", t->name);
		int f = t->fn();
		printf("== %s : %s\n", t->name, f ? "FAIL" : "ok");
		fails += f ? 1 : 0;
		ran++;
	}
	gc_term();

	printf("ngc_unit: %d tests , %d failed\n", ran, fails);
	return (fails || ran == 0) ? 1 : 0;
}
