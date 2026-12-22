//rt : the fastmem fault path (rt.h fastmem , design sec. 15.3 w/ the A32 amendment , docs/dynarec/A32.md A.17) .
//owner : rt module . A32 w/ the 1 gb window only (elsewhere rt_fm_on stays 0 , the check form everywhere)
//
//handler   SIGSEGV / SIGBUS , async signal safe (table lookups only) : the pc in the tcb , its block (rt_find_host) ,
//          a site at that word (bsearch of the block's fm sites) -> rt.fm_cur = site , rt.fm_ret = pc + 4 , pc =
//          s_fmslow , return . anything else chains : the old handler , or the old action back + return (the access
//          faults again , the default action) . only the cpu thread runs tcb code
//s_fmslow  save_all , rt_c_fmslow (the evcall record's timed eval : mmio , the gather pipe , unmapped , a ram access
//          that crosses the window's ram top) , restore_all , on at fm_ret (resume : A32 insns are 4 bytes , the
//          access is the row's last word , nothing after it ran). the site's pc gets HINT_SLOWMEM and its block retires
//          (the recompile uses the check form there) ; the retired block runs on to its exit (code is only reclaimed
//          by a flush , at compile time) , a loop in it faults again (fm_refaults)
#include "rt.h"
#include "jit_hint.h"
#include "gc/gc_context.h"
#include "gc/mem/gmem.h"
#include "gc/mem/gpipe.h"

u8 rt_fm_on;

#if NGC_JIT_HOST && NGC_JIT_A32
#include <signal.h>
#include <ucontext.h>

static struct sigaction old_segv, old_bus;
static bool installed;

static void chain(int sig, siginfo_t* si, void* uc)
{
	struct sigaction& o = sig == SIGBUS ? old_bus : old_segv;
	if ((o.sa_flags & SA_SIGINFO) && o.sa_sigaction)
	{
		o.sa_sigaction(sig, si, uc);
		return;
	}
	if (o.sa_handler != SIG_DFL && o.sa_handler != SIG_IGN)
	{
		o.sa_handler(sig);
		return;
	}
	//the default action : the access faults again w/ it
	sigaction(sig, &o, 0);
}

static const rt_fm* fm_find(u32 at)
{
	const u8* p = rt.tcb + at;
	jblock* b = rt_find_host(p);
	if (!b || !b->nfm)
		return 0;
	u32 lo = b->fm0, hi = b->fm0 + b->nfm;
	while (lo < hi)
	{
		u32 m = (lo + hi) / 2;
		if (rt.fm[m].at < at)
			lo = m + 1;
		else
			hi = m;
	}
	return lo < b->fm0 + b->nfm && rt.fm[lo].at == at ? &rt.fm[lo] : 0;
}

static void on_fault(int sig, siginfo_t* si, void* ctx)
{
	ucontext_t* uc = (ucontext_t*)ctx;
	u32 pc = (u32)uc->uc_mcontext.arm_pc;
	u32 t = (u32)(uintptr_t)rt.tcb;
	const rt_fm* s = 0;
	if (rt.ready && pc - t < RT_TCB_SIZE && !(uc->uc_mcontext.arm_cpsr & (1u << 5)))
		s = fm_find(pc - t);
	if (!s)
	{
		chain(sig, si, ctx);
		return;
	}
	rt.fm_cur = s;
	rt.fm_ret = pc + 4;
	uc->uc_mcontext.arm_pc = (u32)(uintptr_t)rt.s_fmslow;
}

bool rt_fm_install()
{
	rt_fm_on = 0;
	if (gmem_window_size() < 0x40000000u)
		return false;
	if (!installed)
	{
		struct sigaction a;
		memset(&a, 0, sizeof(a));
		a.sa_sigaction = on_fault;
		a.sa_flags = SA_SIGINFO;
		sigemptyset(&a.sa_mask);
		if (sigaction(SIGSEGV, &a, &old_segv) != 0)
			return false;
		if (sigaction(SIGBUS, &a, &old_bus) != 0)
		{
			sigaction(SIGSEGV, &old_segv, 0);
			return false;
		}
		installed = true;
	}
	const char* e = getenv("NGC_JIT_FORCECHECK");
	bool force = e && *e && *e != '0';
	rt_fm_on = !force;
	ngc_log("rt : fastmem %s", force ? "off (NGC_JIT_FORCECHECK)" : "on");
	return true;
}

void rt_fm_remove()
{
	rt_fm_on = 0;
	if (!installed)
		return;
	sigaction(SIGSEGV, &old_segv, 0);
	sigaction(SIGBUS, &old_bus, 0);
	installed = false;
}

//the slow access of site rt.fm_cur w/ the registers in the frame (rt_a32_save_all's area) ; ctx.dc = r10 (the stub
//stored it) . as rt_c_evt : sched_cyc / pc / npc exact before , the block end after (r10 in the frame)
uintptr_t rt_c_fmslow(u8* frame)
{
	const rt_fm& s = *rt.fm_cur;
	const rt_rec& r = rt.rec[s.rec];
	u32* R = (u32*)(frame + RT_SAVE_OFS);
	gc_context* c = gc_ctx();
	u32 ea = R[s.ea];
	rt_st.fm_faults++;
	c->scyc = rt.dcref - (u64)(s64)c->dc - r.rem;
	c->pc = r.gpc;
	c->npc = r.gpc + 4;
	u64 a[3] = { ea & r.am[0], (s.kind & FM_LD) ? 0 : rt_host_saved(frame, s.val) & r.am[1], 0 };
	u64 v[2] = { 0, 0 };
	r.ev(v, a, r.aux);
	rt_set_end(c->scyc + r.rem);
	if (s.kind & FM_LD)
		rt_host_put(frame, s.val, v[0] & r.rm);
	R[A32_DC] = (u32)c->dc;
	//accesses outside ram , and 0xC / 0x4 (the 2 gb window's unmapped half) , hint (a fault in 0x0 / 0x8 ram would be a
	//mode that protects ram , design sec. 15.3)
	if (mem_ram_pa(ea, s.kind & 15) == 0xFFFFFFFF || (ea & 0x40000000))
	{
		jblock& b = rt.blk[r.blk];
		if (b.dead)
			rt_st.fm_refaults++;
		if (!(s.kind & FM_LD) && gp_hit(ea))
			hint_bump(r.gpc, HINT_GP);
		if (hint_bump(r.gpc, HINT_SLOWMEM) == 1)
			rt_st.fm_sites++;
		if (!b.dead)
			rt_retire(r.blk);
	}
	*(u32*)(frame + RT_A32_SAVE_RET) = rt.fm_ret;
	return 0;
}

#else

bool rt_fm_install()
{
	rt_fm_on = 0;
	return false;
}

void rt_fm_remove()
{
	rt_fm_on = 0;
}

#endif
