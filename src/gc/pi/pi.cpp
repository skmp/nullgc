#include "pi.h"
#include "gc/ai/ai_stream.h"
#include "gc/gc.h"
#include "gc/gc_context.h"
#include "gc/mmio.h"
#include "gc/mem/gpipe.h"
#include "gc/gekko/exceptions.h"
#include "gc/gx/gx.h"
#include "gc/gx/gx_note.h"
#include "gc/cp/cp.h"
#include "gc/pe/pe.h"
#include "gc/dsp/dsp.h"

#define pi (gc_ctx()->pi)

//set on threads other than the emulation one
static __thread bool pi_async;

void pi_irq_thread_async()
{
	pi_async = true;
}

bool pi_irq_defer(bool on)
{
	bool o = pi_async;
	pi_async = on;
	return o;
}

u32 pi_irq_active()
{
	return __atomic_load_n(&pi.intsr, __ATOMIC_ACQUIRE) & __atomic_load_n(&pi.intmr, __ATOMIC_ACQUIRE) & PI_INT_MASK;
}

void pi_irq_raise(u32 bits)
{
	u32 old = __atomic_fetch_or(&pi.intsr, bits, __ATOMIC_ACQ_REL);
	if (!pi_async && (~old & bits & pi.intmr))
		ext_irq_changed();
}

void pi_irq_lower(u32 bits)
{
	__atomic_fetch_and(&pi.intsr, ~bits, __ATOMIC_ACQ_REL);
}

void pi_bus_error(u32 addr)
{
	pi_irq_raise(PI_INT_ERR);
}

void pi_reset_switch(bool pressed)
{
	__atomic_store_n(&pi.rsw_pressed, pressed ? 1 : 0, __ATOMIC_RELEASE);
	if (pressed)
		pi_irq_raise(PI_INT_RSW);
}

static u32 pi_r32(u32 off)
{
	switch (off)
	{
	case PI_INTSR:
		//gx raises (finish , token , cp) are seen at the same time in both gx modes
		dsp_irq_poll();
		gx_poll();
		return __atomic_load_n(&pi.intsr, __ATOMIC_ACQUIRE) | (__atomic_load_n(&pi.rsw_pressed, __ATOMIC_ACQUIRE) ? 0 : PI_RSWST);
	case PI_INTMR:
		return pi.intmr;
	case PI_FIFO_BASE:
		return pi.fifo_base;
	case PI_FIFO_END:
		return pi.fifo_end;
	case PI_FIFO_WPTR:
		gp_settle();
		return pi.fifo_wptr;
	case PI_FIFO_RESET:
		return pi.fifo_reset;
	case PI_RESET:
		return pi.reset;
	case PI_REVISION:
		return PI_REVISION_VALUE;
	}
	mmio_unknown(MMIO_PI, off, 4, false, 0);
	return 0;
}

static void pi_w32(u32 off, u32 v)
{
	switch (off)
	{
	case PI_INTSR:
		__atomic_fetch_and(&pi.intsr, ~(v & PI_INT_W1C), __ATOMIC_ACQ_REL);
		return;
	case PI_INTMR:
		__atomic_store_n(&pi.intmr, v & PI_INT_MASK, __ATOMIC_RELEASE);
		ext_irq_changed();
		return;
	case PI_FIFO_BASE:
		gx_park();
		pi.fifo_base = v & PI_FIFO_ADDR;
		gx_unpark();
		return;
	case PI_FIFO_END:
		gx_park();
		pi.fifo_end = v & PI_FIFO_ADDR;
		gx_unpark();
		return;
	case PI_FIFO_WPTR:
		gx_park();
		if (gx_note_unsent())
			gx_note_reset();
		//the wii's flag can't be written (measured) , the gamecube's can (the 2006 layout , choice)
		pi.fifo_wptr = v & (gc_cfg.wii_fifo ? PI_FIFO_ADDR : PI_FIFO_ADDR | PI_FIFO_WRAP);
		gx_unpark();
		return;
	case PI_FIFO_RESET:
		//fifo abort/reset (the sdk's abort frame pulses bit 0) : the cpu side pipe has nothing in flight ,
		//the gp drops a draw that still waits for vertices and starts at a command again , cp/pe regs to their
		//reset values (cp_fifo_reset , pe_fifo_reset) . the pi fifo regs (wrap flag too) are kept
		pi.fifo_reset = v;
		if (v & 1)
		{
			gx_fifo_abort();
			cp_fifo_reset();
			pe_fifo_reset();
		}
		return;
	case PI_RESET:
		printf("pi: reset reg <- 0x%X\n", v);
		pi.reset = v & PI_RESET_INIT;
		if (!(v & PI_RESET_DI))
			ais_stop();
		if (!(v & PI_RESET_SYS))
		{
			printf("pi: hot reset requested , stopping\n");
			gc_stop_emu();
		}
		return;
	case PI_REVISION:
		return;
	}
	mmio_unknown(MMIO_PI, off, 4, true, v);
}

u32 pi_read(u32 off, u32 sz)
{
	return mmio_rd32(off, sz, pi_r32);
}

//narrow write merge source : w/o the write 1 to clear bits (they would ack)
static u32 pi_peek32(u32 off)
{
	u32 v = pi_r32(off);
	return off == PI_INTSR ? (v & ~PI_INT_W1C) : v;
}

void pi_write(u32 off, u32 v, u32 sz)
{
	mmio_wr32(off, v, sz, pi_peek32, pi_w32);
}

bool pi_init()
{
	return true;
}

void pi_reset()
{
	memset(&pi, 0, sizeof(pi));
	pi.reset = PI_RESET_INIT;
}

void pi_term()
{
}
