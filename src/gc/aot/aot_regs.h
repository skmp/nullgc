#pragma once
#include "types.h"

//the hardware's registers by name (aot_regs.cpp)
#define AREG_PIPE 0xCC008000u
u32 aot_reg_addr(const char* s);//0 : no such name
const char* aot_reg_name(u32 ea, char* t, u32 cap);//an address that has none : its number
