#pragma once
//what the two halves of P_share have in common (aot_share.cpp : values , aot_hp.cpp : host pointers)
#include "aot_opt.h"

#define SH_NOL NIR_NOBLK//no loop
struct sh_st
{
	u16 blk[NIR_MAXN];//node -> block
	u32 w[NIR_MAXB];//estimated runs (pins_weights)
	u16 lh[NIR_MAXB], up[NIR_MAXB];//the innermost loop a block is in , by its head ; a head : the loop around its own
	u16 pre[NIR_MAXB];//a head : the only way in (NIR_NOBLK : more than one) , where what the loop needs is made
	u16 back[NIR_MAXB];//.. the only way around
	u8 call[NIR_MAXB];//a head : a call in the loop
	opnd rep[NIR_MAXN];//a value that is another one now (0 : itself) , its node goes
	u16 ins[NIR_MAXN], nxt[NIR_MAXN];//1 + what goes in before a node , in order
	bool chg;
};
extern sh_st sh;
void sh_look(nfn& f);//the cfg , loops , weights , nothing to change
void sh_apply(nfn& f);//the changes : uses of rep'd values , the new nodes
bool sh_in(u32 b, u32 h);//b is in the loop of head h
bool sh_out(const nfn& f, opnd o, u32 h);//its value is from outside that loop (or a constant)
void sh_ins(u32 at, u32 id);//id before node at
u32 sh_node(nfn& f, u32 op, u32 ty, opnd a, opnd b, u32 aux, u32 at);//a new node before at
static INLINE u32 sh_term(const nfn& f, u32 b)
{
	return f.seq[blk_lim(f, b) - 1];
}
u32 sh_body(const nfn& f, u32 b);//the first node behind the phis and the event test
bool sh_k(const nfn& f, opnd o, u32* v);
opnd sh_kop(nfn& f, u32 v);
//o = root + *k , 0 : a constant . rep'd values seen through
opnd sh_root(const nfn& f, opnd o, u32* k);
opnd sh_r(opnd o);
opnd sh_sum(nfn& f, opnd o, u32 k, u32 at);
bool sh_acc(u32 op, u32* n, bool* st);//a ram access row (guest order , aligned) , its bytes
u32 sh_cls(const nfn& f, u32 id);//its memory class (AMC_*)
//a value that steps by *step every time around loop h : a phi of its head , or one + something from outside
bool sh_ind(const nfn& f, opnd o, u32 h, u32* step);
opnd phi_way(const nfn& f, u32 id, u32 from);//what a phi takes from that block
//what it is before the first time , made at the loop's way in
opnd sh_first(nfn& f, opnd o, u32 h);
//phi [first , itself + step] at h's head
opnd sh_phi(nfn& f, u32 ty, opnd first, u32 h, u32* id);
void sh_phi_back(nfn& f, u32 phi, u32 h, opnd next);

//a pointer's memory c isn't in the own frame (stack_private)
bool sh_not_frame(u32 c);
//a test at block b's head : the n bytes at r + k aren't among those at by + bk (by 0 : at bk)
bool sh_room(u32 n);//for n more tests
void sh_apart(u32 b, opnd r, u32 k, u32 n, opnd by, u32 bk, u32 bn);

void pr_values(nfn& f);//aot_pairs.cpp
void hp_values(nfn& f);
void a32_sel_hp_reg(sel_reg_fn* reg);
u32 sh_times(nfn& f, u32 h);//times around that loop h says itself , 0 : it doesn't
u32 sh_trips(nfn& f, u32 h);//.. up to 7 . 8 : more , or it doesn't
void ah_values(nfn& f);//aot_ahead.cpp
void a32_sel_ahead_reg(sel_reg_fn* reg);
bool a32_emit_ahead(ectx& E, u32 id);
