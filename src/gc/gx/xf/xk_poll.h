#pragma once
//the vertex kernels' maker is on a stack of its own (xk.h , docs/dynarec/VERTEX-KERNELS.md 5.1) : what takes long in the making of one asks
//here whether its thread wants to go on w/ its own work , every 500 insns or so , 2800 at most . anywhere : nothing is held , the other
//thread may go on w/ it later (so no __thread in there , no pointer to anything of a thread's)
#include "types.h"
#define XK_STACK (256 << 10)
extern u8* xk_stk;//the maker's , 0 : there is none
void xk_yield();//from there : back to who runs the maker , if it doesn't wait any more or its time is over
//anybody else who makes one (the builder , sync , tests) has no maker , or is on another stack (xk_yield looks) : nothing
static INLINE void xk_poll()
{
	if (__builtin_expect(__atomic_load_n(&xk_stk, __ATOMIC_RELAXED) != 0, 0))
		xk_yield();
}
//memcpy and memset w/ stops
#define XK_PIECE 1024
static INLINE void xk_copy(void* d, const void* s, size_t n)
{
	for (size_t i = 0; i < n; i += XK_PIECE)
	{
		xk_poll();
		memcpy((u8*)d + i, (const u8*)s + i, n - i < XK_PIECE ? n - i : XK_PIECE);
	}
}
static INLINE void xk_fill(void* d, u8 v, size_t n)
{
	for (size_t i = 0; i < n; i += XK_PIECE)
	{
		xk_poll();
		memset((u8*)d + i, v, n - i < XK_PIECE ? n - i : XK_PIECE);
	}
}
