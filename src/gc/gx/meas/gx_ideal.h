#pragma once
//a core that is through w/ everything at once , behind the driver (clipper_drv.cpp) , window mode : gxreplay's --io core , nullGC's
//--gx-ideal . its registers and its ddr3 are plain memory , what comes there is counted
#include "clipper_drv.h"
#include <string.h>
#include <sys/mman.h>
#ifdef __ARM_NEON
#include <arm_neon.h>
#endif

struct io_cnt
{
	u64 rd, wr, mwr, mwr_b, cmds, segs;
};
struct gx_ideal : clipper_io
{
	u8* m = 0;
	void (*done)() = 0;//after a ring write that had fences (the interrupt)
	u32 wp = 0, rp = 0, fence = 0;
	u32 ver = GV_VERSION_COMPACT;
	bool up = false, err = false;//an EFB_RESET came ; a SEGMENT before it is the driver's probe (clipper_probe) : error 0x04 , as the released core
	io_cnt n = {};
	bool open()
	{
		m = (u8*)mmap(0, CLIPPER_DDR_SPAN, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
		return m != MAP_FAILED;
	}
	u32 w32(u32 o)
	{
		u32 v;
		memcpy(&v, m + (CLIPPER_RING - CLIPPER_DDR_BASE) + o, 4);
		return v;
	}
	u32 rd(u32 r) override
	{
		n.rd++;
		return r == CLIPPER_ID ? CLIPPER_ID_VAL : r == CLIPPER_VERSION            ? ver
		                                          : r == CLIPPER_STATUS           ? (err ? CLIPPER_ST_ERROR | 4 << 8 : CLIPPER_ST_IDLE)
		                                            : r == CLIPPER_RING_RPTR      ? rp
		                                              : r == CLIPPER_RING_WPTR    ? wp
		                                                : r == CLIPPER_FENCE_DONE ? fence
		                                                                          : 0;
	}
	void wr(u32 r, u32 v) override
	{
		n.wr++;
		if (r == CLIPPER_CTRL && (v & CLIPPER_CTRL_SOFT_RESET))
			wp = rp = 0, err = false;
		if (r != CLIPPER_RING_WPTR)
			return;
		//all of it done : only the fences leave something
		wp = v;
		const u32 f0 = fence;
		while (rp != wp)
		{
			const u32 h = w32(rp), op = h >> 24;
			n.cmds++;
			n.segs += op == GV_OP_SEGMENT;
			up |= op == GV_OP_EFB_RESET;
			err |= op == GV_OP_SEGMENT && !up;
			if (op == GV_OP_JUMP)
			{
				rp = 0;
				continue;
			}
			if (op == GV_OP_FENCE)
				fence = w32(rp + 4);
			rp = (rp + 4 * (1 + (h & 0xFFFF))) & (CLIPPER_RING_SZ - 1);
		}
		if (done && fence != f0)
			done();
	}
	//as clipper_hw's : whole lines by 16 bytes , words
	void mwr(u32 pa, const void* s, u32 nb) override
	{
		n.mwr++;
		n.mwr_b += nb;
		u8* d = m + (pa - CLIPPER_DDR_BASE);
		const u8* b = (const u8*)s;
		u32 i = 0;
#ifdef __ARM_NEON
		for (; i < nb && nb - i >= 32 && ((pa + i) & 31); i += 4)
			memcpy(d + i, b + i, 4);
		for (; i + 32 <= nb; i += 32)
		{
			uint8x16_t v0 = vld1q_u8(b + i), v1 = vld1q_u8(b + i + 16);
			vst1q_u8(d + i, v0);
			vst1q_u8(d + i + 16, v1);
		}
		for (; i + 4 <= nb; i += 4)
			memcpy(d + i, b + i, 4);
#endif
		memcpy(d + i, b + i, nb - i);
	}
	void mrd(u32 pa, void* d, u32 nb) override
	{
		memcpy(d, m + (pa - CLIPPER_DDR_BASE), nb);
	}
	void* map(u32 pa, u32) override
	{
		return m + (pa - CLIPPER_DDR_BASE);
	}
	void wait(u32) override
	{
	}
	u64 clk() override
	{
		return clipper_ns() / 13;
	}
	bool irq_wait(u32) override
	{
		return true;
	}
	bool irq_on(u32, int, char*, u32) override
	{
		return true;
	}
	//guest ram stays where it is : one view
	u8* gram(u8* lo, u32, u32, char*, u32) override
	{
		return lo;
	}
};
