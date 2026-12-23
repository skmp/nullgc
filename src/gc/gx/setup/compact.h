#pragma once
#include "types.h"
#include "setup.h"

//compact prims (docs/fpga/COMMANDS.md 5.4 , SETUP.md) : a segment w/ GV_SEG_COMPACT has 4 words a prim and its vertices in
//the prim arena , shared by the prims , and the core sets the triangle up (fpga/rtl/su , the bits of gx_prim_setup) .
//here the words and the arm's side of them ; the unit's model is fpga/model/mdl_suc.cpp
//
//vertex , pairs of words , 8 byte aligned (SETUP.md 2.2) :
//  xy : x | y << 16 , su , s16 each         z : floor(z) << 1
//  c0 : r | g << 8 | b << 16 | a << 24       iw : rcp(w) , f32 , 0 for a nan or a denormal
//  [c1                                       0]  two colors
//  s , t of each texcoord : bits 0-26 B >> (5 , or 4 + g for g > 1) , signed (B : setup.h's T n) , 28-30 g = 14 - K
//  [q of each texcoord : W = rcp(w) q , f32 as iw , padded to a pair]  SUC_QO
#define SUC_VMAX 32
#define SUC_QO 1//a texcoord's q isn't 1 : the vertices have a W for each , iw isn't used
//what a draw's prims have in common (in its state header , words 6 and 7)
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
static INLINE void suc_pack(const suc_prim* p, u32 w[4])
{
	u64 a = (u64)p->x0 | (u64)p->y0 << 10 | (u64)p->x1 << 20 | (u64)p->y1 << 30 | (u64)p->st << 40;
	u64 b = (u64)p->v[0] | (u64)p->v[1] << 21 | (u64)p->v[2] << 42;
	w[0] = (u32)a, w[1] = (u32)(a >> 32), w[2] = (u32)b, w[3] = (u32)(b >> 32);
}

static INLINE void suc_unpack(const u32 w[4], suc_prim* p)
{
	u64 a = w[0] | (u64)w[1] << 32, b = w[2] | (u64)w[3] << 32;
	p->x0 = a & 1023, p->y0 = a >> 10 & 1023, p->x1 = a >> 20 & 1023, p->y1 = a >> 30 & 1023, p->st = a >> 40 & 0x7FFF;
	for (u32 i = 0; i < 3; i++)
		p->v[i] = b >> (i * 21) & 0x1FFFFF;
}

//the state header's words 6 , 7 (COMMANDS.md 5.5)
static INLINE void suc_hdr(const suc_draw* d, u32 w[2])
{
	w[0] = d->ntex | d->ncol << 4 | (d->flags & SUC_QO) << 8;
	w[1] = (u32)d->ofs_x | (u32)d->ofs_y << 16;
}
//false : counts out of range
static INLINE bool suc_hdr_get(const u32 w[2], suc_draw* d)
{
	d->ntex = w[0] & 15;
	d->ncol = w[0] >> 4 & 3;
	d->flags = w[0] >> 8 & SUC_QO;
	d->ofs_x = (s32)(w[1] & 0x7FF);
	d->ofs_y = (s32)(w[1] >> 16 & 0x7FF);
	return d->ncol <= 2 && d->ntex <= 8;
}

static INLINE u32 suc_vwords(const suc_draw* d)
{
	return 4 + (d->ncol == 2 ? 2 : 0) + d->ntex * 2 + (d->flags & SUC_QO ? (d->ntex + 1) & ~1u : 0);
}
//the arm's side (compact.cpp) . a draw's flags : from its triangles
void suc_draw_get(const gx_rs* rs, const gx_tri* t, u32 n, suc_draw* d);
void suc_vtx(const gx_rs* rs, const suc_draw* d, const gx_svtx* v, u32* w);
//culls as gx_prim_setup does (false : nothing to draw) , the box
bool suc_box(const gx_rs* rs, const gx_tri* t, suc_prim* p);
