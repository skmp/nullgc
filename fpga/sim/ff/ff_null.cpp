//nullGC on the simulated fpga (crl_ff) : nullGC_ffsim , all of it (--gx-backend clipper --clipper-io sim --clipper-mem window
//--dsp fpga) , nullGC_dspsim , the renderer's stub (--dsp fpga alone , any gx backend) . the simulation moves only while nullGC
//waits on it , so --gx-inline . nullGC_dspsim --gx-backend clipper --clipper-io sim --gx-sync relaxed --fpga-irq async : fencesim.cpp's
//fences w/ the gx thread and the dsp , both interrupts
#include "ff_io.h"
#include "gc/dsp/dsp_core.h"
#include "gc/gx/clipper/clipper.h"

static void done()
{
	printf("%s: %llu clocks of 100 MHz , %llu errors on the ports ; the dsp's port : %llu reads , %llu clocks at most\n", ff_who, (unsigned long long)ff_clk,
	       (unsigned long long)ff_d->errs, (unsigned long long)ff_p.reads, (unsigned long long)ff_p.max);
}

static void* open_sim()
{
	static char a0[] = "nullGC";
	static char* av[] = { a0, 0 };
	if (ff_d)
		return ff_io();
	ff_cfg c;
#ifdef FF_STUB
	ff_who = "nullGC_dspsim";
	c.video = false;
#else
	ff_who = "nullGC_ffsim";
#endif
	ff_init(1, av, c);
	atexit(done);
	return ff_io();
}

static struct ff_reg
{
	ff_reg()
	{
#ifdef FF_STUB
		dsp_fpga_sim_open = open_sim;
#else
		gx_clipper_sim_open = open_sim;
#endif
	}
} reg;
