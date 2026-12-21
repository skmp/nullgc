//idle skip (idle.h)
#include "idle.h"
#include "region.h"
#include "gc/mem/gmem.h"

u32 jit_idle_skip = IDLE_NORMAL;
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

void idle_exit(gc_context* c)
{
	idle_st.exits++;
	//an interp'd back edge (ctx.npc) may be the fall through too
	u32 n = rgn_idle_len(c->pc);
	if (n && c->scyc < c->snext)
	{
		//one cycle an insn (the interpreter's CPU_CPI) : the iterations up to the first that ends at or past the event
		u64 l = n, k = (c->snext - c->scyc + l - 1) / l;
		if (c->pc == last_pc && mem_io_timed == last_io)
			idle_st.skips++;
		else if (jit_idle_skip == IDLE_AGGR)
		{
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
