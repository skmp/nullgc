#pragma once
//ssa module (owner : ssa/passes/irint module) : the lifters' guest slot reads / writes -> M values , Braun et al.
//"simple and efficient construction of ssa form" (design sec. 6.4 , rd_slot / wr_slot) . the lifter core (lift.cpp)
//calls these , lifters go through l_rd / l_wr
//
//values : a read gives the slot's current value , across blocks too : a single pred block asks its pred , a merge or
//loop head gets a phi (aux = SSA_PHI_HOME | slot) , incomplete until the block is sealed (all its preds lifted) ,
//trivial ones are replaced by their value . the region entry is a virtual pred of the first G block : its reads are
//the live in loads , they go into a preheader that becomes block 0 (the G entry block moves to a new id)
//writes : buffered per block , stored (st_slot) before the block's terminator and before helpers (ssa_sync) , only
//the slots written since the last store . so the context is canonical at every block boundary : gblk (an event exit)
//needs no sync list , exits need nothing else (lazy writeback within a block) , and a phi of slot s always equals
//the context's s at its block head (out of ssa uses that) . after a helper (ssa_forget) the block reads the context
//again : in the block itself , or w/ a load before its terminator when a successor asks
//slot mode (profile.slotmode , P_SLOTMODE) : rd gives a K_SLOT use , wr stores at once . synthetic names (S_SYN0+)
//are not tracked : rd loads , wr stores
//
//state lives in L.ss (nir_scratch , NIR_SCRATCH bytes) ; the lifter core guarantees :
//  ssa_begin once , then ssa_enter(b) before any node goes into block b (b may be entered again later , open or ended)
//  ssa_term before every terminator (the node isn't added yet , the current block is the one it ends)
//  ssa_sync before an OF_SYNC helper (interp) , ssa_forget right after it
//  ssa_end after the last block , before nb_end
//lifters may branch only to their G block's in region targets (l_taken_blk / l_fall_blk) and their own new blocks ,
//a branch into a sealed block fails the compile (f.oflow , the interp profile runs instead)
#include "lift.h"

//phi aux : the guest slot it is the value of (out of ssa : its home)
#define SSA_PHI_HOME 0x80000000u

void ssa_begin(lctx& L);
void ssa_enter(lctx& L, u16 b);
opnd ssa_rd(lctx& L, u32 s);
void ssa_wr(lctx& L, u32 s, opnd v);
void ssa_sync(lctx& L);
void ssa_forget(lctx& L);
#if NGC_AOT
//after a call that may only change the slots of out : the others keep their values
void ssa_forget_set(lctx& L, const sset& out);
#endif
void ssa_term(lctx& L, u32 op);
void ssa_end(lctx& L);
//---- fp ----
//slot s into the context now if it is written and not stored yet in the current block (an fp commit's cold path runs
//the interpreter on the operands it reads)
void ssa_flush_slot(lctx& L, u32 s);
//stats (tests) : phis made , trivial ones removed , live in loads , loads after helpers for successors
struct ssa_stats
{
	u32 phis, trivial, livein, reload;
};
extern ssa_stats ssa_st_last;
