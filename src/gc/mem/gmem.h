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

//bulk , src/dst are in guest byte order
void g_copy_in(u32 pa, const void* src, u32 len);
void g_copy_out(void* dst, u32 pa, u32 len);
static INLINE void g_fill(u32 pa, u8 v, u32 len)
{
	memset(gptr(pa, len), v, len);
	gmem_dirty(pa, len);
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
