//--cpu irint (see cpu_irint.h)
#include "cpu_irint.h"
#include "jit_hint.h"
#include "irint.h"
#include "region.h"
#include "idle.h"
#include "gc/gc_context.h"
#include "gc/sched.h"
#include "gc/mem/gmem.h"
#include "gc/gekko/gekko_int.h"
#include "gc/gx/gx.h"

#define I_B_SELF 0x48000000

//the interpreter's core , shared (init , reset , run flag , test hooks)
extern std::atomic<bool> b_cpu_run;
extern bool int_stop_on_self_branch;
extern u64 int_max_cycles;
extern bool int_exact_events;
bool int_cpu_init();
void int_cpu_term();
void int_cpu_reset(u32 reset_vector);
void int_cpu_thread_init();
void int_cpu_thread_term();
//gekko/exceptions.h (its regs.h macros would hit the ctx member names here)
bool check_interrupts();

irint_stats irint_st;
static const jit_profile* prof = &kIrint;
static nir_arena* ar;
static nfn F;
static irx* X;

void irint_set_profile(const jit_profile* p)
{
	prof = p ? p : &kIrint;
}

//---- code cache ----
//regions frozen into one bump buffer , (pc , mtag , region flags) hash chains , everything goes when it fills
#define RC_SIZE (16u << 20)
#define RC_HASH 16384
struct rcode
{
	u32 pc0;
	u16 mtag;
	u8 rfl, rsvd;
	u32 next;//offset + 1 of the next in the chain , 0 : end
	nfn f;
};
static u8* rc_mem;
static u32 rc_used;
static u32 rc_hash[RC_HASH];

static u32 rc_h(u32 pc, u32 mtag)
{
	return ((pc >> 2) ^ (mtag * 0x9E37u)) & (RC_HASH - 1);
}

static void rc_flush()
{
	rc_used = 0;
	memset(rc_hash, 0, sizeof(rc_hash));
	irint_st.flushes++;
}

static u32 al16(u32 v)
{
	return (v + 15) & ~15u;
}

template<typename T>
static T* rc_copy(u8*& p, const T* src, u32 n)
{
	T* d = (T*)p;
	if (n)
		memcpy(d, src, n * sizeof(T));
	p += al16(n * sizeof(T));
	return d;
}

static rcode* rc_freeze(const nfn& f, u32 rfl)
{
	u32 sz = al16(sizeof(rcode)) + al16(f.nn * sizeof(irn)) + al16(f.nn * 4) + al16(f.nn * 2) + al16(f.nseq * 2) + al16(f.nb * sizeof(irb)) + al16(f.npred * 2) + al16(f.npool * 8) + al16(f.ng * sizeof(ginsn));
	verify(sz <= RC_SIZE);
	if (rc_used + sz > RC_SIZE)
		rc_flush();
	u8* p = rc_mem + rc_used;
	rcode* r = (rcode*)p;
	p += al16(sizeof(rcode));
	memset(r, 0, sizeof(rcode));
	r->pc0 = f.pc0;
	r->mtag = f.mtag;
	r->rfl = (u8)rfl;
	nfn& d = r->f;
	d.props = f.props;
	d.pc0 = f.pc0;
	d.mtag = f.mtag;
	d.n = rc_copy(p, f.n, f.nn);
	d.aux = rc_copy(p, f.aux, f.nn);
	d.gidx = rc_copy(p, f.gidx, f.nn);
	d.nn = d.maxn = f.nn;
	d.seq = rc_copy(p, f.seq, f.nseq);
	d.nseq = d.maxseq = f.nseq;
	d.b = rc_copy(p, f.b, f.nb);
	d.nb = d.maxb = f.nb;
	d.pred = rc_copy(p, f.pred, f.npred);
	d.npred = d.maxpred = f.npred;
	d.pool = rc_copy(p, f.pool, f.npool);
	d.npool = d.maxpool = f.npool;
	d.g = rc_copy(p, f.g, f.ng);
	d.ng = d.maxg = f.ng;
	rc_used = (u32)(p - rc_mem);
	u32 h = rc_h(f.pc0, f.mtag);
	r->next = rc_hash[h];
	rc_hash[h] = (u32)((u8*)r - rc_mem) + 1;
	return r;
}

//the region's words are still what it was compiled from
static bool rc_same(const rcode* r)
{
	const nfn& f = r->f;
	for (u32 i = 0; i < f.ng; i++)
		if (g_fetch32(f.g[i].gpc) != f.g[i].word)
			return false;
	return true;
}

static rcode* rc_find(u32 pc, u32 mtag, u32 rfl)
{
	for (u32 o = rc_hash[rc_h(pc, mtag)]; o;)
	{
		rcode* r = (rcode*)(rc_mem + o - 1);
		if (r->pc0 == pc && r->mtag == mtag && r->rfl == rfl)
		{
			if (rc_same(r))
				return r;
			irint_st.stale++;
			return 0;
		}
		o = r->next;
	}
	return 0;
}

bool irint_compile(u32 pc, const jit_profile& p, u32 rflags, nfn** out, char* err, u32 errcap)
{
	F.ar = ar;
	rgn_form(F, pc, p, rflags);
	*out = &F;
	if (F.oflow)
	{
		snprintf(err, errcap, "region former: arena overflow");
		return false;
	}
	if (!pm_run(F, p, err, errcap))
		return false;
	cfg_build(F);
	if (F.oflow)
	{
		snprintf(err, errcap, "cfg: arena overflow");
		return false;
	}
	return true;
}

static rcode* rc_compile(u32 pc, u32 rfl)
{
	char err[256];
	nfn* f;
	irint_st.compiles++;
	if (!irint_compile(pc, *prof, rfl, &f, err, sizeof(err)))
	{
		//the fallback : the same region , every insn through interp
		if (irint_st.fails++ < 16)
		{
			printf("irint: %s at 0x%08X: %s , using %s\n", prof->name, pc, err, kIrintInterp.name);
			nir_dump(F, stdout);
		}
		if (!irint_compile(pc, kIrintInterp, rfl, &f, err, sizeof(err)))
		{
			printf("irint: %s at 0x%08X: %s\n", kIrintInterp.name, pc, err);
			die("irint: the interp profile failed");
		}
	}
	return rc_freeze(*f, rfl);
}

//the cache is shared by --cpu irint and --cpu jit's fallback , and tests init irint over a running jit core : counted
static u32 rc_users;
bool irint_cache_init()
{
	jit_debug_env();
	const char* pn = getenv("NGC_IRINT_PROFILE");
	if (pn && *pn)
	{
		const jit_profile* p = jit_profile_find(pn);
		if (!p)
		{
			printf("irint: no profile '%s'\n", pn);
			return false;
		}
		prof = p;
	}
	if (!ar)
		ar = nir_arena_new();
	if (!X)
		X = irx_new();
	if (!rc_mem)
	{
		rc_mem = (u8*)malloc(RC_SIZE);
		verify(rc_mem != 0);
	}
	rc_flush();
	rc_users++;
	return true;
}

void irint_cache_term()
{
	if (rc_users && --rc_users)
		return;
	ngc_log("irint : %llu compiles , %llu failed , %llu stale , %llu flushes , %llu invals", (unsigned long long)irint_st.compiles, (unsigned long long)irint_st.fails, (unsigned long long)irint_st.stale, (unsigned long long)irint_st.flushes, (unsigned long long)irint_st.invals);
	free(rc_mem);
	rc_mem = 0;
	irx_free(X);
	X = 0;
	nir_arena_free(ar);
	ar = 0;
}

u32 irint_region(u32 rfl)
{
	gc_context* c = gc_ctx();
	rcode* r = rc_find(c->pc, c->mtag, rfl);
	if (!r)
		r = rc_compile(c->pc, rfl);
	irint_st.runs++;
	return irint_run(*X, r->f);
}

//---- cpu_if ----
static bool irint_init()
{
	if (!int_cpu_init())
		return false;
	if (!irint_cache_init())
		return false;
	ngc_log("irint init (%s)", prof->name);
	return true;
}

static void irint_term()
{
	idle_log();
	irint_cache_term();
	int_cpu_term();
}

static void irint_reset(u32 reset_vector)
{
	int_cpu_reset(reset_vector);
	hint_clear();
	if (rc_mem)
		rc_flush();
}

//the entry check catches stale code , these only count (the hooks are exercised)
static void irint_inval(u32 pa, u32 len)
{
	irint_st.invals++;
}

static void irint_flush_all()
{
	irint_st.invals++;
}

void irint_cache_drop()
{
	if (rc_mem)
		rc_flush();
}

static void irint_thread_run()
{
	ngc_log("cpu thread run (irint)");
	gc_context* c = gc_ctx();
	do
	{
		while (c->scyc < c->snext)
		{
			if (gmem_dirty_pending())
				gmem_dirty_drain(irint_inval);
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
				continue;
			}
			u32 rfl = (int_stop_on_self_branch ? (u32)RF_STOPB : 0u) | (int_exact_events ? (u32)RF_EXACT : 0u);
			u32 ek = irint_region(idle_rfl(rfl));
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

cpu_if cpu_irint = {
	int_cpu_thread_init,
	int_cpu_thread_term,
	irint_thread_run,
	irint_init,
	irint_term,
	irint_reset,
	&b_cpu_run,
	irint_inval,
	irint_flush_all
};
