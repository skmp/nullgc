#pragma once
//guest saves become host saves (docs/dynarec/AOT-STAGES.md stage 7) . a function saves what it may not change into its frame and
//brings it back : who can prove that nobody else looks there (ASV_PURE) needs neither . the caller's value stays where the
//caller has it , a register or the context , the allocator moves it aside when its place is needed . the caller may hold it dirty
//over the call : what the context has of such a slot at entry is only given back , it may be old
//who leaves in between (the unwinder , aot_nat.cpp) puts the guest's stack right : the word a restore would load is a hole that
//the frame itself fills w/ what it found , then the first caller out that has the slot in its map w/ that
#include "aot.h"
#include "gc/jit/lift.h"
#include "gc/jit/pass.h"

//who saves what where : aot_prog.hs of each function , what its callees need right in the context (sum.chg) w/o those . after
//aot_sums , before the conventions
void aot_hsaves(aot_prog& p);
u32 aot_hs_find(const aot_prog& p, u32 fn, u32 slot);//its number in fn's list , AOT_NONE

//at an insn , before it (a call : the lr is its own already) , bits by the list
struct aot_hpt
{
	u32 pc;
	u64 own;//it isn't the caller's value any more
	u64 open;//.. is in the frame , some restore may come
	s32 sp;//r1 at entry less r1 here
	bool at;//.. is known
	bool lru;//reads the lr of the entry for something else than to save it , out of a register
	bool all;//its op finds all the guest has in the context , or nobody knows
	u64 lrs;//gprs that hold that lr , bit 32 : lr
};
//sorted by pc , of the function asked for last
const aot_hpt* aot_hs_at(const aot_prog& p, u32 fn, u32 pc);
void aot_hs_drop();//(another program)

//---- in the ir ---- (lift_env.save : the saves and restores of the insn at L that are the host's . true : that was all of it)
bool aot_hs_lift(void* u, lctx& L);
u32 aot_hs_skip(const aot_prog& p, u32 fn, u32 pc);//of an lmw / stmw : those registers (bit r)
#define AOT_LRIN 1//a ld_slot's aux : the lr of the entry
//M -> M , behind the other passes (aot_opt.cpp) : what the restores bring back is the context's at entry , in the maps of the places it
//may leave at as S_MEM + slot
extern const jit_pass P_hsave;
//H -> H , before the allocator : a store of a saved slot that puts back what the context has all the time
extern const jit_pass P_hback;
//the place of a site : where the guest goes on if that is in the function , else the insn it is at
const aot_hpt* aot_hs_site(const nfn& f, u32 id, u32 gpc);
