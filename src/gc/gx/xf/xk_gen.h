#pragma once
//vertex kernels made at run time (docs/dynarec/VERTEX-KERNELS.md) : what a kernel is made from (the key) , what it reads and leaves ,
//and the generator , key -> nir (jit/nir_vec.h) . the back end and the table are xk.h's
#include "types.h"
struct nfn;
struct nir_arena;

//---- the key : all that a kernel is chosen by , compared as bytes . what isn't used is 0 (a source nobody reads , the modes of an unlit
//channel) , else one type has many keys . numbers that only are other values are in the constants : matrices , colors , lights ,
//sizes , an array's address and stride
//an attribute as vtx_op has it
struct xk_at
{
	u8 mode;//GX_VA_* , 0 : not in the vertex , what reads it gets XKC_FILL's
	u8 fmt;//GX_F_* , GX_C_* (5 : 6 7 too ; f32 : 5 .. 7 too)
	u8 cnt;//components (a color : 1)
	u8 fb;//fraction bits
	u8 ofs;//bytes from the vertex's start
};
//xk_ch.l : a light is on for ..
#define XK_LC 1//the color
#define XK_LA 2//the alpha
//a channel . bits : 0 the color , 1 the alpha
struct xk_ch
{
	u8 lit;
	u8 msrc, asrc;//material , ambient (lit ones) from the vertex's color
	u8 grey;//every light's color is k k k , its alpha k too if it's on for it : one sum
	u8 df[2];//CC_DIFF , 3 is 1 ; color , alpha
	u8 at[2];//bit 0 CC_ATTN , 1 CC_SPOT
	u8 l[8];//the lights that are on , by their number , XK_LC | XK_LA ; 0 : no more
};
enum : u8
{
	XG_ZERO,//0 0
	XG_CLR,//row 32 , 33 : channel 0 , 1 (its r g / 255) as it is
	XG_REG
};
enum : u8
{
	XG_PNONE,
	XG_PQ,//a post matrix , its q too
	XG_PQ1,//its q is 1
	XG_PNQ,//s t q normalized first
	XG_PNQ1
};
//texcoord i of the packed vertex . the same as xc_sel.h's xc_tk , xc_tg
struct xk_tg
{
	u8 kind;
	u8 row;//TG_ROW , 32 33 a channel
	u8 in;//XG_REG : (a b 1 1) , 1 (a b c 1) , 2 a matrix for each vertex , its index at mofs , 3 .. w/ c
	u8 r3;//has a q row
	u8 id;//s t are a b
	u8 post;//XG_P*
	u8 q1;//q is 1
	u8 mofs;
};
enum : u8
{
	XKK_FULL,
	XKK_POS//positions , codes and rejection alone : of the key only ortho , pm and pos , the rest is 0
};
struct xk_key
{
	u8 vb;//bytes of a packed vertex
	u8 nc, nt;//its colors , texcoords
	u8 qo;//SUC_QO : a W of each texcoord
	u8 ncol;//channels the xf has (a color past them is 0)
	u8 ortho;
	u8 pm;//a position matrix for each vertex , its index in the vertex' first byte
	u8 kd;//XKK_*
	xk_at pos, nrm, clr[2], tex[8];//nrm.cnt 9 : w/ binormal , tangent
	xk_ch ch[2];
	xk_tg tg[8];
};
static_assert(sizeof(xk_key) == 164, "no holes");
//(xk_name.cpp) its text , one word : every bit of it , so it's what a config has (aotconfig : vertex NAME) and the log prints
//  vb24,nt1,nc1/1,p:1.4.3.0+0,n:1.4.3.0+12,c0:1.5.1.0+24,L0.m3.on3.a0.d22.at33.l3,g0:2.5.0.p0.id.q1
//  pos,ortho,p:1.4.3.0+0
//docs/dynarec/VERTEX-KERNELS.md 2.1 . what isn't a key (xk_bad) ends in ",?" , nobody reads that
#define XK_NAME 768
const char* xk_name(const xk_key* k, char buf[XK_NAME]);//returns buf
//text -> key , 0 : it is one , and xk_name of it is s ; else why not (a constant string) , *k is nothing then
const char* xk_read(const char* s, xk_key* k);
//what no key has (numbers that don't exist , something where nothing is used) , 0 : it is one . not whether there can be a kernel (xk_cant)
const char* xk_bad(const xk_key* k);
//the position kernel's key of a full one
void xk_pos_key(const xk_key* k, xk_key* o);

//---- the constants : pieces one behind the other , each 8 aligned , which ones and where is up to the generator (what's read
//together is one vldm) . filled when the state changes , the gx thread's (xc_one.h x1_fill)
enum : u8
{
	XKC_POSM,//12 f32 , the position matrix' rows
	XKC_PROJ,//4 : proj 0 .. 3
	XKC_PROJZ,//2 : proj 4 , 5
	XKC_VPXY,//2 : vp 0 , 1
	XKC_VPZ,//2 : vp 2 , 5
	XKC_VPO,//2 : vp 3 , 4
	XKC_K12,//2 : 12 , XC_RCP1
	XKC_NRMM,//10 : the normal matrix' rows of 3 , 0x1.fffffep127f
	XKC_MAT,//2 words , channel i's material : v & m | c
	XKC_AMB,//2 words , its ambient : m , c , 255 for what isn't lit (c)
	//light i & 7 , as the key's l counts them , of channel i >> 3
	XKC_LGREY,//4 : position , k
	XKC_LPOS,//4 : position , 0
	XKC_LCOL,//4 : r g b a , 0 where it isn't on
	XKC_LDIR,//4 : direction , 0
	XKC_LATT,//4 : a0 a1 a2 , 0
	XKC_LK,//4 : k0 k1 k2 , 0
	//texcoord i
	XKC_TEXM2,//8 : its matrix' first 2 rows
	XKC_TEXM3,//12
	XKC_POST2,//8 , the post matrix'
	XKC_POST3,//12
	XKC_TSIZE,//2 : texels in s , t
	//attribute i (XKA_POS ..)
	XKC_ARR,//2 words : the array's address , - its stride . an element ends there (the host's order : its bytes go down)
	XKC_FILL,//4 words : x y z 1 , or a color in the first (r the low byte)
	XKC_MEM,//2 words : the addresses of the position (and texture) matrices and the normal ones , for indices in the vertex
	XKC_N
};
enum : u8
{
	XKA_POS,
	XKA_NRM,
	XKA_CLR,//+ 0 , 1
	XKA_TEX = 4//+ 0 .. 7
};
struct xk_pc
{
	u8 k, i;
	u16 ofs;//in the block
};
#define XK_PCS 64
#define XK_KB 1024//a block at most (vldr's reach)

//---- the kernel : aapcs , a leaf . n > 0 vertices , done as the next multiple of 4 (s has as many , the last one again) , s[i] : the end
//of vertex i in the stream (it goes down from there) , up to 4 bytes before it may be read . the stack : its own frame , under 512 bytes
//what it leaves : every packed vertex whole at o (.. xc_tg.h's words) , none of them looked at before
//  for the tests (xc_tri.h) xy , x | y << 16 in 12ths
//  for the clipper p , 4 x , 4 y , 4 z , 4 w in clip space
//  ins , a halfword each : all ones inside the view volume . then its code is 0 , the others' are the caller's (xc_code4 of p)
//the same bits as today's kernels in every word
//XKK_POS : the same s , n , k , xy , p and ins , no packed vertex (o is 0) . what is drawn goes through the full kernel after the tests , from its s
//again : positions are done twice there , nothing is handed over
struct xk_out
{
	u8* o;//vb each , 4 aligned
	f32* p;//16 aligned
	u32* xy;//16 aligned
	u16* ins;//8 aligned
};
typedef void xk_fn(const u8* const* s, s32 n, const void* k, const xk_out* o);
//xarg's numbers , how far they move a round
enum : u32
{
	XK_AS,//16
	XK_AO,//4 vb
	XK_AP,//64
	XK_AXY,//16
	XK_AINS//8
};

//---- the generator (xk_gen.cpp) , on the maker's stack : no heap , nothing of the gx thread's state
//why there can't be a kernel for this key yet , 0 : there can (the log's words , a constant string)
const char* xk_cant(const xk_key* k);
//the block's pieces to l (XK_PCS) , how many ; *bytes : its size
u32 xk_consts(const xk_key* k, xk_pc* l, u32* bytes);
//f from ar's memory , a round . what it makes of a key xk_cant lets through is valid (nir_validate) : else it's a bug , the caller stops
void xk_gen(nfn& f, nir_arena* ar, const xk_key* k);

//---- the check's side (xk_eval.cpp) : f done row by row in c++ , on any host , as an a9 does (flush to zero , its estimates) , before
//or after the back end (registers aren't looked at) . a pointer out of the constants is its word + base
bool xk_eval(const nfn& f, const u8* const* s, s32 n, const void* k, const xk_out* o, u64 base, char* err, u32 errcap);
