#pragma once
#include "types.h"

//guest memory , one allocation , one base pointer
//le hosts : guest physical space is stored byte reversed below mem_base , mem_base=ram_top-4
//           an N byte be access at pa is one native access at mem_base-pa+(4-N) , no bswaps
//           (u32 base-pa , u16 base-pa+2 , u8 base-pa+3 , u64 base-pa-4) , unaligned is fine too
//be hosts : forward , mem_base is the start of ram , access at mem_base+pa
//the emulator context (gc_context.h) is in the same allocation , above base on le , below on be
//nothing outside gmem may compute host addresses of guest ram

#define RAM_SIZE (24*1024*1024)
#define RAM_MASK ((32*1024*1024)-1)

//gc physical space , reserved as one window when the host can (fastmem) . A32 jit hosts : 2 gb , ea
//w/o its top bit (gmem_ea_mask , a bic in the jit , design sec. 15.1) : 0x0 / 0x8 in the low gb , 0x4 / 0xC in the high
//one (unmapped : the slow path knows the uncached segment) ; 1 gb when 2 aren't free in one piece , ea w/o its top two
//bits , 0xC is 0x8 then . a guard below it (an access at its last pa of up to 8 bytes reaches under the window) . the
//window maps ram only , the rest is PROT_NONE
#if defined(__arm__) && !defined(__aarch64__) && NGC_FASTMEM_WINDOW
#define GMEM_WINDOW_SIZE (2048u*1024*1024)
#define GMEM_WINDOW_MIN (1024u*1024*1024)
#else
#define GMEM_WINDOW_SIZE (512u*1024*1024)
#define GMEM_WINDOW_MIN GMEM_WINDOW_SIZE
#endif
#define GMEM_GUARD (64*1024)

//bytes reserved for gc_context (gc/gc_context.h , gc_ctx())
#define GC_CTX_SIZE 0x8000

extern u8* mem_base;

//host pointer to the lowest host byte of guest [pa,pa+n) , pa+n<=RAM_SIZE
#if HOST_BIG_ENDIAN
static INLINE u8* gptr(u32 pa, u32 n)
{
	return mem_base + pa;
}
#else
static INLINE u8* gptr(u32 pa, u32 n)
{
	return mem_base + 4 - n - pa;
}
#endif

//single accesses , memcpy so its alias/alignment safe (one ldr/str on armv7 , mov on x86)
static INLINE u8 g_r8(u32 pa)
{
	return *gptr(pa, 1);
}
static INLINE u16 g_r16(u32 pa)
{
	u16 v;
	memcpy(&v, gptr(pa, 2), 2);
	return v;
}
static INLINE u32 g_r32(u32 pa)
{
	u32 v;
	memcpy(&v, gptr(pa, 4), 4);
	return v;
}
#if defined(__LP64__) || defined(_WIN64)
static INLINE u64 g_r64(u32 pa)
{
	u64 v;
	memcpy(&v, gptr(pa, 8), 8);
	return v;
}
#else
//32 bit hosts , two words straight into the result regs (a u64 memcpy goes through the stack)
static INLINE u64 g_r64(u32 pa)
{
	u32 w0, w1;
	u8* p = gptr(pa, 8);
	memcpy(&w0, p, 4);
	memcpy(&w1, p + 4, 4);
#if HOST_BIG_ENDIAN
	return ((u64)w0 << 32) | w1;
#else
	return ((u64)w1 << 32) | w0;
#endif
}
#endif

static INLINE void g_w8(u32 pa, u8 v)
{
	*gptr(pa, 1) = v;
}
static INLINE void g_w16(u32 pa, u16 v)
{
	memcpy(gptr(pa, 2), &v, 2);
}
static INLINE void g_w32(u32 pa, u32 v)
{
	memcpy(gptr(pa, 4), &v, 4);
}
#if defined(__LP64__) || defined(_WIN64)
static INLINE void g_w64(u32 pa, u64 v)
{
	memcpy(gptr(pa, 8), &v, 8);
}
#else
static INLINE void g_w64(u32 pa, u64 v)
{
	u32 hi = (u32)(v >> 32), lo = (u32)v;
	u8* p = gptr(pa, 8);
#if HOST_BIG_ENDIAN
	memcpy(p, &hi, 4);
	memcpy(p + 4, &lo, 4);
#else
	memcpy(p, &lo, 4);
	memcpy(p + 4, &hi, 4);
#endif
}
#endif

//code invalidation : ram written by something other than a cpu store (dma , loaders , efb copies , g_copy_in /
//g_fill) . pages the dynarec translated from (gmem_code_mark) are recorded in an atomic bitmap , any thread ;
//the cpu thread drains it at its dispatcher (gmem_dirty_drain -> cpu_if.inval) . cheap w/o translated code
#define GMEM_PAGE_SHIFT 12
#define GMEM_PAGES (RAM_SIZE >> GMEM_PAGE_SHIFT)
extern u32 gmem_code_any;
extern u32 gmem_code[GMEM_PAGES / 32];//a bit per page w/ translated code
void gmem_dirty_pages(u32 pa, u32 len);
static INLINE void gmem_dirty(u32 pa, u32 len)
{
	if (__atomic_load_n(&gmem_code_any, __ATOMIC_RELAXED))
		gmem_dirty_pages(pa, len);
}
//dynarec , cpu thread : pages [pa , pa+len) hold translated code / no page does
void gmem_code_mark(u32 pa, u32 len);
//a page of [pa , pa+len) (ram) has translated code
bool gmem_code_in(u32 pa, u32 len);
void gmem_code_clear();
//true if a code page got dirty since the last drain
bool gmem_dirty_pending();
//calls inval(page pa , page size) for every dirty code page and clears them , returns how many
u32 gmem_dirty_drain(void (*inval)(u32 pa, u32 len));

//the second view (docs/de10/DE10.md 3.1 , the clipper backend's window mode) : guest ram mapped twice , cached
//(mem_base , gptr : the cpu's cached accesses , ifetch , the emulated gp / cp) and write combining (gptr_uc : the
//cpu's uncached 0xC accesses , every dma : g_copy_in / g_copy_out / g_fill , gptr_dma) . same layout , the same
//bytes , a host cache in between that only the guest's dcbst / dcbf / dcbi keep straight (gmem_cm_*) . gmem_uc is
//the byte offset uc - cached , 0 w/ one view (everywhere else) ; gmem_fast the segments the inline paths (mem.h ,
//the jit's evm_t) take as ram : 0x51 (0x0 0x8 0xC) , 0x11 w/ two views (0xC through mem_slow_* , gptr_uc) , 0 while
//maintenance is queued (mem_slow_* runs it first : a load after a dcbi reads what's below , a store isn't dropped)
extern ptrdiff_t gmem_uc;
extern u32 gmem_fast;
#if NGC_AOT_RUN
void gmem_fast_ctx();//gc_reset : what native code has in the context (gc/aot/aot_run.h AN_FAST , AN_GCODE)
#endif
static INLINE u8* gptr_uc(u32 pa, u32 n)
{
	return gptr(pa, n) + gmem_uc;
}
#define gptr_dma gptr_uc
//the two views : uc_lo the lowest host byte of the write combining view of [0 , RAM_SIZE) (0 : one view again) ;
//gmem_ram_lo the cached view's
u8* gmem_ram_lo();
void gmem_views(u8* uc_lo);
//two views set (gmem_ipl_begin's one view for a while doesn't count) : fastmem only where 0xC faults (gmem_ea_mask)
bool gmem_two_views();
//a barrier after write combining stores , before the cached view or another master reads (dsb on arm)
void gmem_uc_barrier();
//the hle ipl and the loaders (gc_reset , bootrom_boot) store as the ipl's cpu would : the cached view for
//everything in between (g_copy_in , g_fill too) , then all of ram flushed (cleaned and dropped) as the ipl leaves it
void gmem_ipl_begin();
void gmem_ipl_end();

//cache maintenance the guest drives (two views) : dcbst clean , dcbf flush , dcbi inv , queued (the next one merges
//w/ the last when it's the same op and adjacent) , run as one batch (gmem_cm_fn) at the guest's sync , before the
//clipper's doorbell , before the cpu's next ram access , a dcbz , an icbi or a write combining access (the guest's
//order kept) and when the queue fills . off
//(gmem_cm_fn 0) : nothing queued
#define GMEM_CM_CLEAN 1
#define GMEM_CM_INV 2
#define GMEM_CM_FLUSH 3
#define GMEM_CM_MAX 256
struct gmem_cr
{
	u32 pa, n, op;
};
extern void (*gmem_cm_fn)(const gmem_cr* r, u32 n);
extern u32 gmem_cm_n;
//fn 0 : off (what's queued runs on the old fn first)
void gmem_cm_set(void (*fn)(const gmem_cr* r, u32 n));
//an ea's line (ram only)
void gmem_cm_ea(u32 ea, u32 op);
void gmem_cm_add(u32 pa, u32 n, u32 op);
void gmem_cm_run();
static INLINE void gmem_cm_flush()
{
	if (__atomic_load_n(&gmem_cm_n, __ATOMIC_RELAXED))
		gmem_cm_run();
}
//a dma's writes to ram (di , aram , exi , the locked cache's) for the emulated gp , that reads through the cached view :
//on hw it reads memory , a game doesn't dcbi what only the gp reads . before : the lines flushed (one the dma has a
//part of keeps the cpu's bytes , none is written back over the dma's later) , after : dropped . one view , the ipl's
//stores : nothing
static INLINE void gmem_dma_pre(u32 pa, u32 n)
{
	if (gmem_uc)
	{
		gmem_cm_add(pa, n, GMEM_CM_FLUSH);
		gmem_cm_flush();
	}
}
static INLINE void gmem_dma_post(u32 pa, u32 n)
{
	if (gmem_uc)
	{
		gmem_cm_add(pa, n, GMEM_CM_INV);
		gmem_cm_flush();
	}
}
//stats : lines queued , ranges run , batches
struct gmem_cm_stats
{
	u64 lines, ranges, batches;
};
extern gmem_cm_stats gmem_cm_st;

//after a dma wrote the ddr3 (two views) : the simulated window's (fpga/sim/win_sim.h) , else 0
extern void (*gmem_dma_fn)(u32 pa, u32 n);
//bulk , src/dst are in guest byte order , dma : the write combining view
void g_copy_in(u32 pa, const void* src, u32 len);
void g_copy_out(void* dst, u32 pa, u32 len);
static INLINE void g_fill(u32 pa, u8 v, u32 len)
{
	if (gmem_uc)
		gmem_cm_flush();
	memset(gptr_uc(pa, len), v, len);
	if (gmem_uc)
	{
		gmem_uc_barrier();
		if (gmem_dma_fn)
			gmem_dma_fn(pa, len);
	}
	gmem_dirty(pa, len);
}
//dcbz : a line zeroed through the cached view (a cpu store , after the queued maintenance)
static INLINE void g_zline(u32 pa)
{
	gmem_cm_flush();
	memset(gptr(pa, 32), 0, 32);
	gmem_dirty(pa, 32);
}

//byte stream reader (gx fifo , xfb , ..) , walks a descending host pointer on le hosts
struct g_stream
{
	u8* p;
#if HOST_BIG_ENDIAN
	void init(u32 pa)
	{
		p = mem_base + pa;
	}
	u8* next(u32 n)
	{
		u8* rv = p;
		p += n;
		return rv;
	}
#else
	void init(u32 pa)
	{
		p = mem_base + 4 - pa;
	}
	u8* next(u32 n)
	{
		p -= n;
		return p;
	}
#endif
	u8 r8()
	{
		return *next(1);
	}
	u16 r16()
	{
		u16 v;
		memcpy(&v, next(2), 2);
		return v;
	}
	u32 r32()
	{
		u32 v;
		memcpy(&v, next(4), 4);
		return v;
	}
	u64 r64()
	{
		u64 v;
		memcpy(&v, next(8), 8);
		return v;
	}
	void skip(u32 n)
	{
		next(n);
	}
};

//effective -> physical , 0x0 (physical , msr.dr=0) , 0x8 (cached) , 0xC (uncached) segments
//0xE0000000+ (L2 , ipl) never aliases ram , ~0 if all n bytes aren't in ram
static INLINE u32 mem_ram_pa(u32 ea, u32 n)
{
	u32 pa = ea & 0x1FFFFFFF;
	if (((0x51 >> (ea >> 29)) & 1) && pa <= RAM_SIZE - n)
		return pa;
	return 0xFFFFFFFF;
}

//the inline paths' : 0xC goes to the slow path w/ two views (gmem_fast)
static INLINE u32 mem_fast_pa(u32 ea, u32 n)
{
	u32 pa = ea & 0x1FFFFFFF;
	if (((gmem_fast >> (ea >> 29)) & 1) && pa <= RAM_SIZE - n)
		return pa;
	return 0xFFFFFFFF;
}

//slow path , everything that isn't ram (mmio , gather pipe , unmapped) , takes any ea
//one entry per size/direction , dynarec thunks call these
//mem_io_timed : counts the mmio reads whose value is a function of the time , not only of what events did (vi beam
//position , ai sample counter , dsp csr's reset / init windows , the rtc) : the idle skip (jit/idle.h) doesn't skip
//a poll of one . every other register changes only when an event (or a store) changes it
extern u32 mem_io_timed;
u8 mem_slow_r8(u32 ea);
u16 mem_slow_r16(u32 ea);
u32 mem_slow_r32(u32 ea);
u64 mem_slow_r64(u32 ea);
void mem_slow_w8(u32 ea, u8 v);
void mem_slow_w16(u32 ea, u16 v);
void mem_slow_w32(u32 ea, u32 v);
void mem_slow_w64(u32 ea, u64 v);

//interpreter fetch
static INLINE u32 g_fetch32(u32 ea)
{
	u32 pa = mem_ram_pa(ea, 4);
	if (pa != 0xFFFFFFFF)
		return g_r32(pa);
	return mem_slow_r32(ea);
}

//alloc/free the window (or ram+context) , sets mem_base
bool gmem_init();
void gmem_term();
//true if the window got reserved (else just ram + context) , its size (0 : none)
bool gmem_has_window();
u32 gmem_window_size();
//the ea bits fastmem drops (A32) : ea & ~mask = the window offset
u32 gmem_ea_mask();
