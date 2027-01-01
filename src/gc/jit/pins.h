#pragma once
//pins : registers across the blocks of a region (the tier 2 regions , cpu_jit.cpp) , core . runs on the H region
//between select and ra : the guest slots (and ossa's names) worth it , by their loads and stores weighted w/ the
//blocks' estimated frequency , get a host register each for the whole region ; ra allocates the rest (f.hd becomes a
//copy of the description w/o the pins) . f.pin / f.npin the result
//
//rewrite    h_ldctx s -> h_pinrd s (its value is the register , no code) , h_stctx s , v -> h_pinwr s , v (a move , or
//           nothing : v is computed in the register when nothing needs the old content from v's def on) . a value read
//           from a pin that is still used after the pin's next write is copied right before that write . the
//           registers are given here (f.hreg , NF_PIN0 / 1) , ra keeps them
//loads      the pins live into the region (a path reads them , or stores them back , before it writes them) are loaded in
//           the preheader (block 0 , profile.pins : there is one)
//stores     lazy : the context of a pinned slot is stale (dirty) until something reads it . region exits and sync ops
//           (interp , lwarx .. , not memory accesses) store the dirty ones first , an event tail (h_gblk) and al4's
//           tail get a state map of them (SMK_REG / SMK_WORD) instead . after an interp the pins its insn writes are
//           loaded again (gisa::ud)
//calls      the pins in caller saved registers are stored (dirty) before a helper call and loaded after it , they are
//           handed out only where that pays
//checks     ra_validate simulates the pins too : what a slot means , what its register and its context hold , over the
//           region's edges
#include "pass.h"
#include "hreg.h"

extern const jit_pass P_pins;
struct pin_stats
{
	u64 regions, pins, loads, flushes, moves, joined, copies;//moves : pinwr w/ code , joined : w/o
};
extern pin_stats pin_st;
//the pin of slot s (index in f.pin) , 0xFF none
u32 pin_of(const nfn& f, u32 s);
#if NGC_AOT
//whole functions (docs/dynarec/AOT.md) : slots that are never live together share a register ; registers out of the caller
//saved ones too , for what doesn't live over calls ; over a call (ir_eff) :
//  a slot the callees neither read nor change stays in its callee saved register . dirty : the call's state map has it
//  (SMK_REG ..) , a special return writes it back ; clean : listed as SMK_HOME
//  one they read or may change is stored before it when dirty , one they may change and one in a caller saved register is
//  loaded after it when it is read again
//a ret stores only what the callers need (its in)
struct pins_opt
{
	u8 callee, caller;//gprs for pins : r4 .. (6 at most) ; lr , r3 , r2 (3 at most)
	u8 order;//who chooses first : 0 the one that saves most , 1 .. most for the blocks it is live in
};
extern pins_opt pins_fn;
//a block's estimated runs * 64 per entry of f , w[f.nb] (P_CFG , uses the scratch)
void pins_weights(nfn& f, u32* w);
#endif
