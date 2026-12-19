#pragma once
#include "mdl.h"

//mdl_fuzz.cpp : the setup fuzz's triangles for fpga/sim/tsp_att (perspective , q != 1 , slivers , the widths' worst
//cases) . mdl_fz_seed seeds them
void mdl_fz_seed(u64 s);
void mdl_fz_tri(gx_tri* t, gx_rs* r);
