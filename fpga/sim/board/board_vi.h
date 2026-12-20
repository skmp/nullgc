#pragma once
#include "types.h"

//the board's vi conversion (docs/fpga/RTL.md 6.14 , crl_board_yuv) : bt.601 yuv -> rgb in integers , the pixel pair
//of a yuyv word (guest order y0 u y1 v) shares u and v . the board bench's reference and core_sim's xfb dump
static INLINE u8 board_clamp8(s32 x)
{
	return x < 0 ? 0 : x > 255 ? 255
	                           : (u8)x;
}
static INLINE void board_yuv_rgb(u8 y, u8 u, u8 v, u8 rgb[3])
{
	s32 c = y - 16, d = u - 128, e = v - 128;
	//a negative sum is 0 (the rtl's sign bit) : no shift of a negative value
	s32 r = 298 * c + 409 * e + 128, g = 298 * c - 100 * d - 208 * e + 128, b = 298 * c + 516 * d + 128;
	rgb[0] = r < 0 ? 0 : board_clamp8(r >> 8);
	rgb[1] = g < 0 ? 0 : board_clamp8(g >> 8);
	rgb[2] = b < 0 ? 0 : board_clamp8(b >> 8);
}
//a line of yuyv (guest order , w even) to rgb triples
static INLINE void board_yuyv_line(const u8* s, u32 w, u8* rgb)
{
	for (u32 x = 0; x < w; x += 2, s += 4, rgb += 6)
	{
		board_yuv_rgb(s[0], s[1], s[3], rgb);
		board_yuv_rgb(s[2], s[1], s[3], rgb + 3);
	}
}
