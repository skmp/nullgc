#pragma once
//vectors in nir : the rows of ops_a32_vec.def , for kernels made at run time (docs/dynarec/VERTEX-KERNELS.md) . such a region has
//P_HIR | P_VEC , host a32 and one block , a loop's body w/o its loop : 4 vertices . ssa
//  a type is a register's size and its elements : v4f32 v4i32 v8i16 v16i8 in a q , d2f32 d2i32 d4i16 d8i8 in any d (v2f32 is the
//  jit's pair , d0-d15) . the elements choose the insn ; what an operand's elements are isn't looked at (a mask goes into a vand
//  of floats) , its size is
//  %3.lo %3.hi  a half of a q (OV_SEL) , wants a d . %3[1] : a lane
//  a tied result (=0 =1) is in its operand's register . the operand's last use in the block's order , or the back end copies it
//  a list ([%3, %4]) : neighbours , ascending , qs or ds . a value is in one list , the same one can be used many times
//  loads into neighbours are a load each w/ the same number (vldc , xld)
#include "hreg.h"

#define OV_SEL_SH 19
#define OV_SEL (15u << OV_SEL_SH)
enum : u32
{
	XS_ALL,
	XS_LO,
	XS_HI,
	XS_LANE = 4//+ n , 0 .. 7
};
static INLINE u32 val_sel(opnd o)
{
	return (o & OV_SEL) >> OV_SEL_SH;
}
static INLINE opnd mk_sel(opnd o, u32 s)
{
	return (o & ~OV_SEL) | s << OV_SEL_SH;
}
static INLINE opnd mk_lane(opnd o, u32 n)
{
	return mk_sel(o, XS_LANE + n);
}

//aux
#define XVA_U 0x100u
#define XVA_SU 0x200u
enum : u32
{
	XVC_EQ,
	XVC_GE,
	XVC_GT,
	XVC_LE,//vcmpz's
	XVC_LT
};
static INLINE u32 XVM(s32 ofs, u32 x)
{
	return ((u32)ofs & 0xFFFF) | x << 16;
}
static INLINE s32 xvm_ofs(u32 aux)
{
	return (s16)aux;
}
static INLINE u32 xvm_x(u32 aux)
{
	return aux >> 16;
}
#define XV_SLOTS 24//vspl , vfil
#define XV_LIST 4
#define XV_LDM 8//d registers , core registers of one vldc / xld number

//a type's bytes (8 , 16 ; 0 : no vector) , an element's bits , is it f32
static INLINE u32 xv_size(u32 ty)
{
	if (ty >= T_V4F32 && ty <= T_V16I8)
		return 16;
	return ty >= T_D2F32 && ty <= T_D8I8 ? 8 : 0;
}
static INLINE u32 xv_el(u32 ty)
{
	static const u8 b[8] = { 32, 32, 16, 8, 32, 32, 16, 8 };
	return ty >= T_V4F32 && ty <= T_D8I8 ? b[ty - T_V4F32] : 0;
}
static INLINE bool xv_flt(u32 ty)
{
	return ty == T_V4F32 || ty == T_D2F32;
}

//the rows' own columns
enum : u8
{
	//xk_sched.h's QC_*
	XVQ_FP,
	XVQ_MLA,
	XVQ_INT,
	XVQ_SH,
	XVQ_MULL,
	XVQ_TRN,
	XVQ_DUP,
	XVQ_LD,
	XVQ_ST,
	XVQ_ARM
};
struct xv_row
{
	const char* shape;
	u8 cls, iq, id;
};
#define XV_FIRST OP_a32_vadd
#define XV_LAST OP_a32_xpld
extern const xv_row kXv[XV_LAST - XV_FIRST + 1];
static INLINE bool is_xv(u32 op)
{
	return op >= XV_FIRST && op <= XV_LAST;
}
static INLINE const xv_row& xvi(u32 op)
{
	return kXv[op - XV_FIRST];
}
//v in every word by one vmov.i32 / vmvn.i32 / vmov.i8 / vmov.f32 : the insn's cmode << 8 | op << 12 | imm8 , ~0u : none has it
u32 xv_imm(u32 v);
//.. by vorr.i32 / vbic.i32 : one byte that isn't 0
u32 xv_imm_orr(u32 v);

//an empty region w/ its block open : nb_add(f , OP_a32_v.. , ..) , then nb_end
void xv_begin(nfn& f, nir_arena* a);
//the rules above and the rows' (nir_validate asks for a region w/ P_VEC) , w/ P_RA the registers' classes , ties and lists too .
//not whether a register still has the value : that's the back end's to check
bool xv_valid(const nfn& f, char* err, u32 errcap);
