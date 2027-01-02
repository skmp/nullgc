#pragma once
//programs for the whole function ir (docs/dynarec/AOT.md) , made here : functions that call each other (direct , through ctr
//and lr , conditional , tail calls , recursion) , saves , loops , switches , conditional returns , every int op and most fp
//and psq ones . af_run runs one as ir , the callees' too , and by the interpreter
#include "types.h"
#if NGC_AOT
#include "gc/aot/aot.h"

enum
{
	AF_INT,
	AF_FPX,//fp , --fp exact : the interpreter's results
	AF_FAST,//fp , psq , --fp fast (what the MiSTer runs) : results are those of the lifters alone , a guest block at a time
	AF_PIPE,//AF_INT's w/ writes to the gather pipe : what arrives in the fifo is looked at too
	AF_HLE//more to a kind : functions we do ourselves are called too (gc/aot/aot_hle.h) , done in af_own's ways
};
struct af_prog
{
	u32 kind;//AF_* (AF_PIPE : AF_INT and pipe)
	bool pipe;
	aot_config c;
	aot_prog p;
	sset want;//what is looked at when it is done (the entry's live_out , ways w/ summaries)
	u32 ncode;
	bool wild;//saved registers are read and changed through an address , or saved in other shapes (no AA_LOCAL_BOUNDS , af_sums doesn't know)
	u32 nconv;//conventions in p.conv (af_own)
	bool own;//(af_own)
	u32 fp;//FP_* : every other program of floats is --fp fast's , the others safe's
};
//program n of a kind , into guest ram ; its tables (not aot_find's : jump tables too) , summaries off
//(deep : one function that calls itself so often instead , for AW_NATIVE)
void af_gen(af_prog& a, u32 kind, u32 seed, u32 deep = 0);
void af_exc(bool on);//the programs from here on raise exceptions and change msr too
void af_low(bool on);//.. no address the window has nothing at (AW_NATIVE : nobody takes the fault)
void af_far(u32 on);//.. some functions go back to somewhere else (only w/ AW_LR) ; 2 : some past their caller too (w/o AW_SUMS)
void af_leaf(bool on);//.. call small functions as well , that are made part of them (aot_inlines ; not deep)
void af_free(af_prog& a);
void af_seed(u32 seed);//the random numbers after it
//in , out , live_out of every function from its insns , sum.ok
void af_sums(af_prog& a);
//the same by the analyser , w/ these assumptions (AA_*) ; after af_sums (want)
void af_own(af_prog& a, u32 assume);
extern bool af_gst;//af_own : the stores nobody knows the place of test whether it is the pipe (aot_prog.gst)
//how it is run
enum : u32
{
	AW_SUMS = 1 << 0,//AIR_AFTER : effects known (af_sums) , else AIR_BEFORE
	AW_LR = 1 << 1,//rets look at the lr
	AW_MIX = 1 << 2,//some of the callees by the interpreter
	AW_EVENT = 1 << 3,//an event some time : the ir is left , the interpreter goes on from the context
	AW_COMPACT = 1 << 4,//the ids renumbered
	AW_FINAL = 1 << 5,//made into A32 w/ registers too (not run)
	AW_OSSA = 1 << 6,//run after P_ossa , what select gets
	AW_PROMOTE = 1 << 7,//run after P_promote : guest slots are values , the context has what somebody reads (the rest is junk)
	AW_NATIVE = 1 << 8,//w/ AW_FINAL : linked (aot_nat.h) , on A32 run : by a dispatcher , the time up now and then
	AW_HOLES = 1 << 9//.. some of the functions left out : they are the interpreter's
};
//0 : the same registers , memory , time as the reference , 1 : not (says so) , 2 : a pass failed (says so)
u32 af_run(af_prog& a, u32 way, bool say);
//A32 : left at every look at the time in turn (most : at so many of them) and entered again right there , nothing in between ; n : how
//many . 0 .. 2 as af_run , no holes
u32 af_turns(af_prog& a, u32 way, u32 most, bool say, u32* n);
//by the interpreter , junk in all the summaries say nobody reads (aot_jstep.h , after af_own) : 0 as w/o
u32 af_junk(af_prog& a, bool say);
struct af_stat
{
	u64 lost;//runs of wild programs that don't end , not compared
	u64 irfn, insns, calls, left, events, nodes;//functions compiled , guest insns run , calls between ir functions , exits
	u64 psq, psqi;//psq insns lifted / through interp
	u64 maxg;//insns of the biggest function
	u64 big;//no room for their A32 form , or the ir
	u64 vars, vcalls, consts;//variants , calls of one , functions w/ constants at entry
	u64 hle, hleno;//calls of functions done here , left to their own code (af_own , w/o the pass : none)
	u64 piped, held;//functions w/ the pipe's position in a value , over event heads too
	u64 cin, cout;//places of arguments , of results
	u64 nat, blks, looks;//AW_NATIVE : times the code was entered , blocks run by the interpreter in between , times it looked at the clock
	u64 res;//.. entered in the middle of a function
	u64 fpd;//.. AF_FAST : not compared , the host's fp makes another end
	u64 open, lean, junk;//calls that may go anywhere , lean copies , functions whose standard entry puts junk in registers (af_own)
	u64 hsp, hsf, hss, hsl;//programs , functions w/ guest saves that are the host's , those , functions that do w/o an lr but for that (af_own)
	u64 inl;//calls whose function is part of the caller (af_own)
	u64 lines;//access lines of the config
	u64 jcalls, jfills, jva, jbits;//af_junk : calls , slots , those of varargs functions , cr fields that got some bits only
	u64 same;//AF_FAST : programs the interpreter gets the same results for
};
extern af_stat af_st;
void af_init();
void af_term();
#endif
