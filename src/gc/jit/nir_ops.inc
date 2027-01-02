//every M/H op row , in id order : OP(name , level , "signature" , flags , eval)
//one .def per owner , rows may be added to the owner's file only (ids are this order , nothing stores them)
//signature : "args > results" , space separated tokens
//  i1 i8 i16 i32 i64 f32 f64 v2f64 cr4 ptr   a value of that type (node , imm , pool const , slot mode slot)
//  *                                       a value , the node's ty is its type
//  unk                                     a value of any type (H rows only : helper call arguments)
//  #<ty>                                   an immediate only (K_IMM , K_POOL for wide ones)
//  slot blk ext list                       a guest slot name , a block , a helper id , a pool list
//  eff                                     an effect record (nir.h ir_eff)
//  '?' suffix                              optional (K_NONE allowed)
//up to 3 args , 2 results . eval : ev_<name> (defined by the owner) or ev_none
//the H rows come last (hreg.h OP_H_FIRST) : HG generic host rows (ops_h.def) , HX x86-64 rows (ops_x64.def , op
//names x64_<name>) , HA A32 rows (ops_a32.def , a32_<name> , after the x64 ones : their ids don't move) . their
//constraint columns are read by hreg.cpp (kHops) , here they are plain rows w/o eval
#include "ops_core.def"
#include "ops_int.def"
#include "ops_brls.def"
#include "ops_fp.def"
#if NGC_AOT
//whole functions (docs/dynarec/AOT-STAGES.md) , a file per stage , the same for the A32 rows (ops_a32.def)
#include "ops_pipe.def"
#include "ops_share.def"
#include "ops_hle.def"
#include "ops_hsave.def"
#include "ops_late.def"
#include "ops_access.def"
#endif
#ifndef HG
#define NIR_OPS_HG
#define HG(n, s, f, c, h) OP(n, L_H, s, f, ev_none)
#define HX(n, s, f, c, h, z) OP(x64_##n, L_H, s, f, ev_none)
#define HA(n, s, f, c, h, z) OP(a32_##n, L_H, s, f, ev_none)
#endif
#include "ops_h.def"
#include "ops_x64.def"
#include "ops_a32.def"
#ifdef NIR_OPS_HG
#undef NIR_OPS_HG
#undef HG
#undef HX
#undef HA
#endif
