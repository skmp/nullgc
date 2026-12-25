#pragma once
//region former (design sec. 6.2) : guest code at a pc -> G-IR , one G node per insn (aux = the word , gi = its ginsn)
//guest blocks end where gisa::ends_block says or after GISA_BLK_CAP insns (1 w/ RF_EXACT) , exactly where the
//interpreter's do : events are delivered only between them (sec. 17) . a block that runs into another one's head
//goes on through its insns (they are in the region twice) , a block that wouldn't fit whole isn't formed (only
//the first may be cut by max_insns , the fuzz harness) . light profiles (max_blocks 1) take one
//guest block ; bigger ones follow direct branch targets and fall throughs (calls : to small leaves , profile.calls) within the caps , back edges
//only w/ profile.loops . each G block's tpc/fpc are the taken / fall through pcs (0 : none) , succ[0]/[1] the in
//region blocks for them
#include "pass.h"

enum : u32
{
	RF_STOPB = 1 << 0,//test mode (gc_set_test_mode) : stop before a 'b .' that isn't the region entry (EK_STOPB exit)
	RF_EXACT = 1 << 1,//--cpu-exact-events : one insn per guest block
	RF_RAN = 1 << 3,//the entry's block ran as tier 1 before (GF_RAN) , rgn_form only
	RF_IDLE = 1 << 2//idle skip (--idle-skip) : an idle loop is its own region , its back edge an EK_IDLE exit
};
//f is reset (nfn_init on its arena) , props = P_GIR , mtag = ctx.mtag
void rgn_form(nfn& f, u32 pc, const jit_profile& p, u32 flags);
//the in region block that starts at pc , NIR_NOBLK if none (G level , or M blocks that kept their G ids)
u32 rgn_blk_at(const nfn& f, u32 pc);
//branch target of a bx / bcx word at pc (AA honoured)
u32 rgn_br_target(u32 gop, u32 word, u32 pc);
//an idle loop at pc : its insns (the guest block , 0 if not one) . loads w/o update (lbz lhz lha lwz and the x
//forms) , compares (cmp cmpi cmpl cmpli) and register tests (rlwinm andi. andis.) , ending in a b / bc (no lk , no
//ctr decrement) back to pc . no stores , calls or other side effects , and every register (gpr / cr field) the
//loop writes is written before it is read in an iteration : w/ memory unchanged each iteration is the one before
u32 rgn_idle_len(u32 pc);
