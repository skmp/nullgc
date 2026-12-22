//--cpu jit (see cpu_jit.h) , core
#include "cpu_jit.h"
#include "cpu_irint.h"
#include "lockstep.h"
#include "irint.h"
#include "passes.h"
#include "region.h"
#include "idle.h"
#include "jit_hint.h"
#include "jit.h"
#include "rt.h"
#include "ra.h"
#include "gc/gc_context.h"
#include "gc/sched.h"
#include "gc/mem/gmem.h"

#define I_B_SELF 0x48000000

//the interpreter's core , shared (init , reset , run flag , test hooks)
extern std::atomic<bool> b_cpu_run;
extern bool int_stop_on_self_branch;
extern bool int_exact_events;
extern u64 int_max_cycles;
bool int_cpu_init();
void int_cpu_term();
void int_cpu_reset(u32 reset_vector);
void int_cpu_thread_init();
void int_cpu_thread_term();
bool check_interrupts();

cpu_jit_stats cpu_jit_st;
bool jit_lockstep;
static bool native;//rt_init worked
static bool verbose;

//---- regions w/o a translation ----
//(pc , mtag) the back end failed on : they go straight to irint until a flush
#define NJ_SIZE 65536
static u64 nj[NJ_SIZE];
static u64 nj_key(u32 pc, u32 mtag)
{
	return (1ull << 63) | ((u64)mtag << 32) | pc;
}
static u32 nj_h(u64 k)
{
	return (u32)((k * 0x9E3779B97F4A7C15ull) >> 48) & (NJ_SIZE - 1);
}
static bool nj_has(u64 k)
{
	for (u32 i = nj_h(k), n = 0; n < NJ_SIZE; i = (i + 1) & (NJ_SIZE - 1), n++)
	{
		if (nj[i] == k)
			return true;
		if (!nj[i])
			return false;
	}
	return false;
}
static void nj_clear()
{
	memset(nj, 0, sizeof(nj));
	cpu_jit_st.nojit = 0;
}
static void nj_add(u64 k)
{
	//past 3/4 full : start over (they get one more compile try each)
	if (cpu_jit_st.nojit >= NJ_SIZE * 3 / 4)
		nj_clear();
	u32 i = nj_h(k);
	while (nj[i])
		i = (i + 1) & (NJ_SIZE - 1);
	nj[i] = k;
	cpu_jit_st.nojit++;
}

//---- fail reasons (by text , the messages name ops not pcs) ----
#define FR_MAX 32
static struct
{
	char msg[96];
	u64 n;
} fr[FR_MAX];
static u32 nfr;
static void fr_add(const char* m)
{
	for (u32 i = 0; i < nfr; i++)
		if (strncmp(fr[i].msg, m, sizeof(fr[i].msg) - 1) == 0)
		{
			fr[i].n++;
			return;
		}
	if (verbose)
		printf("jit: %s\n", m);
	if (nfr < FR_MAX)
	{
		u32 n = strlen(m);
		n = n < sizeof(fr[nfr].msg) - 1 ? n : (u32)sizeof(fr[nfr].msg) - 1;
		memcpy(fr[nfr].msg, m, n);
		fr[nfr].msg[n] = 0;
		fr[nfr++].n = 1;
	}
}
u32 cpu_jit_fails(u32 i, u64* n, const char** msg)
{
	if (i < nfr)
	{
		*n = fr[i].n;
		*msg = fr[i].msg;
	}
	return nfr;
}

//---- dispatch ----
static void jit_flush_all_blocks()
{
	if (native)
		rt_flush();
	nj_clear();
}

//an exit rt hands to C
static u32 exit_c(u32 ek)
{
	gc_context* c = gc_ctx();
	if (ek == EK_PRECOND)
	{
		//as irint : the guest block by the interpreter , a few failures drop the speculation (recompile)
		cpu_jit_st.guards++;
		if (ctrack_guard_failed(c->pc))
		{
			jit_flush_all_blocks();
			irint_cache_drop();
		}
		//the guards are before the head's time test : entered by a link w/ an event due nothing of the block ran ,
		//the next dispatch runs it after the event (the same boundary as the interpreter)
		if (c->scyc >= c->snext)
			return EK_FIXED;
		return irint_interp_blk();
	}
	return ek;
}

static bool native_ok(u32 rfl)
{
	//no exact events in translated code (sec. 17)
	return native && !(rfl & RF_EXACT);
}

static bool try_compile(u32 rfl)
{
	gc_context* c = gc_ctx();
	u64 k = nj_key(c->pc, c->mtag);
	if (nj_has(k))
		return false;
	char err[192];
	if (jit_compile(jit_host(), c->pc, rfl, err, sizeof(err)))
		return true;
	fr_add(err);
	nj_add(k);
	return false;
}

u32 cpu_jit_region(u32 rfl)
{
	gc_context* c = gc_ctx();
	//w/o the runtime the pipeline still runs once per region (its fail reasons show what is missing) . the runtime
	//may be up w/o this core (the unit tests)
	bool nat = native || rt_ready();
	bool have = !(rfl & RF_EXACT) && ((nat && rt_lookup(c->pc, c->mtag)) || try_compile(rfl));
	if (have && nat)
	{
		u32 ek = EK_FIXED;
		cpu_jit_st.dispatches++;
		u32 why = rt_step(&ek);
		if (why == RT_DONE)
		{
			cpu_jit_st.native++;
			return ek;
		}
		if (why == RT_TIME)
			return EK_EVENT;
		if (why == RT_EXIT)
		{
			cpu_jit_st.native++;
			return exit_c(ek);
		}
		//RT_MISS w/ a block there : rt dropped it on the way , irint runs it
	}
	cpu_jit_st.fallback++;
	return irint_region(rfl);
}

//---- cpu_if ----
static bool jit_cpu_init()
{
	if (!NGC_JIT_HOST)
	{
		printf("--cpu jit: translated code runs on x86-64 and armv7 (A32) hosts only\n");
		return false;
	}
	if (!int_cpu_init())
		return false;
	if (!irint_cache_init() || !jit_init())
		return false;
	const char* v = getenv("NGC_JIT_VERBOSE");
	verbose = v && *v && *v != '0';
	native = rt_init();
	if (!native)
		ngc_log("jit: the runtime isn't ready , every region runs on irint");
	if (jit_lockstep)
	{
		//lockstep compares one guest block at a time : light regions on irint too
		irint_set_profile(&kIrint);
		ngc_log("jit: lockstep against the interpreter");
	}
	nj_clear();
	hint_clear();
	nfr = 0;
	ngc_log("jit init (%s)", jit_host().name);
	return true;
}

static void jit_cpu_term()
{
	idle_log();
	ngc_log("jit : %llu compiles , %llu failed , %llu emitted , %llu native runs , %llu irint runs , %llu guard fails", (unsigned long long)jit_st.compiles, (unsigned long long)jit_st.fails, (unsigned long long)jit_st.emitted, (unsigned long long)cpu_jit_st.native, (unsigned long long)cpu_jit_st.fallback, (unsigned long long)cpu_jit_st.guards);
	if (jit_st.compiles)
		ngc_log("jit : %llu guest insns , %llu host bytes , lower %llu us , emit %llu us", (unsigned long long)jit_st.ginsns, (unsigned long long)jit_st.hbytes, (unsigned long long)jit_st.us_lower, (unsigned long long)jit_st.us_emit);
	if (ra_st.regions)
	{
		ngc_log("jit : ra %llu nodes , %llu spills , %llu fills , %llu remats , %llu home refills , %llu copies , %llu dropped , max live %u gpr %u xmm", (unsigned long long)ra_st.nodes, (unsigned long long)ra_st.spills, (unsigned long long)ra_st.fills, (unsigned long long)ra_st.remats, (unsigned long long)ra_st.homes, (unsigned long long)ra_st.copies, (unsigned long long)ra_st.drops, ra_st.maxpress[0], ra_st.maxpress[1]);
		jit_host().stats();
	}
	for (u32 i = 0; i < nfr; i++)
		ngc_log("jit : %llu x %s", (unsigned long long)fr[i].n, fr[i].msg);
	if (jit_lockstep)
		ngc_log("jit-lockstep : %llu blocks , %llu checked , %llu skipped , %llu diverged", (unsigned long long)ls_st.blocks, (unsigned long long)ls_st.checked, (unsigned long long)ls_st.skipped, (unsigned long long)ls_st.diverged);
	if (native)
		rt_term();
	native = false;
	jit_term();
	irint_cache_term();
	int_cpu_term();
}

static void jit_cpu_reset(u32 reset_vector)
{
	int_cpu_reset(reset_vector);
	hint_clear();
	jit_flush_all_blocks();
	hint_clear();
	irint_cache_drop();
}

static void jit_inval(u32 pa, u32 len)
{
	if (native)
		rt_inval(pa, len);
}

static void jit_icfi()
{
	if (native)
		rt_icfi();
}

static void jit_thread_run()
{
	ngc_log("cpu thread run (jit%s)", jit_lockstep ? " , lockstep" : "");
	gc_context* c = gc_ctx();
	bool miss = false;
	do
	{
		while (c->scyc < c->snext)
		{
			if (gmem_dirty_pending())
				gmem_dirty_drain(jit_inval);
			//b . : the idle loop , or the end of a hw-test (as the interpreter)
			u32 w = g_fetch32(c->pc);
			if (w == I_B_SELF)
			{
				if (int_stop_on_self_branch)
				{
					b_cpu_run = false;
					sched_break();
					break;
				}
				//nothing runs until the next event : skip to it (the same as one cycle at a time)
				c->npc = c->pc;
				c->scyc = c->snext;
				miss = false;
				continue;
			}
			u32 rfl = (int_stop_on_self_branch ? (u32)RF_STOPB : 0u) | (int_exact_events ? (u32)RF_EXACT : 0u);
			if (!jit_lockstep)
				rfl = idle_rfl(rfl);
			u32 ek;
			if (jit_lockstep)
			{
				ek = ls_block(rfl);
				if (ls_failed())
				{
					b_cpu_run = false;
					sched_break();
					break;
				}
			}
			else if (native_ok(rfl) && !miss)
			{
				//translated code until it needs C . a miss comes back here first (time , 'b .') , then compiles
				cpu_jit_st.dispatches++;
				u32 why = rt_run(&ek);
				miss = why == RT_MISS;
				if (why == RT_EXIT)
					ek = exit_c(ek);
				else
					ek = EK_FIXED;
			}
			else
			{
				miss = false;
				ek = cpu_jit_region(rfl);
			}
			if (ek == EK_IDLE)
				idle_exit(c);
			if (ek == EK_STOPB)
			{
				b_cpu_run = false;
				sched_break();
				break;
			}
		}
		std::atomic_signal_fence(std::memory_order_seq_cst);

		sched_run_due();
		check_interrupts();

		if (int_max_cycles && sched_now() >= int_max_cycles)
			b_cpu_run = false;
	}
	while (b_cpu_run);
}

cpu_if cpu_jit = {
	int_cpu_thread_init,
	int_cpu_thread_term,
	jit_thread_run,
	jit_cpu_init,
	jit_cpu_term,
	jit_cpu_reset,
	&b_cpu_run,
	jit_inval,
	jit_icfi
};
