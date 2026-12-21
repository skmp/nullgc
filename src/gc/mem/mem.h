#pragma once
#include "types.h"
#include "gmem.h"
#include "_vmem.h"

bool mem_init();
void mem_reset();
void mem_term();

//ea accesses , ram inline , everything else through the slow path (0xC too w/ two views , gmem_fast)
static INLINE u8 ReadMem8(u32 ea)
{
	u32 pa = mem_fast_pa(ea, 1);
	if (pa != 0xFFFFFFFF)
		return g_r8(pa);
	return mem_slow_r8(ea);
}
static INLINE u16 ReadMem16(u32 ea)
{
	u32 pa = mem_fast_pa(ea, 2);
	if (pa != 0xFFFFFFFF)
		return g_r16(pa);
	return mem_slow_r16(ea);
}
static INLINE u32 ReadMem32(u32 ea)
{
	u32 pa = mem_fast_pa(ea, 4);
	if (pa != 0xFFFFFFFF)
		return g_r32(pa);
	return mem_slow_r32(ea);
}
static INLINE u64 ReadMem64(u32 ea)
{
	u32 pa = mem_fast_pa(ea, 8);
	if (pa != 0xFFFFFFFF)
		return g_r64(pa);
	return mem_slow_r64(ea);
}

static INLINE void WriteMem8(u32 ea, u8 v)
{
	u32 pa = mem_fast_pa(ea, 1);
	if (pa != 0xFFFFFFFF)
		g_w8(pa, v);
	else
		mem_slow_w8(ea, v);
}
static INLINE void WriteMem16(u32 ea, u16 v)
{
	u32 pa = mem_fast_pa(ea, 2);
	if (pa != 0xFFFFFFFF)
		g_w16(pa, v);
	else
		mem_slow_w16(ea, v);
}
static INLINE void WriteMem32(u32 ea, u32 v)
{
	u32 pa = mem_fast_pa(ea, 4);
	if (pa != 0xFFFFFFFF)
		g_w32(pa, v);
	else
		mem_slow_w32(ea, v);
}
static INLINE void WriteMem64(u32 ea, u64 v)
{
	u32 pa = mem_fast_pa(ea, 8);
	if (pa != 0xFFFFFFFF)
		g_w64(pa, v);
	else
		mem_slow_w64(ea, v);
}

#define IReadMem32 g_fetch32

bool IsOnRam(u32 address);
u32 GetRamPageFromAddress(u32 RamAddress);
