#pragma once
//--xf-fast on neon , to a backend that takes compact prims (gx_backend cbegin , setup/compact.h) : the draw's vertices right
//from the stream and the arrays to packed vertices and prims in the segment's arena . no gx_vtx , no gx_tri , no planes
//(the core's) . lines , points and clipped triangles too . included by xf_fast.cpp , in this order :
//  xc.h       the window , a kernel's arguments
//  xc_rd.h    readers : a component format each , 4 vertices at a time
//  xc_pos.h   positions : codes , window coordinates (all of a window's vertices)
//  xc_lit.h   lighting , a kernel per kind of light
//  xc_tg.h    colors and texcoords into the packed vertices
//  xc_tri.h   triangles : 4 at a time cull , box , prim words ; then vertices and tile lists
//  xc_clip.h  the clipper ; lines and points
//  xc_list.h  triangles , quads : the vertices that are there more than once
//  xc_sel.h   which kernels a state needs , the draw
//a draw goes in windows of up to XF_CHUNK vertices : positions of all , the triangles' tests , then the attributes of the
//ones a drawn triangle has , each once a window (at[]) . everything is chosen when the state changes (xc_sel.h) : a list of
//steps (xc_st) , every one a loop over the vertices w/ no choice left in it . xc_tabs : all of the kernels , the test
//wants each of them used
#include "gc/gx/setup/compact.h"

#define XC_WIN 64//window : up to 4 kept ones , then the new ones from 4 on
#define XC_FIRST 4
#define XQ_N 144//vertices of the stream a list's window takes , whole triangles and quads (more : they don't fit the l1)
#define XC_SLOTS (XQ_N + 4)//places in the window , only a list's has more than XC_WIN
#define XC_NONE 0xFFFFFFFFu
#define XC_ODD 0x80000001u//xw.tr
#define XC_VW 30//words a vertex , at most (2 colors , 8 texcoords w/ a q each)
//codes , both kinds in the order of xf_vert's oc and rj
#define XC_OC 0x3F
#define XC_RJ_SH 6
#define XC_RJ (63 << XC_RJ_SH)

//4 vertices' x y z (or s t q)
typedef f32 xc_v3[3][4];
#define XC_BLK (XC_WIN / 4 + 1)//what the kernels do at once

//the window . v : a vertex's first words but the color
static struct
{
	alignas(64) u32 v[XC_SLOTS][4];
	alignas(16) f32 p[XC_SLOTS / 4][4][4];//clip space , x y z w of 4
	alignas(16) u32 code[XC_SLOTS];
	alignas(16) u32 xy[XC_SLOTS];
	const u8* s[XC_SLOTS];//the end of its bytes in the stream (le : they go down from here) , or in ks
	u32 at[XC_SLOTS];//its place in the arena , 8 bytes units , XC_NONE : not there
	alignas(8) u8 te[XC_WIN + 16];//.. all ones : one does (x1_tb)
	alignas(16) u32 tr[XC_WIN + 12];//strips in a row (XT_JOIN) : the triangle that starts here , 1 , an odd one of its strip XC_ODD , 0 : none
} xw;
//the kept vertices' bytes at the end of a piece (their stream goes away) , two sets in turn
#define XC_SZ 144//9 indices , nbt , 2 colors , 8 texcoords : 141
static u8 xc_ks[2][XC_FIRST][XC_SZ + 16];

//a step : its kernel does n vertices (a multiple of 4 , s : their places in the stream , up to 3 past s[n] can be read) ,
//o the first's packed words
struct xc_st;
typedef void xc_fn(const xc_st* q, const u8* const* s, u32 n, u8* o);
struct xc_st
{
	xc_fn* fn;
	u32 skip;//steps from this one to the next (the ones between are its arguments)
	u32 vb;//bytes a packed vertex
	u32 wo;//the words' offset in it , bytes
	u32 wq;//the W's
	const void* in;
	void* out;
	//readers : the place in a vertex , the array's end , its stride , the vector in an element
	u32 ofs;
	const u8* a;
	u32 stride, sub;
	f32 k, z;//scale , the 3rd component of a 2 component format
	//colors : (v & m) | c ; lights : the light , its color (0 where it isn't on)
	u32 m, c;
	const xf_light* lt;
	f32 lc[4];
	//texgens : matrix rows (memory of the xf) , the post matrix , the vertex's index's place , texture size
	const f32 *tm, *pm;
	u32 mofs;
	f32 n[2];
	u32 zm;//all ones : the 3rd input is the vertex's , 0 : it's 1
};

//what the steps leave for each other
alignas(16) static xc_v3 xb_pos[XC_BLK], xb_nrm[XC_BLK], xb_bin[XC_BLK], xb_tan[XC_BLK], xb_tex[8][XC_BLK];
alignas(16) static xc_v3 xb_eye[XC_BLK + 1], xb_n[XC_BLK + 1], xb_bt[XC_BLK], xb_tt[XC_BLK], xb_cf[2][XC_BLK];
alignas(16) static f32 xb_rn[XC_BLK + 1][4];
alignas(16) static u32 xb_clr[2][XC_WIN + 4], xb_lit[2][XC_WIN + 4];//r g b a , r the low byte
alignas(16) static s16 xb_sum[XC_BLK + 1][16];//r g b a of 4 (+ 1 : xl_grey does 8 at a time)
alignas(16) static xc_v3 xb_out[8];//the clipper's texcoords , 4 vertices

//out of line , each of its own
#define XC_FN static __attribute__((noinline)) void

static INLINE u32 xc_u32(const u8* p)
{
	u32 v;
	memcpy(&v, p, 4);
	return v;
}
static INLINE u32 xc_u16(const u8* p)
{
	u16 v;
	memcpy(&v, p, 2);
	return v;
}
//one word of each of 4 packed vertices
static INLINE void xc_st1(u8*& o, u32 vb, vu4 v)
{
	vst1q_lane_u32((u32*)o, v, 0);
	o += vb;
	vst1q_lane_u32((u32*)o, v, 1);
	o += vb;
	vst1q_lane_u32((u32*)o, v, 2);
	o += vb;
	vst1q_lane_u32((u32*)o, v, 3);
	o += vb;
}
//two
static INLINE void xc_st2(u8*& o, u32 vb, vu4 a, vu4 b)
{
	uint32x4x2_t z = vzipq_u32(a, b);
	vst1_u32((u32*)o, vget_low_u32(z.val[0]));
	o += vb;
	vst1_u32((u32*)o, vget_high_u32(z.val[0]));
	o += vb;
	vst1_u32((u32*)o, vget_low_u32(z.val[1]));
	o += vb;
	vst1_u32((u32*)o, vget_high_u32(z.val[1]));
	o += vb;
}
static INLINE v43 xc_ld3(const xc_v3* b)
{
	return { vld1q_f32((*b)[0]), vld1q_f32((*b)[1]), vld1q_f32((*b)[2]) };
}
static INLINE void xc_sv3(xc_v3* b, const v43& v)
{
	vst1q_f32((*b)[0], v.x);
	vst1q_f32((*b)[1], v.y);
	vst1q_f32((*b)[2], v.z);
}
