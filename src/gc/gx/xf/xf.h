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
//a draw in pieces , as its vertices come (--xf-fast on neon , a backend that takes records or compact prims) . xf_open : how it goes ,
//  XF_WHOLE   not here : xf_draw w/ all of them
//  XF_LOADED  xf_piece
//  XF_RAW     xf_piece_raw : right from the stream (records : a fused loader's format , compact prims : any) , up to 4 bytes
//             before it are read too
//then pieces of any size (>= 1 , a loaded one can be empty) , last : the draw's end . the state stays the same until then .
//a piece's vertices aren't looked at after it . a draw that never ends (fifo abort) is just dropped
struct vtx_plan;
struct gx_stream;
#define XF_WHOLE 0
#define XF_LOADED 1
#define XF_RAW 2
#define XF_CHUNK 60//done at once (whole triangles and quads) : positions , attributes and the stream fit the l1 ; loaded pieces are best this size
u32 xf_open(u32 prim, const vtx_plan* p);
void xf_piece(const gx_vtx* v, u32 n, bool last);
void xf_piece_raw(const gx_stream* s, u32 n, bool last);
//draws in a row , the same but for their counts and nothing between them : the n vertices at s , a draw's right after its xf_open
//(XF_RAW) , and the draws behind it , as many as are whole in r->bytes from s on , drawn as one w/ the backend . in all of these
//bytes a command may start . how many it took , 0 : none (xf_piece_raw then) , else it was the end of the draw
struct xf_run
{
	u32 op, bytes;//the draw's command
	//what was in them : draws , their vertices , the draws w/o any besides
	u32 draws, verts, empty;
};
u32 xf_join(const gx_stream* s, u32 n, xf_run* r);
extern bool xf_no_join;//--gx-verts single : each draw alone , not w/ the ones right behind it (to compare ; not in gc_config.h : the aot version is made from that)
extern bool xf_no_raw;//tests : XF_LOADED for XF_RAW , w/ compact prims XF_WHOLE (the scalar path's)
extern bool xf_no_reuse;//tests : lists w/ compact prims as the other prims , every vertex transformed , by the kernels in c++ , any light by xl_light , none by xk.h's
//tests : count the kernels of xc.h that run ; those of group g (0 : there is none)
extern bool xc_cov;
u32 xc_cov_get(u32 g, const char** name, u32* n, const u32** hits);
