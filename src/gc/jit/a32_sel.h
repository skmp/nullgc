#pragma once
//A32 select's state and helpers (a32_sel.cpp) for the row modules (a32_sel_fp.cpp) , sel module . a row module
//registers its rows through its hook , called last from sel_init (an op's rows : first match wins , then evcall)
#include "a32.h"
#include "hreg.h"

//map turns an M value into the H operand that holds it (0 : a deferred node not materialized yet) . uses : M uses of
//each result (dead pure nodes are skipped , a dead sum w/ a live carry keeps its def used) . flags : what the last
//flags writer selected in this block compared (cmp / tst of two H operands) , so a cr store and its branch share
//one compare ; any HF_WF / HF_CALL row clears it
struct sctx
{
	nfn* f;
	opnd map[NIR_MAXN][2];
	u16 uses[NIR_MAXN][2];
	u8 dfr[NIR_MAXN];
	u16 sb[NIR_MAXN];//the block of an M node
	u16 cb;//the current one
	u16 gi, fop;
	u8 fok, fty;
	opnd fa, fb;
};
static_assert(sizeof(sctx) <= NIR_SCRATCH, "select state fits the scratch");

static INLINE opnd vo(u16 h, u32 r = 0)
{
	return mk_val(h, r);
}
static INLINE void s_def(sctx& S, u32 id, u32 r, opnd v)
{
	S.map[id][r] = v;
}
//a constant operand (an imm , a pool word , an M const's value) , its value masked to ty
bool isk(const sctx& S, opnd o);
u32 kval(const sctx& S, opnd o, u32 ty);
//a new H node at the append point (gi = the M node's) , a flags writer / call clears the compare cache
u16 s_add(sctx& S, u16 op, u8 ty, opnd a0, opnd a1, opnd a2, u32 aux);
//an h_const of v
opnd s_const(sctx& S, u32 v, u32 ty);
//the H operand of M operand o (materialized) , in a register (an M const : its h_const)
opnd s_op(sctx& S, opnd o);
opnd s_reg(sctx& S, opnd o, u32 ty);
//the M node that defines o (0 : not a value)
const irn* m_def(sctx& S, opnd o);

//a row : true when it lowered node id (false : the next row for the op is tried)
typedef bool sel_fn(sctx& S, u32 id, const irn& n);
typedef void sel_reg_fn(u32 op, sel_fn* fn);
//---- step 0 hooks ----
void a32_sel_mem_reg(sel_reg_fn* reg);
void a32_sel_fp_reg(sel_reg_fn* reg);
#if NGC_AOT
void a32_sel_aot_reg(sel_reg_fn* reg);//whole functions' rows (gc/aot/aot_opt.cpp)
//M op (ld* st*) at an insn the config has an access line for (gc/aot/aot_access.cpp) , r its value . false : none
bool a32_sel_access(sctx& S, u32 op, opnd ea, opnd v, opnd* r);
//node id's gather pipe position (its value map's gp entry , 0 : none) , o bytes behind it , and to the access rows from n0 on
//(gc/aot/aot_pipe.cpp)
opnd a32_sel_gp(sctx& S, u32 id, u32* o);
void a32_sel_gp_to(sctx& S, u32 n0, opnd p, u32 o);
#endif
//fp compares (deferred , a32_sel_fp.cpp) : the condition of cr bit k , the field's context word , from the flags of one
//vcmp . fp_mat : a deferred fp node (s_op) into registers , false : not one
bool a32_sel_isfc(u32 op);
u32 a32_sel_fcc(sctx& S, const irn& d, u32 k);
opnd a32_sel_fcrw(sctx& S, const irn& d);
bool a32_sel_fp_mat(sctx& S, u32 id, const irn& d);
//---- fastmem ----
//ld32 / st32 of H operands as sel_fm does : the pipe append , the fm row , the evcall
opnd a32_sel_ld32(sctx& S, opnd ea);
void a32_sel_st32(sctx& S, opnd ea, opnd v);
//ld / st of insn gi go through the fm rows (rt.h rt_fm_on , no HINT_SLOWMEM at its pc)
bool a32_fm_ok(const nfn& f, u32 gi);
//---- a32_mem ---- (a32_opt_mem.cpp) aux of the h* / gpp* rows
static INLINE u64 hma_mk(u32 maux, s32 d, u32 go, bool k)
{
	return maux | (u64)(d & 0xFFFF) << 32 | (u64)go << 48 | (u64)k << 56;
}
static INLINE s32 hma_d(u64 w)
{
	return (s16)(w >> 32);
}
static INLINE u32 hma_go(u64 w)
{
	return (u32)(w >> 48) & 0xFF;
}
static INLINE bool hma_k(u64 w)
{
	return (w >> 56) & 1;
}
//hst32 of a pair's lane (the row's lane bit , a32_emit_fp.cpp)
static INLINE u32 hma_lane(u64 w)
{
	return (u32)(w >> 57) & 1;
}
//hld32 into a pair : 1.0 in ps1 , else the word too . fmld's : FMA_ONE
static INLINE bool hma_one(u64 w)
{
	return (w >> 58) & 1;
}
#define HMA_ONE (1ull << 58)
//operand k of row id , a pair , is read by halves as s registers : it has to be in p0-p15 . k 3 : the result is written so
bool a32_p_low(const nfn& f, u32 id, u32 k);
//fld* / fst* aux : the M node's (24 bits , the ops take none) | go << 24
#define FMA_GO_SHIFT 24
//.. of a pair two singles' insns load (gc/aot/aot_pairs.cpp) , fmldp's too : | how far behind the row's insn the other one is . that one's
//word is the lower
#define FMA_TWO (1u << 23)
#define FMA_LOW (1u << 22)
#define FMA_ONE (1u << 21)
