#pragma once
#include "types.h"
#include "gc/gc_context.h"

//event scheduler , time is in gekko core cycles (486 mhz)
//the cpu runs until sched_next , then sched_run_due() calls the due events in time order ,
//events due at the same cycle in the order they were added
//events are one shot , a periodic event re adds itself from its callback

//param is the value given to sched_add , late is how many cycles past 'when' it runs
typedef void sched_cb(u32 param, u32 late);

#define SCHED_MAX 64

//current cycle , the cpu loop advances it (in gc_context , the dynarec reaches it from its base register)
#define sched_cyc (gc_ctx()->scyc)
//cycle of the earliest event (or sooner , after sched_break) , only the cpu thread writes it
#define sched_next (gc_ctx()->snext)

//the timeslice : bounds a run , so that the cpu loop sees what other threads want of it . nothing is called for it , the run that is on
//at its end books the next one , so many cycles from there . it isn't one of the events
#define sched_slice (*ctx_spr64(CTX_SSLICE))
//compiled code may do that by itself (ANT_TIME , gc/aot/aot_ccall.cpp) while the next slice ends before or at this cycle : no event is
//due till there . who enters the code takes something off it (aot_run.cpp)
#define sched_free (*ctx_spr64(CTX_SFREE))

static INLINE u64 sched_now()
{
	return sched_cyc;
}
//cb(param) at cycle 'when' (past/now = asap) , returns an id for sched_cancel , never 0
//ids are 64 bit and never reused , holding one past its event is safe
u64 sched_add(u64 when, sched_cb* cb, u32 param);
//add relative to now
static INLINE u64 sched_in(u64 cycles, sched_cb* cb, u32 param)
{
	return sched_add(sched_cyc + cycles, cb, param);
}
//removes a pending event , stale/0 ids are ignored , returns true if it was pending
bool sched_cancel(u64 id);
//true if id is still pending
bool sched_pending(u64 id);
//the earliest event's cycle , the slice isn't one (~0 : none)
u64 sched_first();
//slices of that many cycles , the first from now on
void sched_slices(u32 cycles);
//return from the cpu loop asap (interrupt check , stop) , next and free are recomputed by sched_run_due . (free : at the slice's last
//cycle next is the slice's end anyway , ANT_TIME would take it for one)
static INLINE void sched_break()
{
	sched_next = sched_cyc;
	sched_free = 0;
}
//runs everything due at sched_cyc , recomputes sched_next
void sched_run_due();
//drops all events , time 0
void sched_reset();
