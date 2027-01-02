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
#include "gc/gx/gx_note.h"

u8 rt_fm_on;

//---- batched pipe writes ---- (rt.h)
gp_midst gp_mid;
static_assert(sizeof(gp_mid.pre) >= 2 * GP_BURST + GP_RUN_MAX + 64, "room for what waits");

//pre's bytes [f , f + n) , laid out as gp_buf
static u8* mid_ptr(u32 f, u32 n)
{
	return HOST_BIG_ENDIAN ? gp_mid.pre + f : gp_mid.pre + sizeof(gp_mid.pre) - n - f;
}
//the run's bytes [from , to) go behind pre's , all of them but the last hold ones to the pipe (settled , nothing in it)
static void gp_join(gc_context* c, u32 to, u32 hold)
{
	u32 n = to - gp_mid.from;
	verify(n <= GP_RUN_MAX && gp_mid.npre + n <= sizeof(gp_mid.pre));
	memcpy(mid_ptr(gp_mid.npre, n), gp_ptr(c, gp_mid.from, n), n);
	const u32 e = gp_mid.npre + n - hold;
	c->gp_fill = 0;
	for (u32 at = 0; at < e;)
	{
		u32 k = e - at < GP_RUN_MAX ? e - at : GP_RUN_MAX;
		memcpy(gp_ptr(c, c->gp_fill, k), mid_ptr(at, k), k);
		at += k;
		c->gp_fill += k;
		if (c->gp_fill >= c->gp_lim)
			gp_burst();
	}
	memmove(mid_ptr(0, hold), mid_ptr(e, hold), hold);
	gp_mid.npre = hold;
}
//the pipe's rest (< GP_BURST , settled) to pre's byte at
static void gp_aside(gc_context* c, u32 at)
{
	memcpy(mid_ptr(at, c->gp_fill), gp_ptr(c, 0, c->gp_fill), c->gp_fill);
	gp_mid.npre += c->gp_fill;
	c->gp_fill = 0;
}
//(a pipe w/ GP_BURST bytes or more in the middle of a run : the bursts are late , they go now)
//in the ring the rest of the run still goes to where it was : as many bytes as slow accesses put in between (over) it's
//behind the pipe's real place . no burst from there on may be sent before the run's end , the gx thread would read what the
//run writes over it : the last over bytes wait in pre , and what a slow pipe write adds (pipe) goes behind them
static void mid_now(gc_context* c, bool pipe)
{
	gp_settle();
	if (c->gp_fill >= GP_BURST)
		gp_burst();
	if (gp_mid.ring && pipe)
	{
		gp_settle();
		memmove(mid_ptr(c->gp_fill, gp_mid.npre), mid_ptr(0, gp_mid.npre), gp_mid.npre);
		gp_aside(c, 0);
	}
}
static void mid_over()
{
	if (gp_mid.over > sizeof(gp_mid.pre) - (GP_BURST + GP_RUN_MAX + 64))
		gp_mid.over = 0;//(hundreds of them in one run)
}
static void mid_aside(gc_context* c, bool pipe)
{
	if (gp_mid.ring && pipe)
	{
		gp_mid.over += c->gp_fill;
		gp_aside(c, gp_mid.npre);
	}
	else
	{
		memmove(mid_ptr(c->gp_fill, gp_mid.npre), mid_ptr(0, gp_mid.npre), gp_mid.npre);
		gp_aside(c, 0);
	}
}
u32 gp_mid_in(gc_context* c, u32 go, bool pipe)
{
	u32 st = c->gp_fill;
	if (st == GP_MISS)
		c->gp_fill = gp_mid.fill;
	else if (st == GP_STASH)
	{
		mid_over();
		gp_join(c, gp_mid.fill + go, gp_mid.over);
	}
	else
	{
		gp_mid.fill = st;
		gp_mid.ring = gp_in_ring(c);
		gp_mid.over = gp_mid.npre = 0;
		c->gp_fill = st + go;
		st = GP_STASH;
	}
	mid_now(c, st == GP_STASH && pipe);
	return st;
}
void gp_mid_out(gc_context* c, u32 st, u32 go, bool pipe)
{
	gp_settle();
	if (st == GP_MISS)
		gp_mid.fill = c->gp_fill;
	else
	{
		gp_mid.from = gp_mid.fill + go;
		mid_aside(c, pipe);
	}
	c->gp_fill = st;
}
void gp_mid_end(gc_context* c)
{
	if (c->gp_fill >= GP_STASH)
		gp_join(c, gp_mid.fill + c->gp_fill - GP_STASH, 0);
	else
		c->gp_fill = gp_mid.fill;
}
#if NGC_AOT_RUN
void gp_hold_in(bool pipe)
{
	gc_context* c = gc_ctx();
	gx_note_end(c->gp_fill);
	if (!c->gp_lim)
	{
		c->gp_lim = GP_BURST;
		mid_over();
		gp_mid.fill = c->gp_fill;
		gp_join(c, gp_mid.fill, gp_mid.over);
	}
	else
	{
		gp_mid.fill = c->gp_fill;
		gp_mid.ring = gp_in_ring(c);
		gp_mid.over = gp_mid.npre = 0;
	}
	mid_now(c, pipe);
}
void gp_hold_out(bool pipe)
{
	gc_context* c = gc_ctx();
	gp_settle();
	gp_mid.from = gp_mid.fill;
	mid_aside(c, pipe);
	c->gp_lim = 0;
}
void gp_hold_end()
{
	gc_context* c = gc_ctx();
	c->gp_lim = GP_BURST;
	gp_join(c, c->gp_fill, 0);
}
#endif

#if NGC_JIT_HOST && NGC_JIT_A32
#if NGC_AOT_RUN
#include "gc/aot/aot_run.h"
#endif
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
#if NGC_AOT_RUN
	//(aot_act may be 0 : its code still runs to where it looks at the time when it was stopped)
	if (const uintptr_t to = aot_on_fault(pc, (uintptr_t)si->si_addr))
	{
		uc->uc_mcontext.arm_pc = (u32)to;
		return;
	}
#endif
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

//the ea of an access through a host pointer : the window dropped its top bits , only one segment has anything there but
//ram (0 / 8 / C alias) : mmio and the efb the same at 0 , the locked cache and the ipl at E / F , above the low half of
//the 2 gb window only C and E / F
static u32 hp_ea(u32 hp, s32 d)
{
	u32 m = gmem_ea_mask(), w = ((u32)(uintptr_t)mem_base - hp + (u32)d) & ~m;
	if (m == 0x80000000u)
		return (w & 0x40000000) ? w | m : w;
	return (w & 0x20000000) ? w | m : w;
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
	if (s.fl & FMF_HP)
		ea = hp_ea(ea, s.d);
	else if (s.fl & FMF_GP)
		ea = gp_mid.ea + (u32)(s32)s.d;
	rt_st.fm_faults++;
	c->scyc = rt.dcref - (u64)(s64)c->dc - r.rem;
	c->pc = r.gpc;
	c->npc = r.gpc + 4;
	u64 a[3] = { ea & r.am[0], (s.kind & FM_LD) ? 0 : rt_host_saved(frame, s.val) & r.am[1], 0 };
	u64 v[2] = { 0, 0 };
	const bool pipe = !(s.kind & FM_LD) && gp_hit(ea);
#if NGC_AOT
	if (s.fl & FMF_POS)
	{
		c->gp_fill = R[A32_BASE] - R[s.pos] + s.go;
		gp_hold_in(pipe);
	}
	u32 gst = (s.go && !(s.fl & FMF_POS)) || (s.fl & FMF_GP) ? gp_mid_in(c, s.go, pipe) : 0;
#else
	u32 gst = s.go || (s.fl & FMF_GP) ? gp_mid_in(c, s.go, pipe) : 0;
#endif
	r.ev(v, a, r.aux);
	if (gst)
		gp_mid_out(c, gst, s.go, pipe);
#if NGC_AOT
	if (s.fl & FMF_POS)
		gp_hold_out(pipe);
#endif
	rt_set_end(c->scyc + r.rem);
	if (s.kind & FM_LD)
		rt_host_put(frame, s.val, v[0] & r.rm);
	R[A32_DC] = (u32)c->dc;
	if (s.fl & FMF_GP)
	{
		if (hint_bump(r.gpc, HINT_NOGP) == GP_MAXMISS)
			rt_retire(r.blk);
		*(u32*)(frame + RT_A32_SAVE_RET) = rt.fm_ret;
		return 0;
	}
	//vldr / vstr off a host pointer w/ an ea that isn't a multiple of 4 : the any address row there from now on
	if ((s.fl & FMF_HP) && (ea & 3) && hr_cls(s.val) != A32C_G && hint_bump(r.gpc, HINT_UNAL) == 1 && !rt.blk[r.blk].dead)
		rt_retire(r.blk);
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
