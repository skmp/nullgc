#include "gc.h"
#include "gc_config.h"
#include "gc_context.h"
#include "cpu_if.h"
#include "gc/bootrom/boot.h"
#include "gc/jit/jit.h"
#include "gc/jit/cpu_jit.h"
#include "gc/jit/lockstep.h"

#include "gc/mem/mem.h"
#include "gc/cp/cp.h"
#include "gc/pe/pe.h"
#include "gc/gx/gx.h"
#include "gc/vi/vi.h"
#include "gc/pi/pi.h"
#include "gc/mi/mi.h"
#include "gc/dsp/dsp.h"
#include "gc/di/di.h"
#include "gc/si/si.h"
#include "gc/exi/exi.h"
#include "gc/ai/ai.h"
#include "gc/host/video_out.h"
#include "gc/host/audio_out.h"
#include "gc/host/pad_in.h"
#include "gc/host/fpga_irq.h"
#include "gc/sched.h"
#include "platform/plat_pin.h"
#if NGC_AOT_RUN
#include "gc/aot/aot_run.h"
#endif

gc_config gc_cfg;

void gc_config_init(gc_config* c)
{
	memset(c, 0, sizeof(*c));
	c->dump_frame = -1;
	c->pads = 1;
	c->gx_spin = -1;
	c->pe_finish_delay = PE_FINISH_DELAY;
}

//the blocks , init/reset in this order , term in the opposite one
struct gc_block
{
	bool (*init)();
	void (*reset)();
	void (*term)();
};
static const gc_block gc_blocks[] = {
	{ pi_init, pi_reset, pi_term },
	{ mi_init, mi_reset, mi_term },
	{ cp_init, cp_reset, cp_term },
	{ pe_init, pe_reset, pe_term },
	{ gx_init, gx_reset, gx_term },//after cp (its config) and pe
	{ vi_init, vi_reset, vi_term },
	{ dsp_init, dsp_reset, dsp_term },
	{ ai_init, ai_reset, ai_term },
	{ di_init, di_reset, di_term },
	{ si_init, si_reset, si_term },
	{ exi_init, exi_reset, exi_term },
};
#define GC_BLOCKS (sizeof(gc_blocks) / sizeof(gc_blocks[0]))
static u32 gc_blocks_up;

//init im , in an order so everything needed is inited
//false if something can't start (bad file args) , gc_term cleans up what was inited
bool gc_init()
{
	fverify(mem_init());
	verify(cpu != 0);
	fverify(cpu->init());

	vo_init();
	if (!audio_out_init() || !pad_in_init())
		return false;

	//here starts the fun
	for (gc_blocks_up = 0; gc_blocks_up < GC_BLOCKS; gc_blocks_up++)
	{
		if (!gc_blocks[gc_blocks_up].init())
			return false;
	}

	return true;
}

//reset in the same order as they are inited , the blocks get zeroed state
//the gx consumer thread is stopped first (it touches ram , pi/pe/cp state) and started again at the end
void gc_reset(u32 reset_vector)
{
	gx_stop();
	sched_reset();
	//the hle ipl's stores (mem_reset's fill too) : the cpu's , the cached view (gmem.h)
	gmem_ipl_begin();
	mem_reset();
	gc_reset_cpu(reset_vector);

	gc_context* c = gc_ctx();
	memset(&c->cp, 0, sizeof(c->cp));
	memset(&c->pe, 0, sizeof(c->pe));
	memset(&c->vi, 0, sizeof(c->vi));
	memset(&c->pi, 0, sizeof(c->pi));
	memset(&c->mi, 0, sizeof(c->mi));
	memset(&c->dsp, 0, sizeof(c->dsp));
	memset(&c->di, 0, sizeof(c->di));
	memset(&c->si, 0, sizeof(c->si));
	memset(&c->exi, 0, sizeof(c->exi));
	memset(&c->ai, 0, sizeof(c->ai));
	memset(&c->ais, 0, sizeof(c->ais));

	vo_reset();
	audio_out_reset();
	pad_in_reset();
	for (u32 i = 0; i < GC_BLOCKS; i++)
		gc_blocks[i].reset();

	//after everything is ready , boot the bootrom (fake one here , just inits regs/mem/spr/mmr)
	bootrom_fakeboot();
	gmem_ipl_end();

	gx_start();
}

//terminate in oposite order that they are inited
void gc_term()
{
	gx_stop();
	while (gc_blocks_up)
		gc_blocks[--gc_blocks_up].term();

	pad_in_term();
	audio_out_term();
	vo_term();

	cpu->term();
	mem_term();
}
//emulation thread
u32 THREADCALL thread_gc_run(void* param)
{
	plat_thread_pin(PIN_CPU);
	cpu->thread_init();
	fpga_irq_thread();

	cpu->run();

	cpu->thread_term();
	return 0;
}

cThread gc_thread(thread_gc_run, 0);
void gc_start()
{
	gc_thread.Start();
}
void gc_pause()
{
	gc_thread.Suspend();
}
void gc_unpause()
{
	gc_thread.Start();
}
void gc_waitend()
{
	gc_thread.WaitToEnd(0xFFFFFFFF);
}
void gc_stop()
{
	*cpu->cpu_running = false;
#if NGC_AOT_RUN
	an_want();
#endif
}
void gc_stop_emu()
{
	*cpu->cpu_running = false;
	sched_break();
}
bool gc_running()
{
	return *cpu->cpu_running;
}
void gc_reset_cpu(u32 reset_vector)
{
	cpu->reset(reset_vector);
#if NGC_AOT_RUN
	//(it clears the sprs)
	gmem_fast_ctx();
	//(a stop may have come before that)
	an_want();
#endif
}

extern bool int_stop_on_self_branch;
extern u64 int_max_cycles;
extern bool cpu_halt_on_invalid;
void gc_set_test_mode(bool stop_on_self_branch, u64 max_cycles)
{
	int_stop_on_self_branch = stop_on_self_branch;
	int_max_cycles = max_cycles;
	if (stop_on_self_branch)
		cpu_halt_on_invalid = true;
}
void gc_set_halt_on_invalid(bool halt)
{
	cpu_halt_on_invalid = halt;
}
extern bool cpu_halted_invalid;
bool gc_halted_invalid()
{
	return cpu_halted_invalid;
}
extern bool int_exact_events;
void gc_set_exact_events(bool exact)
{
	int_exact_events = exact;
}

//normaly will be able to detect , init , and hot swap cpu cores w/o chainging threads
void gc_set_cpu_core(u32 core)
{
	if (core == GC_CPU_INTERPRETER)
		cpu = GetInterpreter();
	else if (core == GC_CPU_IRINT)
		cpu = GetIrint();
	else if (core == GC_CPU_JIT)
		cpu = GetJit();
	else
		cpu = GetDynarec();
}

bool gc_jit_available()
{
	return NGC_JIT_HOST != 0;
}

void gc_set_jit_lockstep(bool on)
{
	jit_lockstep = on;
}

bool gc_jit_lockstep_failed()
{
	return ls_failed();
}