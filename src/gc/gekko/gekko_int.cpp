#include "gekko_int.h"
#include "regs.h"
#include "cpu_ops.h"
#include "cpu_ops_common.h"
#include "spr.h"
#include "exceptions.h"
#include "timer.h"
#include "mtag.h"
#include "gisa.h"

#include "gc/sched.h"
#include "gc/gc_config.h"
#include "gc/mem/mem.h"
#include "gc/gx/gx.h"

//core cycles per instruction , flat for now
#define CPU_CPI (1)
//longest run w/o returning to the loop (stop flag , max cycles , interrupts raised on other threads)
#define CPU_SLICE (2048)
//--gx-sync relaxed : the gx's interrupts come whenever its thread is done anyway
#define CPU_SLICE_RELAXED (16384)

std::atomic<bool> b_cpu_run(true);

//headless test mode
bool int_stop_on_self_branch = false;
u64 int_max_cycles = 0;
//events after every instruction (the pre block rule timing) , --cpu-exact-events
bool int_exact_events = false;

static u64 slice_ev;

u32 RotMask[32][32];
bool int_cpu_init()
{
	for (u32 mb = 0; mb < 32; mb++)
	{
		for (u32 me = 0; me < 32; me++)
		{
			u32 mask = ((u32)-1 >> mb) ^ ((me >= 31) ? 0 : ((u32)-1) >> (me + 1));
			RotMask[mb][me] = (mb > me) ? ~(mask) : (mask);
		}
	}

	ngc_log("cpu init");
	return true;
}

void int_cpu_term()
{
	ngc_log("cpu term");
}

u64 cpu_slice_id()
{
	return slice_ev;
}

//bounds a run , the loop then sees gc_stop and pi_irq_raise from other threads
static void slice_event(u32 param, u32 late)
{
	slice_ev = sched_in(gc_cfg.gx_relaxed ? CPU_SLICE_RELAXED : CPU_SLICE, slice_event, 0);
}

void int_cpu_reset(u32 reset_vector)
{
	ngc_log("cpu reset");
	b_cpu_run = true;
	pc = reset_vector;
	npc = reset_vector;
	memset(gpr, 0, sizeof(gpr));
	memset(fpr, 0, sizeof(fpr));
	memset(gc_ctx()->fpden, 0, sizeof(gc_ctx()->fpden));

	set_cr(0);
	set_xer(0);
	cnt = 0;
	fpscr_write(0);
	gc_ctx()->exc_pending = 0;
	gc_ctx()->resv_valid = 0;
	gc_ctx()->exc_taken = 0;
	gc_ctx()->dc = 0;
	memset(gc_ctx()->sr, 0, sizeof(gc_ctx()->sr));

	//state the ipl leaves for a dol : translation on (bats) , fp on
	msr = MSR_FP | MSR_IR | MSR_DR | MSR_RI;

	//stack pointer (?)
	gpr[1] = 0x81600000;

	spr_reset();
	//the ipl/os leaves paired singles , psq and the gather pipe on
	HID2 = HID2_LSQE | HID2_WPE | HID2_PSE;
	timer_reset();
	mtag_reset();

	sched_cancel(slice_ev);
	slice_ev = sched_in(gc_cfg.gx_relaxed ? CPU_SLICE_RELAXED : CPU_SLICE, slice_event, 0);
}

void int_cpu_thread_init()
{
	ngc_log("cpu thread init");
}

void int_cpu_thread_term()
{
	ngc_log("cpu thread term");
}

//ends the current run , the loop services events/interrupts
void int_cpu_end_timeslice()
{
	sched_break();
}

//events and interrupts are delivered only between guest blocks : a block ends after a block ending op
//(branches , sc , rfi , isync , mtmsr , mtfs* , icbi , some mtspr , gisa::ends_block) , an op that raised an
//exception , or GISA_BLK_CAP ops . the dynarec ends its blocks at the same points , so both deliver
//events on the same instruction boundary (time still advances per op , mftb/dec reads are exact)
static_assert(GISA_BLK_CAP < 256, "ctx.ileft is a u8");
void int_cpu_thread_run()
{
	ngc_log("cpu thread run");
	gc_context* c = gc_ctx();
	u32 cap = int_exact_events ? 1 : GISA_BLK_CAP;

	//main cpu loop
	do
	{
		//run blocks up to the next event
		while (c->scyc < c->snext)
		{
			c->ileft = cap;
			for (;;)
			{
				//get opcode
				u32 op = g_fetch32(pc);

				//b . : the idle loop (a whole block , pc stays) , or the end of a hw-test
				if (op == 0x48000000)
				{
					if (int_stop_on_self_branch)
					{
						b_cpu_run = false;
						sched_break();
						break;
					}
					//nothing runs until the next event : skip to it (the same as one op at a time) . mid block scyc
					//can be past snext already , then it is the one op
					npc = pc;
					//(gx work first , async)
					if (c->scyc < c->snext && gx_idle_wait())
						sched_break();
					else
						c->scyc = c->scyc < c->snext ? c->snext : c->scyc + CPU_CPI;
					break;
				}

				//decode & execute handler , branches/exceptions set npc
				npc = pc + 4;
				cpu_op_table[gisa::decode(op)](op);
				pc = npc;

				c->scyc += CPU_CPI;
				//the op count , block ending ops (their cpu_op_table wrapper) , exceptions and the halt all end it
				//through ileft , one test per op
				if (--c->ileft == 0)
					break;
			}
			//reload scyc instead of keeping it in registers across the block (i686 gcc moves the u64 add to sse)
			std::atomic_signal_fence(std::memory_order_seq_cst);
		}

		sched_run_due();
		check_interrupts();

		if (int_max_cycles && sched_now() >= int_max_cycles)
			b_cpu_run = false;

		//still running ?
	}
	while (b_cpu_run);
}


cpu_if cpu_interpreter = {
	int_cpu_thread_init,
	int_cpu_thread_term,
	int_cpu_thread_run,
	int_cpu_init,
	int_cpu_term,
	int_cpu_reset,
	&b_cpu_run,
	0,
	0
};
