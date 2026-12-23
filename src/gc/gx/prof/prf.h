#pragma once
#include "types.h"

//gx workload profiler (--gx-profile file , off by default) , for sizing the fpga r0's caches and command ring :
//per frame counts of the gx work (draws , vertices , triangles through clip/cull , setup packet bytes , pixels
//through early z / alpha test / writes , efb copies , texture use) and trace driven cache models (prf_cache.h)
//of the efb tile cache , a binned efb and the texture l1 , run inline , host xf / setup times . a text report at gx_term
//
//frames : a frame ends at an efb -> xfb copy w/ draws before it and a vi field started in it (a copy of the same efb
//again goes to the next one) , its time is the vi fields that started in it . the window is in vi fields (--gx-profile-from F --gx-profile-to G ,
//G 0 : to the end) , the hooks go on some fields earlier so the caches are warm , frames that start before F or end
//after G aren't recorded
//cost : off , one predictable branch per draw / triangle batch / bp op / cpu efb access and none in the sw renderer's
//fast paths , + the xf's gx_stats tris_rej / clip / cull counts and draw_end's triangle count (always on) .
//on : the sw renderer runs serially , w/o its fast paths and a triangle at a time (the fpga's order) , the gx
//inline (gc_cfg.gx_inline) , the same pixels either way
//threads : inline only , so every hook comes from the emulation thread in stream order

//profiling configured , hooks on (warm up + window)
extern bool gx_prf_en, gx_prf;

bool gx_prf_open(const char* file, u32 from, u32 to);
//writes the report
void gx_prf_close();

//host clock for the xf / setup times (x86 : tsc , else 0)
static inline u64 gx_prf_clk()
{
#if defined(__x86_64__) || defined(__i386__)
	return __builtin_ia32_rdtsc();
#else
	return 0;
#endif
}

//host clocks in the backend's draw (gx_tri_flush) , the xf's time leaves them out
extern u64 gx_prf_be_clk;
//cp : a draw done , ntri triangles out of the xf , clk : xf_draw's host clocks
//(a draw in pieces , xf_piece .. : the backend's are in it)
void gx_prf_draw(u32 prim, u32 vat, u32 nvtx, u32 vsz, u32 ntri, u64 clk);
//cp : an op bp write (BP_COPY , BP_PRELOAD , BP_TLUT_LOAD , BP_TEX_INVAL , BP_DRAW_DONE , BP_TOKEN , BP_TOKEN_INT)
//before the backend runs it
struct gx_snap;
void gx_prf_bp(const gx_snap* st, u32 reg);
//cpu efb aperture access (w : poke)
void gx_prf_efb(bool w);
//vi field start (gx_prf_en) , field : its number from 0 (vo_field_count before it's posted)
struct vo_field;
void gx_prf_field(const vo_field* f, u32 field);

//sw backend (gx_prf) : n prims (0 or 1) out of setup , clk : the setup's host clocks
struct gx_prim;
void gx_prf_prim(const gx_prim* p, u32 n, u64 clk);
//sw backend (gx_prf) : runs the pe on q (sw_pe_quad_t) and records it
struct gx_quad;
void gx_prf_quad(gx_quad* q);
