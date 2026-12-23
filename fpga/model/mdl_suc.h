#pragma once
#include "mdl.h"

//the setup unit crl_su (docs/fpga/SETUP.md) : a compact prim (4 words) and its 3 vertices -> the setup store's words , the
//bits of gx_prim_setup . a prototype , not in the command stream
//
//vertex , pairs of words , 8 byte aligned (SETUP.md 2.2) :
//  xy : x | y << 16 , su , s16 each         z : floor(z) << 1
//  c0 : r | g << 8 | b << 16 | a << 24       iw : rcp(w) , f32 , 0 for a nan or a denormal
//  [c1                                       0]  two colors
//  s , t of each texcoord : bits 0-26 B >> (5 , or 4 + g for g > 1) , signed (B : setup.h's T n) , 28-30 g = 14 - K
//  [q of each texcoord : W = rcp(w) q , f32 as iw , padded to a pair]  SUC_QO
#define SUC_VMAX 32
#define SUC_QO 1//a texcoord's q isn't 1 : the vertices have a W for each , iw isn't used
//what a draw's prims have in common (in the state header , SETUP.md 2.3)
struct suc_draw
{
	u32 ncol, ntex, flags;
	s32 ofs_x, ofs_y;
};
//the prim : bbox 4 x 10 bits , state header 15 , vertices 3 x 21 (8 byte units from PRIM_BASE)
struct suc_prim
{
	u32 x0, y0, x1, y1, st, v[3];
};
void suc_pack(const suc_prim* p, u32 w[4]);
void suc_unpack(const u32 w[4], suc_prim* p);

static INLINE u32 suc_vwords(const suc_draw* d)
{
	return 4 + (d->ncol == 2 ? 2 : 0) + d->ntex * 2 + (d->flags & SUC_QO ? (d->ntex + 1) & ~1u : 0);
}
//the arm's side . flags of a draw : from its triangles
void suc_draw_get(const gx_rs* rs, const gx_tri* t, u32 n, suc_draw* d);
void suc_vtx(const gx_rs* rs, const suc_draw* d, const gx_svtx* v, u32* w);
//culls as gx_prim_setup does (false : nothing to draw) , the box
bool suc_box(const gx_rs* rs, const gx_tri* t, suc_prim* p);

//the unit . the words the readers don't look at (SETUP.md 2.4) are 0
void suc_setup(const suc_draw* d, const suc_prim* p, const u32* const v[3], gx_prim* o);
//gx_prim_setup's record w/ the same words 0 : what suc_setup has to give
void suc_ref(gx_prim* p);

//the fuzz's random triangles (mdl_fuzz.cpp) , for the bench
void mdl_fuzz_seed(u64 s);
void mdl_fuzz_tri(gx_tri* t, gx_rs* rs);
void mdl_fuzz_ext(gx_tri* t, gx_rs* rs);
