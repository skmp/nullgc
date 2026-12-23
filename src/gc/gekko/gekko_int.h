#pragma once
#include "types.h"
#include "gc/cpu_if.h"

extern cpu_if cpu_interpreter;
//the timeslice event (CPU_SLICE , bounds a run) : the idle skip goes past it when nothing can raise
u64 cpu_slice_id();