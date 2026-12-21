#pragma once
//--cpu jit (x86-64 and A32 hosts) : the interpreter's dispatch loop over translated code (rt.h) . events and interrupts are
//delivered between dispatches , which end on guest block boundaries (sec. 17) . a region the back end can't compile
//yet (a pass gave up : nir_fail , or the runtime isn't there) runs through irint's code cache instead (cpu_irint.h) ,
//so everything runs end to end whatever has landed ; the reasons are counted and printed at exit
//(NGC_JIT_VERBOSE=1 : each new one when it happens) . --jit-lockstep (lockstep.h) checks every block against the
//interpreter . other hosts : gc_jit_available() is false , the frontends refuse --cpu jit
#include "types.h"
#include "gc/cpu_if.h"

extern cpu_if cpu_jit;

struct cpu_jit_stats
{
	u64 dispatches;//rt_run / rt_step calls
	u64 native;//regions run as translated code
	u64 fallback;//regions run on irint
	u64 guards;//entry guard failures (EK_PRECOND)
	u64 nojit;//regions marked "no translation" (compile failed)
};
extern cpu_jit_stats cpu_jit_st;
//--jit-lockstep
extern bool jit_lockstep;
//one region from ctx.pc (ctx.pc not a 'b .') : translated (compiled on a miss) or the irint fallback , returns the
//exit kind (EK_STOPB : stop , EK_EVENT : the downcount ran out first) . lockstep's jit side
u32 cpu_jit_region(u32 rfl);
//the fail reasons so far (count , text) , i < returned count
u32 cpu_jit_fails(u32 i, u64* n, const char** msg);
