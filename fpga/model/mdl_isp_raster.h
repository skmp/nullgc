//isp_raster bench exports (mdl_fuzz.cpp , docs/fpga/RTL.md 11) : the setup fuzz's random triangles (slivers , lines ,
//huge ones , the width worst cases , scissor boxes) , as fuzz_su makes them
#pragma once
#include "mdl.h"

void mdl_fz_seed(u32 seed);
void mdl_fz_tri(gx_tri* t, gx_rs* r);
