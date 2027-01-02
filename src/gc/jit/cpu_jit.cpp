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
#include "pins.h"
#include "platform/plat.h"
#include "gc/gc_context.h"
#include "gc/sched.h"
#include "gc/gekko/gekko_int.h"
#include "gc/mem/gmem.h"
#include "gc/gx/gx.h"
#if NGC_AOT_RUN
#include "gc/aot/aot_run.h"
#endif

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

static u64 int_cyc;//by the interpreter
//an exit rt hands to C
static u32 exit_c(u32 ek)
{
	gc_context* c = gc_ctx();
	if (ek == EK_PRECOND)
	{
		//as irint : the guest block by the interpreter , a few failures drop the speculation (recompile)
		cpu_jit_st.guards++;
#if NGC_JIT_HOST
		if (jit_alias_guard && cse_guard_failed(c->pc))
		{
			jblock* b = rt_lookup(c->pc, c->mtag);
			if (b && b->rgn)
				rt_retire((u32)(b - rt.blk));
		}
#endif
		if (ctrack_guard_failed(c->pc))
		{
			jit_flush_all_blocks();
			irint_cache_drop();
		}
		//the guards are before the head's time test : entered by a link w/ an event due nothing of the block ran ,
		//the next dispatch runs it after the event (the same boundary as the interpreter)
		if (c->scyc >= c->snext)
			return EK_FIXED;
		const u64 y = c->scyc;
		const u32 r = irint_interp_blk();
		int_cyc += c->scyc - y;
		return r;
	}
	return ek;
}

static bool native_ok(u32 rfl)
{
	//no exact events in translated code (sec. 17)
	return native && !(rfl & RF_EXACT);
}

//---- tier 2 (regions) ----
//tier 1 is one guest block , compiled on the first miss . no counters in translated code : a timeout names a block
//head (they come tens of thousands a second , at places that have nothing to do w/ the code) , TR_HOT of them outside
//a region at one pc and it becomes a region's entry , which replaces its tier 1 block . a region that is dropped (smc ,
//a fastmem hint , a flush) is compiled as one again on its miss , TR_MAXC times
bool jit_regions = NGC_JIT_A32;
#define TR_N 8192
#define TR_HOT 3
#define TR_MAXC 24
//their compiles may take 1 / TR_SHARE of the time , TR_BURST us ahead
#define TR_SHARE 16
#define TR_BURST 100000
enum : u8
{
	TR_COUNT,
	TR_RGN,
	TR_FAIL
};
static struct
{
	u64 k;
	u8 n, st, nc;
} tr[TR_N];
static u32 ntr;
static u64 tr_us, tr_t0;
static struct
{
	u64 samples, promoted, failed, again, late;
} tr_st;
static void tr_clear()
{
	memset(tr, 0, sizeof(tr));
	ntr = 0;
	tr_us = 0;
	tr_t0 = plat_time_us();
}
//the entry of k , made when add (0 : none)
static u32 tr_find(u64 k, bool add)
{
	u32 i = (u32)((k * 0x9E3779B97F4A7C15ull) >> 40) & (TR_N - 1);
	for (; tr[i].k; i = (i + 1) & (TR_N - 1))
		if (tr[i].k == k)
			return i;
	if (!add)
		return TR_N;
	if (ntr >= TR_N / 2)
	{
		//half full : the counting ones go
		static u64 kk[TR_N / 2];
		static u8 kn[TR_N / 2][2];
		u32 n = 0;
		for (u32 j = 0; j < TR_N; j++)
			if (tr[j].k && tr[j].st != TR_COUNT && n < TR_N / 4)
			{
				kk[n] = tr[j].k;
				kn[n][0] = tr[j].st;
				kn[n++][1] = tr[j].nc;
			}
		memset(tr, 0, sizeof(tr));
		ntr = 0;
		for (u32 j = 0; j < n; j++)
		{
			u32 x = tr_find(kk[j], true);
			tr[x].st = kn[j][0];
			tr[x].nc = kn[j][1];
		}
		return tr_find(k, true);
	}
	tr[i].k = k;
	tr[i].n = tr[i].st = tr[i].nc = 0;
	ntr++;
	return i;
}
//ctx.pc's region into the tcb
static bool tr_compile(u32 i, u32 rfl)
{
	gc_context* c = gc_ctx();
	char err[192];
	u64 t = plat_time_us();
	bool ok = tr[i].nc < TR_MAXC && jit_compile(*jit_host_rgn(), c->pc, rfl | RF_RAN, err, sizeof(err)) != 0;
	tr_us += plat_time_us() - t;
	if (ok)
	{
		tr[i].st = TR_RGN;
		tr[i].nc++;
		return true;
	}
	if (tr[i].nc < TR_MAXC)
		fr_add(err);
	tr_st.failed++;
	tr[i].st = TR_FAIL;
	return false;
}
static bool tr_on(u32 rfl)
{
	return jit_regions && jit_host_rgn() && !jit_lockstep && !(rfl & (RF_STOPB | RF_EXACT));
}
//a timeout at ctx.pc
static void tr_sample(u32 rfl)
{
#if NGC_JIT_HOST
	if (rt.tm_rgn)
		return;
#endif
	if (!tr_on(rfl))
		return;
	gc_context* c = gc_ctx();
	tr_st.samples++;
	u32 i = tr_find(nj_key(c->pc, c->mtag), true);
	if (tr[i].st != TR_COUNT)
		return;
	if (++tr[i].n < TR_HOT)
		return;
	//(NGC_JIT_RGNMAX=n : the first n only , to find a bad one)
	static const char* mx = getenv("NGC_JIT_RGNMAX");
	if (mx && tr_st.promoted >= strtoull(mx, 0, 0))
		return;
	tr[i].n = TR_HOT;
	//an idle loop is a region of its own already
	if (rgn_idle_len(c->pc))
	{
		tr[i].st = TR_FAIL;
		return;
	}
	if (!mx && tr_us * TR_SHARE > plat_time_us() - tr_t0 + TR_BURST * TR_SHARE)
	{
		tr_st.late++;
		return;
	}
	if (tr_compile(i, rfl))
	{
		tr_st.promoted++;
		if (mx)
			ngc_log("jit : region %llu at %08X", (unsigned long long)tr_st.promoted, c->pc);
	}
}

static bool try_compile(u32 rfl)
{
	gc_context* c = gc_ctx();
	u64 k = nj_key(c->pc, c->mtag);
	if (nj_has(k))
		return false;
	if (ntr && tr_on(rfl))
	{
		u32 i = tr_find(k, false);
		if (i < TR_N && tr[i].st == TR_RGN)
		{
			tr_st.again++;
			if (tr_compile(i, rfl))
				return true;
		}
	}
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
	tr_clear();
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
	if (tr_st.samples)
	{
		ngc_log("jit : regions %llu , %llu again , %llu failed , %llu late , of %llu timeouts outside , %llu us", (unsigned long long)tr_st.promoted, (unsigned long long)tr_st.again, (unsigned long long)tr_st.failed, (unsigned long long)tr_st.late, (unsigned long long)tr_st.samples, (unsigned long long)tr_us);
		ngc_log("jit : pins %llu in %llu regions , %llu loads , %llu stores , %llu moves , %llu joined , %llu copies", (unsigned long long)pin_st.pins, (unsigned long long)pin_st.regions, (unsigned long long)pin_st.loads, (unsigned long long)pin_st.flushes, (unsigned long long)pin_st.moves, (unsigned long long)pin_st.joined, (unsigned long long)pin_st.copies);
	}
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
#if NGC_AOT_RUN
	//(ram is another one already : first , nothing below may take that for changed code)
	aot_disarm();
#endif
	int_cpu_reset(reset_vector);
	hint_clear();
	tr_clear();
	jit_flush_all_blocks();
	hint_clear();
	irint_cache_drop();
}

static void jit_inval(u32 pa, u32 len)
{
#if NGC_AOT_RUN
	aot_code_changed(pa, len, "an icbi");
#endif
	if (native)
		rt_inval(pa, len);
}
//a page somebody has written to
static void jit_dirty(u32 pa, u32 len)
{
#if NGC_AOT_RUN
	aot_code_changed(pa, len, "a store or a dma");
#endif
	if (native)
		rt_inval(pa, len);
}

static void jit_icfi()
{
#if NGC_AOT_RUN
	if (aot_armed())
		gmem_dirty_drain(jit_dirty);
#endif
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
				gmem_dirty_drain(jit_dirty);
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
				//nothing runs until the next event : skip to it (the same as one cycle at a time) ; gx work first (async)
				c->npc = c->pc;
				if (gx_idle_wait())
				{
					sched_break();
					break;
				}
				c->scyc = c->snext;
				miss = false;
				continue;
			}
			u32 rfl = (int_stop_on_self_branch ? (u32)RF_STOPB : 0u) | (int_exact_events ? (u32)RF_EXACT : 0u);
			if (!jit_lockstep)
				rfl = idle_rfl(rfl);
#if NGC_AOT_RUN
			//(behind a miss too : the jit's blocks end where it goes on)
			u32 why;
			if (aot_act && aot_run(&why))
			{
				miss = false;
				if (why == AOW_TIME)
					break;
				continue;
			}
			const u32 kind = aot_act ? aot_jit_kind() : AOJ_COUNT;
			const u64 cyc0 = c->scyc, int0 = int_cyc;
#endif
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
				if (why == RT_TIME)
					tr_sample(rfl);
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
#if NGC_AOT_RUN
			if (kind != AOJ_COUNT)
			{
				aot_jit_ran(kind, c->scyc - cyc0 - (int_cyc - int0));
				if (int_cyc != int0)
					aot_jit_ran(AOJ_INT, int_cyc - int0);
			}
#endif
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

		cpu_events();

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
