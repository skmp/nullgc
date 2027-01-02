//rt : block table , lookup , linking , invalidation (rt.h) . owner : rt module
//
//table     a u32 per ram word (rt.tab , mmap'd , untouched pages are free) : block index + 1 of a chain of the blocks
//          starting there (ea segments 0 / 8 / C , mtags) , jblock.next . blocks , call records , links , words
//          are bump arrays reset by a flush
//smc       every block starts w/ an entry check of the guest words it was compiled from (x64 : cmp [r15 - pa] ,
//          word ; jne stale , A32 : a table compare) , like irint's code cache : whoever wrote them (a translated
//          store , interp , irint , the interpreter , dma , the gx thread) , the block is retired at its next entry
//          and the region recompiled . so nothing depends on hid0[icfi] (rt_icfi only counts) , and icbi / dirty
//          pages (rt_inval) only retire blocks whose words did change , early . a sync (dcbz) or interp store into
//          the running block's own later words ends it : the rest of the guest block runs on the interpreter
//          (rt_call.cpp , rt_c_call) , as the interpreter would . a plain store there doesn't : the block finishes on
//          its old words (rt.h smc)
//links     an exit is `call stub_link ; .dd gpc , kind | blk << 8` (A32 : bl) : the first run looks the target up and
//          turns the call into a jmp (b , sec. 14.3) , kept in the target's in links . retiring a block turns its in
//          links back into calls ; a flush drops everything . the patches are the host's (rt_host_link ..) , each
//          one and every new block go through rt_iflush
#include "rt.h"
#include "gc/gc_context.h"
#include "gc/mem/gmem.h"
#if NGC_AOT_RUN
#include "gc/aot/aot_run.h"
#endif
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#if NGC_JIT_HOST

static u32 rd32(const u8* p)
{
	u32 v;
	memcpy(&v, p, 4);
	return v;
}

alignas(16) rt_dcache rt_dc;
void rt_dc_clear()
{
	for (u32 i = 0; i < RT_NDC; i++)
		rt_dc.e[i].pc = 1;
}

jblock* rt_lookup(u32 pc, u32 mtag)
{
	if (!rt.ready)
		return 0;
	u32 pa = mem_ram_pa(pc, 4);
	if (pa == 0xFFFFFFFF)
		return 0;
	for (u32 i = rt.tab[pa >> 2]; i; i = rt.blk[i - 1].next)
	{
		jblock& b = rt.blk[i - 1];
		if (b.gpc == pc && b.mtag == mtag)
			return &b;
	}
	return 0;
}

jblock* rt_find_host(const void* p)
{
	if (!rt.ready || !rt.nblk)
		return 0;
	//bump allocated : code addresses grow w/ the index . the search is on the start (code - pre) , else an address in
	//a block's pre area finds the block before it
	const u8* a = (const u8*)p;
	u32 lo = 0, hi = rt.nblk;
	while (hi - lo > 1)
	{
		u32 m = (lo + hi) / 2;
		if (rt.blk[m].code - rt.blk[m].pre <= a)
			lo = m;
		else
			hi = m;
	}
	jblock& b = rt.blk[lo];
	//the stale record (A32 : and the check table) sits before the entry
	if (a >= b.code - b.pre && a < b.code + b.len)
		return &b;
	return 0;
}

//---- links (the patch itself : rt_host_link / unlink / linked) ----
static void link(u32 site, jblock& t)
{
	if (rt.nlnk >= RT_MAXLNK)
		return;
	rt_link& l = rt.lnk[rt.nlnk];
	l.site = site;
	l.next = t.inl;
	t.inl = ++rt.nlnk;
	rt_host_link(site, t.code);
	rt_st.links++;
}

//an exit call at tcb offset site , linked or not : a call to stub_link again , out of its target's list
void rt_unlink_site(u32 site)
{
	const u8* tg = rt_host_linked(site);
	if (!tg)
		return;
	jblock* t = rt_find_host(tg);
	if (t)
		for (u32* p = &t->inl; *p; p = &rt.lnk[*p - 1].next)
			if (rt.lnk[*p - 1].site == site)
			{
				*p = rt.lnk[*p - 1].next;
				break;
			}
	rt_host_unlink(site);
	rt_st.unlinks++;
}

void rt_retire(u32 bi)
{
	jblock& b = rt.blk[bi];
	if (b.dead)
		return;
	b.dead = 1;
	rt_st.retired++;
	if (rt_dc.e[(b.gpc >> 2) & (RT_NDC - 1)].blk == bi)
		rt_dc.e[(b.gpc >> 2) & (RT_NDC - 1)].pc = 1;
	for (u32* p = &rt.tab[b.pa >> 2]; *p; p = &rt.blk[*p - 1].next)
		if (*p == bi + 1)
		{
			*p = b.next;
			break;
		}
	for (u32 i = b.inl; i; i = rt.lnk[i - 1].next)
	{
		rt_host_unlink(rt.lnk[i - 1].site);
		rt_st.unlinks++;
	}
	b.inl = 0;
}

//guest words [from , to) of b as compiled
bool rt_words_same(const jblock& b, u32 from, u32 to)
{
	for (u32 i = from; i < to; i++)
	{
		u64 w = rt.wd[b.w0 + i];
		if (g_r32((u32)(w >> 32)) != (u32)w)
			return false;
	}
	return true;
}

void rt_inval(u32 pa, u32 len)
{
	rt_st.invals++;
	if (!rt.ready || !rt.nblk || pa >= RAM_SIZE)
		return;
	u32 e = pa + len > RAM_SIZE ? RAM_SIZE : pa + len;
	//every word a block was compiled from marked its page
	if (!len || !gmem_code_in(pa, e - pa))
		return;
	u32 s = pa & ~3u;
	s = s >= 4 * rt.maxng ? s - 4 * (rt.maxng - 1) : 0;
	for (u32 a = s; a < e; a += 4)
		for (u32 i = rt.tab[a >> 2]; i;)
		{
			jblock& b = rt.blk[i - 1];
			u32 nx = b.next;
			if (b.pa + 4 * b.ng > pa && !rt_words_same(b, 0, b.ng))
				rt_retire(i - 1);
			i = nx;
		}
	//regions : their other blocks may be anywhere
	u32 any = 0;
	for (u32 p = pa >> GMEM_PAGE_SHIFT; p <= (e - 1) >> GMEM_PAGE_SHIFT; p++)
		any |= rt.rgnpg[p >> 5] & (1u << (p & 31));
	for (u32 i = 0; i < rt.nrgn && any; i++)
	{
		jblock& b = rt.blk[rt.rgn[i]];
		if (!b.dead && b.lo < e && b.hi > pa && !rt_words_same(b, 0, b.ng))
			rt_retire(rt.rgn[i]);
	}
}

void rt_icfi()
{
	rt_st.icfi++;
	//full : the entry checks keep blocks right , nothing to drop (libogc flash invalidates many times a frame)
	if (!rt.ready || jit_smc != SMC_FLUSH)
		return;
	//looking at every block costs ms (their words are cold) and games come here many times a frame . code the cpu wrote
	//has to be written back first (dcbst , dcbf : rt_inval then , lift_brls.cpp) , dma marks its pages . all of them
	//every 64th time , for code that got there by luck
	if (rt_icfi_lazy() && (rt_st.icfi & 63))
	{
		gmem_dirty_drain(rt_inval);
		return;
	}
	for (u32 i = 0; i < rt.nblk; i++)
		if (!rt.blk[i].dead && !rt_words_same(rt.blk[i], 0, rt.blk[i].ng))
			rt_retire(i);
}

//---- the stubs' C side ----
static uintptr_t out(u32 reason, u32 ek)
{
	rt.reason = reason;
	rt.ek = ek;
	return 0;
}

//leave the block for ctx.pc : the next block's code , or C
static uintptr_t go(u32 ek)
{
	if (ek == EK_STOPB || ek == EK_PRECOND || ek == EK_IDLE)
		return out(RT_EXIT, ek);
	if (rt.step)
		return out(RT_DONE, ek);
	gc_context* c = gc_ctx();
	jblock* t = rt_lookup(c->pc, c->mtag);
	if (!t)
	{
		rt_st.misses++;
		return out(RT_MISS, ek);
	}
#if NGC_AOT_RUN
	//(the cache would find it w/o asking)
	if (aot_stop_at(c->pc, c->mtag))
		return aot_takes(c->pc) ? out(RT_MISS, ek) : (uintptr_t)t->code;
#endif
	rt_dc.e[(c->pc >> 2) & (RT_NDC - 1)] = { c->pc, c->mtag, (u32)(uintptr_t)t->code, (u32)(t - rt.blk) };
	return (uintptr_t)t->code;
}

uintptr_t rt_c_link(const u8* rec)
{
	gc_context* c = gc_ctx();
	u32 gpc = rd32(rec), k = rd32(rec + 4);
	u32 ek = k & 0xFF, src = k >> 8;
	c->pc = c->npc = gpc;
	//test mode stops before a 'b .' ; one a store in the block wrote over isn't one any more
	if (ek == EK_STOPB && g_fetch32(gpc) != 0x48000000)
		ek = EK_FIXED;
	if (ek == EK_STOPB || ek == EK_PRECOND || ek == EK_IDLE || rt.step)
		return go(ek);
	jblock* t = rt_lookup(gpc, c->mtag);
	if (!t)
	{
		rt_st.misses++;
		return out(RT_MISS, ek);
	}
#if NGC_AOT_RUN
	if (aot_stop_at(gpc, c->mtag))
		return aot_takes(gpc) ? out(RT_MISS, ek) : (uintptr_t)t->code;
#endif
	//direct exits of the same mode (a mode change in the block exits through exit_npc / csc anyway)
	if ((ek == EK_FIXED || ek == EK_COND || ek == EK_CALL) && src < rt.nblk && !rt.blk[src].dead && rt.blk[src].mtag == c->mtag)
		link(rt_host_site(rec), *t);
	return (uintptr_t)t->code;
}

uintptr_t rt_c_disp(u32 kind)
{
	gc_context* c = gc_ctx();
	c->npc = c->pc;
	return go(kind);
}

uintptr_t rt_c_cont()
{
	return go(rt.pend);
}

uintptr_t rt_c_time(const u8* rec, u8* frame)
{
	gc_context* c = gc_ctx();
	u32 gpc = rd32(rec), sm = rd32(rec + 4);
	rt_st.timeouts++;
	rt.tm_rgn = gpc & 1;
	gpc &= ~3u;
	//the dirty guest slots the smap lists (P2 : none , the context is canonical at block heads)
	if (sm != 0xFFFFFFFF)
	{
		const u64* e = rt.sm + sm;
		u32 n = (u32)e[0];
		for (u32 i = 1; i <= n; i++)
		{
			u64 v = 0;
			u32 loc = sm_loc(e[i]);
			switch (sm_kind(e[i]))
			{
			case SMK_REG:
				slot_st(sm_slot(e[i]), rt_host_saved(frame, loc));
				break;
			case SMK_WORD: {
				u32 w = (u32)rt_host_saved(frame, loc);
				memcpy((u8*)mem_base + slot_inf(sm_slot(e[i])).ofs, &w, 4);
				break;
			}
			case SMK_F32: {
				//(not written on the way here : the context has it)
				u32 fl = 1;
				if (loc >> 8)
					memcpy(&fl, frame + RT_PFLG_OFS + 4 * ((loc >> 8) - 1), 4);
				if (!fl)
					break;
				//(the bits , as an lfs : no fpu , it quiets nans)
				u64 w = (u32)rt_host_saved(frame, loc & 0xFF);
				ev_fflds(&v, &w, 0);
				slot_st(sm_slot(e[i]), v);
				break;
			}
			case SMK_CMP: {
				//(they come last , their operands' slots are right)
				u32 a = (u32)slot_ld(loc & 0xFF), b = sm_slot(e[i + 1]), so = (loc >> 10) & 3;
				if (!((loc >> 9) & 1))
					b = (u32)slot_ld(b);
				bool lt = (loc >> 8) & 1 ? a < b : (s32)a < (s32)b;
				v = lt ? 8 : a == b ? 2
				                    : 4;
				slot_st(sm_slot(e[i]), v | (so == 2 ? slot_ld(S_SO) & 1 : so));
				i++;
				break;
			}
			case SMK_SPILL:
				memcpy(&v, frame + RT_SPILL_OFS + 8 * loc, 8);
				slot_st(sm_slot(e[i]), v);
				break;
			}
		}
	}
	c->pc = c->npc = gpc;
	return out(RT_TIME, EK_EVENT);
}

uintptr_t rt_c_stale(const u8* rec)
{
	gc_context* c = gc_ctx();
	u32 bi = rd32(rec);
	rt_st.stale++;
	rt_retire(bi);
	c->pc = c->npc = rt.blk[bi].gpc;
	return out(RT_MISS, EK_FIXED);
}

//---- emission ----
bool rt_begin(rt_bld& b, const nfn& f, u32 rfl)
{
	memset(&b.cb, 0, sizeof(b.cb));
	b.f = &f;
	b.rfl = rfl;
	b.ntail = 0;
	b.nexit = 0;
	b.bad = 1;
	b.rgn = 0;
	b.blk = 0xFFFFFFFF;
	if (!rt.ready || !f.ng)
		return false;
	//guest code in ram only (the table , the entry check)
	for (u32 i = 0; i < f.ng; i++)
		if (mem_ram_pa(f.g[i].gpc, 4) == 0xFFFFFFFF)
			return false;
	if (rfl != rt.rfl)
	{
		rt_flush();
		rt.rfl = rfl;
	}
	if (RT_TCB_SIZE - rt.used < RT_MINROOM || rt.nblk + 1 >= RT_MAXBLK || rt.nrec + f.nn >= RT_MAXREC || rt.nwd + f.ng >= RT_MAXWD || rt.nsite + f.nn >= RT_MAXSITE || rt.nsm + f.npool + 1 >= RT_MAXSM || rt.nfm + f.nn >= RT_MAXFM)
		rt_flush();
	if (rt.flush_pend)
		return false;
	b.bad = 0;
	b.blk = rt.nblk;
	b.rec0 = rt.nrec;
	b.wd0 = rt.nwd;
	b.site0 = rt.nsite;
	b.sm0 = rt.nsm;
	b.fm0 = rt.nfm;
	u8* p = rt.tcb + rt.used;
	cb_init(b.cb, p, RT_TCB_SIZE - rt.used, (u64)(uintptr_t)p);
	//the words it was compiled from , the stale record and the entry check of them (b.pre : the entry)
	for (u32 i = 0; i < f.ng; i++)
		rt.wd[rt.nwd++] = ((u64)mem_ram_pa(f.g[i].gpc, 4) << 32) | f.g[i].word;
	b.pre = 0;
	rt_host_entry(b);
	return true;
}

//NGC_JIT_PERFMAP=1 : /tmp/perf-<pid>.map , a line a block (perf report names translated code by its guest pc)
static FILE* pm;
bool rt_perfmap_on()
{
	static int on = -1;
	if (on < 0)
	{
		const char* e = getenv("NGC_JIT_PERFMAP");
		on = e && *e && *e != '0';
		if (on)
		{
			char n[64];
			snprintf(n, sizeof(n), "/tmp/perf-%d.map", (int)getpid());
			pm = fopen(n, "w");
			on = pm != 0;
		}
	}
	return on != 0;
}

void rt_perfmap_line(const u8* at, u32 bytes, const char* what, u32 pc)
{
	if (!rt_perfmap_on())
		return;
	fprintf(pm, "%llx %x %s_%08X\n", (unsigned long long)(uintptr_t)at, bytes, what, pc);
	fflush(pm);
}
void rt_perfmap_stubs()
{
	if (!rt_perfmap_on())
		return;
	const struct
	{
		const u8* p;
		const char* n;
	} s[] = { { rt.s_enter, "enter" }, { rt.s_toc, "toc" }, { rt.s_link, "link" }, { rt.s_disp, "disp" }, { rt.s_dispf, "dispf" }, { rt.s_cont, "cont" }, { rt.s_time, "time" }, { rt.s_stale, "stale" }, { rt.s_fmslow, "fmslow" }, { rt.s_evall, "evall" }, { rt.s_gpb, "gpburst" }, { rt.s_gpmiss, "gpmiss" } };
	for (const auto& a : s)
	{
		//up to the next one (not every host has all of them)
		const u8* e = rt.tcb + rt.stub_end;
		if (a.p < rt.tcb || a.p >= e)
			continue;
		for (const auto& b : s)
			if (b.p > a.p && b.p < e)
				e = b.p;
		fprintf(pm, "%llx %x stub_%s\n", (unsigned long long)(uintptr_t)a.p, (u32)(e - a.p), a.n);
	}
	fflush(pm);
}

static void perfmap(const jblock& j)
{
	if (!rt_perfmap_on())
		return;
	fprintf(pm, "%llx %x %c_%08X_%u\n", (unsigned long long)(uintptr_t)j.code, j.len, j.rgn ? 'r' : 'g', j.gpc, j.ng);
	fflush(pm);
}

jblock* rt_end(rt_bld& b)
{
	if (b.bad || b.cb.oflow || !rt.ready)
	{
		rt_abort(b);
		return 0;
	}
	rt_host_tails(b);
	if (b.rgn && rt.nrgn == RT_MAXRGN)
	{
		u32 k = 0;
		for (u32 i = 0; i < rt.nrgn; i++)
			if (!rt.blk[rt.rgn[i]].dead)
				rt.rgn[k++] = rt.rgn[i];
		rt.nrgn = k;
	}
	if (b.cb.oflow || (b.rgn && rt.nrgn == RT_MAXRGN))
	{
		rt_abort(b);
		return 0;
	}
	const nfn& f = *b.f;
	u32 entry = b.pre;
	jblock& j = rt.blk[b.blk];
	memset(&j, 0, sizeof(j));
	j.gpc = f.g[0].gpc;
	j.mtag = f.mtag;
	j.rfl = (u8)b.rfl;
	j.code = b.cb.p + entry;
	j.len = b.cb.len - entry;
	j.pre = (u16)entry;
	j.ng = f.ng;
	j.nexit = (u16)(rt.nsite - b.site0);
	j.pa = mem_ram_pa(j.gpc, 4);
	j.w0 = b.wd0;
	j.s0 = b.site0;
	j.fm0 = b.fm0;
	j.nfm = rt.nfm - b.fm0;
	j.rgn = b.rgn;
	j.lo = 0xFFFFFFFF;
	for (u32 i = 0; i < f.ng; i++)
	{
		u32 a = (u32)(rt.wd[j.w0 + i] >> 32);
		j.lo = a < j.lo ? a : j.lo;
		j.hi = a + 4 > j.hi ? a + 4 : j.hi;
	}
	if (j.rgn)
	{
		rt.rgn[rt.nrgn++] = b.blk;
		for (u32 i = 0; i < f.ng; i++)
		{
			u32 p = (u32)(rt.wd[j.w0 + i] >> (32 + GMEM_PAGE_SHIFT));
			rt.rgnpg[p >> 5] |= 1u << (p & 31);
		}
		rt_st.regions++;
	}
	rt.nblk = b.blk + 1;
	perfmap(j);
	//the alignment pad traps too (past the mmap's filled steps it would be zero)
	u32 lo = (u32)(b.cb.p - rt.tcb);
	rt.used += (b.cb.len + 15) & ~15u;
	rt_tcb_wrote(rt.used);
	rt_tcb_trap(lo + b.cb.len, rt.used);
	//the whole block (table , record , body , tails , records) before anything can run it
	rt_iflush(b.cb.p, b.cb.len);
	//one block per (pc , mtag) : the new one wins
	jblock* old = rt_lookup(j.gpc, j.mtag);
	if (old)
		rt_retire((u32)(old - rt.blk));
	j.next = rt.tab[j.pa >> 2];
	rt.tab[j.pa >> 2] = b.blk + 1;
	if (!j.rgn && f.ng > rt.maxng)
		rt.maxng = f.ng;
	for (u32 i = 0; i < f.ng; i++)
		gmem_code_mark((u32)(rt.wd[j.w0 + i] >> 32), 4);
	rt_st.blocks++;
	rt_st.tcb_used = rt.used;
	b.bad = 1;//one rt_end per rt_begin
	return &j;
}

void rt_abort(rt_bld& b)
{
	if (!rt.ready || b.blk != rt.nblk)
		return;
	rt.nrec = b.rec0;
	rt.nwd = b.wd0;
	rt.nsite = b.site0;
	rt.nsm = b.sm0;
	rt.nfm = b.fm0;
	//what it wrote back to the trap (the next block may be shorter)
	if (b.cb.p)
	{
		u32 lo = (u32)(b.cb.p - rt.tcb);
		u32 n = b.cb.len < b.cb.cap ? b.cb.len : b.cb.cap;
		rt_tcb_wrote(lo + n);
		rt_tcb_trap(lo, lo + n);
	}
	b.bad = 1;
}

bool rt_ran(u32 pc, u32 mtag)
{
	jblock* b = rt_lookup(pc, mtag);
	return b && rt_words_same(*b, 0, b->ng);
}

#else

void rt_inval(u32 pa, u32 len)
{
	rt_st.invals++;
}

void rt_icfi()
{
	rt_st.icfi++;
}

jblock* rt_lookup(u32 pc, u32 mtag)
{
	return 0;
}

jblock* rt_find_host(const void* p)
{
	return 0;
}

bool rt_ran(u32 pc, u32 mtag)
{
	return false;
}

bool rt_begin(rt_bld& b, const nfn& f, u32 rfl)
{
	memset(&b.cb, 0, sizeof(b.cb));
	b.f = &f;
	b.rfl = rfl;
	b.ntail = 0;
	b.nexit = 0;
	b.bad = 1;
	return false;
}

jblock* rt_end(rt_bld& b)
{
	return 0;
}

void rt_abort(rt_bld& b)
{
}

#endif
