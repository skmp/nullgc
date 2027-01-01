#include "ai.h"
#include "ai_stream.h"
#include "gc/mem/gmem.h"
#include "gc/gc_context.h"
#include "gc/mmio.h"
#include "gc/sched.h"
#include "gc/cpu_if.h"
#include "gc/pi/pi.h"
#include "gc/dsp/dsp.h"

#define ai (gc_ctx()->ai)

u32 ai_dma_rate()
{
	return (ai.cr & AI_CR_AFR) ? 32000 : 48000;
}

u32 ai_stream_rate()
{
	return (ai.cr & AI_CR_AISFR) ? 48000 : 32000;
}

bool ai_stream_playing()
{
	return (ai.cr & AI_CR_PSTAT) != 0;
}

u32 ai_volume()
{
	return ai.vr;
}

//samples counted since cnt_t0
static u64 ai_elapsed(u64 now)
{
	if (!(ai.cr & AI_CR_PSTAT) || now < ai.cnt_t0)
		return 0;
	return (now - ai.cnt_t0) * ai_stream_rate() / GEKKO_CLOCK;
}

u32 ai_sample_count()
{
	mem_io_timed++;
	return ai.cnt_base + (u32)ai_elapsed(sched_now());
}

//the counter starts over from its current value (before a rate/play change)
static void ai_rebase()
{
	ai.cnt_base = ai_sample_count();
	ai.cnt_t0 = sched_now();
}

static void ai_update_irq()
{
	pi_irq_set(PI_INT_AI, (ai.cr & AI_CR_AIINT) && (ai.cr & AI_CR_AIINTMSK));
}

static void ai_schedule();

//AISCNT stepped onto AIIT
static void ai_match(u32 param, u32 late)
{
	ai.ev = 0;
	if (!(ai.cr & AI_CR_AIINTVLD))
	{
		ai.cr |= AI_CR_AIINT;
		ai_update_irq();
	}
	ai_schedule();
}

//next time the counter steps onto AIIT (a match only happens on a step , not on a write)
static void ai_schedule()
{
	sched_cancel(ai.ev);
	ai.ev = 0;
	if (!(ai.cr & AI_CR_PSTAT) || (ai.cr & AI_CR_AIINTVLD))
		return;
	u64 now = sched_now();
	u64 n = ai_elapsed(now);
	u32 d = ai.it - (ai.cnt_base + (u32)n);
	u64 tgt = n + (d ? d : 0x100000000ull);
	u64 rate = ai_stream_rate();
	//first cycle where elapsed reaches tgt
	ai.ev = sched_add(ai.cnt_t0 + (tgt * GEKKO_CLOCK + rate - 1) / rate, ai_match, 0);
}

static u32 ai_r32(u32 off)
{
	switch (off)
	{
	case AI_CR:
		return ai.cr;
	case AI_VR:
		return ai.vr;
	case AI_SCNT:
		return ai_sample_count();
	case AI_IT:
		return ai.it;
	}
	mmio_unknown(MMIO_AI, off, 4, false, 0);
	return 0;
}

static void ai_w32(u32 off, u32 v)
{
	switch (off)
	{
	case AI_CR: {
		//the counter restarts from its value when play/rate change , other writes leave its phase alone
		if ((v ^ ai.cr) & (AI_CR_PSTAT | AI_CR_AISFR))
			ai_rebase();
		const bool rate = ((v ^ ai.cr) & AI_CR_AFR) != 0;
		if (rate)
			dsp_aid_flush();
		u32 cr = (ai.cr & ~AI_CR_RW) | (v & AI_CR_RW);
		if (v & AI_CR_AIINT)
			cr &= ~AI_CR_AIINT;
		ai.cr = cr;
		if (rate)
			dsp_aid_rate();
		ais_update();
		if (v & AI_CR_SCRESET)
		{
			ai.cnt_base = 0;
			ai.cnt_t0 = sched_now();
		}
		ai_update_irq();
		ai_schedule();
		return;
	}
	case AI_VR:
		ai.vr = v & 0xFFFF;
		return;
	case AI_SCNT:
		//read only
		return;
	case AI_IT:
		ai.it = v;
		ai_schedule();
		return;
	}
	mmio_unknown(MMIO_AI, off, 4, true, v);
}

u32 ai_read(u32 off, u32 sz)
{
	return mmio_rd32(off, sz, ai_r32);
}

//narrow writes merge into the current value , w/o the write 1 to clear bit
static u32 ai_peek32(u32 off)
{
	return off == AI_CR ? (ai.cr & ~AI_CR_AIINT) : ai_r32(off);
}

void ai_write(u32 off, u32 v, u32 sz)
{
	mmio_wr32(off, v, sz, ai_peek32, ai_w32);
}

bool ai_init()
{
	return true;
}

void ai_reset()
{
	ais_reset();
}

void ai_term()
{
	ais_term();
}
