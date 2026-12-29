//time reconciliation (gc/host/time_rec.h , a clock of our own) and the fps target (gc/pe/pe_gate.h)
#include "unit.h"
#include "gc/gc.h"
#include "gc/gc_config.h"
#include "gc/cpu_if.h"
#include "gc/sched.h"
#include "gc/pi/pi.h"
#include "gc/pe/pe.h"
#include "gc/pe/pe_gate.h"
#include "gc/host/time_rec.h"
#include "gc/host/audio_out.h"
#include "gc/host/audio_stretch.h"
#include "gc/gekko/bits.h"
#include "gc/gekko/exceptions.h"
#include "gc/mem/mem.h"
#include "platform/plat.h"
#include <math.h>
#include <initializer_list>

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d : %s\n",__FILE__,__LINE__,#c); } } while(0)
#define US 486

//---- the arithmetic ----
static void t_step()
{
	trec_clk t;
	//even , then behind : forward by what is missing , as far as it was earned
	trec_start(&t, 1000, 5000, 0);
	CHECK(trec_step(&t, 1100, 5000 + 100 * US, 0, 100 * US, false) == 0 && t.lag == 0);
	u64 c = 5000 + 100 * US;
	CHECK(trec_step(&t, 1200, c + 50 * US, 0, 50 * US, false) == 50 * US);
	trec_moved(&t, 50 * US);
	CHECK(t.lag == 0 && t.cyc == c + 100 * US);
	//20 times slower : TREC_X for each one executed , the rest stays missing
	trec_start(&t, 1000, 0, 0);
	CHECK(trec_step(&t, 1000 + 2000, 100 * US, 0, 100 * US, false) == 100 * US * TREC_X);
	CHECK(t.lag == 1900 * US);
	//all of it in a handler : nothing
	trec_start(&t, 1000, 0, 0);
	CHECK(trec_step(&t, 1000 + 2000, 100 * US, 0, 0, false) == 0 && t.lag == 1900 * US);
	//a wait (hardly anything executed) is made up in full , 1/60 s a step , 4/60 s in all , the rest is lost
	trec_start(&t, 1000, 0, 0);
	CHECK(trec_step(&t, 1000 + 5000, 100, 0, 100, false) == 5000 * US - 100);
	trec_start(&t, 1000, 0, 0);
	CHECK(trec_step(&t, 1000 + 500000, 0, 0, 0, false) == TREC_MAX && t.lost == 500000ull * US - TREC_KEEP);
	trec_moved(&t, TREC_MAX);
	CHECK(trec_step(&t, 1000 + 500000, 0 + TREC_MAX, 0, 0, false) == TREC_MAX && t.lag == TREC_KEEP - TREC_MAX);
	//ahead
	trec_start(&t, 1000, 0, 0);
	CHECK(trec_step(&t, 1010, 1000 * US, 0, 1000 * US, false) == 0 && t.lag == -990 * US);
	//compile time isn't the guest's
	trec_start(&t, 1000, 0, 70);
	CHECK(trec_step(&t, 4000, 0, 70 + 2900, 0, false) == 0 && t.lag == 100 * US);
	//the queue full : the clock stands , what was missing isn't any more
	CHECK(trec_step(&t, 5000, 0, 2970, 1000, true) == 0 && t.lag == 0 && t.held == 1000);
	//a clock that goes back
	CHECK(trec_step(&t, 4000, 0, 2970, 1000, false) == 0 && t.lag == 0);
}

//---- the scheduler's clock ----
static u64 f_us;
#if !defined(__arm__)
static u64 f_slept;
#endif
static u64 f_time()
{
	return f_us;
}
#if !defined(__arm__)
static void f_sleep(u32 us)
{
	f_slept += us;
	f_us += us;
}
#endif
static bool f_full_v;
static bool f_full()
{
	return f_full_v;
}
static void no_sink(const s16*, u32, u32)
{
}

static u32 ev_n;
static u64 ev_at[16];
static void ev_cb(u32 raise, u32 late)
{
	if (ev_n < 16)
		ev_at[ev_n] = sched_now();
	ev_n++;
	CHECK(late == 0);
	if (raise)
		pi_irq_raise(PI_INT_RSW);
}

//as the cpu loops : n cycles , then what is between two runs
static void run(u64 n)
{
	sched_cyc += n;
	trec_look();
	sched_run_due();
}

static void t_sched()
{
	gc_cfg.time_rec_audio = true;
	gc_reset(0x80003100);
	CHECK(trec_on);
#if !defined(__arm__)
	trec_sleep = f_sleep;
#endif
	trec_time = f_time;
	audio_sink_set(no_sink, f_full);
	f_us = 1000000;
	run(100);
	u64 g = sched_now(), u = f_us;
	//a slow host : half of the console , the guest's time is the clock's all the same
	for (u32 i = 0; i < 2000; i++)
	{
		u64 o = sched_now();
		f_us += 100;
		run(50 * US);
		CHECK(sched_now() >= o);
	}
	CHECK(sched_now() - g == (f_us - u) * US);
	//events on the way each at its time , the first that interrupts ends it , the rest comes after it was taken
	WriteMem32(0xCC003004, PI_INT_RSW);
	msr |= MSR_EE;
	ev_n = 0;
	g = sched_now();
	sched_add(g + 1000 * US, ev_cb, 0);
	sched_add(g + 2000 * US, ev_cb, 1);
	sched_add(g + 3000 * US, ev_cb, 0);
	f_us += 5000;
	run(20 * US);
	CHECK(ev_n == 2 && ev_at[0] == g + 1000 * US && ev_at[1] == g + 2000 * US && sched_now() == ev_at[1]);
	//the handler : no time but its own , however long
	CHECK(check_interrupts());
	trec_irq = true;
	f_us += 3000;
	run(200 * US);
	CHECK(ev_n == 2 && sched_now() == g + 2200 * US);
	WriteMem32(0xCC003000, PI_INT_RSW);
	msr |= MSR_EE;
	run(20 * US);
	CHECK(!trec_irq);
	run(20 * US);
	CHECK(ev_n == 3 && ev_at[2] == g + 3000 * US);
	//(the last 20 us it is ahead : not worth a wait)
	CHECK(sched_now() - g == 8020 * US);
#if !defined(__arm__)
	//idle : an event 10 ms away isn't there any sooner
	g = sched_now();
	u = f_us;
	for (u32 i = 0; i < 300; i++)
		run(16384);
	CHECK(f_slept > 9000 && f_us - u <= (sched_now() - g) / US + 30 && f_us - u + 200 > (sched_now() - g) / US);
	//the queue full : neither the clock nor (100 us aside) the guest , till it's found stuck
	f_full_v = true;
	f_us += 1000;
	g = sched_now();
	u = f_us;
	run(8192);
	for (u32 i = 0; i < 20; i++)
		run(16384);
	CHECK(f_us - u > 90000 && sched_now() - g <= 20 * 16384 + 8192);
	f_full_v = false;
#endif
	audio_sink_set(0);
	trec_time = plat_time_us;
	trec_sleep = plat_sleep_us;
	gc_cfg.time_rec_audio = false;
	gc_reset(0x80003100);
	CHECK(!trec_on);
}

//---- w/ --audio-stretch ----
//a clock that goes on by itself (nothing sleeps on arm) , the host's queue at 'snd' frames a second
static f64 snd, s_lvl;
static u64 s_us;
static u32 s_dry, s_max;
static u64 s_time()
{
	f_us += 4;
	f64 l = s_lvl - (f_us - s_us) * snd / 1e6;
	s_us = f_us;
	s_dry += l < 0 && ast_ws()->play;
	s_lvl = l < 0 ? 0 : l;
	return f_us;
}
static u32 s_level()
{
	return (u32)s_lvl;
}
static void s_sink(const s16*, u32 n, u32)
{
	s_lvl += n;
	s_max = (u32)s_lvl > s_max ? (u32)s_lvl : s_max;
}
static void s_block(u32, u32 late)
{
	static const s16 z[240 * 2] = {};
	audio_sink_push(z, 240, 48000);
	sched_add(sched_now() - late + 5000 * US, s_block, 0);
}
//s seconds , the host needs 'slow' times the console's time for what it executes . the guest's speed
static f64 s_run(f64 slow, u32 s)
{
	u64 u = f_us, g = sched_now();
	while (f_us - u < s * 1000000ull)
	{
		f_us += (u64)(30 * slow);
		run(30 * US);
		if (sched_now() >= audio_pump_at)
			audio_pump();
	}
	return (sched_now() - g) / (f64)((f_us - u) * US);
}

static void t_sound()
{
	gc_cfg.time_rec_audio = gc_cfg.audio_stretch = true;
	trec_time = audio_time = s_time;
#if !defined(__arm__)
	trec_sleep = f_sleep;
#endif
	f_us = s_us = 1000000;
	s_lvl = 0;
	audio_sink_set(s_sink, 0, s_level, 288);
	u32 lo, hi;
	//a fast host , a slow one that keeps up : the clock does it , the sound is left as it is . the host's sound a little
	//slower than its clock : the guest is held now and then , faster : 5% slower for a moment , now and then
	for (f64 slow : { 0.3, 3. })
		for (f64 hz : { 48000., 47900., 48100. })
		{
			snd = hz;
			gc_reset(0x80003100);
			sched_add(1, s_block, 0);
			s_run(slow, hz == 48000 ? 3 : 12);
			ast_range(&lo, &hi);
			s_dry = s_max = 0;
			u32 c = ast_ws()->n_cut, g = ast_ws()->n_gap;
			f64 v = s_run(slow, hz == 48000 ? 2 : 6);
			CHECK(fabs(v - (hz < 48000 ? hz / 48000 : 1)) < 0.001);
			CHECK(ast_range(&lo, &hi) && hi == 100 && lo == (hz > 48000 ? 95 : 100));
			CHECK(!s_dry && ast_ws()->n_gap == g && ast_ws()->n_cut == c && s_max < 2048);
		}
	//it can't keep up (14 times slower , 8 times is what can be made up) : the sound goes w/ what the guest gets
	snd = 48000;
	gc_reset(0x80003100);
	sched_add(1, s_block, 0);
	s_run(14, 2);
	ast_range(&lo, &hi);
	s_dry = 0;
	f64 v = s_run(14, 3) * 100;
	CHECK(v > 40 && v < 70 && ast_range(&lo, &hi) && lo > v - 8 && hi < v + 8 && !s_dry);
	//...and the guest gets as much w/o it
	audio_sink_set(0);
	gc_cfg.audio_stretch = false;
	audio_sink_set(s_sink, 0, s_level, 288);
	gc_reset(0x80003100);
	sched_add(1, s_block, 0);
	s_run(14, 2);
	f64 v2 = s_run(14, 3) * 100;
	CHECK(fabs(v2 - v) < 1);
	audio_sink_set(0);
	trec_time = audio_time = plat_time_us;
	trec_sleep = plat_sleep_us;
	gc_cfg.time_rec_audio = false;
	gc_reset(0x80003100);
}

//a timer interrupt whose handler takes longer than its period in real time (30% of it on the console , a host 10 times
//slower) : the game still runs
static void t_livelock()
{
	const u64 per = 100 * US, hnd = 30 * US;
	trec_clk t;
	trec_start(&t, 1, 0, 0);
	u64 us10 = 10, now = 0, next = per, g_cyc = 0, h_cyc = 0, game = 0;
	while (us10 < 10000000)
	{
		bool irq = now >= next;
		u64 n = irq ? hnd : 10 * US;
		while (next <= now)
			next += per;
		now += n;
		us10 += n * 100 / US;
		(irq ? h_cyc : g_cyc) += n;
		if (!irq)
			game += n;
		u64 a = trec_step(&t, us10 / 10, now, 0, game, false);
		game = 0;
		if (irq)
			continue;
		if (now + a > next)
			a = now < next ? next - now : 0;
		trec_moved(&t, a);
		now += a;
	}
	CHECK(g_cyc * 5 > h_cyc);
}

static void t_mode()
{
	gc_config c;
	const char* why;
	gc_config_init(&c);
	CHECK(!c.time_rec_audio && !c.fps_target);
	trec_mode(&c, true, 0, false, &why);
	CHECK(c.time_rec_audio && !why);
	trec_mode(&c, true, 30, false, &why);
	CHECK(c.time_rec_audio && !c.fps_target && why);
	trec_mode(&c, false, 30, false, &why);
	CHECK(!c.time_rec_audio && c.fps_target == 30 && !why);
	trec_mode(&c, true, 30, true, &why);
	CHECK(!c.time_rec_audio && !c.fps_target && why);
	trec_mode(&c, false, 0, true, &why);
	CHECK(!why);
}

//---- the fps target ----
static u32 isr()
{
	return gc_ctx()->pe.isr & (PE_ISR_TOKEN | PE_ISR_FINISH);
}
static void ack()
{
	WriteMem16(0xCC00100A, PE_ISR_TOKEN_EN | PE_ISR_FINISH_EN | PE_ISR_TOKEN | PE_ISR_FINISH);
}
static void to(u64 c)
{
	while (sched_next <= c)
	{
		if (sched_next > sched_cyc)
			sched_cyc = sched_next;
		sched_run_due();
	}
	sched_cyc = c;
	pe_sync();
}

static void t_gate(u32 fps, u32 fields)
{
	gc_cfg.fps_target = fps;
	gc_reset(0x80003100);
	CHECK(pe_gate_on);
	WriteMem16(0xCC00100A, PE_ISR_TOKEN_EN | PE_ISR_FINISH_EN);
	//the first : at once (its latency)
	pe_gate_xfb();
	pe_draw_done();
	pe_sync();
	CHECK(!isr());
	to(sched_now() + gc_cfg.pe_finish_delay);
	CHECK(isr() == PE_ISR_FINISH);
	ack();
	//the guest : waits for the vblank , draws , quickly , fields apart every time
	u64 fld = gc_ctx()->vi.frame_cyc / 2;
	for (u32 i = 0; i < 20; i++)
	{
		u64 v = gc_ctx()->vi.field_at;
		to(v + 1000);
		//no copy yet : not held
		pe_raise_token();
		pe_set_token((u16)(100 + i));
		pe_sync();
		CHECK(isr() == PE_ISR_TOKEN && gc_ctx()->pe.token == 100 + i);
		ack();
		pe_gate_xfb();
		pe_draw_done();
		//behind it , of the next frame : in order
		pe_raise_token();
		pe_set_token(7);
		pe_raise_token();
		pe_set_token(8);
		pe_sync();
		to(v + GEKKO_CLOCK / (fps + fps / 10) - 1000);
		CHECK(!isr() && gc_ctx()->pe.token == 100 + i);
		to(v + GEKKO_CLOCK / (fps + fps / 10) + 1000);
		CHECK(isr() == (PE_ISR_FINISH | PE_ISR_TOKEN) && gc_ctx()->pe.token == 7);
		//the second token waits for the ack of the first
		to(sched_now() + 5000);
		CHECK(gc_ctx()->pe.token == 7);
		ack();
		to(sched_now() + 5000);
		CHECK(isr() == PE_ISR_TOKEN && gc_ctx()->pe.token == 8);
		ack();
		CHECK(gc_ctx()->vi.field_at == v + fields * fld);
	}
	//a frame that takes longer than the target : when it's done
	to(gc_ctx()->vi.field_at + 5 * fld);
	pe_gate_xfb();
	pe_raise_token();
	pe_sync();
	CHECK(isr() == PE_ISR_TOKEN);
	//never acked : 1 ms
	pe_raise_token();
	pe_set_token(9);
	pe_sync();
	to(sched_now() + 400000);
	CHECK(gc_ctx()->pe.token == 8);
	to(sched_now() + 200000);
	CHECK(gc_ctx()->pe.token == 9);
	//more than it holds : all but the last go
	ack();
	pe_gate_xfb();
	for (u32 i = 0; i < 300; i++)
		pe_set_token((u16)(1000 + i));
	CHECK(gc_ctx()->pe.token == 1255);
	pe_sync();
	CHECK(gc_ctx()->pe.token == 1299);
	//the pi fifo reset drops what waits
	pe_draw_done();
	pe_sync();
	pe_fifo_reset();
	to(sched_now() + 10 * fld);
	CHECK(!isr());
	gc_cfg.fps_target = 0;
	gc_reset(0x80003100);
	CHECK(!pe_gate_on);
}

static int time_rec()
{
	fails = 0;
	t_step();
	t_livelock();
	t_mode();
	t_sched();
	t_sound();
	t_gate(60, 1);
	t_gate(30, 2);
	return fails;
}
UNIT_TEST(time_rec, time_rec);
