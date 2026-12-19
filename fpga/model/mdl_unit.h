#pragma once
#include "mdl.h"

//the units' inner pieces , exported for the rtl module benches (docs/fpga/RTL.md 6 , 7) : each rtl module is checked
//bit for bit against the model function it implements . a bench may add its own exports in a header of its own
//(mdl_<key>.h) , never in mdl.h

//mdl_tex.cpp : the texture unit split as the rtl is (tex_addr , tex_l1 , tex_filt)
//a texel's lines and place : a (and a2 , rgba8's second line w/ two) are 32 byte aligned line addresses , guest pa
//(tm 0) or tmem offset (tm 1) ; n the texel's index in its block , bx by its place
struct mdl_taddr
{
	bool ok, tm, two;
	u32 a, a2, n, bx, by;
};
s32 mdl_tex_lod(const mdl_map* mp, const s32 st[4][2]);//quad lod , 1/32 , biased , -1 .. 320
//filter (true : linear) and levels from the quad's coordinates : l0 , l1 = l0 + 1 when f (mip fraction , 5 bits) != 0
bool mdl_tex_pick(const mdl_map* mp, const s32 st[4][2], u32* l0, u32* l1, u32* f);
u32 mdl_tex_wrap(s32 i, u32 n, u32 mode);
u32 mdl_tex_wrap1(s32 i, u32 a, u32 n, u32 mode);
s32 mdl_tex_lin_pos(s32 s, u32 l);
s32 mdl_tex_lin_next(s32 s, u32 l, u32 n, u32 mode);
u32 mdl_tex_lerp(u32 a, u32 b, u32 f, u32 n);
//texel (x , y) of level l -> its lines , then its colour out of the line bytes (guest order)
void mdl_tex_addr(const mdl_map* mp, u32 l, u32 x, u32 y, mdl_taddr* o);
void mdl_tex_dec(const mdl* m, const mdl_map* mp, const mdl_taddr* ta, u32 x, u32 y, const u8* line, const u8* d2, u8 o[4]);
//the texels of a pixel at level l0 + k as texel() takes them (x[0] y[0] , linear x[1] y[1] and the 6 bit weights)
void mdl_tex_taps(const mdl_map* mp, u32 l0, u32 k, s32 s, s32 t, bool lin, u32 x[2], u32 y[2], u32* fu, u32* fv);
//one filtered texel of level l0 + k (s , t level 0 coordinates , s17.6) , through the model's line cache
void mdl_tex_texel(mdl* m, const mdl_map* mp, u32 l0, u32 k, s32 s, s32 t, bool lin, u32 out[4]);
