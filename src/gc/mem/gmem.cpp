#include "gmem.h"
#include "gc/gc_context.h"
#include "gc/aot/aot_run.h"
#include <errno.h>

u8* mem_base;

static u8* gmem_block;
static size_t gmem_block_size;
//its size , 0 : none
static u32 gmem_window;

//context pages , GC_CTX_SIZE rounded to host pages
static size_t ctx_span()
{
	size_t ps = plat_page_size();
	return (GC_CTX_SIZE + ps - 1) & ~(ps - 1);
}

#if NGC_FASTMEM_WINDOW
//the biggest window that's free , PROT_NONE . on 32 bit hosts first thing in the process (a constructor before the c++
//ones , main , the heap's and the threads' maps : 2 gb in one piece is most of the address space) , gmem_init takes it
struct gmem_rsv
{
	u8* p;
	u32 win;
	//GMEM_WINDOW_SIZE's errno , 0 : it was free
	int err;
};
static gmem_rsv rsv;

static gmem_rsv window_reserve()
{
	gmem_rsv v = {};
	for (u32 win = GMEM_WINDOW_SIZE; win >= GMEM_WINDOW_MIN && !v.p; win >>= 1)
	{
		v.p = (u8*)plat_vmem_reserve(GMEM_GUARD + (size_t)win + ctx_span());
		v.win = v.p ? win : 0;
		if (!v.p && !v.err)
			v.err = errno ? errno : ENOMEM;
	}
	return v;
}

#if defined(__arm__) && !defined(__aarch64__)
__attribute__((constructor(101))) static void window_first()
{
	rsv = window_reserve();
}
#endif
#endif

//le : [guard][window/ram ... ram_top) [context) , base=ram_top-4
//be : [context) [base=ram ... window)
bool gmem_init()
{
	size_t ctx = ctx_span();
	gmem_window = 0;

#if NGC_FASTMEM_WINDOW
	//whole physical space (GMEM_WINDOW_SIZE , down to GMEM_WINDOW_MIN) + a guard below it , only ram + context are
	//committed , the rest stays PROT_NONE
	bool first = rsv.p != 0;
	gmem_rsv v = first ? rsv : window_reserve();
	rsv = {};
	if (v.err)
		printf("gmem : fastmem : can't reserve %u MB (%s)\n", GMEM_WINDOW_SIZE >> 20, strerror(v.err));
	if (v.p)
	{
		gmem_block = v.p;
		gmem_block_size = GMEM_GUARD + (size_t)v.win + ctx;
#if HOST_BIG_ENDIAN
		u8* commit = gmem_block;
		mem_base = gmem_block + ctx;
#else
		u8* ram_top = gmem_block + GMEM_GUARD + v.win;
		u8* commit = ram_top - RAM_SIZE;
		mem_base = ram_top - 4;
#endif
		if (plat_vmem_commit(commit, RAM_SIZE + ctx))
		{
			gmem_window = v.win;
			printf("gmem : fastmem : %u MB reserved at %p%s%s\n", v.win >> 20, gmem_block, first ? " , at startup" : "",
			       v.win < GMEM_WINDOW_SIZE ? " (the smaller window : no fastmem w/ --clipper-mem window)" : "");
			return true;
		}
		printf("gmem : fastmem : can't commit ram in the %u MB window (%s)\n", v.win >> 20, strerror(errno));
		plat_vmem_release(gmem_block, gmem_block_size);
	}
	printf("gmem : fastmem : no window , every access checked\n");
#endif

	//just ram + context , same base arithmetic
	gmem_block_size = RAM_SIZE + ctx;
	gmem_block = (u8*)plat_page_alloc(gmem_block_size);
	if (!gmem_block)
		return false;
#if HOST_BIG_ENDIAN
	mem_base = gmem_block + ctx;
#else
	mem_base = gmem_block + RAM_SIZE - 4;
#endif
	return true;
}

void gmem_term()
{
	//(a stop's signal may look for the context)
	mem_base = 0;
	if (gmem_block)
	{
		if (gmem_window)
			plat_vmem_release(gmem_block, gmem_block_size);
		else
			plat_page_free(gmem_block, gmem_block_size);
	}
	gmem_block = 0;
	gmem_window = 0;
}

bool gmem_has_window()
{
	return gmem_window != 0;
}

u32 gmem_window_size()
{
	return gmem_window;
}

u32 gmem_ea_mask()
{
	return gmem_window >= 0x80000000u ? 0x80000000u : 0xC0000000u;
}

//code pages (cpu thread writes , any thread reads) , dirty code pages (any thread sets , cpu thread drains)
u32 gmem_code_any;
u32 gmem_code[GMEM_PAGES / 32];
static u32 gmem_dirty_bits[GMEM_PAGES / 32];
static u32 gmem_dirty_any;

void gmem_dirty_pages(u32 pa, u32 len)
{
	if (!len || pa >= RAM_SIZE)
		return;
	u32 last = pa + len - 1;
	if (last >= RAM_SIZE)
		last = RAM_SIZE - 1;
	for (u32 p = pa >> GMEM_PAGE_SHIFT; p <= last >> GMEM_PAGE_SHIFT; p++)
	{
		u32 b = 1u << (p & 31);
		if (__atomic_load_n(&gmem_code[p >> 5], __ATOMIC_RELAXED) & b)
		{
			__atomic_fetch_or(&gmem_dirty_bits[p >> 5], b, __ATOMIC_RELEASE);
			__atomic_store_n(&gmem_dirty_any, 1, __ATOMIC_RELEASE);
#if NGC_AOT_RUN
			an_want();
#endif
		}
	}
}

void gmem_code_mark(u32 pa, u32 len)
{
	if (!len || pa >= RAM_SIZE)
		return;
	u32 last = pa + len - 1;
	if (last >= RAM_SIZE)
		last = RAM_SIZE - 1;
	for (u32 p = pa >> GMEM_PAGE_SHIFT; p <= last >> GMEM_PAGE_SHIFT; p++)
		__atomic_fetch_or(&gmem_code[p >> 5], 1u << (p & 31), __ATOMIC_RELAXED);
	__atomic_store_n(&gmem_code_any, 1, __ATOMIC_RELAXED);
}

bool gmem_code_in(u32 pa, u32 len)
{
	for (u32 p = pa >> GMEM_PAGE_SHIFT; p <= (pa + len - 1) >> GMEM_PAGE_SHIFT; p++)
		if (__atomic_load_n(&gmem_code[p >> 5], __ATOMIC_RELAXED) & (1u << (p & 31)))
			return true;
	return false;
}

void gmem_code_clear()
{
	__atomic_store_n(&gmem_code_any, 0, __ATOMIC_RELAXED);
	for (u32 i = 0; i < GMEM_PAGES / 32; i++)
		__atomic_store_n(&gmem_code[i], 0, __ATOMIC_RELAXED);
}

bool gmem_dirty_pending()
{
	return __atomic_load_n(&gmem_dirty_any, __ATOMIC_ACQUIRE) != 0;
}

u32 gmem_dirty_drain(void (*inval)(u32 pa, u32 len))
{
	if (!__atomic_exchange_n(&gmem_dirty_any, 0, __ATOMIC_ACQUIRE))
		return 0;
	u32 n = 0;
	for (u32 i = 0; i < GMEM_PAGES / 32; i++)
	{
		u32 w = __atomic_exchange_n(&gmem_dirty_bits[i], 0, __ATOMIC_ACQUIRE);
		while (w)
		{
			u32 b = __builtin_ctz(w);
			w &= w - 1;
			if (inval)
				inval((i * 32 + b) << GMEM_PAGE_SHIFT, 1u << GMEM_PAGE_SHIFT);
			n++;
		}
	}
	return n;
}

//---- the two views
void (*gmem_dma_fn)(u32 pa, u32 n);
ptrdiff_t gmem_uc;
u32 gmem_fast = 0x51;
//the views' segments , gmem_fast w/ nothing queued
static u32 cm_fast = 0x51;
static void fast_set(u32 v)
{
	__atomic_store_n(&gmem_fast, v, __ATOMIC_RELAXED);
#if NGC_AOT_RUN
	//(before the guest's memory is there there is no context)
	if (mem_base)
		__atomic_store_n(&gc_ctx()->AN_FAST, v, __ATOMIC_RELAXED);
#endif
}
#if NGC_AOT_RUN
void gmem_fast_ctx()
{
	fast_set(gmem_fast);
	gc_ctx()->AN_GCODE = (u32)(uintptr_t)gmem_code;
}
#endif

u8* gmem_ram_lo()
{
	return gptr(RAM_SIZE - 1, 1) < gptr(0, 1) ? gptr(RAM_SIZE - 1, 1) : gptr(0, 1);
}

void gmem_views(u8* uc_lo)
{
	gmem_uc = uc_lo ? uc_lo - gmem_ram_lo() : 0;
	cm_fast = gmem_uc ? 0x11 : 0x51;
	fast_set(gmem_cm_n ? 0 : cm_fast);
}

bool gmem_two_views()
{
	return cm_fast != 0x51;
}

void gmem_uc_barrier()
{
#if defined(__arm__) || defined(__aarch64__)
	__asm__ volatile("dsb sy" ::: "memory");
#else
	__sync_synchronize();
#endif
}

static ptrdiff_t ipl_uc;
static u32 ipl_depth;

void gmem_ipl_begin()
{
	if (ipl_depth++)
		return;
	gmem_cm_flush();
	ipl_uc = gmem_uc;
	gmem_uc = 0;
}

void gmem_ipl_end()
{
	if (!ipl_depth || --ipl_depth)
		return;
	gmem_uc = ipl_uc;
	if (gmem_uc)
	{
		gmem_cm_add(0, RAM_SIZE, GMEM_CM_FLUSH);
		gmem_cm_flush();
	}
}

//---- cache maintenance , the queue (any thread : the cpu's ops and sync , the gx thread's doorbell)
void (*gmem_cm_fn)(const gmem_cr* r, u32 n);
u32 gmem_cm_n;
gmem_cm_stats gmem_cm_st;
static gmem_cr cm_q[GMEM_CM_MAX];
static plat_mutex* cm_mx;

static void cm_lock()
{
	plat_mutex_lock(cm_mx);
}

//the queue run , locked
static void cm_issue()
{
	if (!gmem_cm_n)
		return;
	gmem_cm_st.ranges += gmem_cm_n;
	gmem_cm_st.batches++;
	if (gmem_cm_fn)
		gmem_cm_fn(cm_q, gmem_cm_n);
	__atomic_store_n(&gmem_cm_n, 0, __ATOMIC_RELAXED);
	fast_set(cm_fast);
}

void gmem_cm_set(void (*fn)(const gmem_cr* r, u32 n))
{
	if (!cm_mx)
		cm_mx = plat_mutex_create();
	cm_lock();
	//what was queued for the old one
	cm_issue();
	gmem_cm_fn = fn;
	plat_mutex_unlock(cm_mx);
}

void gmem_cm_add(u32 pa, u32 n, u32 op)
{
	if (!gmem_cm_fn || !n || pa >= RAM_SIZE || !cm_mx)
		return;
	u32 lo = pa & ~31u, hi = n > RAM_SIZE - pa ? RAM_SIZE : (pa + n + 31) & ~31u;
	cm_lock();
	gmem_cm_st.lines += (hi - lo) >> 5;
	gmem_cr* l = gmem_cm_n ? &cm_q[gmem_cm_n - 1] : 0;
	//the same op , touching or overlapping the last range : one range
	if (l && l->op == op && lo <= l->pa + l->n && hi >= l->pa)
	{
		u32 e = l->pa + l->n > hi ? l->pa + l->n : hi;
		l->pa = l->pa < lo ? l->pa : lo;
		l->n = e - l->pa;
	}
	else
	{
		if (gmem_cm_n == GMEM_CM_MAX)
			cm_issue();
		cm_q[gmem_cm_n] = { lo, hi - lo, op };
		__atomic_store_n(&gmem_cm_n, gmem_cm_n + 1, __ATOMIC_RELAXED);
		//every ram access through mem_slow_* (it runs the queue first) until the queue ran
		fast_set(0);
	}
	plat_mutex_unlock(cm_mx);
}

void gmem_cm_ea(u32 ea, u32 op)
{
	u32 pa = mem_ram_pa(ea & ~31u, 32);
	if (pa != 0xFFFFFFFF)
		gmem_cm_add(pa, 32, op);
}

void gmem_cm_run()
{
	if (!cm_mx)
		return;
	cm_lock();
	cm_issue();
	plat_mutex_unlock(cm_mx);
}

//guest order bytes , reversed on le (8 at a time , a reversed u64 is a bswap) , the write combining view (dma)
void g_copy_in(u32 pa, const void* src, u32 len)
{
	//after the write , a drain in between must not see the old bytes as current
	u32 dpa = pa, dlen = len;
	if (gmem_uc)
		gmem_cm_flush();
#if HOST_BIG_ENDIAN
	memcpy(gptr_uc(pa, len), src, len);
#else
	const u8* s = (const u8*)src;
	u8* d = gptr_uc(pa, len) + len;
	while (len >= 8)
	{
		u64 v;
		memcpy(&v, s, 8);
		v = __builtin_bswap64(v);
		d -= 8;
		memcpy(d, &v, 8);
		s += 8;
		len -= 8;
	}
	while (len--)
		*--d = *s++;
#endif
	if (gmem_uc)
	{
		gmem_uc_barrier();
		if (gmem_dma_fn)
			gmem_dma_fn(dpa, dlen);
	}
	gmem_dirty(dpa, dlen);
}

void g_copy_out(void* dst, u32 pa, u32 len)
{
	//the guest's cleans before the dma reads
	if (gmem_uc)
		gmem_cm_flush();
#if HOST_BIG_ENDIAN
	memcpy(dst, gptr_uc(pa, len), len);
#else
	u8* d = (u8*)dst;
	const u8* s = gptr_uc(pa, len) + len;
	while (len >= 8)
	{
		u64 v;
		s -= 8;
		memcpy(&v, s, 8);
		v = __builtin_bswap64(v);
		memcpy(d, &v, 8);
		d += 8;
		len -= 8;
	}
	while (len--)
		*d++ = *--s;
#endif
}
