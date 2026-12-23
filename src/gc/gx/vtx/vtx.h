#pragma once
#include "types.h"
#include "gc/gx/gx_types.h"
#include "gc/gx/gx_stream.h"

//vertex loader (module vtx/ , gx thread)
//decodes vertices of (vcd , vat) from the command stream (+ indexed arrays in guest ram) into gx_vtx
//
//reads : gx_cpr (gx_cp.h) : vcd lo/hi , vat a/b/c , array base/stride (CPR_ARRAY_* , physical) ,
//        matidx a/b (defaults for absent matrix indices) ; field macros in gx_regs.h
//        guest ram through gx_stream / g_r* (gx_ram_ok before an array read , out of ram reads 0)
//produces : gx_vtx (gx_types.h) , attributes the vcd doesn't have :
//        pnmtx/texmtx from the cp matrix index regs , pos 0 , nrm/bin/tan 0 , clr 0 (r g b a = 0) , tex 0
//        (the xf decides what it uses from XF_INVTXSPEC / XF_NUM_COLORS / texgen sources)
//
//stream order : pnmtx idx , tex0-7 mtx idx (u8 each) , pos , nrm (nbt) , clr0 , clr1 , tex0-7
//each of pos/nrm/clr/tex is direct (the data) , index8 or index16 (u8/u16 index into its array :
//pos 0 , nrm 1 , clr 2-3 , tex 4-11 , data at (base + index * stride) & GX_PA_MASK , same layout as direct ,
//the stride reg is 8 bits , gx_cp.cpp masks it) . a position index of all ones (index8 0xFF , index16 0xFFFF) skips
//the vertex : gx_vtx.skip , the cp leaves it out of the draw (the attribute is still read) ; other attributes' all
//ones indices read their element
//conversions :
//  matrix indices : low 6 bits (a row of XF_POS_MTX) , absent ones from CPR_MATIDX_A/B (6 bits each ,
//    pnmtx tex0 tex1 tex2 tex3 in a , tex4-7 in b)
//  pos/tex : u8 s8 u16 s16 -> value / (1 << shift) , f32 as is (bits copied) , 8 bit formats unshifted
//    when VAT_BYTE_DEQUANT is clear ; 2 component pos -> z 0 , 1 component tex -> t 0
//  normals : the vat shift doesn't apply , s8 / 64 , s16 / 16384 (6 / 14 fraction bits) , u8/u16 the integer
//    unscaled (measured) ; nbt = normal , binormal , tangent (9 components) ; w/ VAT_NRM_IDX3 an
//    indexed nbt has an index per vector , vector k read at base + index_k * stride + k * 3 * component size
//  colors : expanded to 8 bit by bit replication (x << (8-n) | x >> (2n-8)) , rgb formats a = 255
//  undefined formats : components 5-7 read as f32 , colors 6-7 as rgba8888 (the cp sizes them 4 bytes)
//  an array read that leaves ram reads as all zero bytes (the whole attribute / nbt3 vector)
//  vertex cache : arrays are read from ram at every vertex , like a cache invalidated before every draw
//    (INVAL_VTX_CACHE is a no-op that's counted) ; stale cache hits on hw are timing dependent anyway
//
//the cp computes the vertex size itself (gx_vtx_size) and moves the stream on by n * size whatever
//vtx_load read , a jit / specialised loader keyed on (vcd , vat) can replace the generic one behind
//this interface : vtx_begin finds/builds the decoded plan of the (vcd , vat a/b/c) words in a small cache ,
//plan->load is what runs (vtx_load_generic now , anything w/ the same signature later)

bool vtx_init();
void vtx_reset();
void vtx_term();

//LOAD_CP_REG reg was written (gx_cpr already has the value)
void vtx_cp_changed(u32 reg);
//INVAL_VTX_CACHE : the hw vertex cache (indexed array data) is dropped
void vtx_inval();
//a draw w/ vat starts (gx_cpr won't change until its last vtx_load)
void vtx_begin(u32 vat);
//n vertices of vat from s (n * gx_vtx_size(vat) bytes) into out[0..n)
//a buffer only vtx_load writes (and the xf , attributes the vertices don't have) : there a vertex's defaults are written once
//for the vertices of one format after another
void vtx_buf(gx_vtx* b, u32 n);
//the plan of a draw w/ vat (vtx_begin)
struct vtx_plan;
const vtx_plan* vtx_plan_of(u32 vat);
void vtx_load(u32 vat, gx_stream* s, u32 n, gx_vtx* out);

//the decoded plan , one op per attribute present , in stream order
#define VOP_PNMTX 0
#define VOP_TEXMTX 1//slot = coord
#define VOP_POS 2
#define VOP_NRM 3//cnt 3 (n) or 9 (nbt) , nidx 3 for nbt3
#define VOP_CLR 4//slot = channel , fmt = color format
#define VOP_TEX 5//slot = coord
struct vtx_op
{
	u8 kind;//VOP_*
	u8 mode;//GX_VA_DIRECT / INDEX8 / INDEX16
	u8 fmt;//GX_F_* or GX_C_*
	u8 cnt;//components
	u8 slot;
	u8 arr;//array , indexed modes
	u8 csz;//bytes per component (colors : the whole color)
	u8 nidx;//indices in the stream (1 , nbt3 : 3)
	f32 scale;//int formats : 1 / (1 << fraction bits)
};

struct vtx_plan;
typedef void vtx_load_fn(const vtx_plan* p, gx_stream* s, u32 n, gx_vtx* out);

#define VTX_MAX_OPS 21
struct vtx_plan
{
	u32 key[5];//vcd lo , vcd hi , vat a , b , c
	bool valid;
	u32 build;//another number each time one is built
	u32 size;//stream bytes per vertex
	u32 nops;
	vtx_op op[VTX_MAX_OPS];
	vtx_load_fn* load;
	//the fused loaders' formats (load isn't the generic one) : words from the vertex's start of the normal , color 0 , texcoord
	//0 (1 comes next) , 0 : not there
	u8 w_nrm, w_clr, w_tex, ntex;
};

void vtx_plan_build(vtx_plan* p, const u32* key);
u32 vtx_op_size(const vtx_op* o);//bytes in the stream
vtx_load_fn vtx_load_generic;
//the loader for p : a fused one (all direct , f32 position (3) , f32 normal (3) , rgba8 color 0 , f32 texcoords (2) , 0-2)
//or the generic
vtx_load_fn* vtx_load_pick(const vtx_plan* p);

//counters (gx thread , tests read them after gx_sync)
struct vtx_stats_t
{
	u32 builds;//plans built (cache misses)
	u32 invals;//INVAL_VTX_CACHE commands
	u32 skipped;//vertices w/ an all ones position index
	u32 raw;//draws done from the stream , not loaded (XF_RAW)
};
extern vtx_stats_t vtx_stats;
