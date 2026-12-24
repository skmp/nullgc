//idle skip (idle.h)
#include "idle.h"
#include "region.h"
#include "gc/mem/gmem.h"
#include "gc/sched.h"
#include "gc/gx/gx.h"
#include "gc/gekko/gekko_int.h"

u32 jit_idle_skip = IDLE_NORMAL;
//gekko/exceptions.h (its regs.h macros would hit the ctx member names here)
u32 ext_irq_pending();
idle_stats idle_st;

//the last EK_IDLE exit : its head , mem_io_timed then
static u32 last_pc = 1, last_io;

u32 idle_rfl(u32 rfl)
{
	return jit_idle_skip != IDLE_OFF && !(rfl & RF_EXACT) ? rfl | RF_IDLE : rfl;
}

void idle_log()
{
	if (idle_st.exits)
		ngc_log("idle : %llu exits , %llu skipped to the event , %llu aggressive , %llu guest cycles skipped", (unsigned long long)idle_st.exits, (unsigned long long)idle_st.skips, (unsigned long long)idle_st.aggr, (unsigned long long)idle_st.cyc);
}

//the iterations of l cycles from c's time up to the first that ends at or past t
static u64 iters(u64 span, u64 l)
{
	return span <= 0xFFFFFFFFu ? (u64)(((u32)span + (u32)l - 1) / (u32)l) : (span + l - 1) / l;
}

void idle_exit(gc_context* c)
{
	idle_st.exits++;
	//an interp'd back edge (ctx.npc) may be the fall through too
	u32 n = rgn_idle_len(c->pc);
	//gx work on its way (--fpga-irq async) : waited for w/ the time stopped , then the guest looks again
	if (n && c->scyc < c->snext && c->pc == last_pc && mem_io_timed == last_io && gx_idle_wait())
		sched_break();
	if (n && c->scyc < c->snext)
	{
		//one cycle an insn (the interpreter's CPU_CPI)
		u64 l = n, t = c->snext, k;
		if (c->pc == last_pc && mem_io_timed == last_io)
		{
			//the timeslice only bounds the run for raises from the gx thread : w/ the gx drained (what
			//check_interrupts does at each slice , both gx modes , inline it may raise and break) and nothing
			//pending , none can come before the next real event , every slice up to it would find the same
			//(prefer audio : the time doesn't jump , each slice waits for the clock and sees what came meanwhile)
			bool quiet = !trec_on && !ext_irq_pending();
			t = c->snext;
			if (quiet && c->scyc < t)
			{
				u64 o = sched_first_except(cpu_slice_id());
				if (o > t && o != ~(u64)0)
					t = o;
			}
			k = c->scyc < t ? iters(t - c->scyc, l) : 0;
			idle_st.skips += k != 0;
		}
		else if (jit_idle_skip == IDLE_AGGR)
		{
			k = iters(t - c->scyc, l);
			u64 a = (IDLE_AGGR_CYC + l - 1) / l;
			k = a < k ? a : k;
			idle_st.aggr++;
		}
		else
			k = 0;
		c->scyc += k * l;
		idle_st.cyc += k * l;
	}
	last_pc = n ? c->pc : 1;
	last_io = mem_io_timed;
}
