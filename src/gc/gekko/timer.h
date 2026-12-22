#pragma once
#include "types.h"
#include <stdint.h>
#include "gc/sched.h"

//time base and decrementer , both tick at core/12 (bus/4 , 40.5 mhz)
//kept as an offset from the scheduler clock , nothing ticks per instruction
#define TB_DIV 12//tb_div12 below

//x / 12 , exact for every x . 32 bit hosts have no 64 bit divide by a constant (libgcc's __udivmoddi4 , a call
//per mftb) : (x / 4) / 3 as the high half of (x / 4) * ceil(2^65 / 3) , from 32x32 products
static INLINE u64 tb_div12(u64 x)
{
#if UINTPTR_MAX == 0xFFFFFFFFu
	u64 y = x >> 2;
	u32 a0 = (u32)y, a1 = (u32)(y >> 32);
	const u32 b0 = 0xAAAAAAABu, b1 = 0xAAAAAAAAu;
	u64 p00 = (u64)a0 * b0, p01 = (u64)a0 * b1, p10 = (u64)a1 * b0, p11 = (u64)a1 * b1;
	u64 mid = (p00 >> 32) + (u32)p01 + (u32)p10;
	return (p11 + (p01 >> 32) + (p10 >> 32) + (mid >> 32)) >> 1;
#else
	return x / 12;
#endif
}

#if UINTPTR_MAX == 0xFFFFFFFFu
//the last whole tick far enough back : a clock less than 2^32 cycles past it is one umull (the cpu thread's)
extern u64 tb_near_cyc, tb_near_tick;
#endif
static INLINE u64 tb_ticks()
{
#if UINTPTR_MAX == 0xFFFFFFFFu
	u64 now = sched_now(), past = now - tb_near_cyc;
	if (__builtin_expect((u32)(past >> 32) != 0, 0))
	{
		//2^32 cycles on , or the clock went back
		tb_near_tick = tb_div12(now);
		tb_near_cyc = tb_near_tick * TB_DIV;
		return tb_near_tick;
	}
	return tb_near_tick + (u32)(((u64)(u32)past * 0xAAAAAAABu) >> 35);
#else
	return tb_div12(sched_now());
#endif
}
//64 bit tb , tbl/tbu are its halves
u64 tb_read();
void tb_write(u64 v);
void tb_write_l(u32 v);//mtspr 284
void tb_write_u(u32 v);//mtspr 285

//dec counts down , the 0 -> -1 transition (msb 0 -> 1) requests a decrementer exception
u32 dec_read();
//mtspr 22 , a write that sets the msb from 0 to 1 requests one too
void dec_write(u32 v);

//cpu reset , tb = 0 , dec = 0xFFF00000 , cancels/reschedules the dec event
void timer_reset();
