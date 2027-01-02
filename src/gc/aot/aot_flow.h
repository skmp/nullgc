#pragma once
//a light forward analysis of a function's machine code (aot_flow.cpp) : what each register holds as a constant , an offset
//from r1 at entry , or its own value at entry . for aot_find (jump tables , addresses built in code) and aot_facts
#include "aot.h"

enum : u8
{
	AV_ANY,//anything , but it doesn't come from r1
	AV_CONST,//v . r 1 : by way of r2 / r13 , 2 : what a register is known to hold at entry
	AV_SP,//r1 at entry + v
	AV_SPX,//comes from r1 , somehow
	AV_ENTRY,//the value at entry of gpr r (32 lr , 33 ctr)
	AV_CRS,//mfcr : the cr fields in v are the ones at entry
	AV_FP,//(stack) ps0 of fpr r at entry
	AV_PS//(stack) ps0 ps1 of fpr r at entry , as singles
};
struct aval
{
	u8 k, r;
	u32 v;
};
//a frame whose place under r1 at entry isn't known : its start is SP_VAR (an offset no other frame gets to)
#define SP_VAR 0xC0000000u
#define IN_VAR(o) ((s32)(o) < -0x20000000)
//constants at one place : gprs , gqrs , cr bits (gisa crbits order : bit 31 - n is cr bit n)
struct aconst
{
	u32 kr, r[32];
	u32 kq, q[8];
	u32 ck, cv;
	u32 assumed;//AA_*
};
//why a value isn't known (numbers for the totals , nothing else looks)
enum : u8
{
	AY_OTHER,//made in some way nobody follows
	AY_ENTRY,//what the function was entered w/
	AY_CALL,//a call left it
	AY_IND,//(gqrs) a call of nobody knows whom did . lr : a call did , it wasn't written since
	AY_JOIN,//one constant on one way here , another on another
	AY_WORD,//loaded from a known address (a global)
	AY_LOAD,//loaded through a pointer
	AY_STACK,//loaded from the stack
	AY_COUNT
};
#define AF_MAXSLOT 80
struct aslot
{
	s32 ofs;
	u32 size;
	aval v;
};
struct ast
{
	aval r[34];//gprs lr ctr
	u32 fe0, fe1;//fpr lanes as at entry
	u32 fr1;//ps1 lanes that came back through psq_l
	u32 xe;//XS_* as at entry
	u8 cre;//cr fields as at entry
	u8 on;//reached
	u16 ns;
	u8 kq;//gqr n is q[n]
	u32 q[8];
	u32 ck, cv;//cr bits known (crbits order) , their values
	u8 ry[34], qy[8];//AY_* of those that aren't
	aslot s[AF_MAXSLOT];
};
//what a call leaves alone
enum : u8
{
	AFC_FACTS,//what fa.pres says of its targets , nothing if one is unknown
	AFC_ABI,//what the abi says (aot_find's guesses)
	AFC_NONE
};
struct aflow
{
	aot_prog* p;
	u32 fi;
	u8 calls;//AFC_*
	bool rec;//the last round , fa / acc are filled
	bool esc;
	bool ps1;//ps1 is back after psq_st / psq_l (AA_PS1_SINGLE , gqr0 is 0)
	ast* in;//per block
	const aconst* ent;//what is known at entry , 0 : what sum.k0 nk of the function says
	//aflow_visit : before each insn (site 0) , at each call (its state , lr written) , at each return (pc 0) . reached ones only
	void (*vis)(void* u, aflow& f, u32 bi, u32 pc, const aot_site* site, const ast& s);
	void* vu;
};
//in f.in (static , one at a time) the state at each block's head
void aflow_run(aflow& f, aot_prog& p, u32 fi, u8 calls);
void aflow_insn(aflow& f, ast& s, u32 pc, u32 w, u32 g);
void aflow_visit(aflow& f, void (*vis)(void* u, aflow& f, u32 bi, u32 pc, const aot_site* site, const ast& s), void* u);
u32 aflow_assumed();//what the last run took (AA_*)
void aflow_consts(const ast& s, aconst* c);
void aot_known_of(const aot_prog& p, u32 i, aconst* c);//sum.k0 nk of fn[i] (aot_var.cpp)
void aflow_free();
u32 aot_copy_fn(aot_prog& p, u32 i, u32 var);//(aot_var.cpp) fn[i] once more , behind the others . in no aot_prog.var yet
void aot_depths(const aot_prog& p, u32 i);//how often the blocks of fn[i] run , for
u32 aot_loop_w(u32 b);//8 for each loop block b is in
u32 aflow_mem(const ast& s, u32 w, u32 g, aval* ea);//the class of its access (AMC_*) and where
bool aot_is_sys(const aot_prog& p, const aot_fn& f);
bool aot_is_helper(const aot_prog& p, const aot_fn& f);//AFN_HELPER , by its insns

struct ajt
{
	u32 table, count;
	u32 rel;//added to each entry
	bool all;
	bool like;//looks like one , not resolved
};
//the table of block b's bctr (relative to the function) , after aflow_run . false : none found
bool aflow_table(aflow& f, u32 b, u32 lo, u32 hi, ajt* t);
bool aot_again(aot_prog& p, u8* may);//(aot_again.cpp) of those that don't come back who does , by a context
void aot_again_ret(aot_prog& p);
u32 aot_again_by(const aot_prog& p, u32 fn);//(aot_again_valid.cpp) the same once more , for the checker : by which insn
u32 aot_twice_by(const aot_prog& p, u32 fn);
bool aot_text(const aot_prog& p, u32 pc);
