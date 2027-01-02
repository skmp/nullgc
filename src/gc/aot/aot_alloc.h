#pragma once
//registers over a whole function (docs/dynarec/AOT-STAGES.md , stage 2) : the guest slots as values (P_promote) , the select
//over ssa (a32_sel.cpp) , one allocator for all of them (P_alloc) and what checks it
#include "gc/jit/nir.h"
#include "gc/jit/pass.h"

//M ssa , the context right at every block's end -> M ssa w/ value maps : a slot's value is a value , its stores are gone but
//for those somebody reads
extern const jit_pass P_promote;
//its M again : equal phis , phis of singles , values made where they are wanted (aot_sink.cpp)
extern const jit_pass P_sink;
bool aot_k_single(const nfn& f, const irn& n, u32* bits);//an f64 constant the f32 has all of
//its M again , before P_sink : singles that are only moved are words (aot_bits.cpp)
extern const jit_pass P_bits;
extern u64 aot_words;//loads it made words
//H ssa w/ value maps (the select's) -> P_RA over blocks : no phi , a value in one register from its def to its last use , state
//maps from the value maps
extern const jit_pass P_mapk;//.. , the last before it
extern const jit_pass P_alloc;
//what is left out of the registers , for tests (0 : nothing) : general registers , units of the vfp bank
extern bool alloc_high;//pairs may be above d15
extern u32 alloc_k[2];
//how many of the registers calls leave alone it may take : general ones , doubles
extern u32 alloc_kept[2];
//P_alloc gave up but knows better now : the same again from the function as it was (aot_alloc_fresh : for another function)
extern bool alloc_again;
void aot_alloc_fresh();
void aot_alloc_try();//with other registers
//aux of a phi w/o a register (h_phi) : its value is in spill slot n , in the context's slot n (AL_MEM , AL_CTX | n ; neither : dead)
#define AL_MEM (1u << 16)
#define AL_CTX (1u << 17)
#define AL_SLOTS 255u//of the frame , a whole function's is as big as it takes

//natural loops : the innermost one's head of each block (NIR_NOBLK : none) , the head of the loop around the one of a head .
//P_CFG . a way around w/o a head that dominates it is no loop here
struct aot_loops
{
	u16 in[NIR_MAXB], up[NIR_MAXB];
};
void aot_loops_of(const nfn& f, aot_loops& l);
//b is in the loop of head h
bool aot_in_loop(const aot_loops& l, u32 b, u32 h);

//the registers of f (P_RA , P_alloc's) against what it was made of (ssa , the same names) . false + err
struct nir_snap;
bool aot_alloc_validate(const nfn& f, const nfn& was, char* err, u32 errcap);

struct aot_alloc_stats
{
	u64 fns, nodes;//functions , H nodes
	u64 us_promote, us_alloc;
};
extern aot_alloc_stats alloc_st;
u64 aot_now();//us
