#include "mem.h"
#include "gpipe.h"
#include "l2cache.h"
#include "gc/mmio.h"
#include "gc/gc_config.h"
#include "gc/cp/cp.h"
#include "gc/gx/gx.h"
#include "gc/gx/gx_note.h"
#include "gc/pe/pe.h"
#include "gc/vi/vi.h"
#include "gc/pi/pi.h"
#include "gc/mi/mi.h"
#include "gc/dsp/dsp.h"
#include "gc/di/di.h"
#include "gc/si/si.h"
#include "gc/exi/exi.h"
#include "gc/ai/ai.h"
#ifdef __ARM_NEON
#include <arm_neon.h>
#endif

//write gather pipe , bursts go to the pi fifo , the cp (gc/gx) reads them when linked
template<u32 sz>
void GX_FIFO_Write(u32 addr, u32 data)
{
	if (sz == 1)
		gp_append<u8>((u8)data);
	else if (sz == 2)
		gp_append<u16>((u16)data);
	else
		gp_append<u32>(data);
}

//32 bytes , inline (gcc calls memcpy for them on arm)
static INLINE void burst_copy(void* d, const void* s)
{
#ifdef __ARM_NEON
	uint8x16_t a = vld1q_u8((const u8*)s), b = vld1q_u8((const u8*)s + 16);
	vst1q_u8((u8*)d, a);
	vst1q_u8((u8*)d + 16, b);
#else
	memcpy(d, s, GP_BURST);
#endif
}

//in the ring : the pi / cp hear of the full bursts , bytes past them
static u32 gp_publish(gc_context* c)
{
	u32 w = c->gp_wptr, n = c->gp_fill - GP_RING - w, k = n / GP_BURST;
	if (k)
	{
		//(gp_arm : no burst at end , none past ram)
		c->pi.fifo_wptr += k * GP_BURST;
		c->gp_bursts += k;
		c->gp_wptr = w + k * GP_BURST;
		gmem_dirty(w, k * GP_BURST);
		gx_fifo_written_n(k);
	}
	return n % GP_BURST;
}

void gp_settle()
{
	gc_context* c = gc_ctx();
#if NGC_AOT_RUN
	if (!c->gp_lim)
		gp_hold_end();
#endif
	gx_note_end(c->gp_fill);
	if (!gp_in_ring(c))
		return;
	u32 n = gp_publish(c);
	if (n)
		memcpy(gp_ptr(c, 0, n), gptr(c->gp_wptr, n), n);
	c->gp_fill = n;
	c->gp_lim = GP_BURST;
	gx_note_pos();
}

//how far the ring can be written from the pi's wptr (all bursts there were published) , in gp_lim , false : not far enough
static bool gp_arm(gc_context* c)
{
	if (HOST_BIG_ENDIAN || !gc_cfg.gx_relaxed)
		return false;
	const pi_state* p = &c->pi;
	u32 w = p->fifo_wptr & PI_FIFO_ADDR, n = GP_BATCH + GP_OVER / GP_BURST;
	//the burst at end wraps , a wptr past it goes on
	if (w <= p->fifo_end && (p->fifo_end - w) / GP_BURST < n)
		n = (p->fifo_end - w) / GP_BURST;
	u32 room = w < RAM_SIZE ? (RAM_SIZE - w) / GP_BURST : 0;
	if (room < n)
		n = room;
	if (n)
		n = gx_fifo_credit(n);
	if (n * GP_BURST < GP_ARM_MIN)
		return false;
	c->gp_wptr = w;
	c->gp_lim = GP_RING + w + n * GP_BURST - GP_OVER;
	return true;
}

//one burst , seen by the pi and the cp at once
static void burst_1(gc_context* c)
{
	pi_state* p = &c->pi;
	u32 wptr = p->fifo_wptr & PI_FIFO_ADDR;

	//room in the cp ring first (back pressure) , then the bytes , then the cp sees them
	gx_fifo_reserve();
	//buffer bytes [0,32) -> ram [wptr,wptr+32) , same layout , one copy
	if (wptr <= RAM_SIZE - GP_BURST)
	{
		burst_copy(gptr(wptr, GP_BURST), gp_ptr(c, 0, GP_BURST));
		//not a cpu store to that address , code invalidation has to hear about it
		gmem_dirty(wptr, GP_BURST);
	}
	else
		EMUWARN("gather pipe burst to 0x%08X , not ram", wptr);

	//end is the last burst slot (inclusive , as on hw) , wrapping sets the wrap flag . only the burst at end
	//wraps , a wptr past it goes on (measured , PI_FIFO_ADDR wide)
	if (wptr == p->fifo_end)
		p->fifo_wptr = p->fifo_base | PI_FIFO_WRAP;
	else
		p->fifo_wptr = (p->fifo_wptr & PI_FIFO_WRAP) | ((wptr + GP_BURST) & PI_FIFO_ADDR);
	gx_fifo_written();
	c->gp_bursts++;
}

void gp_burst()
{
	gc_context* c = gc_ctx();
#if NGC_AOT_RUN
	if (!c->gp_lim)
	{
		gp_hold_end();
		return;
	}
#endif
	if (gp_in_ring(c))
	{
		u32 n = gp_publish(c);
		if (gp_arm(c))
			return;
		if (n)
			memcpy(gp_ptr(c, 0, n), gptr(c->gp_wptr, n), n);
		c->gp_fill = n;
		c->gp_lim = GP_BURST;
		gx_note_pos();
		return;
	}
	while (c->gp_fill >= GP_BURST)
	{
		u32 n = c->gp_fill;
		if (gp_arm(c))
		{
			memcpy(gptr(c->gp_wptr, n), gp_ptr(c, 0, n), n);
			c->gp_fill = GP_RING + c->gp_wptr + n;
			gx_note_pos();
			return;
		}
		burst_1(c);
		//move the bytes that crossed down
		u32 left = n - GP_BURST;
		if (left)
			memmove(gp_ptr(c, 0, left), gp_ptr(c, GP_BURST, left), left);
		c->gp_fill = left;
	}
	gx_note_pos();
}

void gp_reset()
{
	gc_context* c = gc_ctx();
	c->gp_fill = 0;
	c->gp_bursts = 0;
	c->gp_lim = GP_BURST;
	memset(c->gp_buf, 0, sizeof(c->gp_buf));
}

//0xCC00xxxx / 0x0C00xxxx , per block , off relative to the block
static INLINE u32 regs_read(u32 addr, u32 sz)
{
	u32 off = addr & 0xFFF;
	switch (addr & 0xF000)
	{
	case 0x0000:
		return cp_read(off, sz);
	case 0x1000:
		return pe_read(off, sz);
	case 0x2000:
		return vi_read(off, sz);
	case 0x3000:
		return pi_read(off, sz);
	case 0x4000:
		return mi_read(off, sz);
	case 0x5000:
		return dsp_read(off, sz);
	case 0x6000:
		off &= 0x3FF;
		switch (addr & 0xC00)
		{
		case 0x000:
			return di_read(off, sz);
		case 0x400:
			return si_read(off, sz);
		case 0x800:
			return exi_read(off, sz);
		default:
			return ai_read(off, sz);
		}
	case 0x8000:
		//the fifo is write only
		mmio_unknown(MMIO_GP, off, sz, false, 0);
		return 0;
	}
	mmio_unknown(MMIO_NONE, addr & 0xFFFF, sz, false, 0);
	return 0;
}

static INLINE void regs_write(u32 addr, u32 v, u32 sz)
{
	u32 off = addr & 0xFFF;
	switch (addr & 0xF000)
	{
	case 0x0000:
		cp_write(off, v, sz);
		return;
	case 0x1000:
		pe_write(off, v, sz);
		return;
	case 0x2000:
		vi_write(off, v, sz);
		return;
	case 0x3000:
		pi_write(off, v, sz);
		return;
	case 0x4000:
		mi_write(off, v, sz);
		return;
	case 0x5000:
		dsp_write(off, v, sz);
		return;
	case 0x6000:
		off &= 0x3FF;
		switch (addr & 0xC00)
		{
		case 0x000:
			di_write(off, v, sz);
			return;
		case 0x400:
			si_write(off, v, sz);
			return;
		case 0x800:
			exi_write(off, v, sz);
			return;
		default:
			ai_write(off, v, sz);
			return;
		}
	case 0x8000:
		if (sz == 1)
			GX_FIFO_Write<1>(addr, v);
		else if (sz == 2)
			GX_FIFO_Write<2>(addr, v);
		else
			GX_FIFO_Write<4>(addr, v);
		return;
	}
	mmio_unknown(MMIO_NONE, addr & 0xFFFF, sz, true, v);
}

template<u32 sz>
u32 ReadMem_regs(u32 addr)
{
	u32 v = regs_read(addr, sz);
	if (mmio_trace)
		printf("mmio: r%u 0x%08X = 0x%X\n", sz * 8, addr, v);
	return v;
}

template<u32 sz>
void WriteMem_regs(u32 addr, u32 data)
{
	if (mmio_trace)
		printf("mmio: w%u 0x%08X = 0x%X\n", sz * 8, addr, data);
	regs_write(addr, data, sz);
}

//efb cpu peek/poke aperture , the gx backend answers (after the gx side is synced)
template<u32 sz>
u32 ReadMem_efb(u32 addr)
{
	return gx_efb_read(addr, sz);
}

template<u32 sz>
void WriteMem_efb(u32 addr, u32 data)
{
	gx_efb_write(addr, data, sz);
}

//do default memmap ;)
//ram (0x0/0x8/0xC 24MB) is gmem , mem_ram_pa , never gets to the handlers
void mem_map_defualt()
{
	//0xc8000000 Embedded Framebuffer (EFB) , 0x08000000 physical , x << 2 | y << 12 , z buffer at +0x400000
	_vmem_handler efb_rw = _vmem_register_handler_Template(ReadMem_efb, WriteMem_efb);
	_vmem_map_handler(efb_rw, 0xC800, 0xC87F);
	_vmem_map_handler(efb_rw, 0x0800, 0x087F);

	//0xCC000000     Hardware registers , 0x0C000000 physical
	_vmem_handler reg_rw = _vmem_register_handler_Template(ReadMem_regs, WriteMem_regs);
	_vmem_map_handler(reg_rw, 0xCC00, 0xCC00);
	_vmem_map_handler(reg_rw, 0x0C00, 0x0C00);

	//0xe0000000 0xe0003fff 16k L2 Cache (locked cache , l2cache.cpp)
	l2c_map();
	//0xfff00000   1MB IPL (mapped here at bootup)
}

//init/reset/term
bool mem_init()
{
	fverify(gmem_init());

	_vmem_reset();
	return true;
}

void mem_reset()
{
	g_fill(0, 0, RAM_SIZE);
	gp_reset();
	l2c_reset();
	_vmem_reset();
	mem_map_defualt();
}

void mem_term()
{
	_vmem_term();
	gmem_term();
}

//slow path , ram that straddles the end goes a byte at a time
static u64 slow_rbytes(u32 ea, u32 n)
{
	u64 rv = 0;
	for (u32 i = 0; i < n; i++)
		rv = (rv << 8) | mem_slow_r8(ea + i);
	return rv;
}
static void slow_wbytes(u32 ea, u64 v, u32 n)
{
	for (u32 i = 0; i < n; i++)
		mem_slow_w8(ea + i, (u8)(v >> ((n - 1 - i) * 8)));
}
#define slow_straddle(ea) (mem_ram_pa(ea,1)!=0xFFFFFFFF)

u32 mem_io_timed;

//ram w/ two views (gmem.h) : the queued maintenance first (the guest's order) , 0xC the write combining view , a
//barrier after its stores (the cached view's next access , the core's reads see them)
static INLINE bool uc_seg(u32 ea)
{
	gmem_cm_flush();
	return gmem_uc && (ea >> 29) == 6;
}
template<typename T>
static T uc_r(u32 pa)
{
	T v;
	memcpy(&v, gptr_uc(pa, sizeof(T)), sizeof(T));
	return v;
}
template<typename T>
static void uc_w(u32 pa, T v)
{
	memcpy(gptr_uc(pa, sizeof(T)), &v, sizeof(T));
	gmem_uc_barrier();
	//code written here needs no dcbst , the lazy icfi (rt_icfi) hears of it this way
	gmem_dirty(pa, sizeof(T));
}

u8 mem_slow_r8(u32 ea)
{
	u32 pa = mem_ram_pa(ea, 1);
	if (pa != 0xFFFFFFFF)
		return uc_seg(ea) ? uc_r<u8>(pa) : g_r8(pa);
	return (u8)_vmem_RF8[_vmem_MemInfo[ea >> 16]](ea);
}
u16 mem_slow_r16(u32 ea)
{
	u32 pa = mem_ram_pa(ea, 2);
	if (pa != 0xFFFFFFFF)
		return uc_seg(ea) ? uc_r<u16>(pa) : g_r16(pa);
	if (slow_straddle(ea))
		return (u16)slow_rbytes(ea, 2);
	return (u16)_vmem_RF16[_vmem_MemInfo[ea >> 16]](ea);
}
u32 mem_slow_r32(u32 ea)
{
	u32 pa = mem_ram_pa(ea, 4);
	if (pa != 0xFFFFFFFF)
		return uc_seg(ea) ? uc_r<u32>(pa) : g_r32(pa);
	if (slow_straddle(ea))
		return (u32)slow_rbytes(ea, 4);
	return _vmem_RF32[_vmem_MemInfo[ea >> 16]](ea);
}
//mmio has no 64 bit regs , hi word first
u64 mem_slow_r64(u32 ea)
{
	u32 pa = mem_ram_pa(ea, 8);
	if (pa != 0xFFFFFFFF)
		return uc_seg(ea) ? uc_r<u64>(pa) : g_r64(pa);
	if (slow_straddle(ea))
		return slow_rbytes(ea, 8);
	return ((u64)mem_slow_r32(ea) << 32) | mem_slow_r32(ea + 4);
}

void mem_slow_w8(u32 ea, u8 v)
{
	u32 pa = mem_ram_pa(ea, 1);
	if (pa != 0xFFFFFFFF)
		uc_seg(ea) ? uc_w<u8>(pa, v) : g_w8(pa, v);
	else
		_vmem_WF8[_vmem_MemInfo[ea >> 16]](ea, v);
}
void mem_slow_w16(u32 ea, u16 v)
{
	u32 pa = mem_ram_pa(ea, 2);
	if (pa != 0xFFFFFFFF)
		uc_seg(ea) ? uc_w<u16>(pa, v) : g_w16(pa, v);
	else if (slow_straddle(ea))
		slow_wbytes(ea, v, 2);
	else
		_vmem_WF16[_vmem_MemInfo[ea >> 16]](ea, v);
}
void mem_slow_w32(u32 ea, u32 v)
{
	u32 pa = mem_ram_pa(ea, 4);
	if (pa != 0xFFFFFFFF)
		uc_seg(ea) ? uc_w<u32>(pa, v) : g_w32(pa, v);
	else if (slow_straddle(ea))
		slow_wbytes(ea, v, 4);
	else
		_vmem_WF32[_vmem_MemInfo[ea >> 16]](ea, v);
}
//the gather pipe takes 64 bit stores whole (stfd , psq_st) , other mmio gets hi word first
void mem_slow_w64(u32 ea, u64 v)
{
	u32 pa = mem_ram_pa(ea, 8);
	if (pa != 0xFFFFFFFF)
		uc_seg(ea) ? uc_w<u64>(pa, v) : g_w64(pa, v);
	else if (slow_straddle(ea))
		slow_wbytes(ea, v, 8);
	else if (gp_hit(ea))
		gp_append<u64>(v);
	else
	{
		mem_slow_w32(ea, (u32)(v >> 32));
		mem_slow_w32(ea + 4, (u32)v);
	}
}

bool IsOnRam(u32 address)
{
	return mem_ram_pa(address, 1) != 0xFFFFFFFF;
}
u32 GetRamPageFromAddress(u32 RamAddress)
{
	verify(IsOnRam(RamAddress));
	return (RamAddress & RAM_MASK) / PAGE_SIZE;
}