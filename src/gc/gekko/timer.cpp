#include "timer.h"
#include "regs.h"
#include "exceptions.h"

static u64 dec_ev;
#if UINTPTR_MAX == 0xFFFFFFFFu
u64 tb_near_cyc, tb_near_tick;
#endif

u64 tb_read()
{
	return tb_ticks() + gc_ctx()->tb_ofs;
}
void tb_write(u64 v)
{
	gc_ctx()->tb_ofs = v - tb_ticks();
}
void tb_write_l(u32 v)
{
	tb_write((tb_read() & 0xFFFFFFFF00000000ull) | v);
}
void tb_write_u(u32 v)
{
	tb_write(((u64)v << 32) | (tb_read() & 0xFFFFFFFF));
}

u32 dec_read()
{
	gc_context* c = gc_ctx();
	return c->dec_base - (u32)(tb_ticks() - c->dec_tick);
}

static void dec_event(u32 param, u32 late);
//next 0 -> -1 transition , dec+1 ticks from now (2^32 after it already is -1)
static void dec_schedule()
{
	sched_cancel(dec_ev);
	u64 t = tb_ticks();
	u64 when = (t + (u64)dec_read() + 1) * TB_DIV;
	dec_ev = sched_add(when, dec_event, 0);
}
static void dec_event(u32 param, u32 late)
{
	dec_ev = 0;
	exc_pend(EXC_PEND_DEC);
	dec_schedule();
}

void dec_write(u32 v)
{
	gc_context* c = gc_ctx();
	u32 old = dec_read();
	c->dec_base = v;
	c->dec_tick = tb_ticks();
	if (!(old & 0x80000000) && (v & 0x80000000))
		exc_pend(EXC_PEND_DEC);
	dec_schedule();
}

void timer_reset()
{
	gc_context* c = gc_ctx();
	c->tb_ofs = 0 - tb_ticks();
	c->dec_base = 0xFFF00000;
	c->dec_tick = tb_ticks();
	dec_schedule();
}
