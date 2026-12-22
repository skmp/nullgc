#pragma once
//lifter core (design sec. 6.4) : G-IR -> M-IR . per insn the first that applies : a hand lifter / recipe from the
//module tables (lift_int.cpp , lift_brls.cpp , registered in lift_init) , else interp (one insn by the interpreter)
//guest state goes through the ssa module (ssa.h) : l_rd / l_wr name slots , values come back . every M block ends in
//one terminator ; a G block that the lifters leave open gets its fall through (br to the next in region block or
//exit) , or exit_npc after an interp'd last insn (it may have branched)
#include "pass.h"
#include "region.h"

struct lctx
{
	nfn& f;
	const jit_profile& p;
	//the insn being lifted
	u16 gb;//its G block , the M block lifted from it keeps the id
	u16 nid;//its G node (f.n[nid].fl NF_NO* , f.dead[nid] : dead flags from P_gdead)
	u16 gi;//its ginsn , every node a lifter adds gets it (time , pc)
	u32 gpc, op, gop;//pc , word , gisa id
	bool last;//last insn of the G block
	bool interp_last;//it went through interp
	u16 gsucc[NIR_MAXB][2];//the G blocks' succ (taken , fall through) , saved before lifting
	void* ss;//ssa module state (in nir_scratch)
	u32 ssa_props;//the ssa module sets P_SSA if its values cross blocks
	//---- fp ---- the fast fp lifters' last pure nodes in block fpb (lift_fp.cpp fe : one conversion per value)
	//(the last 16 : f64 > f32 , values from the context are few and used all over the block)
	u16 fpc[48];
	u16 fpb = NIR_NOBLK;
	u8 fpn[2] = { 0, 0 };
	lctx(nfn& f_, const jit_profile& p_) : f(f_), p(p_)
	{
	}
};

//a lifter : true when it lifted L's insn (may add blocks , must leave the current block ended or open) ,
//false to fall back to interp , w/ nothing emitted
typedef bool lift_fn(lctx& L);
struct lift_tab
{
	lift_fn* f[gisa::GOP_COUNT + 1];
};
//the module tables , each sets its own ops' entries (lift_int.cpp , lift_brls.cpp)
void lift_int_reg(lift_tab& t);
void lift_brls_reg(lift_tab& t);
//---- fp ----
void lift_fp_reg(lift_tab& t);
//fills the table once (thread safe enough : the cpu thread / tests)
void lift_init();
extern lift_tab lift_table;

//---- builder for lifters ----
//new node in the current block , returns its result 0 (0 if it has none) , gi = L.gi
opnd l_emit(lctx& L, u16 op, u8 ty, opnd a0 = 0, opnd a1 = 0, opnd a2 = 0, u32 aux = 0);
static INLINE opnd l_res1(opnd v)
{
	return v | OV_RES1;
}
//constant : an imm if it fits , else a const node
opnd l_k32(lctx& L, u32 v);
opnd l_k64(lctx& L, u8 ty, u64 v);
//guest slots (ssa module)
opnd l_rd(lctx& L, u32 s);
void l_wr(lctx& L, u32 s, opnd v);
//guest state canonical in the context before a helper (OF_SYNC op) / cached values dropped after one that may write it
void l_sync(lctx& L);
void l_forget(lctx& L);
//---- fp ----
//slot s into the context if this block wrote it since its last store (ssa_flush_slot)
void l_flush(lctx& L, u32 s);
//blocks : a new M block (BF_EXIT w/ exit) , emit into b from now on , the current one , ended already
u16 l_newblk(lctx& L, u8 fl);
void l_at(lctx& L, u16 b);
u16 l_cur(lctx& L);
bool l_ended(lctx& L, u16 b);
//the in region block for the current G block's taken target / fall through (NIR_NOBLK : out of the region)
static INLINE u16 l_taken_blk(lctx& L)
{
	return L.gsucc[L.gb][0];
}
static INLINE u16 l_fall_blk(lctx& L)
{
	return L.gsucc[L.gb][1];
}
//terminators (the ssa module flushes what the edge needs first)
void l_br(lctx& L, u16 b);
void l_cbr(lctx& L, opnd c, u16 t, u16 f);
void l_exit(lctx& L, u32 pc, u32 kind);
void l_exit_npc(lctx& L, u32 kind);
void l_exit_ind(lctx& L, opnd v, u32 kind);
//the fallback : the current insn by the interpreter
void l_interp(lctx& L);
//the tail of block b (NIR_NOBLK : empty)
u16 l_tail(lctx& L, u16 b);
