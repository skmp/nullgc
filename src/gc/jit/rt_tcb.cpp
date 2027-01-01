//rt : tcb (rwx in .text) , dispatcher entry (rt.h) . owner : rt module
//the stubs (rt_host_stubs : rt_x64.cpp , rt_a32.cpp) are emitted at tcb offset 0 by the host's encoder (no asm file)
//and survive flushes . translated code runs on the frame the enter stub builds
#include "rt.h"
#include "pass.h"
#include "a32_enc.h"
#include "jit_hint.h"
#include "gc/gc_context.h"
#include "gc/mem/gmem.h"
#if NGC_AOT_RUN
#include "gc/aot/aot_run.h"
#endif

rt_stats rt_st;

u32 jit_smc = SMC_FULL;
bool rt_icfi_lazy()
{
	return NGC_JIT_A32 && jit_fp_fast && jit_smc == SMC_FLUSH;
}

#if NGC_JIT_HOST
#include <sys/mman.h>

//24 MB in .text (sec. 14.1 , owner decision) , page aligned , remapped rwx at init : int3 on x86-64 , udf on A32
//(`@` starts a comment there : %progbits)
#if NGC_JIT_X64
asm(".pushsection .text.ngc_rt_tcb,\"ax\",@progbits\n"
    ".balign 4096\n"
    ".globl ngc_rt_tcb\n"
    ".hidden ngc_rt_tcb\n"
    "ngc_rt_tcb:\n"
    ".fill 25165824,1,0xCC\n"
    ".popsection\n");
static_assert((RT_ALLOC & 15) == 8, "pushes + the allocation keep rsp 16 aligned");
#else
asm(".pushsection .text.ngc_rt_tcb,\"ax\",%progbits\n"
    ".balign 4096\n"
    ".globl ngc_rt_tcb\n"
    ".hidden ngc_rt_tcb\n"
    "ngc_rt_tcb:\n"
    ".fill 6291456,4,0xE7F000F0\n"
    ".popsection\n");
static_assert((RT_A32_ALLOC & 7) == 0, "sp stays 8 aligned");
static_assert(a32_modimm(RT_A32_ALLOC) >= 0, "the frame size a modimm");
//b / bl between any two tcb addresses reach (+-32 MB)
static_assert(RT_TCB_SIZE <= (32u << 20) - 8, "the tcb in b / bl reach");
#endif
extern "C" u8 ngc_rt_tcb[];
static_assert(RT_TCB_SIZE == 25165824, "the .fill above");

rt_glob rt;
static u8* tcb_map;//the mmap fallback
//tcb bytes past the stubs (and the aot) that may hold code (blocks , aborted ones) : [rt_base() , dirty) . the mmap starts zero
//(A32 : andeq , a slide) , it's trap filled up to filled in steps
static u32 dirty, filled;
#define RT_FILL_STEP (64u << 10)

//[lo , hi) back to the trap (int3 / udf) , through the icache : a stray branch into old or unused tcb traps
void rt_tcb_trap(u32 lo, u32 hi)
{
	if (lo >= hi)
		return;
#if NGC_JIT_X64
	memset(rt.tcb + lo, 0xCC, hi - lo);
#else
	for (u32 i = lo & ~3u; i < hi; i += 4)
		*(u32*)(rt.tcb + i) = 0xE7F000F0;
	__builtin___clear_cache((char*)rt.tcb + lo, (char*)rt.tcb + hi);
#endif
}

void rt_tcb_wrote(u32 hi)
{
	if (hi > dirty)
		dirty = hi;
	if (hi > filled)
	{
		u32 f = (hi + RT_FILL_STEP - 1) & ~(RT_FILL_STEP - 1);
		if (f > RT_TCB_SIZE)
			f = RT_TCB_SIZE;
		rt_tcb_trap(hi, f);
		filled = f;
	}
}

void rt_iflush(const u8* p, u32 n)
{
#if NGC_JIT_A32
	__builtin___clear_cache((char*)p, (char*)p + n);
#endif
	u32 i = (u32)(rt_st.iflush++ % RT_NFL);
	rt.fl_lo[i] = (u32)(p - rt.tcb);
	rt.fl_hi[i] = (u32)(p + n - rt.tcb);
}

bool rt_iflushed(u32 lo, u32 hi)
{
	u32 n = rt_st.iflush < RT_NFL ? (u32)rt_st.iflush : RT_NFL;
	for (u32 i = 0; i < n; i++)
		if (rt.fl_lo[i] <= lo && hi <= rt.fl_hi[i])
			return true;
	return false;
}

static void* map_rw(u64 n)
{
	void* p = mmap(0, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
	return p == MAP_FAILED ? 0 : p;
}


bool rt_init()
{
	if (rt.ready)
	{
		rt.refs++;
		return true;
	}
	u8* t = ngc_rt_tcb;
	rt_st.rwx_fallback = 0;
	rt_st.tcb_mmap = 0;
	//NGC_RT_MMAP=1 : the fallback on purpose (its test)
	const char* fm = getenv("NGC_RT_MMAP");
	bool force = fm && *fm && *fm != '0';
	if (force || mprotect(t, RT_TCB_SIZE, PROT_READ | PROT_WRITE | PROT_EXEC) != 0)
	{
		//no rwx .text (selinux execmod , ..) : an rwx mapping , C is reached through the stubs / the veneer (x64) /
		//movw , movt ; blx (A32)
		void* p = mmap(0, RT_TCB_SIZE, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		if (p == MAP_FAILED)
		{
			ngc_log("rt: no rwx memory , translated code can't run");
			return false;
		}
		t = tcb_map = (u8*)p;
		rt_st.tcb_mmap = 1;
		rt_st.rwx_fallback = !force;
		ngc_log(force ? "rt: NGC_RT_MMAP , the tcb is an rwx mmap" : "rt: the .text remap was refused , the tcb is an rwx mmap");
	}
	//perf looks into its map only for anonymous memory , .text is the binary's : anonymous pages over it , at the same
	//address (the code is what it is without them)
	bool over = !tcb_map && rt_perfmap_on();
	if (over && mmap(t, RT_TCB_SIZE, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) == MAP_FAILED)
	{
		//(a MAP_FIXED that failed may have taken the old pages)
		ngc_log("rt: NGC_JIT_PERFMAP : no anonymous memory over the tcb");
		return false;
	}
	rt.tcb = t;
	//.text : the .fill traps already ; the mmap : the first step before the stubs (the rest of their page too)
	dirty = 0;
	filled = tcb_map || over ? 0 : RT_TCB_SIZE;
	rt_tcb_wrote(1);
	//the side tables , one mapping each (untouched pages cost nothing)
	rt.tab = (u32*)map_rw((u64)sizeof(u32) * (RAM_SIZE / 4));
	rt.blk = (jblock*)map_rw((u64)sizeof(jblock) * RT_MAXBLK);
	rt.rec = (rt_rec*)map_rw((u64)sizeof(rt_rec) * RT_MAXREC);
	rt.lnk = (rt_link*)map_rw((u64)sizeof(rt_link) * RT_MAXLNK);
	rt.wd = (u64*)map_rw((u64)sizeof(u64) * RT_MAXWD);
	rt.site = (u32*)map_rw((u64)sizeof(u32) * RT_MAXSITE);
	rt.sm = (u64*)map_rw((u64)sizeof(u64) * RT_MAXSM);
	//---- fastmem ----
	rt.fm = (rt_fm*)map_rw((u64)sizeof(rt_fm) * RT_MAXFM);
	rt.nfm = 0;
	rt.nrgn = 0;
	memset(rt.rgnpg, 0, sizeof(rt.rgnpg));
	if (!rt.tab || !rt.blk || !rt.rec || !rt.lnk || !rt.wd || !rt.site || !rt.sm || !rt.fm)
	{
		ngc_log("rt: no memory for the tables");
		rt.ready = 1;
		rt.refs = 1;
		rt_term();
		return false;
	}
	rt_host_stubs();
	rt_iflush(rt.tcb, rt.stub_end);
	rt_perfmap_stubs();
	rt.used = dirty = rt.stub_end;
#if NGC_AOT_RUN
	rt.aot_lo = rt.aot_hi = 0;
#endif
	rt_tcb_wrote(rt.used);
	rt.nblk = rt.nrec = rt.nlnk = rt.nwd = rt.nsite = rt.nsm = 0;
	rt.maxng = 1;
	rt.rfl = 0;
	rt.in_code = rt.flush_pend = rt.step = 0;
	rt_dc.step = 0;
	rt_dc_clear();
	rt.refs = 1;
	rt.ready = 1;
	rt_st.tcb_used = rt.used;
	//---- fastmem ----
	rt_fm_install();
	return true;
}

void rt_term()
{
	if (!rt.ready || --rt.refs)
		return;
	if (rt_st.blocks)
		ngc_log("rt : %llu blocks , %llu KB tcb , %llu flushes , %llu links , %llu unlinks , %llu retired (%llu stale , %llu smc) , %llu runs , %llu timeouts , %llu misses , %llu calls , %llu invals , %llu icfi , %llu iflush", (unsigned long long)rt_st.blocks, (unsigned long long)(rt_st.tcb_used >> 10), (unsigned long long)rt_st.flushes, (unsigned long long)rt_st.links, (unsigned long long)rt_st.unlinks, (unsigned long long)rt_st.retired, (unsigned long long)rt_st.stale, (unsigned long long)rt_st.smc, (unsigned long long)rt_st.runs, (unsigned long long)rt_st.timeouts, (unsigned long long)rt_st.misses, (unsigned long long)rt_st.calls, (unsigned long long)rt_st.invals, (unsigned long long)rt_st.icfi, (unsigned long long)rt_st.iflush);
	//---- fastmem ----
	if (rt_st.fm_emitted)
		ngc_log("rt : fastmem %llu sites , %llu faults , %llu sites hinted , %llu refaults", (unsigned long long)rt_st.fm_emitted, (unsigned long long)rt_st.fm_faults, (unsigned long long)rt_st.fm_sites, (unsigned long long)rt_st.fm_refaults);
	rt_fm_remove();
	//---- fp ----
	if (rt_st.fpx || rt_st.evall)
		ngc_log("rt : fp %llu commit fallbacks (the interpreter) , %llu other evals (fpev rows , tails) , %u pcs hinted (HINT_FPX)", (unsigned long long)rt_st.fpx, (unsigned long long)rt_st.evall, hint_count(HINT_FPX));
	gmem_code_clear();
	gmem_dirty_drain(0);
#define UNMAP(n, cnt)                                \
	if (rt.n)                                        \
		munmap(rt.n, (u64)sizeof(*rt.n) * (cnt));     \
	rt.n = 0;
	UNMAP(tab, RAM_SIZE / 4)
	UNMAP(blk, RT_MAXBLK)
	UNMAP(rec, RT_MAXREC)
	UNMAP(lnk, RT_MAXLNK)
	UNMAP(wd, RT_MAXWD)
	UNMAP(site, RT_MAXSITE)
	UNMAP(sm, RT_MAXSM)
	UNMAP(fm, RT_MAXFM)
#undef UNMAP
	if (tcb_map)
		munmap(tcb_map, RT_TCB_SIZE);
	else if (rt.tcb)
	{
		//.text : all of it traps again for the next rt_init (its stubs may be shorter)
		rt_tcb_trap(0, dirty);
		mprotect(rt.tcb, RT_TCB_SIZE, PROT_READ | PROT_EXEC);
	}
	tcb_map = 0;
	rt.tcb = 0;
	rt.ready = 0;
	rt.refs = 0;
}

bool rt_ready()
{
	return rt.ready != 0;
}

void rt_flush()
{
	if (!rt.ready)
		return;
	if (rt.in_code)
	{
		//from a helper inside translated code : at the next return to C
		rt.flush_pend = 1;
		return;
	}
	rt_st.flushes++;
	for (u32 i = 0; i < rt.nblk; i++)
		rt.tab[rt.blk[i].pa >> 2] = 0;
	rt.nblk = rt.nrec = rt.nlnk = rt.nwd = rt.nsite = rt.nsm = 0;
	rt.nfm = 0;
	rt.nrgn = 0;
	memset(rt.rgnpg, 0, sizeof(rt.rgnpg));
	rt.maxng = 1;
	rt_dc_clear();
	//the old code back to the trap
	rt_tcb_trap(rt_base(), dirty);
	rt.used = dirty = rt_base();
	rt.flush_pend = 0;
#if NGC_AOT_RUN
	//(those it hasn't looked at yet)
	if (aot_armed())
		gmem_dirty_drain([](u32 pa, u32 len) { aot_code_changed(pa, len, "a store"); });
#endif
	//no code pages , nothing pending on them
	gmem_code_clear();
	gmem_dirty_drain(0);
#if NGC_AOT_RUN
	aot_mark();
#endif
}

#if NGC_AOT_RUN
u32 rt_reserve_max()
{
	const u32 lo = (rt.stub_end + 31) & ~31u;
	return lo + RT_AOT_LEFT < RT_TCB_SIZE ? RT_TCB_SIZE - RT_AOT_LEFT - lo : 0;
}
bool rt_reserve(u32 n)
{
	if (!rt.ready || rt.in_code)
		return false;
	const u32 lo = (rt.stub_end + 31) & ~31u, hi = n ? (lo + n + 31) & ~31u : 0;
	if (n > RT_TCB_SIZE || hi + RT_AOT_LEFT > RT_TCB_SIZE)
		return false;
	rt_tcb_trap(rt.stub_end, rt_base());
	rt.aot_lo = rt.aot_hi = 0;
	rt_flush();
	rt.aot_lo = n ? lo : 0;
	rt.aot_hi = hi;
	rt.used = rt_base();
	rt_tcb_wrote(rt.used);
	return true;
}
#endif

//---- dispatch ----
void rt_set_end(u64 end)
{
	gc_context* c = gc_ctx();
	s64 d = (s64)(c->snext - end);
	//clamped so exit refunds (< 256) never overflow it
	if (d > 0x3FFFFFFF)
		d = 0x3FFFFFFF;
	else if (d < -0x3FFFFFFF)
		d = -0x3FFFFFFF;
	c->dc = (s32)d;
	rt.dcref = end + (u64)d;
}

static u32 run(jblock* b, u32* ek)
{
	gc_context* c = gc_ctx();
	rt_st.runs++;
	rt_set_end(c->scyc);
	rt.reason = RT_MISS;
	rt.ek = EK_FIXED;
	rt.in_code = 1;
	((void (*)(u8*, u8*))(void*)rt.s_enter)(mem_base, b->code);
	rt.in_code = 0;
	c->scyc = rt.dcref - (u64)(s64)c->dc;
	if (rt.flush_pend)
		rt_flush();
	*ek = rt.ek;
	return rt.reason;
}

u32 rt_run(u32* ek)
{
	gc_context* c = gc_ctx();
	jblock* b = rt_lookup(c->pc, c->mtag);
	if (!b)
	{
		rt_st.misses++;
		*ek = EK_FIXED;
		return RT_MISS;
	}
	return run(b, ek);
}

u32 rt_step(u32* ek)
{
	gc_context* c = gc_ctx();
	jblock* b = rt_lookup(c->pc, c->mtag);
	if (!b)
	{
		*ek = EK_FIXED;
		return RT_MISS;
	}
	//its linked exits would chain on : unlinked (they link again under rt_run)
	for (u32 i = 0; i < b->nexit; i++)
		rt_unlink_site(rt.site[b->s0 + i]);
	rt.step = 1;
	rt_dc.step = 1;
	u32 r = run(b, ek);
	rt.step = 0;
	rt_dc.step = 0;
	return r;
}

#else

bool rt_init()
{
	return false;
}

void rt_term()
{
}

bool rt_ready()
{
	return false;
}

void rt_flush()
{
	rt_st.flushes++;
}

u32 rt_run(u32* ek)
{
	*ek = EK_FIXED;
	return RT_MISS;
}

u32 rt_step(u32* ek)
{
	*ek = EK_FIXED;
	return RT_MISS;
}

#endif
