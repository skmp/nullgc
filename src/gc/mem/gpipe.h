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

//gp_fill is at gp_lim or past it : all full bursts go
void gp_burst();
//relaxed gx sync (gc_cfg.gx_relaxed , threaded , le hosts) : the bytes go right into the ring in ram , no buffer : ram is
//below the context , laid out like gp_buf , so a gp_fill of GP_RING + pa is ram's byte pa to every append , compiled or
//not . only as far as gp_arm looked (no pi wrap , no full ring , no watermark up to there) , gp_lim is before that by the
//longest run of appends that checks once . at gp_lim the pi / cp write pointers and dist move for all full bursts at once
//and it looks again . the rest of the emulator never sees the gap : whatever reads or changes the pi fifo regs or the gx'
//state settles first (gx_poll , gx_poll_irq , gx_park , gx_sync , gx_stop , pi fifo reads , a new wpar) : the bursts are
//sent , what is left goes to gp_buf . every timeslice (gx_poll_irq) and every vi field (gx_poll) comes there too , so no
//burst stays unseen (a slice's end w/o C , ANT_TIME : it sends them itself , the ring stays) . strict / inline : gp_buf
//always , a burst at a time
#define GP_BATCH 32
#define GP_OVER GP_RUN_MAX//bytes a run can write past gp_lim (- 1)
#define GP_ARM_MIN (GP_BUF_SIZE + GP_OVER + GP_BURST)//bytes it has to see : what gp_buf can hold is before gp_lim
#define GP_RING ((u32)(CTX_OFS(gp_buf) + GP_BUF_SIZE - 4))//ram's byte 0 is right below mem_base + 4
static INLINE bool gp_in_ring(const gc_context* c)
{
	return c->gp_lim > GP_BURST;
}
//bytes of the burst that isn't full yet
static INLINE u32 gp_part(const gc_context* c)
{
	return gp_in_ring(c) ? (c->gp_fill - GP_RING) % GP_BURST : c->gp_fill;
}
void gp_settle();
void gp_reset();
#if NGC_AOT_RUN
//code that holds the position in a register over accesses (gc/aot/aot_pipe.cpp) , one of them isn't ram : gp_fill = the
//position , gp_hold_in , the access , gp_hold_out . the code goes on writing where it was : gp_lim is 0 until its next look (or
//whatever settles w/ gp_fill = the position) , that joins the bytes from there on w/ what was before them (rt_fault.cpp) .
//pipe : the access writes the pipe
void gp_hold_in(bool pipe);
void gp_hold_out(bool pipe);
void gp_hold_end();//gp_lim is 0
#endif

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
	if (f >= c->gp_lim)
		gp_burst();
}
