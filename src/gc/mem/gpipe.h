#pragma once
#include "types.h"
#include "gc/gc_context.h"
#include "gc/gekko/spr.h"

//cpu write gather pipe , stores to 0xCC008000 (any size) append here
//every full 32 bytes go to ram at the pi fifo wptr (gc_ctx()->pi , fifo_base/end/wptr , see pi.h)
//the buffer is laid out like ram (reversed on le) , so a burst is one memcpy
//fill/buf are at fixed [mem_base+CTX_OFS(gp_*)] , a jit can inline gp_append

#define GP_ADDR 0x0C008000

//0xCC008xxx or physical 0x0C008xxx , the pi fifo
static INLINE bool gp_hit(u32 ea)
{
	return (ea & 0x0FFFF000) == GP_ADDR && ((ea >> 28) == 0xC || (ea >> 28) == 0);
}

//the cpu gathers when hid2[wpe] and wpar is the pi fifo , the only bus target that takes bursts
//ungathered stores to the fifo go to the pi one by one , it packs them into the same 32 byte bursts ,
//so both land in gp_buf , only bne (the cpu side buffer) and the wpar reset tell them apart
//a wpar elsewhere is not modeled : nothing is gathered , stores go where they go (ram : the same bytes)
static INLINE bool gp_gather_on()
{
	return (HID2 & HID2_WPE) && (WPAR & WPAR_GB_ADDR) == GP_ADDR;
}

//flushes all full bursts
void gp_burst();
//relaxed gx sync (gc_cfg.gx_relaxed , threaded) : up to GP_BATCH bursts are only copied to ram (c->gp_credit of them ,
//no pi wrap , no full ring , no watermark on the way : gp_arm looks once) , gp_settle then moves the pi / cp write
//pointers , dist and the doorbell for all of them . the rest of the emulator never sees the gap : whatever reads or
//changes the pi fifo regs or the gx' state settles first (gx_poll , gx_poll_irq , gx_park , gx_sync , gx_stop ,
//pi fifo reads) . every timeslice (gx_poll_irq) and every vi field (gx_poll) comes there too , so no burst stays
//unseen . strict / inline : no credit , a burst at a time
#define GP_BATCH 16
void gp_settle();
void gp_reset();

//host pointer to buffer bytes [f,f+n)
#if HOST_BIG_ENDIAN
static INLINE u8* gp_ptr(gc_context* c, u32 f, u32 n)
{
	return c->gp_buf + f;
}
#else
static INLINE u8* gp_ptr(gc_context* c, u32 f, u32 n)
{
	return c->gp_buf + GP_BUF_SIZE - n - f;
}
#endif

template<typename T>
static INLINE void gp_append(T v)
{
	gc_context* c = gc_ctx();
	u32 f = c->gp_fill;
	memcpy(gp_ptr(c, f, sizeof(T)), &v, sizeof(T));
	f += sizeof(T);
	c->gp_fill = f;
	if (f >= GP_BURST)
		gp_burst();
}
