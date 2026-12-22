#pragma once
#include "types.h"
#include "gc/gx/gx_types.h"

//the module is compiled twice (xf_fp.h) : the names both have
#if XF_FAST_TU
#define XFN(n) xf_f_##n
#else
#define XFN(n) xf_x_##n
#endif
#define xf_st XFN(st)
#define xf_assemble XFN(assemble)
#define xf_codes XFN(codes)

//xf module internals , shared by xf.cpp (transform , lighting , texgen) and xf_prim.cpp (primitive assembly ,
//clipping , culling , setup)

//transformed vertex : clip space position + lit colors + texcoords , one flat float array so the clipper
//interpolates everything (attributes are linear in clip space)
#define XV_P 0//x y z w
#define XV_C 4//[chan][r g b a] , 8 bits c as c 256 / 255 (what the clipper interpolates , the 8 bit value is floor , 255 max)
#define XV_T 12//[coord][s t q]
#define XV_N 36
struct xf_vert
{
	f32 a[XV_N];
	u8 oc;//clip planes it's outside of , bit CP_* (xf_prim.cpp)
	u8 rj;//view volume sides it's beyond : x > w , x < -w , y > w , y < -w , z >= 0 , z < -w
	s32 x, y;//su position , window z (oc 0 only)
	f32 z;
};

//per draw state , decoded from the xf/bp regs at the start of a draw
struct xf_state
{
	u32 ncol, ntex;
	f32 vp[6];//viewport scale x y z , offset x y z
	u32 cull;//BP_GENMODE cull , 0 none 1 back 2 front 3 all
	u32 line_pt;//BP_LINE_PT
	u32 tq;//bit i : texcoord i's s t are multiplied by rcp(q) when q is 1 too (xf.cpp)
	u32 tc_ofs;//texcoords w/ line offsets (bit i) , point offsets (bit 8 + i) enabled
};
extern xf_state xf_st;

//primitive assembly + clip + cull + setup of the transformed vertices of one draw (xf_prim.cpp)
void xf_assemble(u32 prim, const xf_vert* v, u32 n);
//oc , rj , and x y z when oc is 0 , from a (xf_prim.cpp)
void xf_codes(xf_vert* v);
