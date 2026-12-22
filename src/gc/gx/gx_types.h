#pragma once
#include "types.h"

//structs passed between the gx modules , the pipeline (all on the gx thread) :
//  cp (gx_cp.cpp) : fifo/dl commands , cp/xf/bp register storage
//  vtx (vtx/) : vertex data in the stream + arrays -> gx_vtx , per (vcd , vat)
//  xf (xf/) : gx_vtx -> transform , lighting , texgen -> primitive assembly , clip , cull -> gx_tri (su space)
//  backend (backend.h , null / sw/) : gx_tri + gx_snap , efb copies , tmem loads , peek/poke
//  sw backend : raster (sw/) -> gx_quad -> tev (tev/ , samples through tex/) -> gx_quad_out -> pe/efb (sw/)
//all float math is plain ieee single (no fma contraction , -ffp-contract=off) , or the xf's truncating 24 bit floats
//(xf/xf_fp.h , integers inside) , so every host gets the same bits

//canonical vertex , what the vertex loader produces for one vertex
//attributes the vcd doesn't have are left as documented in vtx/vtx.h (the xf reads XF_INVTXSPEC for what's there)
struct gx_vtx
{
	//what most vertices have is in the first 64 bytes
	f32 pos[3];//object space , z = 0 for 2 component positions
	u8 clr[2][4];//r , g , b , a , 0-255 (rgb formats : a = 255)
	f32 nrm[3];//normal
	f32 tex[8][2];//s , t (t = 0 for 1 component texcoords)
	f32 bin[3];//binormal (nbt)
	f32 tan[3];//tangent (nbt)
	u8 pnmtx;//pos/nrm matrix index (0-63 , in rows of XF_POS_MTX)
	u8 texmtx[8];//texcoord matrix index (0-63)
	u8 skip;//position index all ones : the vertex is skipped (the cp drops it before the xf)
	u8 pad[2 + 28];//to 160 , whole 32 byte lines
};
#define GX_VTX_USED 132//bytes w/o the end

//screen space vertex , what the xf hands to the rasterizer
//su space : the setup unit's coordinates , 1/12 px , the +342 bias of the viewport/scissor regs included , pixel px
//covers [12 px , 12 px + 12) , its sample is at 12 px + 6 . the xf clamps to 0 .. GX_SU_MAX (14 bits) , only the
//corners of a widened line / point can be up to 255 outside
//efb pixel = su - 342 + ... : the rasterizer applies the scissor offset (BP_SCISSOR_OFS) , see setup/
#define GX_SU_ONE 12
#define GX_SU_HALF 6
#define GX_SU_MAX 16383
#define GX_SU_BIAS 342
struct gx_svtx
{
	s32 x, y;//su space , 1/12 px
	f32 z;//window z , 24 bit units , setup takes floor(z) clamped to 0 .. 0xFFFFFF
	f32 w;//clip space w (> 0 after clipping) , only the texcoords are perspective correct (1/w)
	f32 clr[2][4];//lit colors r g b a , setup takes floor(c) clamped to 0-255
	f32 tex[8][3];//s / q , t / q , q after texgen / post transform , not scaled to texels ; setup takes q / w for the planes
};

//triangle , counter clockwise or not : culling is done (xf) , the rasterizer draws both windings
//lines and points arrive as 2 triangles each (GX_TRI_LINE/POINT)
#define GX_TRI_LINE 1
#define GX_TRI_POINT 2
#define GX_TRI_BACK 4//back facing (cull mode allowed it)
struct gx_tri
{
	gx_svtx v[3];
	u32 flags;
};

//bp state snapshot , the whole bp register file
//the cp keeps one live copy (gx_bp , gx_cp.h) , a backend gets a pointer valid during the call ,
//one that queues work copies it when seq changed (seq counts writes that changed a value)
#define GX_BP_REGS 256
struct gx_snap
{
	u32 bp[GX_BP_REGS];//24 bit values
	//bp 0xE0-0xE7 are two registers each : a tev color reg (bit 23 clear) or a konst reg (set) , bp[] has the
	//last write , these both sets (raw 24 bit , [konst][reg - 0xE0])
	u32 tevreg[2][8];
	u32 seq;
};

//sw raster -> tev : one 2x2 pixel quad (lod is per quad)
//pixel i of the quad is (x + (i & 1) , y + (i >> 1))
#define GX_QUAD_PX(i) ((i) & 1)
#define GX_QUAD_PY(i) ((i) >> 1)
//texcoords are texel units w/ GX_TC_FRAC fraction bits (s17.7 , wrapped to +-2^24 , setup/setup.h)
#define GX_TC_FRAC 7
struct gx_quad
{
	s32 x, y;//efb coordinates of pixel 0 , both even
	u32 mask;//covered pixels , bit i
	u32 sm;//rgb565_z16 w/ multisampling : covered samples , bit 3 i + k
	u32 z[4];//24 bit , interpolated window z (clamped)
	u32 zf[6];//z for the fog (setup/fog.h , gx_fz_set) , only used w/ fog
	s32 clr[2][4][4];//[chan][pixel][r g b a] , 0-255 (rasterized lit colors)
	s32 tc[8][4][2];//[texcoord][pixel][s t] = (s/q , t/q) * the BP_TC_SCALE size , texels , GX_TC_FRAC bits
};

//tev -> pe/efb
struct gx_quad_out
{
	u8 c[4][4];//[pixel][r g b a]
	u32 z[4];//24 bit , replaced by z texturing when enabled
	u32 zf;//the quad's z for the fog , by the in mask
	u32 mask;//in mask & alpha test pass
};
