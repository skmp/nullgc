#pragma once
//the code buffer every encoder writes into (x64_enc.h , a32_enc.h) , core . bytes go in little endian one at a time ,
//so the encoders and their tests are host independent (a ppc64be host emits the same bytes)
#include "types.h"

//bytes at p[0 .. cap) , `at` is the run time address of p[0] (branch math ; rx alias + delta if the tcb ever splits)
struct cbuf
{
	u8* p;
	u32 len, cap;
	u8 oflow;//wrote past cap : the contents are garbage , the caller retries w/ more room or gives up
	u64 at;
};
static INLINE void cb_init(cbuf& c, u8* p, u32 cap, u64 at)
{
	c.p = p;
	c.len = 0;
	c.cap = cap;
	c.oflow = 0;
	c.at = at;
}
static INLINE void cb_u8(cbuf& c, u32 v)
{
	if (c.len < c.cap)
		c.p[c.len] = (u8)v;
	else
		c.oflow = 1;
	c.len++;
}
static INLINE void cb_u16(cbuf& c, u32 v)
{
	cb_u8(c, v);
	cb_u8(c, v >> 8);
}
static INLINE void cb_u32(cbuf& c, u32 v)
{
	cb_u16(c, v);
	cb_u16(c, v >> 16);
}
static INLINE void cb_u64(cbuf& c, u64 v)
{
	cb_u32(c, (u32)v);
	cb_u32(c, (u32)(v >> 32));
}
//address of the next byte
static INLINE u64 cb_pc(const cbuf& c)
{
	return c.at + c.len;
}
//the word at ofs (patch points) , out of the buffer : oflow
static INLINE void cb_put32(cbuf& c, u32 ofs, u32 v)
{
	if (ofs + 4 > c.cap || ofs + 4 < ofs)
	{
		c.oflow = 1;
		return;
	}
	for (u32 i = 0; i < 4; i++)
		c.p[ofs + i] = (u8)(v >> (i * 8));
}
static INLINE u32 cb_get32(const cbuf& c, u32 ofs)
{
	if (ofs + 4 > c.cap || ofs + 4 < ofs)
		return 0;
	return c.p[ofs] | (c.p[ofs + 1] << 8) | (c.p[ofs + 2] << 16) | ((u32)c.p[ofs + 3] << 24);
}
