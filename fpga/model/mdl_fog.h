//fog bench exports (mdl_fuzz.cpp , docs/fpga/RTL.md 11) : fuzz_fog's random fog registers (BP 0xE8 - 0xF2 : every one
//random , a and c near each other , a or c 0 , the exponent range's ends , ze = c) , a state from the seed
#pragma once
#include "mdl.h"

void mdl_fz_fog(u32 seed, gx_snap* st);
