#pragma once
#include "mdl.h"

//tex_l1's bench (fpga/sim/tex_l1 , docs/fpga/RTL.md 6.5) : line_rd , the 32 guest order bytes of line a (byte
//address , tm : tmem) through the model's cache (fill on a miss , keep set as a texel fetch sets it)
void mdl_tex_line(mdl* m, bool tm, u32 a, u8 out[32], bool keep);
