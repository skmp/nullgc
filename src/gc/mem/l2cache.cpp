#include "l2cache.h"
#include "mem.h"
#include "gc/gekko/spr.h"

static u8 l2c_buf[L2C_SIZE];

//host pointer to the lowest host byte of lc [o,o+n) , o+n<=L2C_SIZE
#if HOST_BIG_ENDIAN
static INLINE u8* lcptr(u32 o, u32 n)
{
	return l2c_buf + o;
}
#else
static INLINE u8* lcptr(u32 o, u32 n)
{
	return l2c_buf + L2C_SIZE - n - o;
}
#endif

bool l2c_enabled()
{
	return (HID2 & HID2_LCE) != 0;
}

static u32 lc_rd(u32 o, u32 n)
{
	o &= L2C_MASK;
	u32 rv = 0;
	if (o + n <= L2C_SIZE)
	{
		if (n == 1)
			return *lcptr(o, 1);
		if (n == 2)
		{
			u16 v;
			memcpy(&v, lcptr(o, 2), 2);
			return v;
		}
		memcpy(&rv, lcptr(o, 4), 4);
		return rv;
	}
	//wraps , a byte at a time
	for (u32 i = 0; i < n; i++)
		rv = (rv << 8) | *lcptr((o + i) & L2C_MASK, 1);
	return rv;
}
static void lc_wr(u32 o, u32 v, u32 n)
{
	o &= L2C_MASK;
	if (o + n <= L2C_SIZE)
	{
		if (n == 1)
			*lcptr(o, 1) = (u8)v;
		else if (n == 2)
		{
			u16 h = (u16)v;
			memcpy(lcptr(o, 2), &h, 2);
		}
		else
			memcpy(lcptr(o, 4), &v, 4);
		return;
	}
	for (u32 i = 0; i < n; i++)
		*lcptr((o + i) & L2C_MASK, 1) = (u8)(v >> ((n - 1 - i) * 8));
}

u32 l2c_r32(u32 ofs)
{
	return lc_rd(ofs, 4);
}
void l2c_w32(u32 ofs, u32 v)
{
	lc_wr(ofs, v, 4);
}

//0xE000 slow path handler
template<u32 sz>
u32 l2c_read(u32 addr)
{
	if (!l2c_enabled())
		return 0;
	return lc_rd(addr, sz);
}
template<u32 sz>
void l2c_write(u32 addr, u32 data)
{
	if (l2c_enabled())
		lc_wr(addr, data, sz);
}

void l2c_reset()
{
	memset(l2c_buf, 0, sizeof(l2c_buf));
}

void l2c_map()
{
	_vmem_handler h = _vmem_register_handler_Template(l2c_read, l2c_write);
	_vmem_map_handler(h, L2C_BASE >> 16, L2C_BASE >> 16);
}

void l2c_zero_line(u32 ea)
{
	memset(lcptr(ea & L2C_MASK & ~31, 32), 0, 32);
}

//dmau : mem addr (0-26) , len_u (27-31) . dmal : lc addr (0-26) , ld (27) , len_l (28-29) , t , f
//len = len_u:len_l lines , 0 is 128 . ld=1 : ram -> lc , ld=0 : lc -> ram
//the memory side takes a physical or 0x8/0xC address (mem_ram_pa) , non ram lines are skipped . a dma : the write
//combining view w/ two (gmem.h)
void l2c_dma(u32 dmau, u32 dmal)
{
	if (!l2c_enabled())
		return;
	u32 lines = ((dmau & DMAU_LEN_U) << 2) | ((dmal & DMAL_LEN_L) >> 2);
	if (lines == 0)
		lines = 128;
	u32 ma = dmau & DMAU_MEM_ADDR;
	u32 lo = dmal & DMAL_LC_ADDR & L2C_MASK;
	bool ld = (dmal & DMAL_LD) != 0;

	gmem_cm_flush();
	u32 pa0 = mem_ram_pa(ma, 32);
	if (!ld && pa0 != 0xFFFFFFFF)
		gmem_dma_pre(pa0, lines * 32);
	for (u32 i = 0; i < lines; i++)
	{
		u32 pa = mem_ram_pa(ma, 32);
		if (pa != 0xFFFFFFFF)
		{
			//same byte order on both sides
			if (ld)
				memcpy(lcptr(lo, 32), gptr_dma(pa, 32), 32);
			else
			{
				memcpy(gptr_dma(pa, 32), lcptr(lo, 32), 32);
				gmem_dirty(pa, 32);
			}
		}
		ma += 32;
		lo = (lo + 32) & L2C_MASK;
	}
	if (gmem_uc && !ld)
		gmem_uc_barrier();
	if (!ld && pa0 != 0xFFFFFFFF)
		gmem_dma_post(pa0, lines * 32);
}
