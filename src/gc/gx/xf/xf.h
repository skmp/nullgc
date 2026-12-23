#pragma once
#include "types.h"
#include "gc/gx/gx_types.h"

//transform unit + primitive assembly (module xf/ , gx thread)
//gx_vtx -> position/normal transform (matrix indices) , projection , lighting (2 channels) , texgen ,
//post transform -> primitive assembly (GX_PRIM_*) -> clip (view volume , near/far) -> cull -> viewport ->
//gx_tri in su space (gx_types.h : 1/12 px , +342 bias , window z , w , colors 0-255 , s/q t/q q) through gx_tri_new()
//lines/points become 2 triangles each (BP_LINE_PT width/size/tex offsets) , flags GX_TRI_LINE/POINT
//
//reads : gx_xf (gx_cp.h) : matrices , normal/post matrices , lights , all XF_* regs (gx_regs.h)
//        gx_bp.bp[BP_GENMODE] (cull mode , texgen/color counts) , gx_bp.bp[BP_LINE_PT]
//        gx_cpr.vcd (what the vertices carry , if needed beyond XF_INVTXSPEC)
//produces : gx_tri (gx_tri_new() slots , filled completely before the next gx_tri_new)
//precision : the hw's truncating floats (xf_fp.h , xf_lu.h)

bool xf_init();
void xf_reset();
void xf_term();
//the fifo reset (PI 0x3018) : what the xf keeps of earlier vertices (xf.cpp) starts over
void xf_fifo_reset();

//word i of a LOAD_XF of n words at a goes to xf address xf_load_addr(a , n , i) , ~0u : dropped . the matrix memory
//(0x000 - 0x0FF , a load that stays in it) takes word pairs (measured r4) : pair k at (a & ~3) + 2k , + 1 , an odd last
//word is dropped (a lone word is lost , an unaligned start lands in the row's first words) . 0x400+ (normals) , 0x600+
//(lights) and the regs take single words . not measured : 5 word loads at 6 / 7 (once like a 4 word load at 8) , loads
//running past 0x100 (here word by word) , LOAD_INDX (word by word)
static INLINE u32 xf_load_addr(u32 a, u32 n, u32 i)
{
	if (a + n > 0x100)
		return a + i;
	return (i | 1) < n ? (a & ~3u) + i : ~0u;
}
//xf memory / regs [addr , addr+n) changed (gx_xf has the values) , for cached derived state
void xf_changed(u32 addr, u32 n);
//one draw : prim GX_PRIM_* , v[0..n)
void xf_draw(u32 prim, const gx_vtx* v, u32 n);
//the same w/ the vertices still in the stream s (all there , not consumed) , in the format of a fused loader's plan . false :
//not done , load them
struct vtx_plan;
struct gx_stream;
bool xf_draw_raw(u32 prim, const vtx_plan* p, const gx_stream* s, u32 n);
