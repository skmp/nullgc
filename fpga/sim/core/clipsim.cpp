//nullGC_clipsim : nullGC (src/nullGC.cpp) w/ --clipper-io sim , the clipper backend (src/gc/gx/clipper/) on the verilated
//core (core_io.cpp : crl_core , the ddr3 model w/ its defaults) . the core moves only while the backend waits on it (a
//register access , STATUS.IDLE) : what a run costs is the core's clocks , printed at exit
#include "core_io.h"
#include "gc/gx/clipper/clipper.h"
#include "../../../tests/fence/field_crc.h"
#include <time.h>

static u64 t0;

static void done()
{
	if (!core_t)
		return;
	double s = (clipper_ns() - t0) * 1e-9;
	printf("nullGC_clipsim: %llu core clocks in %.1f s , %.0f clocks a second\n", (unsigned long long)core_t->clk, s,
	       core_t->clk / (s > 0 ? s : 1));
}

static void* open_sim()
{
	//the context's args (the units' $test$plusargs) : none
	static char a0[] = "nullGC_clipsim";
	static char* av[] = { a0, 0 };
	tb_ddr3::cfg dc;
	core_who = "nullGC_clipsim";
	core_init(1, av, dc);
	t0 = clipper_ns();
	atexit(done);
	return core_io();
}

static struct clipsim_reg
{
	clipsim_reg()
	{
		gx_clipper_sim_open = open_sim;
		field_crc_on();
	}
} reg;
