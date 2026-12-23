//guest ram in the simulated window (DE10.md 3.1) : two buffers that aren't coherent . lo : what the cpu's cache shows , uc : the
//ddr3 . only the guest's maintenance moves lines : clean , flush lo -> uc , inv uc -> lo
//a cache w/o an invalidated line reads it from the ddr3 when the cpu looks next , after the dma that it was invalidated for .
//nothing tells of a look here : the emulated dma does (gmem_dma_fn) , it takes such a line along to lo , once . one that wasn't
//invalidated stays stale , as it should . what the rtl writes (copies , the dsp's dma) wants the inv after it , here only
#pragma once
#include <cstring>
#include <vector>
#include "gc/mem/gmem.h"
#include "clipper_drv.h"

struct win_sim
{
	u8 *lo = 0, *uc = 0;
	u64 n = 0, lines = 0;
	std::vector<bool> gone;//a line : inv was the last thing the guest did to it

	void set(u8* l, u8* u, u64 size);
	bool cm(const mem_wc_range& r)
	{
		u64 a = (r.va & ~31ull) - (uintptr_t)lo, e = ((r.va + r.len + 31) & ~31ull) - (uintptr_t)lo;
		if (!lo || e > n || a >= e)
			return false;
		bool inv = r.op == MEM_WC_INV;
		if (inv)
			memcpy(lo + a, uc + a, e - a);
		else
			memcpy(uc + a, lo + a, e - a);
		for (u64 l = a >> 5; l < e >> 5; l++)
			gone[l] = inv;
		lines += (e - a) >> 5;
		return true;
	}
	void dma(u32 pa, u32 len)
	{
		u64 a = gptr(pa, len) - lo, e = a + len;
		for (u64 l = a >> 5; l < (e + 31) >> 5; l++)
			if (gone[l])
			{
				memcpy(lo + l * 32, uc + l * 32, 32);
				//the rest of a line that comes in pieces
				gone[l] = (l + 1) * 32 > e || l * 32 < a;
			}
	}
};
static win_sim win;

inline void win_sim::set(u8* l, u8* u, u64 size)
{
	lo = l;
	uc = u;
	n = size;
	gone.assign(size >> 5, false);
	gmem_dma_fn = [](u32 pa, u32 len) { win.dma(pa, len); };
}
