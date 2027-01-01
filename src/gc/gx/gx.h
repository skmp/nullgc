#pragma once
#include "types.h"

//gx : the cp fifo consumer and the graphics pipeline behind it
//the cpu (gather pipe , gp_burst) writes commands into the fifo in guest ram , the consumer reads them on
//its own thread (or inline on the cpu thread w/ --gx-inline : single core hosts) .
//both modes run the same gx_drain() . the cpu and the gx thread share only guest ram , gc_ctx()->gx
//(gx_shared , atomics) , the pi/pe irq atomics and the park handshake below
//both are deterministic and give the same results (sync points below) , except for a guest that reads
//ram the gx writes (efb copies) or rewrites ram the gx reads w/o waiting for a draw done/token first :
//inline the gx is done w/ a command when its burst lands , threaded at the next sync point
//
//fifo model (measured on a wii , docs/hw/GX_CP.md) : the cp ring is [base , end+32) (end is the last 32 byte slot ,
//like the pi) , the cp reads while rptr != wptr . dist (the hw rw distance) is a plain 29 bit register : bursts add
//32 when the cp is linked (CP_CR_LINK) , each 32 byte line the cp fetches takes 32 off , pointer writes leave it .
//a command is only executed whole (draws : whole vertices) , one not all there is fetched up to wptr and waits ,
//commands across the ring end are read through a bounce buffer . rptr/dist are published w/ release ,
//the cpu's CP_SR/RD_PTR/WR_PTR/DIST reads are built from them , the hi/lo watermark sr bits and the cp irq follow dist
//back pressure : a burst waits while the ring is full and the consumer can make progress (the hw has none , its gp
//drains while the cpu works ; w/ reads off a full ring is overwritten like on the hw)

//block hooks (gc.cpp)
bool gx_init();
void gx_reset();
void gx_term();
//consumer thread , gc_reset/gc_term stop it before touching any state , gc_reset starts it again
//(not in inline mode) . threaded raises go through pi_irq_thread_async
void gx_start();
void gx_stop();
//inline mode (gc_cfg.gx_inline) in effect
bool gx_is_inline();

//cpu side , gather pipe (gp_burst , linked) : reserve waits for room (back pressure) before the burst
//lands in ram , written publishes it (wptr , dist , doorbell ; inline : drains)
void gx_fifo_reserve();
void gx_fifo_written();
//relaxed , threaded : how many bursts (<= max) can land w/o a look at the consumer in between (room , the end of the
//ring , the high watermark) , 0 : one at a time w/ the calls above . gx_fifo_written_n publishes n of them at once
u32 gx_fifo_credit(u32 max);
void gx_fifo_written_n(u32 n);

//cpu side , CP mmio (cp.cpp)
//sr bits from the live state (CP_SR_*) , pointers , distance
u16 gx_cp_sr();
u32 gx_cp_rptr();
u32 gx_cp_wptr();
u32 gx_cp_dist();
//fifo config / cr writes : park stops the consumer at a command boundary (waits) , apply the change ,
//unpark lets it go on (inline : drains what's now runnable)
void gx_park();
void gx_unpark();
//after cp.fifo / cp.cr changed (parked) : re reads base/end/bp/watermarks/cr into the consumer config ,
//ptr : CP_F_WPTR/RPTR/DIST written (index) or ~0
void gx_cfg_changed(u32 ptr);
//CP_CLEAR : clears the overflow/underflow bits
void gx_cp_clear(u16 bits);

//cpu side sync points : everything the cpu can observe of the gx (cp/pe/pi regs , the pi irq lines at
//interrupt checks , the xfb at vi scan out) is taken after a poll , so threaded mode shows the cpu
//exactly what inline mode does (inline drains at every burst) : the gx takes no emulated time (but the pe
//finish latency , pe.h , counted from the poll that saw the draw done)
//inline : drains , threaded : waits until the consumer did all it can (fifo drained , parked on a
//breakpoint , or out of data) , two atomic loads when it's idle
//--fpga-irq async (gx_async) : no wait . the pe's part of the draw dones / tokens whose fence has retired , the rest as it
//is now ; look : the fpga is asked , not only the interrupt's flag looked at
void gx_poll(bool look = false);
//cpu thread , once a field : the vertex kernels' share of it (xf/xk.h)
void gx_field();
//the interrupt checks' (every timeslice , ee on) : gx_poll , or (threaded , --gx-sync relaxed) no wait : the thread's
//raises are seen when it gets there , as from a gp that takes time . the rest still waits : register reads , the idle
//skip , every vi field , so the gx is a field behind at most . when is the host's timing : not deterministic
void gx_poll_irq();
//async : the fpga's interrupt says when a draw done / token is through , the cpu only waits where the guest does nothing (an
//idle loop , 'b .') : until something came (true , the guest looks again) or no gx work is left (false : the time may
//go on to the next event) . else false at once
bool gx_async();
bool gx_idle_wait();
//gx side , GXF_* : the pe hears of it once all the work so far is done , false : not async , nothing done
enum
{
	GXF_NONE,
	GXF_FINISH,
	GXF_TOKEN,//PE_TOKEN = tok
	GXF_TOKEN_INT
};
bool gx_fence(u32 act, u32 tok);
struct gx_fence_stat
{
	u32 n, nirq;//fences queued , of them w/ an interrupt
	u32 waits;//at idle
	u64 us;
};
extern gx_fence_stat gx_fst;
//an interrupt didn't come : the fences are polled , for the rest of the run
extern bool gx_irq_lost;
//poll + the triangles still batched go to the backend , before efb peek/poke and in tests
void gx_sync();
//pi fifo reset (PI 0x18 bit 0) : the consumer drops a draw waiting for vertices
void gx_fifo_abort();

//cpu efb aperture 0xC8000000 (0x08000000) , syncs first
u32 gx_efb_read(u32 addr, u32 sz);
void gx_efb_write(u32 addr, u32 v, u32 sz);
