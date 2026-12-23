#pragma once
//the jit (design sec. 2 , 10 , 12-14 , 17) , core : the host gate , targets , the compile driver , time helpers for
//the emitters , the disassembly hook . the pipeline :
//
//  rgn_form -> gdead -> lift (+ braun ssa) -> ctrack -> dce -> ossa      (P1 , src/gc/jit/README.md)
//           -> x64_legal -> x64_sel  (M -> H , x64.h)  -> ra (ra.h) -> x64_peep -> x64_emit (rt_bld , rt.h) -> TCB
//           -> a32_legal -> a32_sel  (M -> H , a32.h)  -> ra (kA32)  -> a32_peep -> a32_emit                  (A32)
//
//every stage but emit is a pass of the target's profile (pass.h) , so NGC_JIT_VALIDATE / NGC_JIT_DUMP work across
//all of them . a pass that can't handle a region calls nir_fail ; the region then runs through irint (cpu_jit.h)
//modules : ra (ra.h , ra_*.cpp) , x64 (x64.h , x64_enc.h , x64_*.cpp , ops_x64.def) , a32 (a32.h , a32_enc.h ,
//a32_*.cpp , ops_a32.def) , rt (rt.h , rt_*.cpp)
#include "pass.h"
#include "hreg.h"

//translated code runs on x86-64 hosts (P2) and armv7 A32 hosts (P4 , docs/dynarec/A32.md : the MiSTer's cortex-a9 ,
//arm state , vfp + neon , hard float , little endian , linux) . the code generator builds and its tests run
//everywhere : ra , select , the encoders , the validators are host independent ; only rt executes code (and is a
//stub elsewhere)
#if defined(__x86_64__) && !defined(_WIN32)
#define NGC_JIT_X64 1
#else
#define NGC_JIT_X64 0
#endif
#if defined(__arm__) && !defined(__aarch64__) && defined(__ARM_ARCH) && __ARM_ARCH >= 7 && defined(__ARM_PCS_VFP) && defined(__ARM_NEON) && defined(__ARMEL__) && defined(__linux__)
#define NGC_JIT_A32 1
#else
#define NGC_JIT_A32 0
#endif
//the A32 runtime runs blocks (rt flips it when rt_a32.cpp is complete , and NGC_JIT_A32_RT in CMakeLists.txt)
#define NGC_JIT_A32_RT 1
#define NGC_JIT_HOST (NGC_JIT_X64 || (NGC_JIT_A32 && NGC_JIT_A32_RT))

struct rt_bld;
struct jblock;
struct jit_target
{
	const char* name;
	const hdesc* hd;
	const jit_profile* prof;//front , mid , out of ssa , legalize , select , ra , peephole (the passes)
	//layout + emit f (P_HIR | P_RA) into the runtime's buffer (rt_begin'd) , false + nir_fail if it can't
	bool (*emit)(nfn& f, rt_bld& b);
	//prints the back end's counters (--cpu jit exit , after ra's line)
	void (*stats)();
};
extern const jit_target kJitX64, kJitA32;
//jit : light regions (one guest block , like irint) , the P2 pipeline ; jit_a32 : the same on A32 (P4)
extern const jit_profile kJitX64Prof, kJitA32Prof;

//---- compile ----
struct jit_stats
{
	u64 compiles, fails, emitted;//regions tried , failed (cpu_jit counts why) , in the tcb
	u64 ginsns, hbytes;//guest insns , host bytes of the emitted ones
	u64 us_lower, us_emit;//time in the pipeline / emit
};
extern jit_stats jit_st;
//the arena (one per core) , once
bool jit_init();
void jit_term();
//forms the region at pc w/ t's profile and runs the pipeline up to emit . *out (the core's arena) stays valid until
//the next compile . false + err if a pass failed (nir_fail) , validation failed or the arena overflowed
bool jit_lower(const jit_target& t, u32 pc, u32 rfl, nfn** out, char* err, u32 errcap);
//jit_lower + emit into the runtime , the published block , or 0 + err
jblock* jit_compile(const jit_target& t, u32 pc, u32 rfl, char* err, u32 errcap);
//the target cpu_jit uses : kJitA32 on A32 hosts , else kJitX64 (also where no translated code runs : the code
//generator's tests lower w/ it)
const jit_target& jit_host();
//tier 2 : regions of several guest blocks w/ loops , for the pcs the timeouts find hot (cpu_jit.cpp) . 0 : the host has
//none (x64)
extern const jit_target kJitA32Rgn;
extern const jit_profile kJitA32RgnProf;
const jit_target* jit_host_rgn();
//--jit-regions on|off
extern bool jit_regions;
//--jit-alias-guard on|off (cse.cpp)
extern bool jit_alias_guard;
//--cycle-checks reduced|full (P_gchk)
extern bool jit_cycle_full;
//--jit-irq-regs keep|drop (dse.cpp)
extern bool jit_irq_regs;

//---- time (sec. 17) , for the emitters (irint does the same , irint.cpp) ----
//every guest block is charged at its head (h_gblk) ; a node of insn k (ofs in its block) sees :
//  rem_at    = len - k     charged , not run when the insn starts (its own included) : a call's record ,
//                          sched_cyc = sched_next - dc - rem_at
//  rem_after = len - k - 1 charged , not run once it is done : the refund of an exit / branch / exception after it
//nodes w/o an insn (NIR_NOGI) : 0 . len is jit_blen of the insn's guest block
u32 jit_blen(const nfn& f, u32 gi);
u32 jit_rem_at(const nfn& f, u32 id);
u32 jit_rem_after(const nfn& f, u32 id);

//---- disassembly (lockstep reports , NGC_JIT_DUMP=host) ----
//[p , p+len) at address addr as text into buf (objdump on x86-64 , llvm-mc --disassemble on A32 hosts , NGC_JIT_DIS
//a command for the bytes' file there ; else a hex dump) , buf
const char* jit_dis(const u8* p, u32 len, u64 addr, char* buf, u32 cap);
//an llvm-mc to run (NGC_LLVM_MC , llvm-mc , llvm-mc-21 .. llvm-mc-14 , the first that runs) , 0 if none (or no
//popen on this host) . looked up once
const char* jit_llvm_mc();
