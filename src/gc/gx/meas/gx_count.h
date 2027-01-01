#pragma once
#include "types.h"

//counters for the vertices and draws of the gx thread (gx_count.cpp) , --gx-count file (nullGC , gxreplay) . only in NGC_GX_COUNT builds
//(cmake) , else the hooks aren't there : a build that counts isn't one to take times w/ (each vertex is copied and looked up a few times)
//  vertex reuse : what xc_new (xf/xc_tri.h) is asked for , finds , and why not
//  the same w/ other tables (models on the same vertices) , their time on this host : gxc_bench
//  draws : sizes , what was written since the one before , runs that could be one
//while it counts each draw goes alone and lists w/o their search (xf_no_join , xf_no_reuse) : it's about the game's draws and xc_new's
//table , not about what xf/xc_list.h finds
//the part about xc_new needs the neon kernels (32 bit arm , --xf-fast , clipper w/ compact prims) , the rest runs everywhere

#ifndef NGC_GX_COUNT
#define NGC_GX_COUNT 0
#endif

#if NGC_GX_COUNT
extern const char* gxc_file;//--gx-count
extern u32 gxc_keep;//frames whose vertices are kept for gxc_bench
extern bool gxc_on;
void gxc_open();//counts from here on
void gxc_close();//the report

//gx_cp.cpp : before a cp register is written ; n xf words were at a ; a bp register was
void gxc_cp(u32 reg);
void gxc_xf(u32 a, u32 n);
void gxc_bp(u32 reg);
struct vtx_plan;
struct gx_stream;
void gxc_draw(u32 prim, u32 vat, u32 count, const vtx_plan* p);
void gxc_piece(const gx_stream* s, u32 n);
void gxc_draw_end();
void gxc_frame();//an xfb copy

//xf/xc_*.h : m new vertices at window places i0 .. (s : the ends of their bytes in the piece) , vb bytes packed ; a kept one moved ;
//place i asked for its first time , found or not ; the table emptied (seg : another segment , the places are gone too) ; n words w/ np
//prims , nr references went to the arena
void gxc_window(const u8* const* s, u32 i0, u32 m, u32 vb);
void gxc_move(u32 a, u32 o);
void gxc_new(u32 i, bool hit);
void gxc_empty(bool seg);
void gxc_put(u32 n, u32 np, u32 nr);
#define GXC(x)                                     \
	do                                         \
	{                                          \
		if (__builtin_expect(gxc_on, 0)) \
			x;                         \
	} while (0)
#else
#define GXC(x) \
	do     \
	{      \
	} while (0)
#endif
