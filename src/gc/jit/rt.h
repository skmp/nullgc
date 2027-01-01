#pragma once
//rt : the jit runtime (design sec. 14 , 16 , 17 , 18) , x86-64 and A32 (docs/dynarec/A32.md A.11) . owner : rt module
//(rt_tcb.cpp , rt_blk.cpp , rt_call.cpp , rt_x64.cpp , rt_a32.cpp , tests/jit_rt_test.cpp) . this header is the
//contract (core) ; rt may add internal fields to rt_bld and jblock , not change what the functions promise . on hosts
//w/o NGC_JIT_HOST everything here is a stub (rt_init false) and builds w/o warnings
//
//tcb       24 MB inside .text , remapped rwx (fallback : an rwx mmap , reported once) . the stubs at offset 0 survive
//          a flush , blocks are bump allocated , a full tcb flushes everything (sec. 14.1)
//frame     the dispatcher's : callee saved regs pushed , r15 = mem_base (the context at r15 + CTX_OFS(f)) , rsp
//          16 aligned in translated code , [rsp + RT_SPILL_OFS + 8k] spill slot k , [rsp + RT_SYN_OFS +
//          8 (s - S_SYN0)] synthetic name s (ossa) . translated code never pushes ; it calls only rt stubs
//time      ctx.dc = sched_next - sched_cyc at the end of the charged block (sec. 17) , in memory ([r15+dc]) . the
//          dispatcher sets it from scyc on entry , scyc = snext - dc on every return to C . a stub that calls C
//          sets scyc = snext - dc - rem first , dc = snext - scyc - rem after
//lookup    pc -> block for (pc , mtag) (sec. 14.2 : a direct table of tcb offsets per ram word , entry 0 = miss) ;
//          rfl (region.h RF_*) is constant during a run (rt_flush when it changes)
//exits     the BL trick w/ an inline record (sec. 14.3) : add [dc],rem ; call stub_link ; record . stub_link looks the
//          target up , rewrites the call into a jmp (linked , in links of the target for unlinking) , or returns
//          RT_MISS to C . EK_STOPB / EK_PRECOND / EK_IDLE / EK_EXC .. never link (cpu_jit handles them) ; indirect exits look up
//          (an IC is P3)
//smc       a block is valid while its guest words are unchanged and correctness may not depend on hid0[icfi]
//          (libogc flash invalidates many times a frame : rt_icfi must not drop the cache) . rt's pick : every block
//          starts w/ an entry check of its words (cmp dword [r15 - pa] , word ; jne stale , like irint's code cache) ,
//          a changed block retires there (RT_MISS) , whoever wrote the words (translated stores , interp , irint , the
//          interpreter , dma , the gx thread) . icbi / dirty pages (rt_inval) retire blocks whose words changed early
//          (frees their links) , icfi only counts . a sync store (dcbz) or an interp store into the running block's
//          own later words ends it : the rest of the guest block runs on the interpreter from there (the interpreter's
//          result) . a plain native store there doesn't (no smaps for the dirty values in host registers) : the block
//          finishes on its old words and the entry check sees the change next time , so t_smc case (d) differs from
//          the interpreter (jit_rt pins it) ; a gather pipe burst over its own block isn't seen
//stubs     dispatcher (rt_run / rt_step) , stub_link , stub_timeout (smap flush , ctx.pc = the block , RT_TIME) ,
//          stub_call (evcall / interp : time , pc , exc_taken -> refund + exit at ctx.npc) , exception exit . the
//          dispatcher keeps the guest end of the charged block as dcref - ctx.dc (dc is clamped to +-2^30 , so
//          sched_next far away is fine) . exits w/ EK_EXC / EK_CSC / indirect ones look the next block up , they
//          never link ; EK_STOPB / EK_PRECOND return RT_EXIT . rt_step undoes its block's links first
//A32       the same protocol (A.11) : r11 = mem_base , dc lives in r10 (stored to ctx.dc around every C call that
//          reads or moves it) , exits are `bl s_link ; .word gpc , kind | blk << 8` patched to `b target` , the entry
//          check compares a table of the words before the stale record (ldmda / ldmia) , C is reached by bl in reach
//          else movw / movt ip ; blx ip , every block and patched word goes through __builtin___clear_cache
#include "jit.h"
#include "cbuf.h"
//the host internals (rt_x64.cpp , rt_a32.cpp , rt_tcb.cpp , rt_blk.cpp)
#include "x64_enc.h"
#include "a32_enc.h"
#include "gc/mem/gmem.h"

#define RT_TCB_SIZE (24u << 20)
#define RT_NSPILL 64
#define RT_SPILL_OFS 0
#define RT_SYN_OFS (RT_SPILL_OFS + 8 * RT_NSPILL)
//A32 f32 pins : words , not 0 once the region wrote the lanes (pins.h , SMK_F32)
#define RT_NPFLG 16
#define RT_PFLG_OFS (RT_SYN_OFS + 8 * NIR_FRAMESYN)
#define RT_FRAME (RT_PFLG_OFS + 4 * RT_NPFLG)
//rt internal : the register save area of stub_timeout (smap flush) , 16 gprs then 16 xmms , and the whole
//allocation (pushes + it = 8 mod 16 , so rsp is 16 aligned in translated code)
#define RT_SAVE_OFS RT_FRAME
#define RT_ALLOC (((RT_SAVE_OFS + 16 * 8 + 16 * 16 + 15) & ~15) + 8)
//A32 (A.4) : the same spill slots and names , then r0-r12 , (sp) , lr (the timeout tail stores it) as words and
//d0-d31 , then APSR , the host FPSCR and a return address (rt_a32_save_all's , slow paths that resume) ; 8 aligned
//(push {r4-r12 , lr} + vpush {d8-d15} keep sp 8 aligned)
#define RT_A32_SAVE_LR (RT_SAVE_OFS + 4 * 14)
#define RT_A32_SAVE_D (RT_SAVE_OFS + 4 * 16)
//then the apsr , the host fpscr , a stub's return address , a pad word (rt_a32_save_all)
#define RT_A32_SAVE_PSR (RT_A32_SAVE_D + 8 * 32)
#define RT_A32_SAVE_FPSCR (RT_A32_SAVE_PSR + 4)
#define RT_A32_SAVE_RET (RT_A32_SAVE_PSR + 8)
//32 aligned : a modimm (sub sp , sp , #ALLOC)
#define RT_A32_ALLOC ((RT_A32_SAVE_PSR + 16 + 31) & ~31)

//---- life ----
//tcb , table , stubs . false : translated code can't run here (no rwx , not an x86-64 host) , cpu_jit then runs
//everything through irint (reported)
bool rt_init();
void rt_term();
bool rt_ready();
//drops every block (tcb full , reset , a guard blacklisting) , the stubs stay
void rt_flush();
//guest ram [pa , pa+len) may hold new code (icbi , dirty pages) / hid0[icfi] (see smc above)
void rt_inval(u32 pa, u32 len);
void rt_icfi();

//---- running ----
enum : u32
{
	RT_MISS,//no block for (ctx.pc , ctx.mtag) : cpu_jit compiles one (or runs the region on irint)
	RT_TIME,//a block head found the downcount out , ctx.pc = that block , nothing of it ran
	RT_EXIT,//an exit cpu_jit handles , *ek its kind (EK_STOPB , EK_PRECOND)
	RT_DONE//rt_step : the block ran and left normally , *ek its exit kind , ctx.pc the next pc
};
//translated code from ctx.pc until it needs C ; on return the context is canonical , scyc = snext - dc
u32 rt_run(u32* ek);
//one block (the one at ctx.pc) , no chaining (exits return instead of jumping) : lockstep , tests . RT_MISS if
//none , RT_DONE after a normal exit
u32 rt_step(u32* ek);

//---- blocks ----
struct jblock
{
	u32 gpc;
	u16 mtag;
	u8 rfl, rgn;//rgn : a region of several guest blocks (tier 2)
	u8* code;//entry (rx address)
	u32 len;//host bytes (main + cold + records)
	u16 ng;//guest insns
	u16 nexit;
	//rt internal
	u32 pa;//of gpc
	u32 next;//table chain (block index + 1 , 0 : end)
	u32 inl;//in links (rt_glob.lnk index + 1)
	u32 w0;//guest words rt_glob.wd[w0 ..] , ng of them
	u32 s0;//exit sites rt_glob.site[s0 ..] , nexit of them (tcb offsets of the calls)
	u8 dead;//retired (out of the table , code stays till a flush)
	u16 pre;//host bytes before code (the stale record , A32 : the check table) , rt_find_host
	//---- fastmem ----
	u32 fm0, nfm;//fastmem sites rt_glob.fm[fm0 ..] (tcb offset order)
	u32 lo, hi;//its guest words lie in [lo , hi) (pa)
};
jblock* rt_lookup(u32 pc, u32 mtag);
//there is one and its words are ram's
bool rt_ran(u32 pc, u32 mtag);
//the block whose code holds host address p (fault / profiler reverse lookup) , 0 if none
jblock* rt_find_host(const void* p);

//---- emission (x64_emit calls these) ----
#define RT_MAXTAIL 32
struct rt_bld
{
	cbuf cb;//the block's code , in the tcb
	const nfn* f;
	u32 rfl;
	//cold tails the site emitters queue (timeout tails , ..) , rt_end emits them after the body
	u32 ntail;
	struct
	{
		u32 at;//the jcc's rel32 field
		u32 kind, a0, a1, a2;
	} tail[RT_MAXTAIL];
	u32 nexit;
	u8 bad;//a site emitter failed (records full , ..) : rt_end refuses
	u8 rgn;//set after rt_begin : a tier 2 region
	//rt internal : the block's index , rt_glob counts at rt_begin (rt_abort rolls back) , the entry's offset in cb
	u32 blk, rec0, wd0, site0, sm0, pre;
	//---- fastmem ----
	u32 fm0;
};
//room in the tcb for f (flushes when full) , b.cb aimed there . false : not ready / doesn't fit an empty tcb
bool rt_begin(rt_bld& b, const nfn& f, u32 rfl);
//cold tails , records , publish (table , in links , code page marks) . 0 if the code overflowed (b.cb.oflow) or
//a site failed ; the space is reclaimed
jblock* rt_end(rt_bld& b);
void rt_abort(rt_bld& b);

//site emitters (the runtime protocol , x86-64) . rem : jit.h jit_rem_at (calls) / jit_rem_after (exits) . each
//writes at most RT_SITE_MAX bytes into the body (its cold tail goes after it , rt_end)
#define RT_SITE_MAX 40
//h_gblk : cmp dword [r15+dc],0 ; jle <tail> ; sub dword [r15+dc],blen . the tail : flush smap sm (NIR_NOSMAP :
//none , the context is canonical at block heads in P2) , ctx.pc = gpc , RT_TIME
void rt_x64_gblk(rt_bld& b, u32 gpc, u32 blen, u32 sm);
//h_exit (to gpc) , h_exit_npc (to ctx.npc) , h_exit_ind (to the pc in gpr r) , kind EK_*
void rt_x64_exit(rt_bld& b, u32 kind, u32 gpc, u32 rem);
void rt_x64_exit_npc(rt_bld& b, u32 kind, u32 rem);
void rt_x64_exit_ind(rt_bld& b, u32 kind, u32 r, u32 rem);
//x64_evcall / evcallv : args in rdi rsi rdx (a missing / imm one : x64_emit loaded it) , the result in rax masked to
//ty (T_NONE : evcallv) . op the M op (kOps[op].eval , its flags : OF_TIME / OF_MEM* / OF_CALL -> sched_cyc , pc ,
//npc exact before , dc after ; OF_TRAP -> exc_taken : refund rem - 1 , exit at ctx.npc) , aux its aux , gi the insn
void rt_x64_evcall(rt_bld& b, u32 op, u32 aux, u32 ty, u32 gi, u32 rem);
//h_interp : the insn gi (f.g[gi] word , gop) by the interpreter , time and exc_taken as above
void rt_x64_interp(rt_bld& b, u32 gi, u32 rem);
//the same protocol on A32 (docs/dynarec/A32.md A.11.3) , a32_emit calls them ; each writes at most RT_A32_SITE_MAX
//body bytes . registers a site may touch : r0-r3 , r12 , lr , the flags , r10 (dc) . a stub (b.bad = 1) where rt
//hasn't the A32 runtime
#define RT_A32_SITE_MAX 48
//rt_a32_interp : + mtmsr's inline path
#define RT_A32_INTERP_MAX 96
//h_gblk : subs r10 , r10 , #blen ; ble <tail> (the flags) , the tail tests the old dc
void rt_a32_gblk(rt_bld& b, u32 gpc, u32 blen, u32 sm);
//h_gchg : sub r10 , r10 , #blen . dc may go to 0 and below until the next h_gblk
void rt_a32_gchg(rt_bld& b, u32 blen);
//h_exit : [add r10 , r10 , #rem] ; bl s_link ; .word gpc ; .word kind | blk << 8
void rt_a32_exit(rt_bld& b, u32 kind, u32 gpc, u32 rem);
//h_exit_npc : ldr ip , [r11 , #npc] ; str ip , [r11 , #pc] ; [add r10] ; mov r0 , #kind ; b s_disp
void rt_a32_exit_npc(rt_bld& b, u32 kind, u32 rem);
//h_exit_ind : str r , [r11 , #pc] ; [add r10] ; mov r0 , #kind ; b s_disp
void rt_a32_exit_ind(rt_bld& b, u32 kind, u32 r, u32 rem);
//a32_evcall / evcallv : args in r0-r2 (a32_emit loaded them) , the result in r0 masked to ty (T_NONE : evcallv)
void rt_a32_evcall(rt_bld& b, u32 op, u32 aux, u32 ty, u32 gi, u32 rem);
void rt_a32_interp(rt_bld& b, u32 gi, u32 rem);
u32 rt_a32_msr(cbuf& c, u32 w, u32 gpc);
u32 rt_a32_gpb(cbuf& c, s32 code, u32* sl, bool any = false);
//---- fp ----
//an fp cold tail's call (s_evall , rt_c_evall below) : str lr , [sp , #SAVE_LR] ; bl s_evall ; .word rec (12 bytes) .
//op the M op , aux its aux , gi the insn , ha / hr the operands' / results' hregs (HR_NONE none) , fpx an fp commit
#define RT_A32_EVALL_SZ 12
//time : an op that sees time (the gather pipe's) , rem its jit_rem_at : sched_cyc exact before , the block end after
void rt_a32_evall(rt_bld& b, u32 op, u32 aux, u32 gi, const u8* ha, const u8* hr, bool fpx, bool time = false, u32 rem = 0);
//the gather pipe rows' burst tail : str lr , [sp , #SAVE_LR] ; bl s_gpb ; .word rec
void rt_a32_gpburst(rt_bld& b, u32 op, u32 aux, u32 gi, u32 rem);
void rt_c_gpburst(u32 idx);
//---- batched pipe writes ---- (a32_mem) the bytes of a run go to gp_buf past gp_fill , gp_fill moves at its end . what
//needs the pipe's real state in the middle (a slow access at a fastmem site in the run , go = the run's bytes so far) :
//gp_mid_in makes it (the bytes counted , full bursts sent ; after a slow pipe write in a run in the ring (pipe) as many
//bytes as it wrote stay behind , rt_fault.cpp) , gp_mid_out puts what is left aside (gp_mid.pre) and marks
//gp_fill GP_STASH : the run writes on where it was , its end comes to rt_c_gpburst (>= GP_BURST) , which joins them .
//a run whose ea isn't the pipe (gptst's tail , rt_c_gpmiss) : gp_fill GP_MISS , the writes land in the window's
//unmapped part and fault , each a slow store to its ea in order
#define GP_MISS 0x10000000u
#define GP_STASH 0x20000000u
struct gp_midst
{
	u32 fill;//the run's first byte (GP_STASH) , the pipe's real fill (GP_MISS)
	u32 from, npre;//the bytes before from are pre[npre]
	u32 ea;//GP_MISS : the ea tested
	u32 over;//bytes slow pipe writes put in the middle of a run in the ring
	bool ring;
	u8 pre[1024];//< a burst , + over
};
extern gp_midst gp_mid;
struct gc_context;
u32 gp_mid_in(gc_context* c, u32 go, bool pipe);
void gp_mid_out(gc_context* c, u32 st, u32 go, bool pipe);
//gp_fill >= GP_MISS at the end of a run (the bytes added) : back to the real one
void gp_mid_end(gc_context* c);
//str lr , [sp , #SAVE_LR] ; bl s_gpmiss ; .word rec . ea the gpr w/ the ea
void rt_a32_gpmiss(rt_bld& b, u32 op, u32 aux, u32 gi, u32 rem, u32 ea);
void rt_c_gpmiss(const u8* rec, u8* frame);

//---- fastmem (A32 , design sec. 15.1 - 15.3 , docs/dynarec/A32.md A.17) ----
//rt_fm_on : the window is there (gmem_window_size 1 or 2 gb) , the fault handler is installed , NGC_JIT_FORCECHECK isn't
//set : a32_sel lowers ld8 / ld16 / ld16s / ld32 / st8 / st16 / st32 to the fm rows (bic + one access below r11) .
//0 elsewhere (tests may set it : select / emit w/o a runtime)
extern u8 rt_fm_on;
//the access word an fm row emits next is a fastmem site : a fault there runs the evcall record of (op , aux , ty , gi ,
//rem) w/ ea in gpr ea (a store's value in hreg val , a load's result into val : a gpr's number or an fp hreg) , n the access bytes , ld a load . call
//it right before the access word (it records the cb offset)
//fl (FMF_*) : what ea is . d , go : the h* / gpp* rows' (ops_a32_mem.def)
#define FMF_HP 1//ea holds a host pointer (hptr) , the access d bytes past it
#define FMF_GP 2//a batched gather pipe write , d bytes past the tested ea (only a missed run's faults , rt_c_gpmiss)
#define FMF_POS 4//the pipe's position is in a gpr , FMF_POS | its number << 8 , go bytes behind it (gc/aot/aot_pipe.cpp)
void rt_a32_fmsite(rt_bld& b, u32 op, u32 aux, u32 ty, u32 gi, u32 rem, u32 ea, u32 val, u32 n, bool ld, u32 fl = 0, s32 d = 0, u32 go = 0);

//---- stats ----
struct rt_stats
{
	u64 blocks, flushes, links, unlinks, invals, icfi, misses, runs, timeouts;
	u64 tcb_used;
	u8 rwx_fallback;//the .text remap was refused , an mmap is in use
	u8 tcb_mmap;//the tcb is an rwx mmap (the fallback , or NGC_RT_MMAP)
	//retired : entry check saw new words (stale) , icbi / dirty pages w/ new words (inval) ; smc : a store into
	//the running block's later words (the rest of the guest block ran on the interpreter) . calls : rt_c_call (the
	//records that may leave the block : interp , trapping ops)
	u64 stale, retired, smc, calls;
	//icache flushes (A32 : __builtin___clear_cache per block and per patched word ; x64 counts the same points)
	u64 iflush;
	//---- fastmem ----
	//faults at fm sites (the slow access ran , the code went on) , sites that faulted first (hinted , their block
	//retired) , faults in a block retired already (a loop in it before it left) , fm sites emitted
	u64 fm_faults, fm_sites, fm_refaults, fm_emitted;
	//---- fp ----
	//s_evall calls : fp commits that ran the interpreter (fpx) , conversion evals of edge values (evall)
	u64 fpx, evall;
	u64 regions;//tier 2 blocks
};
extern rt_stats rt_st;

//--smc : when a block's guest words are looked at again (a store or a disc load over them) . full : at every entry .
//flush : all of them once , when the guest drops its icache (hid0[icfi]) , entries cost nothing . none : never . icbi and
//dma retire the changed blocks of their range in all three . (every host : the options and the lifters use them)
enum : u32
{
	SMC_NONE,
	SMC_FLUSH,
	SMC_FULL
};
extern u32 jit_smc;
//hid0[icfi] checks what was written back since the last one only (a32 , --fp fast)
bool rt_icfi_lazy();


//---- rt internal (rt_tcb.cpp , rt_blk.cpp , rt_call.cpp , rt_x64.cpp , rt_a32.cpp) ----
#if NGC_JIT_HOST
//a call site (evcall , interp) : the record the code passes (x64 ecx , A32 r3 : an index , the records live outside
//the tcb)
enum : u8
{
	RR_TIME = 1 << 0,//sched_cyc / pc / npc exact before , dc after
	RR_TRAP = 1 << 1,//exc_taken : refund , exit at ctx.npc
	RR_MEMW = 1 << 2,//may store into the running block (smc) , RR_EA : a[0] is the ea (ea_n bytes)
	RR_EA = 1 << 3,
	RR_INTERP = 1 << 4,//cpu_op_table[gop](word)
	//---- fp ----
	RR_EVALL = 1 << 5,//s_evall's : operands / results in the save area (xa , xr)
	RR_FPX = 1 << 6//an fp commit's fallback (hint_bump HINT_FPX , FPX_MAXFAIL of them retire the block)
};
struct rt_rec
{
	ev_fn* ev;
	u64 am[3], rm;//operand masks (the op's types , 0 : missing) , the result's (irint ty_mask)
	u32 aux, gpc, blk, word;
	u16 gop, gi, rem;//rem : jit_rem_at
	u8 fl, ofs, ea_n;
	//---- fp ----
	//an evall record (RR_EVALL) : the M op , its operands' / results' host registers (HR_NONE : none) , read from /
	//written to the save area
	u16 xop;
	u8 xa[3], xr[2];
};
//rt_bld.tail kinds
#define RT_TK_TIME 0
//an in link : the exit call at tcb offset site jumps to the block that owns the list
struct rt_link
{
	u32 site, next;
};
#define RT_NFL 32
struct rt_glob
{
	u8* tcb;
	u32 stub_end, used;
	u8 ready, in_code, flush_pend, step;
	u8 generic;//tests : calls through rt_c_ev / rt_c_evt (rec.ev , a probe may replace it) , not the per op copies
	u32 refs;
	//time : the guest cycle at the end of the charged block is dcref - ctx.dc
	u64 dcref;
	u32 reason, ek, pend;
	//stubs (rt_x64.cpp / rt_a32.cpp)
	u8 *s_enter, *s_toc, *s_link, *s_disp, *s_dispf, *s_cont, *s_time, *s_stale;
	//x64 : veneers to the call records' C side (rt_c_ev , rt_c_evt , rt_c_call) , blocks out of their rel32 reach
	//use them
	u8* v_call[3];
	//blocks , table (a tcb offset chain per ram word) , call records , links , words , exit sites , smaps
	jblock* blk;
	u32 nblk;
	u32* tab;
	rt_rec* rec;
	u32 nrec;
	rt_link* lnk;
	u32 nlnk;
	u64* wd;//pa << 32 | word
	u32 nwd;
	u32* site;
	u32 nsite;
	u64* sm;
	u32 nsm;
	u32 rfl, maxng;
	//regions : their words may be anywhere (rt_inval looks at every one) ; the last timeout was in one
#define RT_MAXRGN 8192
	u32 nrgn;
	u32 rgn[RT_MAXRGN];
	u32 rgnpg[GMEM_PAGES / 32];//pages w/ words of regions
	u8 tm_rgn;
	//the last RT_NFL icache flushes (tcb offsets [lo , hi)) , tests check that every written word lies in one
	u32 fl_lo[RT_NFL], fl_hi[RT_NFL];
	//---- fastmem ----
	//sites (rt_fm) , the handler's hand off to s_fmslow (the site , where to go on) , the stub
	struct rt_fm* fm;
	u32 nfm;
	const struct rt_fm* fm_cur;
	u32 fm_ret;
	u8* s_fmslow;
	//---- fp ----
	u8* s_evall;
	u8* s_gpb;//a gather pipe row w/ a full burst
	u8* s_gpmiss;//a run of them , another ea
#if NGC_AOT_RUN
	u32 aot_lo, aot_hi;//the aot's code (gc/aot/aot_run.cpp) , behind the stubs , a flush leaves it alone
#endif
};
extern rt_glob rt;
//where the blocks begin
static INLINE u32 rt_base()
{
#if NGC_AOT_RUN
	return rt.aot_hi ? rt.aot_hi : rt.stub_end;
#else
	return rt.stub_end;
#endif
}
#if NGC_AOT_RUN
//n bytes for the aot (0 : none any more) , [rt.aot_lo , rt.aot_hi) , 32 aligned . every block goes . false : less than RT_AOT_LEFT would
//be left for them
#define RT_AOT_LEFT (8u << 20)
bool rt_reserve(u32 n);
u32 rt_reserve_max();//the most it takes
#endif

//the dispatch cache (A32 , s_dispf) : direct mapped by pc , what rt_lookup found last . filled by rt_c_disp , a
//retired block's line and a flush clear it ; step (rt_step : no chaining) sits before it , the stub reads both
#define RT_NDC 2048
struct rt_dcache
{
	u32 pad[3], step;
	struct
	{
		u32 pc, mtag, code, blk;//pc 1 : empty
	} e[RT_NDC];
};
extern rt_dcache rt_dc;
void rt_dc_clear();
#define RT_MAXBLK (1u << 17)
#define RT_MAXREC (1u << 20)
#define RT_MAXLNK (1u << 18)
#define RT_MAXWD (1u << 21)
#define RT_MAXSITE (1u << 19)
#define RT_MAXSM (1u << 18)
//---- fastmem ----
//a site : the access word's tcb offset , its record (rt_rec_ev's) , ea a gpr , val an hreg (a gpr , or an fp register) , n | FM_LD
struct rt_fm
{
	u32 at, rec;
	u8 ea, val, kind, fl;
	s16 d;
	u8 go, pos;
};
#define FM_LD 0x10
#define RT_MAXFM (1u << 19)
//the fault path (rt_fault.cpp) : handlers in / out (rt_init / rt_term , A32 w/ the window) , the slow access
bool rt_fm_install();
void rt_fm_remove();
uintptr_t rt_c_fmslow(u8* frame);
//room a compile needs in the tcb (a region's worst case , rt_begin flushes below it)
#define RT_MINROOM (2u << 20)
//c side of the stubs : a host address to go on at , 0 : back to C (rt.reason / rt.ek)
uintptr_t rt_c_link(const u8* rec);
uintptr_t rt_c_disp(u32 kind);
uintptr_t rt_c_cont();
uintptr_t rt_c_time(const u8* rec, u8* frame);
uintptr_t rt_c_stale(const u8* rec);
//the call records' C side (rt_call.cpp) : a host register per operand (x64 rdi rsi rdx , A32 r0-r2) , the record
//index (ecx / r3) ; the result in rax / r0 . rt_c_call's leave flag : x64 rdx (a struct in rax:rdx) , A32 r1 (v | x
//<< 32 in r0:r1)
#if NGC_JIT_X64
typedef u64 rt_word;
struct rt_ret
{
	u64 v, x;
};
static INLINE rt_ret rt_ret_mk(u64 v, u32 x)
{
	rt_ret r = { v, x };
	return r;
}
#else
typedef u32 rt_word;
typedef u64 rt_ret;
static INLINE rt_ret rt_ret_mk(u32 v, u32 x)
{
	return v | (u64)x << 32;
}
#endif
//pure evals (no time , no exits) , timed ones w/o exits (loads , stores) , the rest
rt_word rt_c_ev(rt_word a0, rt_word a1, rt_word a2, u32 rec);
rt_word rt_c_evt(rt_word a0, rt_word a1, rt_word a2, u32 rec);
rt_ret rt_c_call(rt_word a0, rt_word a1, rt_word a2, u32 rec);
//the record of an evcall / interp site (rt_call.cpp , its time / trap / smc rules ; 0 + b.bad if full) , not yet
//counted : the site emitter takes its index (rt.nrec++) when it emits the call
rt_rec* rt_rec_ev(rt_bld& b, u32 op, u32 aux, u32 ty, u32 gi, u32 rem);
rt_rec* rt_rec_interp(rt_bld& b, u32 gi, u32 rem);
//the leanest C side a record allows : 0 rt_c_ev , 1 rt_c_evt , 2 rt_c_call (may leave : the site tests the flag) ,
//and the function (op's per op copy of 0 / 1 where there is one and !rt.generic)
u32 rt_call_kind(const rt_rec& r);
const void* rt_call_fn(u32 op, u32 k);
//the guest block end is now `end` : dc (clamped) , dcref
void rt_set_end(u64 end);
void rt_retire(u32 bi);
void rt_unlink_site(u32 site);
bool rt_words_same(const jblock& b, u32 from, u32 to);
void rt_tables_init();
//the icache over [p , p + n) (A32 : __builtin___clear_cache ; x64 : nothing) , counted and kept in rt.fl_*
void rt_iflush(const u8* p, u32 n);
//tcb bytes up to hi were written (the mmap's trap fill follows them) ; [lo , hi) back to the trap
void rt_tcb_wrote(u32 hi);
void rt_tcb_trap(u32 lo, u32 hi);
//tcb offsets [lo , hi) lie in one of the last RT_NFL flushes
bool rt_iflushed(u32 lo, u32 hi);

//---- host hooks (rt_x64.cpp , rt_a32.cpp) ----
//NGC_JIT_PERFMAP (rt_blk.cpp) : asked for , the stubs' lines
bool rt_perfmap_on();
void rt_perfmap_stubs();
void rt_perfmap_line(const u8* at, u32 bytes, const char* what, u32 pc);
//the stubs at rt.tcb (rt.s_* , rt.stub_end)
void rt_host_stubs();
//rt_begin : the stale record , the entry check of b's words (rt.wd[b.wd0 ..]) , b.pre the entry's offset
void rt_host_entry(rt_bld& b);
//rt_end : the cold tails (b.tail)
void rt_host_tails(rt_bld& b);
//an exit's call site from its record (the return address the stub got)
u32 rt_host_site(const u8* rec);
//the exit at tcb offset site : jump to tgt / call stub_link again ; its target if it is linked , else 0
void rt_host_link(u32 site, const u8* tgt);
void rt_host_unlink(u32 site);
const u8* rt_host_linked(u32 site);
#if NGC_JIT_A32
//A32 stub pieces (rt_a32.cpp) : save_all stores ip , r0-r11 , [lr] , APSR , the host FPSCR , d0-d31 into the save
//area (r0-r3 , ip free after it) ; restore_all the reverse , ip last . lr : the save area's lr slot too (a timeout
//tail stored lr itself , its bl wrote lr) . call_c : movw / movt ip , fn ; blx ip . st_dc / ld_dc : r10 <-> ctx.dc
void rt_a32_save_all(cbuf& c, bool slr);
void rt_a32_restore_all(cbuf& c, bool slr);
void rt_a32_call_c(cbuf& c, const void* fn);
void rt_a32_st_dc(cbuf& c);
void rt_a32_ld_dc(cbuf& c);
#endif
//the saved register loc (hreg) of a timeout's save area (rt_c_time , smaps) . the low 8 bytes : a slot is one lane ,
//a q / xmm reg holding ps1 too needs a lane in the smap entry first (P3 , P2 emits no smaps)
u64 rt_host_saved(const u8* frame, u32 loc);
//A32 : saved register loc <- v (a slow path's result)
void rt_host_put(u8* frame, u32 loc, u64 v);

//---- fp ----
//s_evall (rt_a32.cpp) : a cold tail's `str lr , [sp , #SAVE_LR] ; bl s_evall ; .word rec` , save_all , rt_c_evall ,
//restore_all , on past the record word . the op's eval on the saved registers (rec.xa , results into rec.xr) , ctx.pc
//and npc its insn's : an fp commit (RR_FPX) runs the interpreter on its st's FAIL , a conversion eval its edge values .
//never leaves the block (MT_FP and MT_FPX0 hold where they are compiled : no fp unavailable , no enabled exception)
void rt_c_evall(const u8* rec, u8* frame);
//the record (0 + b.bad if full) , ha / hr : the operands' / results' hregs (HR_NONE none) , fpx : an fp commit
rt_rec* rt_rec_evall(rt_bld& b, u32 op, u32 aux, u32 gi, const u8* ha, const u8* hr, bool fpx);
#endif
