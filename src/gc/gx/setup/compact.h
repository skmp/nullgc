#pragma once
#include "types.h"
#include "setup.h"
#include "gc/gx/sw/sw_gold_fmt.h"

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

//---- records of up to 8 triangles (COMMANDS.md 5.4.2) , their references : sw_gold_fmt.h's GV_REF_* , GV_REC_*
//a strip's : triangle k has the places k , k + 1 , k + 2 , bit k of fl : k + 1 , k , k + 2 . v0 : place 0 , 1 is behind it , v2 : place 2 ,
//the others are behind it
static INLINE void suc_strip_pack(u32 fl, u32 st, u32 v0, u32 v2, u32 w[4])
{
	w[0] = fl, w[1] = st << 8 | GV_REC_STRIP, w[2] = v0 | v2 << 21, w[3] = v2 >> 11;
}
//a list's : 3 vertices a triangle , counted from v0
static INLINE void suc_list_pack(u32 v0, u32 st, const u8 ix[24], u32 w[8])
{
	w[0] = v0, w[1] = st << 8 | GV_REC_LIST;
	for (u32 i = 0; i < 6; i++)
		w[2 + i] = ix[i * 4] | (u32)ix[i * 4 + 1] << 8 | (u32)ix[i * 4 + 2] << 16 | (u32)ix[i * 4 + 3] << 24;
}
static INLINE u32 suc_rec_st(const u32* w)
{
	return w[1] >> 8 & 0x7FFF;
}
//triangle k of a strip or list record , vw : suc_vwords . false : a vertex past what 21 bits reach
static INLINE bool suc_rec_tri(const u32* w, u32 vw, u32 k, u32 v[3])
{
	const bool strip = w[1] & GV_REC_STRIP;
	u32 all = 0;
	for (u32 j = 0; j < 3; j++)
	{
		if (strip)
		{
			const u32 q = k + (j == 2 ? 2 : j ^ (w[0] >> k & 1));
			v[j] = q < 2 ? (w[2] & 0x1FFFFF) + q * (vw / 2) : (w[2] >> 21 | (w[3] & 0x3FF) << 11) + (q - 2) * (vw / 2);
		}
		else
		{
			const u32 i = k * 3 + j;
			v[j] = (w[0] & 0x1FFFFF) + (w[2 + i / 4] >> (i & 3) * 8 & 255) * (vw / 2);
		}
		all |= v[j];
	}
	return all < 1u << 21;
}
//the scissor for their boxes , in bits the state header has free : x0 y0 x1 y1 , efb pixels , inclusive , h : the header's 8 words
static INLINE void suc_sc_put(const u32 sc[4], u32 h[8])
{
	h[5] = (h[5] & 0x07FFFFFF) | sc[3] >> 5 << 27;
	h[6] = (h[6] & 0x13F) | sc[0] << 9 | sc[1] << 19 | (sc[3] & 7) << 29 | (sc[3] >> 3 & 3) << 6;
	h[7] = (h[7] & 0x07FF07FF) | (sc[2] & 31) << 11 | sc[2] >> 5 << 27;
}
static INLINE void suc_sc_get(const u32 h[8], u32 sc[4])
{
	sc[0] = h[6] >> 9 & 1023, sc[1] = h[6] >> 19 & 1023;
	sc[2] = (h[7] >> 11 & 31) | h[7] >> 27 << 5;
	sc[3] = h[6] >> 29 | (h[6] >> 6 & 3) << 3 | h[5] >> 27 << 5;
}
//the box the core makes from the vertices' first words : x0 y0 x1 y1 . false : it is empty (error 0x09)
static INLINE bool suc_rec_box(const u32 xy[3], const suc_draw* d, const u32 sc[4], u32 b[4])
{
	for (u32 a = 0; a < 2; a++)
	{
		s32 l = 32767, h = -32768;
		for (u32 i = 0; i < 3; i++)
		{
			const s32 c = (s16)(xy[i] >> (a * 16));
			l = c < l ? c : l, h = c > h ? c : h;
		}
		//(a floor)
		const s32 of = (a ? d->ofs_y : d->ofs_x) & ~1;
		l = (s32)((u32)(l + 5 + 12 * 4096) / 12) - 4096 - of;
		h = (s32)((u32)(h - 6 + 12 * 4096) / 12) - 4096 - of;
		l = l > (s32)sc[a] ? l : (s32)sc[a];
		h = h < (s32)sc[2 + a] ? h : (s32)sc[2 + a];
		if (l > h)
			return false;
		b[a] = (u32)l, b[2 + a] = (u32)h;
	}
	return true;
}

//the arm's side (compact.cpp) . a draw's flags : from its triangles
void suc_draw_get(const gx_rs* rs, const gx_tri* t, u32 n, suc_draw* d);
void suc_vtx(const gx_rs* rs, const suc_draw* d, const gx_svtx* v, u32* w);
//culls as gx_prim_setup does (false : nothing to draw) , the box
bool suc_box(const gx_rs* rs, const gx_tri* t, suc_prim* p);
