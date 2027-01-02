#pragma once
#include "types.h"
#include "gc/cpu_if.h"
#include "gc/sched.h"
#include "gc/host/time_rec.h"
#include "gc/host/audio_out.h"

bool check_interrupts();//exceptions.h

extern cpu_if cpu_interpreter;
//a timeslice w/ --gx-sync relaxed : the gx's interrupts come whenever its thread is done anyway . (ANT_TIME , gc/aot/aot_ccall.cpp ,
//goes from one to the next)
#define CPU_SLICE_RELAXED (16384)
#if NGC_AOT_RUN
//what tells an interrupt handler from a thread w/ msr[fp] off , for the aot (gc/aot/aot_run.cpp) . who takes a handler for a thread or
//a thread for a handler is slower , not wrong
extern bool cpu_in_exc;
//check_interrupts would take one
bool cpu_irq_due();
#endif
//between runs , after the blocks that ran till the next event : the time (--time-rec audio) , the events , the interrupts
static INLINE void cpu_events()
{
	if (trec_on)
		trec_look();
	sched_run_due();
	if (sched_now() >= audio_pump_at)
		audio_pump();
	if (check_interrupts())
		trec_irq = true;
}
