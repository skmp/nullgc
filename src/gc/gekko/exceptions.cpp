#if NGC_AOT_RUN
//(gekko/regs.h has pc and others as macros)
#include "gc/aot/aot_run.h"
#endif
#include "exceptions.h"
#include "mtag.h"
#include "gc/sched.h"
#include "gc/pi/pi.h"
#include "gc/gx/gx.h"
#include "gc/dsp/dsp.h"
#include "gekko_int.h"

extern std::atomic<bool> b_cpu_run;

bool cpu_halt_on_invalid = false;
bool cpu_halted_invalid = false;

#if NGC_AOT_RUN
//a handler runs : from an exception on , until interrupts are on again (gekko_int.h) . one taken while they were off (an sc , a first
//float in a critical section) : until its rfi , back to where it was
bool cpu_in_exc;
static struct
{
	u32 at;
	bool off, was;
} exc_from;
static void exc_in(u32 at, u32 m)
{
	exc_from = { at & ~3u, !(m & MSR_EE), cpu_in_exc };
	cpu_in_exc = true;
}
static void exc_out(u32 to)
{
	if (cpu_in_exc && exc_from.off && !(msr & MSR_EE) && to - exc_from.at <= 4)
	{
		cpu_in_exc = exc_from.was;
		exc_from.off = false;
	}
}
#endif

//750cl : srr1 keeps msr 16-23,25-27,30-31 (+ the reason bits) ,
//then pow ee pr fp fe0 se be fe1 ir dr ri are cleared , me ip ile kept , le = ile
void raise_exception(u32 vector, u32 srr0_v, u32 srr1_bits)
{
	u32 m = msr;
	SRR0 = srr0_v;
	SRR1 = (m & MSR_SRR1_MASK) | srr1_bits;
	u32 nm = m & (MSR_ILE | MSR_ME | MSR_IP);
	if (m & MSR_ILE)
		nm |= MSR_LE;
	msr = nm;
	npc = ((m & MSR_IP) ? 0xFFF00000 : 0) | vector;
	gc_ctx()->exc_taken = 1;
	gc_ctx()->ileft = 1;
	mtag_update();
#if NGC_AOT_RUN
	exc_in(srr0_v, m);
#endif
}

void exc_pend(u32 bits)
{
	gc_ctx()->exc_pending |= bits;
	//the loop checks interrupts at the next event
	if (msr & MSR_EE)
		sched_break();
}
void exc_unpend(u32 bits)
{
	gc_ctx()->exc_pending &= ~bits;
}

//pi interrupt cause & mask
//the gx is synced first : its raises show up at the same point in both gx modes (deterministic)
u32 ext_irq_pending()
{
	dsp_irq_poll();
	gx_poll();
	return pi_irq_active();
}

//the checks between blocks : --gx-sync relaxed doesn't wait
static u32 ext_irq_check()
{
	dsp_irq_poll();
	gx_poll_irq();
	return pi_irq_active();
}

void ext_irq_changed()
{
	if (msr & MSR_EE)
		sched_break();
}

//priority : external , then decrementer
bool check_interrupts()
{
	if (!(msr & MSR_EE))
		return false;
	u32 vec;
	if (ext_irq_check())
		vec = EXC_EXT;
	else if (gc_ctx()->exc_pending & EXC_PEND_DEC)
	{
		exc_unpend(EXC_PEND_DEC);
		vec = EXC_DEC;
	}
	else
		return false;
	//between instructions , srr0 = the next one to run
	raise_exception(vec, pc, 0);
	pc = npc;
	return true;
}

#if NGC_AOT_RUN
bool cpu_irq_due()
{
	return (msr & MSR_EE) && (ext_irq_check() || (gc_ctx()->exc_pending & EXC_PEND_DEC));
}
#endif

//fe0|fe1 going on w/ fpscr[fex] already set takes the fp enabled program exception right
//after the instruction , srr0 = the next one (npc) , srr1[15] says so
void msr_write(u32 v)
{
	u32 old = msr;
	msr = v;
	mtag_update();
#if NGC_AOT_RUN
	if (v & MSR_EE)
		cpu_in_exc = false;
#endif
	//ee on : what check_interrupts would take now (the same ext_irq_check , at the same point : the gx is synced
	//there either way) . nothing pending , no break (the os' disable/restore pairs , millions a second)
	if (!(old & MSR_EE) && (v & MSR_EE) && ((gc_ctx()->exc_pending & EXC_PEND_DEC) || ext_irq_check()))
		sched_break();
	if (!(old & (MSR_FE0 | MSR_FE1)) && (v & (MSR_FE0 | MSR_FE1)) && (fpscr & FPSCR_FEX))
		raise_exception(EXC_PROGRAM, npc, SRR1_PROG_FPE | SRR1_PROG_NEXT);
}

void exc_rfi()
{
	u32 m = (msr & ~MSR_SRR1_MASK) | (SRR1 & MSR_SRR1_MASK);
	npc = SRR0 & ~3;
	msr_write(m);
#if NGC_AOT_RUN
	exc_out(npc);
	aot_back(npc);
#endif
}

//logs once per name
void cpu_invalid_op(const char* name, u32 op)
{
	static const char* seen[256];
	static u32 seen_cnt;
	bool found = false;
	for (u32 i = 0; i < seen_cnt; i++)
	{
		if (strcmp(seen[i], name) == 0)
			found = true;
	}
	if (!found || cpu_halt_on_invalid)
	{
		if (!found && seen_cnt < 256)
			seen[seen_cnt++] = name;
		printf("%s : 0x%X @ 0x%X not implemented\n", name, op, pc);
	}
	if (cpu_halt_on_invalid)
	{
		cpu_halted_invalid = true;
		b_cpu_run = false;
		sched_break();
		gc_ctx()->exc_taken = 1;
		gc_ctx()->ileft = 1;
		return;
	}
	exc_program(SRR1_PROG_ILL);
}
