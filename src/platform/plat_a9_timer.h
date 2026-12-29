#pragma once
#include "types.h"

//the cortex-a9's global timer as plat_time_us' clock : mapped from /dev/mem , read w/o a system call (~1 us on the board ,
//its kernel has no vdso clock) , as minicast's freerunning . it counts at a quarter of the cpu's clock , which cpufreq may
//change : the rate is measured against CLOCK_MONOTONIC , again every GT_SYNC us of use
#define GT_SYNC 500000

//the arithmetic alone (tests) . us at a raw count : us + ((raw - raw0) * mult >> 32)
struct gt_line
{
	u64 raw, us, mult;//mult : us a tick , 0.32
};
u64 gt_us(const gt_line& l, u64 raw);
//the line from here on : o the one so far , praw / pus the last sample , raw / us this one . never goes back : ahead of the
//clock it runs slower till that is there , behind it jumps
gt_line gt_next(const gt_line& o, u64 praw, u64 pus, u64 raw, u64 us);

//main thread , before others ask for the time . false : not a cyclone v , no /dev/mem , a clock that isn't right (plat_time_us
//stays w/ the system's) , says why where it is one
bool plat_a9_timer_init();
//false : not in use
bool plat_a9_time_us(u64* us);
