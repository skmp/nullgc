#pragma once
//differential op fuzz (design sec. 21.2) : the interpreter vs lift + irint for each profile given (by default
//irint_noopt : the lifters alone , irint : lifters + passes) , from the same random state . the whole cpu part of the
//context (minus dc , exc_taken , ileft : bookkeeping) and a 192 KB ram window are compared , a mismatch prints the
//differing fields and the region after each pass . module tests (tests/jit_<module>_test.cpp) call fz_op / fz_seq on
//their ops , steering words and state through fz_cfg.tweak
#include "types.h"
#include "gc/jit/pass.h"

//memory ops get their base registers pointed into [FZ_WIN , FZ_WIN + FZ_WIN_SIZE) (ea) , the code is at FZ_PC
#define FZ_WIN 0x800F0000u
#define FZ_WIN_SIZE 0x30000u
#define FZ_PC 0x80004000u

struct fz_cfg
{
	u32 iters;//random words (fz_op) / sequences (fz_seq)
	u32 seed;
	const jit_profile* prof[4];//the irint runs , each compared to the interpreter
	u32 nprof;
	u32 verbose;//1 : one line per op , 2 : + the ir of the first mismatch
	u32 max_report;//mismatches printed per call
	//after the word and the state are made (before both runs) : steer fields , registers , memory .
	//the word may be changed , it must still decode to gop
	void (*tweak)(u32 gop, u32* word, u32 it);
	//P2 : also lift + lower + the jit (jit.h kJitX64 , rt_step) from the same state , compared like the irint runs .
	//a region the back end can't take yet (or no runtime : other hosts , modules not landed) is counted in
	//fz_jit_skips , not a mismatch
	bool jit;
	//fz_seq : the operands from r3 .. r3 + pool - 1 (0 : r0-r26) , so values chain between insns
	u32 pool;
	//fpscr and the denormal marks not compared (--fp fast doesn't keep them)
	bool nofpscr;
};
extern u64 fz_jit_runs, fz_jit_skips;
//iters 200 , seed 1 , irint_noopt + irint , verbose 1 , report 4
void fz_default(fz_cfg& c);

//one op , random words matching its encoding (spr numbers limited to ones w/o side effects outside the context) on
//random states , returns the mismatches
u32 fz_op(u32 gop, const fz_cfg& c);
//every op (gisa ids) for which want(gop) is true (all if 0) , returns the mismatches
u32 fz_ops(bool (*want)(u32 gop), const fz_cfg& c);
//straight line sequences of len insns drawn from ops[] (no branches , no lmw/stmw/string ops) : values cross insns
//(ssa , passes) . memory bases are r28-r31 , r27 a small index , the other operands r0-r26
u32 fz_seq(const u32* ops, u32 nops, u32 len, const fz_cfg& c);
//fixed words from a random state (fz_state) , set(it) then steers it , c.iters times , returns the mismatches
u32 fz_fixed(const u32* w, u32 n, void (*set)(u32 it), const fz_cfg& c);

//fixed words once from the state as it is , no interpreter : irint (or the jit) , the context and memory left as they come
//out . false : not compiled
bool fz_exec(const u32* w, u32 n, bool jit);

//the rng (xorshift , fz_cfg.seed) , for tweak hooks
u32 fz_rnd();
//a number's worth of bits for a longer mask
static INLINE u64 fz_wide(u32 r)
{
	return r | (u64)(r * 0x9E3779B1u) << 32;
}
//its state set (not 0) , the one it had : what ran before doesn't matter , and what runs after goes on as if nothing had
u32 fz_seed(u32 s);
//a random word for gop , 0 if none could be made
u32 fz_word(u32 gop);
//random cpu state + window (mode tag updated)
void fz_state();
//ops w/o side effects outside the context / window for any word (the default fz_ops filter)
bool fz_safe(u32 gop);
