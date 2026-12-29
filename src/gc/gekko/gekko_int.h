#pragma once
#include "types.h"
#include "gc/cpu_if.h"
#include "gc/sched.h"
#include "gc/host/time_rec.h"
#include "gc/host/audio_out.h"

bool check_interrupts();//exceptions.h

extern cpu_if cpu_interpreter;
//the timeslice event (CPU_SLICE , bounds a run) : the idle skip goes past it when nothing can raise
u64 cpu_slice_id();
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
