#pragma once
//floats that stay f32s in the context (docs/dynarec/AOT-STAGES.md stage 8) . a function leaves f0-f13 in the context for whoever may
//read them , mostly nobody does before they are written again : so a single isn't made a double for that . fN's sixteen bytes have
//its two f32s in the low half then , or one that is both lanes , and a byte of fN says so (aot_run.h AN_LATE , LT_*) . who wants the
//f64s looks at the byte first : code that loads fN , a stub between conventions ; C has them all made f64s before it does anything .
//whoever stores f64s over them clears the byte
#include "aot.h"
#include "aot_run.h"
#include "gc/jit/pass.h"

bool aot_late_on(u64 nopass);
void aot_late_regs(aot_prog& p);//which fprs it is for , behind the conventions
bool aot_quiet(const nfn& f, u32 id);
extern const jit_pass P_late;//M , ssa , behind P_sink : the stores , the looks
extern const jit_pass P_late_old;//H , w/ registers , a function P_late wasn't for : they are f64s at its entry and behind its calls
struct aot_late_stats
{
	u32 st, both, look, clr;//fprs left as f32s , of them one f32 for both lanes , looks , bytes cleared for f64s
};
extern aot_late_stats lt_n;
