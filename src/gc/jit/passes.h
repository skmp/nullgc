#pragma once
//cheap passes (owner : ssa/passes/irint module) , design sec. 6.3 , M9 and 10.1 :
//  P_gdead  (G , needs P_GIR , gives P_DEADF) : dead flag elimination over the region cfg (G succ) . backward u64 live
//           set (32 cr bits , XS_* bits << 32 from gisa::ud) , everything live at every exit , every flag (cr , xer
//           ca/ov/so , fpscr) live before an insn that may trap (exceptions stay exact) . gblk heads (events) see only
//           the continuation (D15 : an interrupt handler reading the saved cr / xer / fpscr may see a dead flag stale)
//           unless gdead_strict (NGC_JIT_STRICTFLAGS=1) . results : f.dead[node]
//           (the cr bits / xs bits it writes that nobody reads) and the NF_NORC / NF_NOCA / NF_NOOV node flags the
//           lifters test (L.f.n[L.nid].fl)
//  P_ctrack (M , needs P_MIR) : const tracking , folding through eval (OF_PURE rows w/ an eval) , copy propagation
//           (copy , select w/ a known condition , phis of one value) , known cbr -> br . seeded (sec. 8) w/ the
//           runtime values of r2 , r13 (sda bases) and xer[so] == 0 , read at compile time from the live in loads
//           of the preheader (ssa.h) ; each seed the region used becomes an entry guard in the preheader : a cbr to
//           an exit w/ EK_PRECOND (pc = the region's) . after GUARD_MAXFAIL failures at a pc its regions are compiled
//           w/o seeds (ctrack_guard_failed)
//  P_dce    (M , needs P_MIR , gives P_USES) : mark live dce , keeps OF_SIDE / OF_TERM / OF_EXIT / OF_SYNC / OF_MEM* /
//           OF_TIME / OF_TRAP / OF_SLOTW / OF_CALL nodes and what they use (dead phi cycles go too)
//  P_ossa   (M , needs P_MIR | P_SSA , kills P_SSA) : out of ssa (sec. 10.1) for the backends . a phi homed in guest
//           slot S (aux SSA_PHI_HOME | S) is S : ld_slot S at the block head (the ssa module keeps the context
//           canonical at block boundaries) ; other phis get a synthetic name (S_SYN0+) , stored in each pred before
//           its terminator . every other cross block value gets a synthetic name : st_slot right after its def ,
//           one ld_slot at the head of each block that uses it (not when a guest slot holds that value at that head :
//           the slot is loaded ; an M const is made again) . no cross block K_VAL afterwards (the validator
//           checks) . not in the irint profiles (the jit pipelines take it) , tests run it
#include "pass.h"

extern const jit_pass P_ossa;
//a block only one other leads to , w/ nothing else to go to : part of that one (long straight code is cut at GISA_BLK_CAP ,
//a leaf call , its return) . its gblk stays where it was : the tail of an event leaves for good , so values and pointers
//may live across it . not into the preheader
extern const jit_pass P_join;
//dse.cpp : stores of guest slots nothing reads (regions)
extern const jit_pass P_dse;
struct dse_stats
{
	u64 regs, flags;//stores that went
	u64 cmp;//compares that aren't stored where they are made
	u64 lazy, made, again;//event heads that do them , stores before a reader of the context , compares made again
};
extern dse_stats dse_st;
//--jit-irq-regs keep|drop : registers the guest writes again before it reads them are right at events too (keep)
extern bool jit_irq_regs;
//the state map entries (pool list) of the event head of insn gi , NIR_NOSMAP
u16 dse_lazy(u32 gi);
//guest slots (a bit each) the guest may read from the block head at insn gi on (P_gdead , profile.pins)
const u64* gd_live(u32 gi);
#if NGC_AOT
//the ones read after the call at insn gi came back , on the way on (what a special return out of the callee has to find in the
//context : the guest goes on from there) ; none for a tail call , whose ret says what is
const u64* gd_after(u32 gi);
//a handler of what insn w may raise looks at any register (a whole function , in mode mtag)
bool gd_reads_all(u32 mtag, u32 gop, u32 w);
#endif
//slots holding a value at a block head : tracked for the guest slots of the first OS_VB blocks (values , OS_NONE , 0 : not reached)
#if NGC_AOT
#define OS_VB NIR_MAXB
#else
#define OS_VB 128
#endif
//a jit region's limit
static INLINE u32 os_vb(const nfn& f)
{
	return nir_big(f) ? OS_VB : 128;
}
#define OS_NONE 0x1FFF//(an opnd that is none : K_NONE w/ a payload) a value w/o a name
void nir_slots(nfn& f, opnd (*in)[S_GUEST_END]);
void nir_slot_step(const nfn& f, u32 id, opnd* c);
//--cycle-checks reduced|full (regions) : guest block heads look for a due event only where the region is entered (links ,
//calls , returns) and where a branch back leads , the others just charge their cycles . time is the same , an event waits a
//way forward longer (255 insns at most)
extern const jit_pass P_gchk;
extern bool jit_cycle_full;
//cse.cpp : block local , pure ops and ram loads (A32)
extern const jit_pass P_cse;
struct cse_stats
{
	u64 pure, mem;//nodes that went
	u64 guards;//ranges a region looks at on entry
};
extern cse_stats cse_st;
//--jit-alias-guard on|off : a region looks once , on entry , if what it loads and what it stores off other pointers are apart ,
//loaded values then stay over those stores . they aren't : EK_PRECOND , nothing has run
extern bool jit_alias_guard;
//a guard of the region at pc failed : true the first time , the region has to go (the next one takes nothing for granted)
bool cse_guard_failed(u32 pc);
//D15 off : event heads read every flag
extern bool gdead_strict;
//seed const track w/ runtime values (+ entry guards) , NGC_JIT_NOSEED=1 clears it
extern bool ctrack_seed;
#define GUARD_MAXFAIL 4
//irint : an entry guard of the region at pc failed . true when pc just lost its seeds (flush the code cache)
bool ctrack_guard_failed(u32 pc);
//stats of the last run (tests)
struct pass_stats
{
	u32 heads, unchecked;//guest block heads , those w/o a check
	u32 gdead_rc, gdead_ca, gdead_ov;//NF_NO* set
	u32 folded, copies, cbr, seeds, guards;//ctrack
	u32 dce;//nodes dropped
	u32 joins;//blocks joined
	u32 names;//ossa synthetic names
};
extern pass_stats pass_st;
