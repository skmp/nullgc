#pragma once
#include "types.h"
#include "gc/gx/gx_types.h"
#include "rcp.h"

//triangle setup , 32x32 tile binning and the per pixel fixed point model (module setup/ , gx thread) ,
//shared by every renderer : the sw backend runs the per pixel functions below , the webgpu backend
//uploads the gx_prim records + tile lists and its wgsl does the same integer math (gx/webgpu/wgsl/raster.wgsl) ,
//the fpga will too . everything here is integer (the vertex floats are taken apart bit by bit) : per triangle 32x32->64
//multiplies , per pixel adders (+ shifts , clamps) and for a texcoord w/ a perspective divide one reciprocal and two
//products , so all renderers give the same bits
//
//the model is what a wii does , measured (docs/hw/GX_RASTER.md : what is exact on held out data , what isn't , no
//gamecube has confirmed it) : coverage , z , colors , texcoords bit exact . marked (*) : not measured , our choice
//
//reads : snapshot bp : BP_SCISSOR_TL/BR/OFS , BP_GENMODE (texgens , colors) , BP_TC_SCALE . fog : fog.h
//
//coordinates : su (gx_types.h) , 1/12 px . efb pixel = su pixel - scissor offset (2 * BP_SCISSOR_OFS , x bits 0-9 , y
//10-19 , so always even : su and efb quads are the same) , scissor BP_SCISSOR_TL/BR (su pixels , +342 bias , inclusive) ,
//compared before the offset
//
//coverage : the sample is the pixel center , 12 px + 6 . e_k = (b - a) x (p - a) for the edge a -> b opposite vertex k
//(v1 , v2 swapped when the area is negative) , a pixel is in when every e_k + bias_k >= 0 (bias -1 unless top/left : top
//left fill rule) . for any pixel of the bbox +- 1 |e_k| < 2^31 : an edge value is e_ref + dx (px - x0) + dy (py - y0) in
//32 bit two's complement (intermediate wrap is harmless , the result fits)
//
//planes : v0 is the triangle's first vertex (the original order , not swapped) , (xk , yk) su 1/12 px
//  A = (x1 - x0)(y2 - y0) - (x2 - x0)(y1 - y0) , ex = floor(log2 |A|) , m = sign(A) gx_rcp_su(|A| as 1.24 , lower bits
//  dropped) , w(n) = (n m) >> 15 (2^-(ex + 10)) , d1 = q1 - q0 , d2 = q2 - q0 ,
//  nx = d1 w(y2 - y0) + d2 w(y0 - y1) , ny = d1 w(x0 - x2) + d2 w(x1 - x0) ,
//  slopes Sx = nx >> (ex - 5) , Sy alike : 2^-15 q a 1/12 px (>> : floor , a negative count shifts left)
//  constant b (1/2 q) = 2 q0 + ((-Sx x0 - Sy y0) >> 14) , colors use 2^-31 slopes : ((-nx >> (ex - 21)) x0 ..) >> 30
//  z , colors , at su pixel (X , Y) , from the center of its quad :
//    v = (b + o) / 2 + Sx 12 (X | 1) + Sy 12 (Y | 1) , o = (+-6 (Sx >> c) +-6 (Sy >> c)) >> (14 - c) , + for odd X / Y ,
//    c = 10 for z , 11 for colors ; the value is floor(v) clamped to 0 .. 0xFFFFFF , 0-255
//    q : floor(window z) clamped , floor(color) clamped , 8 bits . colors are linear in screen space
//  texcoords , at the center of the quad's even pixel :
//    v = (b + o) / 2 + Sx (12 (X & ~1) + 6) + Sy (12 (Y & ~1) + 6) , o = (12 (X & 1) Sx + 12 (Y & 1) Sy) >> 14
//a gx_pl / gx_plc is a plane in 2^-15 units at the bbox's first quad : k (the value w/o o) , Sx , Sy , so for quad (i , j) from
//there v = k + 24 i Sx + 24 j Sy + (o << 14) , all mod 2^64 (mod 2^32 for colors) , >> 15 at the end . (o << 14) is
//(+-6 (Sx & ~(2^c - 1)) +-6 ..) & ~0x3FFF
//widths (the fewest that give these bits , proven , docs/fpga/COMMANDS.md 6.8 ; w/ the sign) : su 14 , deltas 15 (lines 16) ,
//A 29 , m 26 , w 25 (lines 26) , nx 50 for z , 34 colors , 51 texcoords . planes at covered pixels : z 46 , colors 30 ,
//texcoords 47 (the weights' cut can put a sliver's plane 2^29 z units off) ; texcoords of uncovered pixels (lod) 60 . stored
//in 64 and 32 here . what the hw does past its own widths isn't known
//
//texcoords (s/q , t/q in texels , the BP_TC_SCALE size n folded in) : planes of s W , t W and W , W = rcp(w) q (xf_fp.h ; the
//xf has s t multiplied by rcp(q) already)
//  the three W scaled by one power of 2 , by the largest exponent , to [0.5 , 1) . a negative float is the ones' complement
//  of its 24 bit mantissa everywhere below , >> : floor
//  the q plane is floor(W 2^24)
//  s , t apart : T = floor(s 2^20) , 36 bits , wraps , 0 under |s| 2^-21
//    B = T n , 38 bits , wraps (so s n wraps to +-131072 texels)
//    K = 14 - max(0 , floor(log2(max |B| 2^-20)) - 9) , 7 at least , |B| : ~B for a negative one , hi = min(15 , K + 2) ,
//    S = ((B >> (20 - hi)) floor(W 2^25)) >> (25 + hi - K)
//  a pixel : p , q = plane >> 14 (1/2 units) , q < 0 : ~q and ~P below , e = bits of q , m its top 21 , R = gx_rcp_px(m) ,
//    s17.7 texels = ((p R) >> 19) >> (K' + e - 30) , the low 25 bits , signed
//    K' (tk) = K , for K = 7 (65536 texels up) 8 , so the pixels get half the coordinate . q = 0 (*) : as 1
//  no divide (GX_PF_TCA) : the 3 W the same and 0xFFFFF8 .. 0xFFFFFF there (w 1 , 2 , 4 ..) : R = 2^20 everywhere , the
//    above is s17.7 = plane >> (K' + 8)
//every pixel of a covered 2x2 quad gets the 4 pixels' attributes (outside ones extrapolated , tex lod)

#define GX_TILE 32
#define GX_EFB_W 640
#define GX_EFB_H 528
#define GX_TILES_X ((GX_EFB_W + GX_TILE - 1) / GX_TILE)
#define GX_TILES_Y ((GX_EFB_H + GX_TILE - 1) / GX_TILE)
#define GX_TILES (GX_TILES_X * GX_TILES_Y)

//raster state from a snapshot
struct gx_rs
{
	s32 ofs_x, ofs_y;//scissor offset , efb = su - ofs
	s32 sc_x0, sc_y0, sc_x1, sc_y1;//efb scissor , inclusive , clamped to the efb
	s32 bx0, by0, bx1, by1;//the scissor box as set (su pixels)
	u32 ntex, ncol;
	bool aa;//multisampling : the bbox 1 px wider (the samples , sw_raster.cpp)
	u32 tcs[8][2];//BP_TC_SCALE size (+1)
};
void gx_rs_setup(gx_rs* rs, const gx_snap* st);
//the scissor limit (measured , pin/raster scis) : w/ the box spanning su pixel row 1364 , a triangle reaching su y 16374
//(that row's sample , after the clamp to 0 .. GX_SU_MAX) is lost whole when , its vertices sorted by x (ties : the
//lower index first) into l m r , m is above the line l -> r (the long-in-x edge is the lower side) . the same in x
//(box over column 1364 , su x 16374) drops , fills or draws a triangle by a rule not found : drawn here . true : lost
#define GX_SC_LIM 1364
static INLINE bool gx_su_lost(const gx_rs* rs, const s32 x[3], const s32 y[3])
{
	s32 cx[3], cy[3], mx = 0, my = 0;
	for (u32 k = 0; k < 3; k++)
	{
		cx[k] = x[k] < 0 ? 0 : x[k] > GX_SU_MAX ? GX_SU_MAX
		                                        : x[k];
		cy[k] = y[k] < 0 ? 0 : y[k] > GX_SU_MAX ? GX_SU_MAX
		                                        : y[k];
		mx = cx[k] > mx ? cx[k] : mx;
		my = cy[k] > my ? cy[k] : my;
	}
	const s32 e = GX_SC_LIM * GX_SU_ONE + GX_SU_HALF;
	if (rs->by0 > GX_SC_LIM || rs->by1 < GX_SC_LIM || my < e)
		return false;
	if (rs->bx0 <= GX_SC_LIM && rs->bx1 >= GX_SC_LIM && mx >= e)
		return false;
	u32 l = 0, m = 1, r = 2, t;
	if (cx[m] < cx[l])
		t = l, l = m, m = t;
	if (cx[r] < cx[m] || (cx[r] == cx[m] && r < m))
		t = m, m = r, r = t;
	if (cx[m] < cx[l] || (cx[m] == cx[l] && m < l))
		t = l, l = m, m = t;
	return (s64)(cy[r] - cy[l]) * (cx[m] - cx[l]) - (s64)(cx[r] - cx[l]) * (cy[m] - cy[l]) > 0;
}
static INLINE bool gx_rs_empty(const gx_rs* rs)
{
	return rs->sc_x0 > rs->sc_x1 || rs->sc_y0 > rs->sc_y1;
}

//planes , 2^-15 units , k at the bbox's first quad (x0 & ~1 , y0 & ~1) , slopes a 1/12 px
struct gx_pl
{
	u32 k[2], sx[2], sy[2];//64 bits , lo hi
};
struct gx_plc
{
	s32 k, sx, sy;
};

//one triangle , all integers (u32 words , the gpu reads them as is , GX_PRIM_W_* offsets)
#define GX_PF_NTEX 0x0F//flags bits 0-3 : texcoords
#define GX_PF_NCOL_SH 4//4-5 : colors
#define GX_PF_TC0 0x100//bit 8 + t : texcoord t is 0 everywhere
#define GX_PF_TCA 0x10000//bit 16 + t : texcoord t needs no divide (its q plane is 0 here)
struct gx_prim
{
	s32 x0, y0, x1, y1;//pixel bbox , efb , scissored , inclusive ; (x0 , y0) is the edges' reference pixel
	s32 e[3];//edge k at the reference pixel's center
	s32 dx[3], dy[3];//edge k step per pixel
	u32 bias;//bit k : edge k is not top/left (needs e_k >= 1)
	u32 st;//backend's state index (webgpu : the snapshot slot)
	u32 flags;
	gx_pl z;
	gx_plc c[2][4];//[chan][r g b a]
	u32 tk[2];//K' (K , 8 for 7) , 4 bits : texcoord t's s at bit t * 4 of tk[0] , t of tk[1]
	gx_pl t[8][3];//[coord][s t q]
};
#define GX_PRIM_WORDS (sizeof(gx_prim) / 4)
#define GX_PRIM_W_E 4
#define GX_PRIM_W_DX 7
#define GX_PRIM_W_DY 10
#define GX_PRIM_W_BIAS 13
#define GX_PRIM_W_ST 14
#define GX_PRIM_W_FLAGS 15
#define GX_PRIM_W_Z 16
#define GX_PRIM_W_C 22
#define GX_PRIM_W_TK 46
#define GX_PRIM_W_T 48

//false : nothing to draw (degenerate , outside the scissor)
//all : the colors and texcoords past ncol / ntex are 0 , else they're not written (the clipper encoder doesn't read them)
bool gx_prim_setup(const gx_rs* rs, const gx_tri* t, gx_prim* p, bool all = true);

//tile lists : tile b's prims are idx[start[b] .. start[b] + count[b]) , in prim order
struct gx_bins
{
	u32 start[GX_TILES], count[GX_TILES];
	u32* idx;
	u32 n, cap;
	u32 lo, hi;//tiles w/ prims are in [lo , hi] (lo > hi : none)
};
void gx_bins_init(gx_bins* b);
void gx_bins_free(gx_bins* b);
//bins prims p[0 .. n)
bool gx_bin(gx_bins* b, const gx_prim* p, u32 n);

//per pixel (the reference model of the gpu code) , efb pixels
void gx_px_edges(const gx_prim* p, s32 px, s32 py, s32 e[3]);
static INLINE bool gx_px_in(const gx_prim* p, const s32 e[3])
{
	return e[0] >= (s32)(p->bias & 1) && e[1] >= (s32)(p->bias >> 1 & 1) && e[2] >= (s32)(p->bias >> 2 & 1);
}
u32 gx_px_z(const gx_prim* p, s32 px, s32 py);
//the z values for the fog of the quad of (px , py) , fog.h
void gx_px_zf(const gx_prim* p, s32 px, s32 py, u32 zf[6]);
//channel c component j
s32 gx_px_color(const gx_prim* p, u32 c, u32 j, s32 px, s32 py);
//texcoord t , s17.7
void gx_px_tc(const gx_prim* p, u32 t, s32 px, s32 py, s32 out[2]);

static INLINE s64 gx_s64(const u32 v[2])
{
	return (s64)((u64)v[1] << 32 | v[0]);
}

//the offsets (o << 14) of a quad's pixels , c : the slope bits dropped
static INLINE s64 gx_pl_ofs(s64 sx, s64 sy, u32 c, u32 i)
{
	u64 m = ~(((u64)1 << c) - 1);
	u64 x = ((u64)sx & m) * 6, y = ((u64)sy & m) * 6;
	return (s64)(((i & 1 ? x : 0 - x) + (i & 2 ? y : 0 - y)) & ~(u64)0x3FFF);
}
#define GX_PL_Z 10
#define GX_PL_C 11
//texcoords
static INLINE s64 gx_pl_ofs_t(s64 sx, s64 sy, u32 i)
{
	u64 x = (u64)sx * 12, y = (u64)sy * 12;
	return (s64)(((i & 1 ? x : 0) + (i & 2 ? y : 0)) & ~(u64)0x3FFF);
}

static INLINE u32 gx_z_clamp(s64 v)
{
	v >>= 15;
	return v < 0 ? 0 : v > 0xFFFFFF ? 0xFFFFFF
	                                : (u32)v;
}
static INLINE s32 gx_c_clamp(s32 v)
{
	v >>= 15;
	return v < 0 ? 0 : v > 255 ? 255
	                           : v;
}

//the low 25 bits , signed
static INLINE s32 gx_tc_wrap(u64 v)
{
	return (s32)((u32)v << 7) >> 7;
}
//plane values -> s17.7 , no divide
static INLINE s32 gx_tc_aff(s64 v, u32 k)
{
	return gx_tc_wrap((u64)(v >> (k + 8)));
}
//the divide : q's reciprocal , *e : its bits
static INLINE u32 gx_tc_rcp(s64 q, u32* e)
{
	u64 a = (u64)(q >> 14 ^ q >> 63) | (q >> 14 == 0 || q >> 14 == -1);
	u32 n = 64 - (u32)__builtin_clzll(a);
	*e = n;
	return gx_rcp_px((u32)(n > 21 ? a >> (n - 21) : a << (21 - n)));
}
//s / q : s a plane value w/ k fraction bits , r , e from gx_tc_rcp
static INLINE s32 gx_tc_mul(s64 s, bool qneg, u32 r, u32 e, u32 k)
{
	//(p r) >> 19 , p up to 50 bits signed
	s64 p = s >> 14;
	p = (p >> 26) * (s64)r * 128 + ((p & 0x3FFFFFF) * (s64)r >> 19);
	p = qneg ? ~p : p;
	s32 sh = (s32)(k + e) - 30;
	return gx_tc_wrap(sh >= 0 ? (u64)(p >> (sh > 63 ? 63 : sh)) : (u64)p << -sh);
}
