#pragma once
#include "mdl.h"
#include "gc/gx/setup/compact.h"

//the setup unit crl_su (docs/fpga/SETUP.md) : a compact prim and its 3 vertices (compact.h) -> the setup store's words , the
//bits of gx_prim_setup . gold_prim's gold_su
//the unit . the words the readers don't look at (SETUP.md 2.4) are 0
void suc_setup(const suc_draw* d, const suc_prim* p, const u32* const v[3], gx_prim* o);
//gx_prim_setup's record w/ the same words 0 : what suc_setup has to give
void suc_ref(gx_prim* p);

//the fuzz's random triangles (mdl_fuzz.cpp) , for the bench
void mdl_fuzz_seed(u64 s);
void mdl_fuzz_tri(gx_tri* t, gx_rs* rs);
void mdl_fuzz_ext(gx_tri* t, gx_rs* rs);
