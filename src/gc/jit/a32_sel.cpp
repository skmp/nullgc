//A32 legalize , select (a32.h) . owner : sel module . enc's stub : legalize and the peephole change nothing , select
//fails every region (it runs on irint) until sel lands
#include "a32.h"

a32_stats a32_st;

//---- legalize ----
static void legal_run(nfn& f, const jit_profile& p)
{
}
const jit_pass P_a32_legal = { "a32_legal", legal_run, P_MIR, 0, 0 };

//---- select ----
static void sel_run(nfn& f, const jit_profile& p)
{
	nir_fail(f, "not yet");
}
const jit_pass P_a32_sel = { "a32_sel", sel_run, P_MIR, P_HIR, P_MIR | P_USES | P_CFG };

//---- peephole ----
static void peep_run(nfn& f, const jit_profile& p)
{
}
const jit_pass P_a32_peep = { "a32_peep", peep_run, P_HIR | P_RA, 0, 0 };
