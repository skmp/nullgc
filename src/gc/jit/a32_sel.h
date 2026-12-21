#pragma once
//a32_sel internals (a32_sel.cpp and its row files a32_sel_mem.cpp , a32_sel_fp.cpp) . owner : sel module
//the select state , the helpers rows build w/ , the row registration (first match wins , sel_reg order : a32_sel.cpp's
//rows , then a32_sel_mem_reg , a32_sel_fp_reg)
#include "a32.h"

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
	u16 gi, fop;
	u8 fok, fty;
	opnd fa, fb;
};
static_assert(sizeof(sctx) <= NIR_SCRATCH, "select state fits the scratch");

static INLINE u32 ty_mask(u32 ty)
{
	switch (ty)
	{
	case T_I1:
		return 1;
	case T_I8:
		return 0xFF;
	case T_I16:
		return 0xFFFF;
	case T_CR4:
		return 0xF;
	}
	return 0xFFFFFFFF;
}
//a constant operand : an imm , a pool word , or the value of an M const (the lifters make one for a constant that
//isn't a K_IMM) , so the rows see its value (imm forms , folding)
static INLINE bool is_kop(opnd o)
{
	return okind(o) == K_IMM || okind(o) == K_POOL;
}
static INLINE bool kdef(const nfn& f, opnd o)
{
	return okind(o) == K_VAL && f.n[val_id(o)].op == OP_const && !f.n[val_id(o)].a[0] && !val_res(o);
}
static INLINE bool isk(const sctx& S, opnd o)
{
	return is_kop(o) || kdef(*S.f, o);
}
static INLINE opnd vo(u16 h, u32 r = 0)
{
	return mk_val(h, r);
}
static INLINE void s_def(sctx& S, u32 id, u32 r, opnd v)
{
	S.map[id][r] = v;
}
//a constant operand's value masked to ty
u32 kval(const sctx& S, opnd o, u32 ty);
u16 s_add(sctx& S, u16 op, u8 ty, opnd a0, opnd a1, opnd a2, u32 aux);
//the H operand of an immediate v (ty) : K_IMM if it fits , else a pool word
opnd s_kop(sctx& S, u32 v, u32 ty);
//a register value holding v
opnd s_const(sctx& S, u32 v, u32 ty);
//the H operand of M operand o (a deferred value gets materialized here)
opnd s_op(sctx& S, opnd o);
//an operand in a register (an M const : its h_const)
opnd s_reg(sctx& S, opnd o, u32 ty);

//a row : true when it lowered node id (false : the next row for the op is tried , none left -> the evcall fallback ,
//then nir_fail)
typedef bool sel_fn(sctx& S, u32 id, const irn& n);
void sel_reg(u32 op, sel_fn* fn);
void a32_sel_mem_reg();
void a32_sel_fp_reg();
//---- fastmem ----
//ld / st of insn gi go through the fm rows (rt.h rt_fm_on , no HINT_SLOWMEM at its pc)
bool a32_fm_ok(const nfn& f, u32 gi);
