#pragma once
//pass manager , profiles as data (design sec. 2.1) . a profile is a constexpr array of passes ; the manager checks each
//pass's needs against the region's properties , then validates (NGC_JIT_VALIDATE=1) and dumps (NGC_JIT_DUMP) between
//any two passes
#include "nir.h"

struct jit_profile;
struct jit_pass
{
	const char* name;
	void (*run)(nfn& f, const jit_profile& p);
	u32 needs, gives, kills;//P_*
};
struct jit_profile
{
	const char* name;
	u8 max_insns, max_blocks;//region caps (rgn_form)
	bool loops;//back edges stay in the region
	bool merges;//blocks w/ several preds
	bool interp_only;//lift every insn through interp (the fallback baseline)
	bool slotmode;//slot mode lift (PS3 V_LOWER shape) , no ssa values across insns
	u8 acc;//fp accuracy level (design 10.5) : 0 fp / ps through interp , 2 level B (lift_fp , landing 1 : "B exact")
	const jit_pass* const* pipe;
	u8 npipe;
	bool calls;//follow bl to small leaf functions , their blr back
	bool pins;//registers across blocks (pins.h) : the lifter makes a preheader for their loads
};

//--fp fast|exact : fast (the default on 32 bit arm) : the fp code is the host's plain ops (ff_* , ops_fp.def) , results
//may be a bit off , fpscr's result bits (fprf fi fr xx) stay as they were , no denormal marks . exact : the
//interpreter's results to the bit (acc 2) . set before the core starts
extern bool jit_fp_fast;

//debug switches , from the environment (jit_debug_env) or set by tests
//NGC_JIT_VALIDATE=1 : validate after every pass ; NGC_JIT_DUMP=form,lift,.. or all : print the region after those
struct jit_dbg
{
	bool validate;
	char dump[256];
};
extern jit_dbg jit_debug;
void jit_debug_env();
bool jit_dump_on(const char* pass);

//runs p's pipeline over f (rgn_form'd) , false (+err) if a pass's needs aren't met , a pass gave up (nir_fail) ,
//validation fails (w/ P_RA the ra validator too) or the arena overflowed
bool pm_run(nfn& f, const jit_profile& p, char* err, u32 errcap);

//---- passes ----
//core : lift.cpp
extern const jit_pass P_lift;
//module ssa/passes (passes.cpp) : G dead flag elimination , M const tracking , M dce
extern const jit_pass P_gdead;
extern const jit_pass P_ctrack;
extern const jit_pass P_dce;

//---- profiles ----
//irint_interp : every insn through interp (the baseline , and the fallback when a compile fails)
//irint_noopt : lifters , no passes
//irint : light (one guest block , design tier 1 shape) w/ the cheap passes , the --cpu irint default
//irint_full : up to 16 guest blocks , loops , 255 insns (full shape , phis from the ssa module)
extern const jit_profile kIrintInterp;
extern const jit_profile kIrintNoOpt;
extern const jit_profile kIrint;
extern const jit_profile kIrintFull;
//0 if no such name
const jit_profile* jit_profile_find(const char* name);
