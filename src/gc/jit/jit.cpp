//the jit's compile driver (jit.h) , core
#include "jit.h"
#include "jit_prof.h"
#include "passes.h"
#include "region.h"
#include "ra.h"
#include "pins.h"
#include "x64.h"
#include "a32.h"
#include "rt.h"
#include "platform/plat.h"

static_assert(RT_NSPILL == kX64.nspill && RT_NSPILL == kA32.nspill, "the frame has the spill slots ra hands out");

jit_stats jit_st;

static const jit_pass* const pipe_x64[] = { &P_gdead, &P_lift, &P_ctrack, &P_dce, &P_ossa, &P_x64_legal, &P_x64_sel, &P_ra, &P_x64_peep };
const jit_profile kJitX64Prof = { "jit", GISA_BLK_CAP, 1, false, false, false, false, 0, pipe_x64, (u8)(sizeof(pipe_x64) / sizeof(pipe_x64[0])) };
//(logged as cpu_jit's exit lines , the text the logs and ctests always had)
static void x64_stats_print()
{
	ngc_log_f("jit_cpu_term", "jit : x64 %llu M nodes , %llu evcalls , %llu fused compares , %llu lea pairs", (unsigned long long)x64_st.sel_nodes, (unsigned long long)x64_st.evcalls, (unsigned long long)x64_st.fused, (unsigned long long)x64_st.peep);
}
const jit_target kJitX64 = { "x64", &kX64, &kJitX64Prof, x64_emit, x64_stats_print };

//P4 : the same light regions on A32 (docs/dynarec/A32.md)
static const jit_pass* const pipe_a32[] = { &P_gdead, &P_lift, &P_ctrack, &P_cse, &P_dce, &P_ossa, &P_a32_legal, &P_a32_sel, &P_a32_mem, &P_ra, &P_a32_peep };
const jit_profile kJitA32Prof = { "jit_a32", GISA_BLK_CAP, 1, false, false, false, false, 2, pipe_a32, (u8)(sizeof(pipe_a32) / sizeof(pipe_a32[0])) };
static void a32_stats_print()
{
	ngc_log_f("jit_cpu_term", "jit : a32 %llu M nodes , %llu evcalls , %llu fused compares , %llu shift pairs , %llu blocks , %llu body insns , %llu pool words", (unsigned long long)a32_st.sel_nodes, (unsigned long long)a32_st.evcalls, (unsigned long long)a32_st.fused, (unsigned long long)a32_st.peep, (unsigned long long)a32_st.blocks, (unsigned long long)a32_st.insns, (unsigned long long)a32_st.pool);
	ngc_log_f("jit_cpu_term", "jit : cse %llu ops , %llu loads , %llu alias guards , %llu blocks joined", (unsigned long long)cse_st.pure, (unsigned long long)cse_st.mem, (unsigned long long)cse_st.guards, (unsigned long long)pass_st.joins);
	ngc_log_f("jit_cpu_term", "jit : %u of %u block heads in regions w/o a cycle check", pass_st.unchecked, pass_st.heads);
	ngc_log_f("jit_cpu_term", "jit : dse %llu register stores , %llu flag stores , %llu compares not stored (%llu event heads , %llu stored later , %llu made again)", (unsigned long long)dse_st.regs, (unsigned long long)dse_st.flags, (unsigned long long)dse_st.cmp, (unsigned long long)dse_st.lazy, (unsigned long long)dse_st.made, (unsigned long long)dse_st.again);
	ngc_log_f("jit_cpu_term", "jit : a32_mem %llu pipe writes in %llu runs , %llu accesses off %llu pointers , %llu alignment checks dropped , %llu singles copied in gprs", (unsigned long long)a32_mst.gpw, (unsigned long long)a32_mst.runs, (unsigned long long)a32_mst.hacc, (unsigned long long)a32_mst.hptr, (unsigned long long)a32_mst.al4, (unsigned long long)a32_mst.copies);
}
const jit_target kJitA32 = { "a32", &kA32, &kJitA32Prof, a32_emit, a32_stats_print };
//tier 2 : regions (irint_full's shape) w/ registers across the blocks (pins.h)
static const jit_pass* const pipe_a32r[] = { &P_gdead, &P_lift, &P_ctrack, &P_join, &P_gchk, &P_cse, &P_dse, &P_dce, &P_ossa, &P_a32_legal, &P_a32_sel, &P_a32_mem, &P_pins, &P_ra, &P_a32_peep };
const jit_profile kJitA32RgnProf = { "jit_a32_rgn", 255, 24, true, true, false, false, 2, pipe_a32r, (u8)(sizeof(pipe_a32r) / sizeof(pipe_a32r[0])), true, true };
const jit_target kJitA32Rgn = { "a32", &kA32, &kJitA32RgnProf, a32_emit, a32_stats_print };

const jit_target& jit_host()
{
#if NGC_JIT_A32
	return kJitA32;
#else
	return kJitX64;
#endif
}

const jit_target* jit_host_rgn()
{
#if NGC_JIT_A32
	return &kJitA32Rgn;
#else
	return 0;
#endif
}

static nir_arena* ar;
static nfn F;

bool jit_init()
{
	if (!ar)
		ar = nir_arena_new();
	jp_init();
	return ar != 0;
}

void jit_term()
{
	jp_term();
	nir_arena_free(ar);
	ar = 0;
}

bool jit_lower(const jit_target& t, u32 pc, u32 rfl, nfn** out, char* err, u32 errcap)
{
	jit_init();
	u64 t0 = plat_time_us();
	F.ar = ar;
	rgn_form(F, pc, *t.prof, rfl);
	F.hd = t.hd;
	*out = &F;
	jit_st.compiles++;
	bool ok = !F.oflow;
	if (!ok)
		snprintf(err, errcap, "region former: arena overflow");
	else
		ok = pm_run(F, *t.prof, err, errcap);
	jit_st.us_lower += plat_time_us() - t0;
	if (!ok)
		jit_st.fails++;
	return ok;
}

jblock* jit_compile(const jit_target& t, u32 pc, u32 rfl, char* err, u32 errcap)
{
	nfn* f;
	if (!jit_lower(t, pc, rfl, &f, err, errcap))
		return 0;
	u64 t0 = plat_time_us();
	static rt_bld b;
	jblock* jb = 0;
	if (!rt_ready())
		snprintf(err, errcap, "rt: not ready");
	else if (!rt_begin(b, *f, rfl & ~(u32)RF_RAN))
		snprintf(err, errcap, "rt: no room in the tcb");
	else if (b.rgn = t.prof->max_blocks > 1, !t.emit(*f, b))
	{
		snprintf(err, errcap, "emit: %s", f->fail ? nir_fail_msg(*f) : "failed");
		rt_abort(b);
	}
	else if (!(jb = rt_end(b)))
		snprintf(err, errcap, "rt: the block didn't fit or a site failed");
	jit_st.us_emit += plat_time_us() - t0;
	if (!jb)
	{
		jit_st.fails++;
		return 0;
	}
	if (jp_on)
		jp_end(*f, *jb);
	jit_st.emitted++;
	jit_st.ginsns += f->ng;
	jit_st.hbytes += jb->len;
	return jb;
}

//---- time ----
u32 jit_blen(const nfn& f, u32 gi)
{
	if (gi >= f.ng)
		return 0;
	u32 g0 = gi - f.g[gi].ofs;
	u32 n = 1;
	while (g0 + n < f.ng && f.g[g0 + n].ofs == f.g[g0].ofs + n)
		n++;
	return n;
}

u32 jit_rem_at(const nfn& f, u32 id)
{
	u32 gi = f.gidx[id];
	if (gi == NIR_NOGI)
		return 0;
	return jit_blen(f, gi) - f.g[gi].ofs;
}

u32 jit_rem_after(const nfn& f, u32 id)
{
	u32 r = jit_rem_at(f, id);
	return r ? r - 1 : 0;
}
