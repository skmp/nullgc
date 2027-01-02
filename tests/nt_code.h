#pragma once
//the copy loop of a note as a game has it , through the aot compiler (aot_note_test.cpp) , for the gx thread's test (gx_xc_test.cpp)
#include "types.h"
//n vertices of pass bytes , those of number ix[i] but for the words in rest . b : what they are . false : not one of these (nothing is
//written then)
bool nt_code_run(const u8* b, u32 n, u32 pass, u32 rest, const u16* ix, u32 seed);
void nt_code_begin();
//(loops run , times one was left in the middle , returns what went wrong)
u32 nt_code_end(u32* loops, u32* left);
