//time reconciliation , time_rec.h
#include "time_rec.h"
#include "audio_out.h"
#include "av_clock.h"
#include "fpga_irq.h"
#include "gc/cpu_if.h"
#include "gc/gc_config.h"
#include "gc/gc_context.h"
#include "gc/sched.h"
#include "gc/pi/pi.h"
#include "gc/pe/pe_gate.h"
#include "gc/gekko/bits.h"
#include "gc/gekko/gekko_int.h"
#include "gc/jit/jit.h"
#include "platform/plat.h"
//(last : its regs.h macros)
#include "gc/gekko/exceptions.h"
#include <stdio.h>

#define CYC_US (GEKKO_CLOCK / 1000000)
static_assert(TREC_MAX == GEKKO_CLOCK / 60, "1/60 s");
//that many times slower than the console isn't the cpu running , it waited (for the gx , the fpga , a disc read)
#define WAIT_X 64
//the audio queue is asked every FULL_US ; full for FULL_ERR us nothing plays it , it isn't asked any more
#define FULL_US 1000
#define FULL_ERR 100000

bool trec_on, trec_irq;
u64 (*trec_time)() = plat_time_us;
void (*trec_sleep)(u32 us) = plat_sleep_us;

static trec_clk T;
static u64 seen, game;//the guest's time at the last look , its cycles outside of handlers since the last step
static u64 full_t, full_t0;
static bool full, full_off;
static u64 wait_us;

void trec_mode(gc_config* c, bool audio, u32 fps, bool det, const char** why)
{
	*why = 0;
	if (det && (audio || fps))
		*why = "--time-rec audio and --fps-target aren't for --test , --frame-crc , the lockstep , exact events , tapes and traces";
	else if (audio && fps)
		*why = "--fps-target needs --time-rec video";
	c->time_rec_audio = audio && !det;
	c->fps_target = audio || det ? 0 : fps;
}

void trec_start(trec_clk* t, u64 us, u64 cyc, u64 comp)
{
	memset(t, 0, sizeof(*t));
	t->us = us;
	t->cyc = cyc;
	t->comp = comp;
}

u64 trec_step(trec_clk* t, u64 us, u64 cyc, u64 comp, u64 game, bool full)
{
	u64 d = us > t->us ? us - t->us : 0, c = comp - t->comp, n = cyc - t->cyc;
	c = c < d ? c : d;
	const u64 q = t->q;
	if (!q)
		d -= c;
	t->us = us;
	t->cyc = cyc;
	t->comp = comp;
	t->exec += n;
	if (full)
	{
		t->held += d;
		d = c = 0;
	}
	d *= CYC_US;
	t->lag += (s64)(d - n);
	//(the sound is ahead : nothing is missing)
	if (full && t->lag > 0)
		t->lag = 0;
	t->cq = q ? t->cq + c * CYC_US : 0;
	if (t->lag > TREC_KEEP)
	{
		u64 x = t->lag - TREC_KEEP;
		if (q)
			x = (x + q - 1) / q * q;
		t->lost += x;
		t->lag -= (s64)x;
		t->cq -= x < t->cq ? x : t->cq;
	}
	if (q && t->cq >= q && t->lag >= (s64)q)
	{
		t->lost += q;
		t->lag -= (s64)q;
		t->cq -= q;
	}
	t->credit += game * TREC_X;
	if (d - (q ? c * CYC_US : 0) > (n + 2048) * WAIT_X)
		t->credit += d;
	if (t->credit > TREC_KEEP)
		t->credit = TREC_KEEP;
	if (t->lag <= 0)
		return 0;
	n = (u64)t->lag < t->credit ? (u64)t->lag : t->credit;
	return n < TREC_MAX ? n : TREC_MAX;
}

void trec_moved(trec_clk* t, u64 n)
{
	t->cyc += n;
	t->lag -= (s64)n;
	t->credit -= n < t->credit ? n : t->credit;
}

static u64 comp_us()
{
	return jit_st.us_lower + jit_st.us_emit;
}

void trec_reset()
{
	trec_on = gc_cfg.time_rec_audio;
	trec_irq = false;
	full = full_off = false;
	seen = game = wait_us = 0;
	//(0 : the first look starts it , the boot's time isn't the guest's)
	T.us = 0;
}

static bool irq_ready()
{
	return pi_irq_active() || (gc_ctx()->exc_pending & EXC_PEND_DEC);
}

//the scheduler's clock n cycles on , through the events before that . how far it got
static u64 forward(u64 n)
{
	u64 at = sched_now(), to = at + n;
	bool was = irq_ready();
	while (*cpu->cpu_running)
	{
		//(the timeslice's only bounds the runs)
		u64 e = sched_first_except(cpu_slice_id());
		if (e >= to)
		{
			sched_cyc = to;
			break;
		}
		if (e > sched_now())
			sched_cyc = e;
		sched_run_due();
		if (!was && irq_ready())
			break;
	}
	return sched_now() - at;
}

static bool full_now(u64 us)
{
	if (full_off || us - full_t < FULL_US)
		return full;
	full_t = us;
	bool f = audio_sink_full();
	if (f && !full)
		full_t0 = us;
	full = f;
	if (full && us - full_t0 > FULL_ERR)
	{
		printf("time : the audio queue stays full , nothing plays it : not looked at any more\n");
		full = false;
		full_off = true;
	}
	return full;
}

bool trec_off(u64* o)
{
	*o = T.us * CYC_US - (u64)T.lag - T.cyc;
	return trec_on && T.us;
}

static u64 step()
{
	u64 us = trec_time();
	T.q = avc_q;
	u64 n = trec_step(&T, us, sched_now(), comp_us(), game, full_now(us));
	game = 0;
	return n;
}

void trec_look()
{
	u64 now = sched_now(), n = now - seen;
	bool ee = (msr & MSR_EE) != 0;
	seen = now;
	if (!trec_irq)
		game += n;
	else if (ee)
		trec_irq = false;
	if (!T.us)
	{
		trec_start(&T, trec_time(), now, comp_us());
		full_t = T.us;
		return;
	}
	if (now - T.cyc < TREC_LOOK)
		return;
	n = step();
	//(one that is there already is taken first)
	if (n && !trec_irq && !(ee && irq_ready()))
	{
		trec_moved(&T, forward(n));
		seen = T.cyc;
	}
	if (T.lag >= -TREC_AHEAD)
		return;
	u64 t0 = T.us;
	while (T.lag < 0 && *cpu->cpu_running)
	{
		//an fpga interrupt : the guest may want it now (a little ahead of the time)
		if (fpga_irq_flags.load(std::memory_order_relaxed) && T.lag > -4 * TREC_AHEAD)
			break;
#if defined(__arm__)
		//short , and a sleep there ends late : it spins , as the other waits
		plat_thread_yield();
#else
		u64 w = (u64)-T.lag / CYC_US + 1;
		trec_sleep(w < 1000 ? (u32)w : 1000);
#endif
		//(it may be the sound's queue it waits for)
		audio_wait();
		step();
	}
	wait_us += T.us - t0;
}

void trec_log(u64 dt)
{
	static trec_clk o;
	static u64 ow;
	if (!trec_on)
	{
		if (gc_cfg.fps_target)
		{
			static u32 h;
			u32 n = pe_gate_frames;
			n = n < h ? 0 : n - h;
			h = pe_gate_frames;
			printf(" , prefer video , fps target %u : %u.%u frames/s\n", gc_cfg.fps_target, (u32)(n * 1000000ull / dt), (u32)(n * 10000000ull / dt % 10));
		}
		else
			printf(" , prefer video\n");
		return;
	}
	//(a reset counts from 0 again)
	if (T.exec < o.exec || wait_us < ow)
	{
		memset(&o, 0, sizeof(o));
		ow = 0;
	}
	printf(" , prefer audio : cpu %u%% , waited %u%% , lost %u ms , audio queue full %u ms\n", (u32)((T.exec - o.exec) * 100 / (CYC_US * dt)),
	       (u32)((wait_us - ow) * 100 / dt), (u32)((T.lost - o.lost) / (CYC_US * 1000)), (u32)((T.held - o.held) / 1000));
	o = T;
	ow = wait_us;
}
