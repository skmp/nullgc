#pragma once
//a function's calling convention (docs/dynarec/AOT-STAGES.md , places and forms) : which guest slots are in host registers at its
//entry and at its return (nir.h nir_conv) , the others are in the context , the standard one : none . chosen once the summaries
//are there , before anything is compiled : a call knows its callee's , recursion is nothing special . who doesn't (the dispatcher ,
//calls through pointers) goes through a stub (aot_nat.cpp)
//  r3 .. r10      gprs in r0 .. r3 , as they are
//  f1.0 .. f8.1   f64s in d0 .. d7
//  lr             a register's too , or told : the function never touches it , whoever asks for it asks the call
//  both           the context has it too : read in there before it is written , but not left there (r1)
//  known          every caller passes the same constant : no register , no store
//which ones : what the loads and stores saved are worth against the loads made for it at the callers that don't have it at hand
#include "aot.h"
#include "gc/jit/pass.h"

//every function's (aot_prove) , all standard w/o the pass
void aot_conv_make(aot_prog& p);
//0 : the standard one
const nir_conv* aot_conv_of(const aot_prog& p, u32 fn);
const nir_conv* aot_conv_at(const aot_prog& p, u32 pc, u32 var);
bool aot_conv_same(const cv_pl* a, u32 na, const cv_pl* b, u32 nb);
//passed to fn i and never written in there : its returns don't bring them , the caller has them still
sset aot_conv_in(const aot_prog& p, u32 i);//what it has in registers from who calls
sset aot_conv_keep(const aot_prog& p, u32 i);

//M -> M , before P_promote : cv_get , cv_put and the loads and stores of the context they stand for
extern const jit_pass P_conv;
