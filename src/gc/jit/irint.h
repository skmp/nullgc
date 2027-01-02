#pragma once
//irint (tgt_irint , design sec. 21) : runs a region's M-IR against the context . the oracle for the lifters and passes
//(the op fuzz) and , as cpu_irint.cpp , the --cpu irint core
//owner : ssa/passes/irint module . runs every M op : control , slots (synthetic names in its frame) , phis (parallel ,
//pred order) , interp , and any row w/ an eval . later : host level (H) evals
//
//time , the jit's scheme (sec. 17) : a gblk (guest block head) first tests for events , then charges the guest
//block's length (sched_cyc = its end , ctx.dc = sched_next - end) . a node of insn k that observes time (OF_TIME ,
//OF_MEM* , OF_CALL) runs at end - rem (rem = len - k , the insn's own cycle not spent yet) w/ ctx pc/npc = the
//insn's ; the end is recomputed after it (a helper may move time) . an exit / branch / exception after insn k
//refunds the len - k - 1 insns that didn't run . the test : a gblk entered inside the region w/ sched_cyc >=
//sched_next leaves w/ EK_EVENT (pc = that block , nothing of it charged) , the entry's doesn't (the dispatcher just
//checked) . so events land on the guest block boundaries of the interpreter (cap 64 , branches , block enders)
//entry guards (passes.h , const track) : EK_PRECOND , irint runs the guest block at the region pc w/ the
//interpreter instead (progress) and counts the failure ; after a few the speculation is dropped for that pc
//(ctrack_guard_failed) and the code cache flushed
#include "nir.h"

struct irx;
irx* irx_new();
void irx_free(irx* x);
//runs f (M level , P_CFG for phis) from block 0 , returns the exit kind (EK_*) ; ctx pc (and npc) = the next guest
//pc , sched_cyc = the cycle after the last insn that ran
u32 irint_run(irx& x, const nfn& f);
#if NGC_AOT
//call / call_ind : runs the callee at target until it is back (ctx pc = lr , r1 as it was) , EK_RET ; another kind : it
//stopped , irint_run leaves w/ it . the interpreter runs it when 0 . ret : irint_run returns EK_RET
//the callee may be ir too : the hook runs it w/ irint_run (another irx , this one's values stay) . it came back when ctx pc is
//where the call returns to , else irint_run leaves (EK_IND) ; not looked at when its ret had no target (the lr is assumed to
//be the caller's then , and may not even be in the context) : irint_paired . a callee that left another mode : EK_CSC
//var : which variant of it (ir_eff.var)
extern u32 (*irint_call)(u32 target, u32 var);
extern bool irint_paired;//the last ret had no target
void irint_args_ctx();//a hook that doesn't run the callee w/ irint_run : its arguments (cv_put) into the context first
extern void (*irint_gblk)();//tests : at a block head , its value map in the context
extern bool irint_vm_junk;//tests : after a site that wasn't left junk is where its value map said the context has nothing
#endif
//value of operand o as a ty (zero extended / masked)
u64 irint_opnd(irx& x, const nfn& f, opnd o, u32 ty);
u64 ty_mask(u32 ty, u64 v);
//the guest block at ctx.pc by the interpreter (its loop body , cap / exact events / 'b .' as it does) ,
//EK_PRECOND (or EK_STOPB in test mode at a 'b .') : guard failures , cpu_jit's fallbacks
u32 irint_interp_blk();
//a node's results after a run (tests)
u64 irint_val(irx& x, u32 id, u32 res);
//stats
struct irint_rstats
{
	u64 guard_fails;
};
extern irint_rstats irint_rst;
