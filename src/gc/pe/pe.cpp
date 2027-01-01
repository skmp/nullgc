#include "pe.h"
#include "pe_gate.h"
#include "gc/gc_config.h"
#include "gc/gc_context.h"
#include "gc/sched.h"
#include "gc/mmio.h"
#include "gc/pi/pi.h"
#include "gc/gx/gx.h"
#include "gc/gx/gx_bbox.h"
#if NGC_AOT_RUN
#include "gc/aot/aot_run.h"
#endif

#define pe (gc_ctx()->pe)

void (*pe_obs)(u32 ev, u32 v);

//levels to the pi , status & enable
//re checked after setting them , a raise on the other thread in between is not lost
static void pe_irq_update()
{
	u16 s = __atomic_load_n(&pe.isr, __ATOMIC_ACQUIRE);
	for (;;)
	{
		pi_irq_set(PI_INT_PE_TOKEN, (s & PE_ISR_TOKEN) && (s & PE_ISR_TOKEN_EN));
		pi_irq_set(PI_INT_PE_FINISH, (s & PE_ISR_FINISH) && (s & PE_ISR_FINISH_EN));
		u16 n = __atomic_load_n(&pe.isr, __ATOMIC_ACQUIRE);
		if (n == s)
			break;
		s = n;
	}
}

void pe_do_token_int()
{
	__atomic_fetch_or(&pe.isr, (u16)PE_ISR_TOKEN, __ATOMIC_ACQ_REL);
	pe_irq_update();
	if (pe_obs)
		pe_obs(PE_OBS_TOKEN_INT, __atomic_load_n(&pe.token, __ATOMIC_ACQUIRE) | (u32)(__atomic_load_n(&pe.isr, __ATOMIC_ACQUIRE) & 3) << 16);
}

void pe_do_token(u16 token)
{
	__atomic_store_n(&pe.token, token, __ATOMIC_RELEASE);
	if (pe_obs)
		pe_obs(PE_OBS_TOKEN, token | (u32)(__atomic_load_n(&pe.isr, __ATOMIC_ACQUIRE) & 3) << 16);
}

void pe_do_finish()
{
	__atomic_fetch_or(&pe.isr, (u16)PE_ISR_FINISH, __ATOMIC_ACQ_REL);
	pe_irq_update();
}

//the gx is through w/ one : w/ an fps target in its turn (pe_gate.h)
void pe_raise_token()
{
	if (pe_gate_on)
		pe_gate_put(PEG_TOKEN_INT, 0, pe_gate_seq());
	else
		pe_do_token_int();
}

void pe_set_token(u16 token)
{
	if (pe_gate_on)
		pe_gate_put(PEG_TOKEN, token, pe_gate_seq());
	else
		pe_do_token(token);
}

void pe_raise_finish()
{
	if (pe_gate_on)
		pe_gate_put(PEG_FINISH, 0, pe_gate_seq());
	else
		pe_do_finish();
}

//gx side : counted , the cpu takes it at its next sync point
void pe_draw_done()
{
	if (pe_gate_on)
		pe_gate_put(PEG_FINISH, 0, pe_gate_seq());
	else
	{
		__atomic_add_fetch(&pe.fin_req, 1, __ATOMIC_ACQ_REL);
#if NGC_AOT_RUN
		an_busy();
#endif
	}
	if (pe_obs)
		pe_obs(PE_OBS_FINISH, (u32)(__atomic_load_n(&pe.isr, __ATOMIC_ACQUIRE) & 3) << 16);
}

//one event for all in flight : it raises , then waits for the last one taken if that's later
static void pe_finish_ev(u32 param, u32 late)
{
	pe.fin_ev = 0;
	pe_raise_finish();
	if (pe.fin_due > sched_now())
		pe.fin_ev = sched_add(pe.fin_due, pe_finish_ev, 0);
}

void pe_sync()
{
	if (pe_gate_on)
	{
		pe_gate_run();
		return;
	}
	u32 n = __atomic_load_n(&pe.fin_req, __ATOMIC_ACQUIRE);
	if (n == pe.fin_seen)
		return;
	pe.fin_seen = n;
	if (!gc_cfg.pe_finish_delay)
	{
		pe_raise_finish();
		return;
	}
	pe.fin_due = sched_now() + gc_cfg.pe_finish_delay;
	if (!sched_pending(pe.fin_ev))
		pe.fin_ev = sched_add(pe.fin_due, pe_finish_ev, 0);
}

//the bits the config regs keep (measured)
static const u16 cfg_mask[5] = { 0x1F, 0xFFFF, 0x1FF, 0x7FF, 0x7 };

static u16 pe_r16(u32 off)
{
	//a read is a sync point (threaded : waits for the consumer) . async : a guest that polls the token gets the last one
	//that is through , w/ or w/o an interrupt
	gx_poll(off == PE_TOKEN);
	if (off < PE_ISR)
		return pe.cfg[off >> 1];
	if (off >= PE_BBOX && off < PE_PERF)
		return gx_bbox_read((off - PE_BBOX) >> 1);
	if (off >= PE_PERF && off < PE_PERF_END)
		return 0;
	if (pe_obs && (off == PE_ISR || off == PE_TOKEN))
		pe_obs(PE_OBS_RD, off);
	switch (off)
	{
	case PE_ISR:
		//the status bits always read 0 (wii) , what is pending shows on the pi lines , while enabled
		return __atomic_load_n(&pe.isr, __ATOMIC_ACQUIRE) & (PE_ISR_TOKEN_EN | PE_ISR_FINISH_EN);
	case PE_TOKEN:
		return __atomic_load_n(&pe.token, __ATOMIC_ACQUIRE);
	case PE_R0C:
		return pe.r0c;
	}
	mmio_unknown(MMIO_PE, off, 2, false, 0);
	return 0;
}

static void pe_w16(u32 off, u16 v)
{
	//acks after the raises of everything already sent . async : not what came after the interrupt it acks , that one would be
	//gone w/ it
	if (!gx_async())
		gx_poll();
	if (off < PE_ISR)
	{
		pe.cfg[off >> 1] = v & cfg_mask[off >> 1];
		return;
	}
	if (off >= PE_BBOX && off < PE_PERF_END)
		return;
	switch (off)
	{
	case PE_ISR: {
		if (pe_obs)
			pe_obs(PE_OBS_WR_ISR, v);
		//0x0C is 6 again before the probe kernel's first read after its own reset (r4 P0 prep) : by its cp init , this
		//write or its stream , not told apart (choice : this write)
		pe.r0c = 6;
		//enables written , a status bit acked by 1 , only that one
		u16 o = __atomic_load_n(&pe.isr, __ATOMIC_ACQUIRE);
		u16 n;
		do
		{
			n = (u16)((o & (PE_ISR_TOKEN | PE_ISR_FINISH) & ~v) | (v & (PE_ISR_TOKEN_EN | PE_ISR_FINISH_EN)));
		}
		while (!__atomic_compare_exchange_n(&pe.isr, &o, n, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE));
		pe_irq_update();
		return;
	}
	case PE_TOKEN:
		__atomic_store_n(&pe.token, v, __ATOMIC_RELEASE);
		return;
	}
	mmio_unknown(MMIO_PE, off, 2, true, v);
}

u32 pe_read(u32 off, u32 sz)
{
	return mmio_rd16(off, sz, pe_r16);
}

void pe_write(u32 off, u32 v, u32 sz)
{
	mmio_wr16(off, v, sz, pe_r16, pe_w16);
}

void pe_fifo_reset()
{
	sched_cancel(pe.fin_ev);
	pe.fin_ev = 0;
	pe.fin_seen = __atomic_load_n(&pe.fin_req, __ATOMIC_ACQUIRE);
	pe_gate_reset(false);
	__atomic_store_n(&pe.isr, (u16)PE_ISR_FINISH_EN, __ATOMIC_RELEASE);
	__atomic_store_n(&pe.token, (u16)0, __ATOMIC_RELEASE);
	pe.r0c = 4;
	gx_bbox_gp_reset();
	pe_irq_update();
}

bool pe_init()
{
	return true;
}

//0x00 / 0x02 read 0x10 / 0xF038 , 0x0C 6 on the wii before the probe kernel wrote anything (measured , r3) : power on
//values or what the loader left , not known (choice : nullGC boots w/ them)
void pe_reset()
{
	sched_cancel(pe.fin_ev);
	memset(&pe, 0, sizeof(pe));
	pe_gate_reset(true);
	pe.cfg[0] = 0x10;
	pe.cfg[1] = 0xF038;
	pe.r0c = 6;
}

void pe_term()
{
}
