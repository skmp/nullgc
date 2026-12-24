#include "cp.h"
#include "gc/gc_context.h"
#include "gc/mmio.h"
#include "gc/gx/gx.h"
#include "gc/pi/pi.h"

#define cp (gc_ctx()->cp)

static u16 cp_r16(u32 off)
{
	//a read is a sync point (threaded : waits for the consumer)
	gx_poll();
	if (off >= CP_FIFO && off < CP_FIFO_END)
	{
		u32 i = (off - CP_FIFO) >> 2;
		u32 v = cp.fifo[i];
		if (i == CP_F_WPTR)
			v = gx_cp_wptr();
		else if (i == CP_F_RPTR)
			v = gx_cp_rptr();
		else if (i == CP_F_DIST)
			v = gx_cp_dist();
		return (u16)((off & 2) ? (v >> 16) : v);
	}
	//not the bounding box (that's pe 0x10-0x16) , reads 0 (measured)
	if (off >= CP_BBOX && off < CP_BBOX + 8)
		return 0;
	switch (off)
	{
	case CP_SR:
		return gx_cp_sr();
	case CP_CR:
		return cp.cr;
	//0x04-0x0C and the token read 0 (measured , wii)
	case CP_CLEAR:
	case 0x08:
	case 0x0A:
	case 0x0C:
	case CP_TOKEN:
		return 0;
	case CP_PERF_SEL:
		return cp.perf_sel;
	}
	mmio_unknown(MMIO_CP, off, 2, false, 0);
	return 0;
}

static void cp_w16(u32 off, u16 v)
{
	//the live pointers / status after everything already sent , like inline
	gx_poll();
	if (off >= CP_FIFO && off < CP_FIFO_END)
	{
		u32 i = (off - CP_FIFO) >> 2;
		//the live pointers as the base of the merge (parked : they don't move)
		gx_park();
		u32 cur = cp.fifo[i];
		if (i == CP_F_WPTR)
			cur = gx_cp_wptr();
		else if (i == CP_F_RPTR)
			cur = gx_cp_rptr();
		else if (i == CP_F_DIST)
			cur = gx_cp_dist();
		//every fifo reg (measured , wii) : low half & 0xFFE0 , high half & 0x1FFF (29 bit) , 32 byte aligned (pi.h)
		if (off & 2)
			cur = (cur & 0xFFFF) | ((u32)(v & CP_F_HI_MASK) << 16);
		else
			cur = (cur & 0xFFFF0000) | (v & CP_F_LO_MASK);
		cp.fifo[i] = cur;
		gx_cfg_changed((i == CP_F_WPTR || i == CP_F_RPTR || i == CP_F_DIST) ? i : ~0u);
		gx_unpark();
		return;
	}
	if (off >= CP_BBOX && off < CP_BBOX + 8)
		return;
	switch (off)
	{
	case CP_SR:
		return;
	case CP_CR:
		gx_park();
		cp.cr = v & CP_CR_MASK;
		gx_cfg_changed(~0u);
		gx_unpark();
		return;
	case CP_CLEAR:
		gx_cp_clear(v);
		return;
	case CP_PERF_SEL:
		cp.perf_sel = v & 7;
		return;
	case CP_TOKEN:
		cp.token = v;
		return;
	}
	mmio_unknown(MMIO_CP, off, 2, true, v);
}

u32 cp_read(u32 off, u32 sz)
{
	return mmio_rd16(off, sz, cp_r16);
}

void cp_write(u32 off, u32 v, u32 sz)
{
	mmio_wr16(off, v, sz, cp_r16, cp_w16);
}

bool cp_init()
{
	return true;
}

//pi fifo reset (PI 0x18 , measured , wii) : cr 0x10 (link only) , hi all ones (0x1FFFFFE0) , lo 0 , perf sel 0 , the overflow /
//underflow bits and the cp line clear ; base/end/pointers/dist/bp kept
void cp_fifo_reset()
{
	gx_park();
	cp.cr = CP_CR_LINK;
	cp.fifo[CP_F_HIWM] = (u32)CP_F_HI_MASK << 16 | CP_F_LO_MASK;
	cp.fifo[CP_F_LOWM] = 0;
	cp.perf_sel = 0;
	gx_cfg_changed(~0u);
	gx_unpark();
	gx_cp_clear(CP_SR_OVF | CP_SR_UNF);
}

void cp_reset()
{
	memset(&cp, 0, sizeof(cp));
}

void cp_term()
{
}
