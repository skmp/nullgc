//sound , game and picture on one clock (host/av_clock.h , gx/clipper/cb_sync.h) : a board w/ clocks of its own (the sound counter , the
//a9's timer , the raster : each off the others , reads that take time , a thread that is away now and then) under the real code : the scheduler ,
//the vi , time_rec or the limit's pacing , the sound's queue , the clipper backend's registers . every frame the raster starts takes the
//registers as the RTL does (the totals at the first blank line , the address before the first line) : what it showed is counted
#include "unit.h"
#ifdef __linux__
#include "gc/gc.h"
#include "gc/gc_config.h"
#include "gc/cpu_if.h"
#include "gc/sched.h"
#include "gc/gx/backend.h"
#include "gc/gx/gx.h"
#include "gc/gx/clipper/clipper.h"
#include "gc/gx/clipper/cb_sync.h"
#include "gc/host/audio_out.h"
#include "gc/host/audio_stretch.h"
#include "gc/host/av_clock.h"
#include "gc/host/time_rec.h"
#include "gc/host/video_out.h"
#include "gc/vi/vi.h"
#include "gc/mem/mem.h"
#include "platform/plat.h"
#include "../fpga/clipper-dumpload/clipper_drv.h"
#include <initializer_list>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d : %s\n",__FILE__,__LINE__,#c); } } while(0)

//(qemu : the arm builds do a part of it)
#if defined(__x86_64__)
#define LONG(x86, other) (x86)
#else
#define LONG(x86, other) (other)
#endif

static u32 rnd_s = 1;
static u32 rnd(u32 n)
{
	rnd_s = rnd_s * 1664525 + 1013904223;
	return (u32)((u64)rnd_s * n >> 32);
}

//ids the pictures carry : their address
#define XFB 0x100000
#define IDS 4096
#define ID_B 96

struct lk_board : clipper_io
{
	//seconds since the start as the sound has it . the a9's timer and the raster off it (ratio - 1)
	f64 t = 0, a9 = 0, vid = 0;
	f64 host0 = 5e6;
	u32 cnt0 = 0;
	f64 stop = 1e99, jump = 1e99;//the counter stands still from there on , or is another
	bool away = true;//the thread is away now and then
	u32 rptr = 0, wptr = 0;
	bool up = false, err = false;//an EFB_RESET came ; a SEGMENT before it : the driver's probe (clipper_probe) , error 0x04

	//the raster : lines (15 khz : half lines) of ht 27 mhz clocks
	u32 reg = 0, cur = 0;//HDMI_MODE
	f64 fs = 0, sw_t = -1;//the frame's start , a switch's end
	u32 ht = 2200, vt = 1125, nht = 2200, nvt = 1125, ev = 0;
	bool fl = false, fnow = false;//the field to come , of the frame that runs
	u32 aud_vs = 0;
	u32 xfb = 0, xfl = 0, ctrl = 0;
	//what was shown
	s32 id = -1;
	u32 n_frm = 0, n_rep = 0, n_drop = 0, n_ht = 0, n_bad = 0;
	f64 lat_lo = 1e9, lat_hi = 0;//from a field's time to the vsync before its picture , ms
	//the sound's queue
	u64 aq_at = 0;
	f64 aq_sum = 0, aq_n = 0;
	u32 aq = 0, aq_lo = ~0u, aq_hi = 0, n_dry = 0, n_over = 0;
	bool aq_on = false;

	bool k15() const
	{
		return (cur & 9) == 9;
	}
	bool pal() const
	{
		return (cur & 4) != 0;
	}
	u32 va() const
	{
		return !(cur & 1) ? 1080 : pal() ? 576
		                                 : 480;
	}
	void totals()
	{
		if (!(reg & 1))
		{
			nht = 2200;
			nvt = 1125;
			return;
		}
		s32 h = reg >> 8 & 7, v = reg >> 12 & 7;
		nht = (pal() ? 864 : 858) + (h > 3 ? h - 8 : h);
		nvt = (pal() ? 625 : 525) + (v > 3 ? v - 8 : v);
	}
	f64 unit() const
	{
		return ht / (cur & 1 ? 27e6 : 148.5e6) / (1 + vid);
	}
	u32 fp() const
	{
		return !(cur & 1) ? 4 : k15()   ? vt - va() - (pal() ? 44 : 36)
		                        : pal() ? 5
		                                : 9;
	}
	u64 count(f64 at) const
	{
		return (u64)(at * 48000 + (at >= jump ? 1e6 : 0));
	}
	u32 cnt(f64 at) const
	{
		return cnt0 + (u32)count(at < stop ? at : stop);
	}
	void take();
	lk_board()
	{
		board = true;
	}
	void adv()
	{
		if (sw_t >= 0)
		{
			if (t < sw_t)
				return;
			cur = reg & 0xD;
			fs = sw_t;
			sw_t = -1;
			totals();
			ht = nht;
			vt = nvt;
			ev = 0;
			fl = fnow = false;
		}
		for (;;)
		{
			const f64 u = unit();
			f64 at = fs + u * (ev == 0 ? va() : ev == 1   ? va() + fp()
			                                    : ev == 2 ? vt - (k15() ? 2 : 1)
			                                              : vt);
			if (at > t)
				return;
			if (ev == 0)
			{
				totals();
				fl = k15() && (nvt & 1) && !fl;
			}
			else if (ev == 1)
				aud_vs = cnt(at);
			else if (ev == 2)
				take();
			else
			{
				fs = at;
				ht = nht;
				vt = nvt;
				fnow = fl;
				n_frm++;
				n_ht += cur && ht != 858 && ht != 864;
				n_bad += k15() && nvt != 525 && nvt != 526 && nvt != 625 && nvt != 624;
			}
			ev = (ev + 1) & 3;
		}
	}
	void sound()
	{
		u64 n = count(t);
		u64 d = n - aq_at;
		aq_at = n;
		if (d > aq)
		{
			n_dry += aq_on ? (u32)(d - aq) : 0;
			aq = 0;
		}
		else
			aq -= (u32)d;
		if (aq_on)
		{
			aq_lo = aq < aq_lo ? aq : aq_lo;
			aq_sum += aq;
			aq_n++;
		}
	}
	u32 rd(u32 r) override
	{
		t += 0.3e-6;
		switch (r)
		{
		case CLIPPER_ID:
			return CLIPPER_ID_VAL;
		case CLIPPER_VERSION:
			return 2;
		case CLIPPER_STATUS:
			rptr = wptr;
			return err ? CLIPPER_ST_ERROR | 4 << 8 : CLIPPER_ST_IDLE;
		case CLIPPER_RING_RPTR:
			return rptr = wptr;
		case CLIPPER_RING_WPTR:
			return wptr;
		case CLIPPER_BOARD_REV:
			return 3;
		case CLIPPER_CAPS:
			return CLIPPER_CAPS_FIELDS | CLIPPER_CAPS_HDMI | CLIPPER_CAPS_15K | caps;
		case CLIPPER_AUDIO_DATA:
			sound();
			return aq;
		case CLIPPER_AUD_CNT:
			return cnt(t);
		}
		adv();
		if (r == CLIPPER_AUD_VS)
			return aud_vs;
		if (r == CLIPPER_HDMI_MODE)
			return reg | cur << 4 | (sw_t >= 0 ? CLIPPER_HDMI_SW : 0);
		if (r == CLIPPER_VI_STATUS)
			return (u32)((t - fs) / unit()) / (k15() ? 2 : 1) | (u32)fl << 12;
		return 0;
	}
	u32 caps = CLIPPER_CAPS_AUD_CNT;
	void wr(u32 r, u32 v) override
	{
		t += 0.1e-6;
		if (r == CLIPPER_RING_WPTR)
			wptr = v;
		else if (r == CLIPPER_AUDIO_DATA)
		{
			sound();
			n_over += aq >= 2048;
			aq += aq < 2048;
			aq_hi = aq > aq_hi ? aq : aq_hi;
			aq_on = true;
		}
		else if (r == CLIPPER_CTRL && v & CLIPPER_CTRL_SOFT_RESET)
			rptr = wptr = 0, err = false;
		else
		{
			adv();
			if (r == CLIPPER_VI_XFB)
				(v & CLIPPER_VI_XFB_LOW ? xfl : xfb) = v;
			else if (r == CLIPPER_VI_CTRL)
				ctrl = v;
			else if (r == CLIPPER_HDMI_MODE)
			{
				if ((v & 0xD) != cur)
					sw_t = t + 0.6e-3;
				reg = v & 0xFFFF;
			}
		}
	}
	void mwr(u32 pa, const void* s, u32) override
	{
		u32 h;
		memcpy(&h, s, 4);
		if (pa >= CLIPPER_RING && pa < CLIPPER_RING + CLIPPER_RING_SZ)
		{
			up |= h >> 24 == GV_OP_EFB_RESET;
			err |= h >> 24 == GV_OP_SEGMENT && !up;
		}
	}
	void mrd(u32, void* d, u32 n) override
	{
		memset(d, 0, n);
	}
	void wait(u32 n) override
	{
		t += n * 1e-8;
	}
	u64 clk() override
	{
		return (u64)(t * 1e8);
	}
	bool irq_wait(u32) override
	{
		return false;
	}
};
static lk_board* B;

static void* lk_open()
{
	return (clipper_io*)B;
}
//the a9's timer : a read takes a little , at times the thread is away in it
static u64 lk_host()
{
	B->t += 0.2e-6;
#if defined(__arm__)
	//(it spins there)
	B->t += 1e-6;
#endif
	if (B->away && !rnd(3000))
		B->t += rnd(2500) * 1e-6;
	return (u64)(B->host0 + B->t * 1e6 * (1 + B->a9));
}
static void lk_sleep(u32 us)
{
	B->t += (us + rnd(80)) * 1e-6;
}

//---- the game ----
static u32 g_n;//fields so far , the next picture's id
static bool g_il;
static f64 g_at[IDS];//when the field was due , B->t
static u32 g_reg(u32 id)
{
	return XFB + id * ID_B;
}
//before the field g_n is shown : the next one's address
static void g_field(u32 field)
{
	g_n = (g_n + 1) % IDS;
	u32 a = g_reg(g_n);
	vi_write(g_il && !field ? VI_BFBL : VI_TFBL, a, 4);
}

void lk_board::take()
{
	if (!ctrl)
		return;
	s32 n = (s32)(((fl ? xfl & ~4u : xfb) - XFB) / ID_B);
	if (id >= 0)
	{
		u32 d = (u32)(n - id + IDS) % IDS;
		n_rep += !d;
		n_drop += d > 1 ? d - 1 : 0;
	}
	if (n != id && n >= 0 && n < IDS)
	{
		//(this frame's vsync)
		f64 l = (fs + unit() * (va() + fp()) - g_at[n]) * 1e3;
		lat_lo = l < lat_lo ? l : lat_lo;
		lat_hi = l > lat_hi ? l : lat_hi;
	}
	id = n;
}

static void a_block(u32 raise, u32 late)
{
	static const s16 z[256 * 2] = {};
	audio_sink_push(z, 256, 48000);
	sched_add(sched_now() - late + 256ull * AVC_FRAME, a_block, 0);
}

#define V480I 0
#define V240P 1
#define V480P 2
#define V576I 3
#define V288P 4
static const struct
{
	u16 vtr;
	u32 htr0, vto, vte;
	u16 clk, dcr;
} vids[] = {
	{ 0x0F06, 0x476901AD, 0x00030018, 0x00020019, 0, VI_DCR_ENB },
	{ 0x0F06, 0x476901AD, 0x00040018, 0x00040018, 0, VI_DCR_ENB | VI_DCR_NIN },
	{ 0x1E0C, 0x476901AD, 0x00060030, 0x00060030, 1, VI_DCR_ENB | VI_DCR_NIN },
	{ 0x1205, 0x4B6A01B0, 0x00000022, 0x00000022, 0, VI_DCR_ENB | 0x100 },
	{ 0x1205, 0x4B6A01B0, 0x00000021, 0x00000021, 0, VI_DCR_ENB | VI_DCR_NIN | 0x100 },
};
static void g_video(u32 v)
{
	vi_write(VI_DCR, VI_DCR_RST, 2);
	vi_write(VI_VTR, vids[v].vtr, 2);
	vi_write(VI_HTR0, vids[v].htr0, 4);
	vi_write(VI_VTO, vids[v].vto, 4);
	vi_write(VI_VTE, vids[v].vte, 4);
	vi_write(VI_CLK, vids[v].clk, 2);
	vi_write(VI_DCR, vids[v].dcr, 2);
	vi_write(VI_HSW, 1 << 8 | 2, 2);
	g_il = v == V480I || v == V576I;
	vi_write(VI_TFBL, g_reg(g_n), 4);
	vi_write(VI_BFBL, g_il ? g_reg(g_n) : 0, 4);
}

static void g_hook(u32 f)
{
	//(when it is due : by what the clock said of it)
	u64 o = 0;
	vo_due_off(&o);
	const bool away = B->away;
	B->away = false;
	const s64 late = avc_on ? (s64)(avc_cyc() - o - sched_now()) : 0;
	g_at[g_n] = B->t - late / 486e6;
	B->away = away;
	g_field(f);
}

static bool g_str = true;//--audio-stretch
static bool lk_start(lk_board* b, u32 mode, bool audio, u32 v)
{
	B = b;
	gc_cfg.clipper_io = "sim";
	gx_clipper_sim_open = lk_open;
	gc_cfg.hdmi_mode = mode;
	gc_cfg.av_clock = gc_cfg.av_lock = true;
	gc_cfg.audio_stretch = g_str;
	gc_cfg.no_weave = true;
	gc_cfg.time_rec_audio = audio;
	avc_host = lk_host;
	trec_sleep = lk_sleep;
	if (!gx_be_clipper.init())
		return false;
	gc_reset(0x80003100);
	vo_set_pacing(!audio);
	g_n = 0;
	g_video(v);
	vi_set_field_hook(g_hook);
	sched_add(1, a_block, 0);
	return true;
}
static void lk_stop()
{
	vi_set_field_hook(0);
	gx_be_clipper.term();
	CHECK(!avc_on && trec_time == plat_time_us && audio_time == plat_time_us);
	vo_set_pacing(false);
	gx_clipper_sim_open = 0;
	avc_host = plat_time_us;
	trec_sleep = plat_sleep_us;
	audio_sink_set(0);
	B = 0;
}

//s seconds , the host needs 'load' times the console's time for what it runs
static void lk_run(f64 s, f64 load)
{
	const f64 to = B->t + s;
	while (B->t < to)
	{
		u64 n = sched_next > sched_cyc ? sched_next - sched_cyc : 0;
		n = n < 81000 ? n : 81000;
		sched_cyc += n;
		B->t += n * load / 486e6 + (B->away && !rnd(5000) ? rnd(2500) * 1e-6 : 0);
		if (trec_on)
			trec_look();
		sched_run_due();
		if (sched_now() >= audio_pump_at)
			audio_pump();
	}
	B->adv();
}
static void lk_zero()
{
	B->n_frm = B->n_rep = B->n_drop = B->n_dry = B->n_over = B->n_ht = B->n_bad = 0;
	B->lat_lo = 1e9;
	B->lat_hi = 0;
	B->aq_lo = ~0u;
	B->aq_hi = 0;
	B->aq_sum = B->aq_n = 0;
}
//till it's locked , s seconds at most . how long
static f64 lk_lock(f64 s, f64 load)
{
	f64 t0 = B->t;
	while (cb_sy.st != CB_SYNC_LOCK && B->t - t0 < s)
		lk_run(0.05, load);
	return B->t - t0;
}

static void lk_line(const char* what, f64 lock)
{
	printf("av_lock : %-34s locked in %4.1f s , %7u frames : %u again , %u left out , %u trimmed ; vsync %.2f - %.2f ms after the field ; sound queue %u - %u , dry %u\n", what, lock,
	       B->n_frm, B->n_rep, B->n_drop, B->n_ht, B->lat_lo, B->lat_hi, B->aq_lo, B->aq_hi, B->n_dry);
}

//---- the clock alone ----
static void t_clock()
{
	for (u32 k = 0; k < 6; k++)
	{
		//the a9 off by up to 200 ppm , the counter wraps after 5 s
		avc_clk c;
		const f64 ppm[] = { 0, 200, -200, 30, -1, 90 };
		f64 t = 0;
		const u32 c0 = 0u - 240000;
		auto host = [&](f64 at) { return (u64)(1e6 + at * 1e6 * (1 + ppm[k] * 1e-6)); };
		auto cnt = [&](f64 at) { return c0 + (u32)(u64)(at * 48000); };
		avc_start(&c, host(0), cnt(0));
		u64 last = 0;
		f64 worst = 0;
		for (u32 i = 0; i < 100000; i++)
		{
			t += (9000 + rnd(3000)) * 1e-6;
			//(the counter somewhere in the look ; one in 50 w/ the thread away)
			f64 a = rnd(50) ? 1e-6 : 2e-3, at = t + a * rnd(1000) * 1e-3;
			avc_read(&c, host(t), cnt(at), host(t + a));
			t += a;
			for (u32 j = 0; j < 3; j++)
			{
				u64 v = avc_at(&c, host(t + j * 3e-3));
				CHECK(v >= last);
				last = v;
			}
			if (i > 1000)
				worst = fmax(worst, fabs(avc_at(&c, host(t)) / 65536. - 1e6 - t * 1e6));
			t += 6e-3;
		}
		CHECK(!c.dead && worst < 40);
		//(the rate as learned)
		CHECK(fabs((c.rate / 4294967296. - 1) * 1e6 + ppm[k]) < 5);
		//hours w/o a look
		CHECK(fabs(avc_at(&c, host(t + 20000)) / 65536. - 1e6 - (t + 20000) * 1e6) < 150000);
		if (k == 0)
			printf("av_clock : 1200 s , off by %.1f us at most\n", worst);
	}
	//every look a long one (the bus is held) : it's steered all the same
	{
		avc_clk c;
		f64 t = 0, worst = 0;
		auto host = [&](f64 at) { return (u64)(1e6 + at * 1e6 * (1 - 150e-6)); };
		avc_start(&c, host(0), 7);
		for (u32 i = 0; i < 30000; i++)
		{
			t += 0.01;
			avc_read(&c, host(t), 7 + (u32)((t + rnd(100) * 1e-6) * 48000), host(t + 100e-6));
			if (i > 3000)
				worst = fmax(worst, fabs(avc_at(&c, host(t)) / 65536. - 1e6 - t * 1e6));
		}
		CHECK(!c.dead && worst < 150);
	}
	//one look w/ nonsense in it doesn't end it , a counter that stands still or is another one does ; the time goes on
	for (u32 k = 0; k < 3; k++)
	{
		avc_clk c;
		avc_start(&c, 1000000, 100);
		u64 us = 1000000, last = 0;
		for (u32 i = 0; i < 300; i++)
		{
			us += AVC_LOOK;
			u32 n = 100 + (u32)((us - 1000000) * 48 / 1000);
			n = k == 0 && i == 100 ? 0x5A5A5A5A : k == 1 && i > 100   ? 48100
			                                      : k == 2 && i > 100 ? n - 48000
			                                                          : n;
			if (!c.dead)
				avc_read(&c, us, n, us + 1);
			u64 v = avc_at(&c, us + 1);
			CHECK(v > last && fabs(v / 65536. - us) < 100);
			last = v;
			CHECK(k ? c.dead == (i > 102) || i <= 103 : !c.dead);
		}
		CHECK(c.dead == (k != 0));
	}
}

//---- time_rec : given up by whole fields ----
static void t_quantum()
{
	const u64 q = 8108100;
	trec_clk t;
	for (u32 k = 0; k < 2; k++)
	{
		trec_start(&t, 1000, 0, 0);
		t.q = k ? q : 0;
		//half of it compiling , then a long stop
		u64 us = 1000, cyc = 0, comp = 0, off0 = us * 486;
		for (u32 i = 0; i < 2000; i++)
		{
			u64 d = i % 500 == 499 ? 300000 : 200;
			us += d;
			comp += i & 1 ? 100 : 0;
			u64 n = trec_step(&t, us, cyc += 100 * 486, comp, 100 * 486, false);
			trec_moved(&t, n);
			cyc += n;
		}
		u64 off = us * 486 - (u64)t.lag - t.cyc;
		CHECK(t.lost && (off - off0) % q == 0 ? k == 1 : k == 0);
		CHECK(t.lag <= (s64)TREC_KEEP && t.cq < 2 * q);
	}
}

//---- everything ----
static void t_modes()
{
	static const struct
	{
		const char* what;
		u32 mode, vid;
		bool audio;
		f64 a9, video;//ppm
		u32 s, s2;
	} m[] = {
		{ "480i on 480i (guest15) , audio", HDMI_GUEST15, V480I, true, 40, -0.001686, 600, 10 },
		{ "240p on 240p (guest15) , audio", HDMI_GUEST15, V240P, true, -60, -5, 120, 0 },
		{ "576i on 576i (guest15) , audio", HDMI_GUEST15, V576I, true, 100, 4, 120, 8 },
		{ "288p on 288p (guest15) , limit", HDMI_GUEST15, V288P, false, 100, 4, 120, 0 },
		{ "480i on 480p (guest) , audio", HDMI_GUEST, V480I, true, 40, 5, 120, 0 },
		{ "480i on 480p (guest) , limit", HDMI_GUEST, V480I, false, -40, -5, 120, 8 },
		{ "576i on 576p (guest) , audio", HDMI_GUEST, V576I, true, 0, -3, 120, 0 },
		{ "480p on 480p (guest) , limit", HDMI_GUEST, V480P, false, 10, 2, 120, 0 },
		{ "480i on 480i (fixed) , limit", HDMI_480I, V480I, false, 25, 6, 120, 0 },
		{ "576i on 576p (fixed) , audio", HDMI_576P, V576I, true, 25, -4, 120, 0 },
	};
	//(NGC_AV_LOCK n : n times as long)
	const char* more = getenv("NGC_AV_LOCK");
	u32 i = 0;
	for (auto& x : m)
	{
		u32 s = LONG(x.s, x.s2) * (more ? atoi(more) : 1);
		if (!s)
			continue;
		lk_board* b = new lk_board;
		b->a9 = x.a9 * 1e-6;
		b->vid = x.video * 1e-6;
		b->cnt0 = 0u - 30 * 48000 - i++;//wraps
		bool ok = lk_start(b, x.mode, x.audio, x.vid);
		CHECK(ok);
		if (ok)
		{
			lk_run(0.3 + rnd(100) * 1e-3, 0.5);
			f64 lock = lk_lock(12, 0.5);
			CHECK(lock < 9.5);
			lk_run(1, 0.5);
			lk_zero();
			u32 tr = cb_sy.n_trim, late = cb_sy.n_late;
			//the queue's level at the start and at the end
			const wsola w0 = *ast_ws();
			u32 lo, hi;
			ast_range(&lo, &hi);
			const f64 w = s < 60 ? s * 0.4 : 20;
			lk_run(w, 0.5);
			const f64 l0 = b->aq_sum / b->aq_n;
			lk_run(s - 2 * w, 0.5);
			b->aq_sum = b->aq_n = 0;
			lk_run(w, 0.5);
			const f64 l1 = b->aq_sum / b->aq_n;
			lk_line(x.what, lock);
			printf("av_lock :     the queue's mean level %.1f , then %.1f frames\n", l0, l1);
			CHECK(fabs(l1 - l0) < 12);
			CHECK(w0.n_jump == ast_ws()->n_jump && w0.n_cut == ast_ws()->n_cut && w0.n_gap == ast_ws()->n_gap);
			CHECK(!b->n_rep && !b->n_drop && b->n_frm > s * 49);
			CHECK(!b->n_dry && !b->n_over && !b->n_bad);
			CHECK(cb_sy.st == CB_SYNC_LOCK && !cb_sy.n_lost && cb_sy.n_late - late < 5 + s / 600);
			//as many frames w/ a pixel more or less as trims , one each ; as many as the drift is
			tr = cb_sy.n_trim - tr;
			CHECK(b->n_ht == tr);
			//(it goes from the middle to the edge first)
			const f64 want = fabs(x.video) * 1e-6 * 48000 * s / (cb_sy.vt * 18. / CB_SYNC_SF);
			CHECK(tr < want * 1.001 + 1.5 && tr > want * 0.999 - 7);
			CHECK(b->lat_lo > 3 && b->lat_hi < 3.7);
			ast_range(&lo, &hi);
			CHECK(lo == 100 && hi == 100);
			avc_log_hook();
			lk_stop();
		}
		delete b;
	}
}

//slow stretches , a change of the game's video , a bitstream w/o the counter , a counter that stops
static void t_slow()
{
	for (u32 k = 0; k < 2; k++)
	{
		const bool audio = !k;
		lk_board* b = new lk_board;
		b->a9 = 3e-5;
		b->vid = -1e-6;
		if (!lk_start(b, HDMI_GUEST15, audio, V480I))
		{
			fails++;
			return;
		}
		lk_run(0.3, 0.5);
		f64 l0 = lk_lock(12, 0.5), worst = 0;
		u32 mv = cb_sy.n_move, tr = cb_sy.n_trim;
		//a stall : 6 ms isn't heard , after a long one the picture is where it was and the sound no later than before
		lk_run(1, 0.5);
		lk_zero();
		lk_run(5, 0.5);
		const f64 q0 = b->aq_sum / b->aq_n;
		for (f64 ms : { 6., 6., 40., 150., 60. })
		{
			const u32 nj = ast_ws()->n_jump;
			b->away = false;
			b->t += ms * 1e-3;
			lk_run(3, 0.5);
			CHECK(ms > 10 || nj == ast_ws()->n_jump);
			lk_zero();
			lk_run(5, 0.5);
			CHECK(b->aq_sum / b->aq_n - q0 < 12 * 48);
			CHECK(!b->n_rep && !b->n_drop && !b->n_dry && !b->n_over && cb_sy.st == CB_SYNC_LOCK && cb_sy.n_move == mv);
			b->away = true;
		}
		for (u32 i = 0; i < LONG(20u, 1u); i++)
		{
			//3 - 5 s of a host too slow : nothing is trimmed
			lk_zero();
			lk_run(3 + rnd(3), audio ? 14 : 1.4);
			CHECK(b->n_ht <= 1);
			f64 l = lk_lock(12, 0.5);
			worst = l > worst ? l : worst;
			lk_run(1, 0.5);
			lk_zero();
			lk_run(3, 0.5);
			CHECK(!b->n_rep && !b->n_drop && !b->n_dry && !b->n_over);
		}
		printf("av_lock : %s : locked in %.1f s , after a slow stretch in %.1f at most , %u frames moved , %u trims\n", audio ? "audio" : "limit", l0, worst, cb_sy.n_move - mv,
		       cb_sy.n_trim - tr);
		//nothing had moved
		CHECK(worst < 1.6 && cb_sy.n_move == mv && cb_sy.n_trim - tr < 15);
		//another video and back
		for (u32 v : { V240P, V576I, V480I })
		{
			if (LONG(false, !audio))
				break;
			g_video(v);
			b->id = -1;
			lk_run(0.5, 0.5);
			CHECK(lk_lock(12, 0.5) < 9.5);
			lk_run(0.5, 0.5);
			lk_zero();
			lk_run(5, 0.5);
			CHECK(!b->n_rep && !b->n_drop && !b->n_dry && !b->n_over && !b->n_bad);
		}
		//the counter stands still , or is another : the a9 goes on , nothing is trimmed any more
		(k ? b->jump : b->stop) = b->t;
		lk_run(1, 0.5);
		CHECK(avc_on && !avc_good() && cb_sy.st == CB_SYNC_OFF && !avc_q);
		lk_zero();
		u64 g = sched_now();
		f64 t0 = b->t;
		lk_run(5, 0.5);
		CHECK(!b->n_ht && fabs((sched_now() - g) / 486e6 / (b->t - t0) - 1) < 1e-3);
		lk_stop();
		delete b;
	}
	//--audio-stretch off : what waits in the queue stays , nothing left out or missing
	for (bool audio : { true, false })
	{
		g_str = false;
		lk_board* b = new lk_board;
		b->a9 = -7e-5;
		CHECK(lk_start(b, HDMI_GUEST, audio, V480I));
		lk_run(5, 0.5);
		lk_zero();
		lk_run(LONG(60, 5), 0.5);
		printf("av_lock : %s , --audio-stretch off : sound queue %u - %u , dry %u , left out %u\n", audio ? "audio" : "limit", b->aq_lo, b->aq_hi, b->n_dry, b->n_over);
		CHECK(!b->n_dry && b->aq_hi < 2040 && b->aq_lo > 100 && cb_sy.st == CB_SYNC_LOCK && !cb_sy.n_lost);
		//a stall : what the empty queue repeated is left out once it's back , the picture stays where it is
		const u32 mv = cb_sy.n_move;
		b->t += 0.12;
		lk_run(2, 0.5);
		lk_zero();
		lk_run(3, 0.5);
		CHECK(!b->n_rep && !b->n_drop && !b->n_dry && b->aq_hi <= 1536 && cb_sy.st == CB_SYNC_LOCK && cb_sy.n_move == mv);
		lk_stop();
		delete b;
		g_str = true;
	}
	//no limit : no trims . then the limit , a reset of the guest in the middle of a trim's way : there again , nothing hangs
	for (bool audio : { true, false })
	{
		lk_board* b = new lk_board;
		CHECK(lk_start(b, HDMI_GUEST15, audio, V480I));
		if (!audio)
		{
			vo_set_pacing(false);
			lk_run(3, 0.5);
			u64 o;
			CHECK(!vo_due_off(&o) && cb_sy.st == CB_SYNC_OFF && !cb_sy.n_move && !cb_sy.n_trim && !avc_q);
			vo_set_pacing(true);
		}
		for (u32 i = 0; i < 200 && cb_sy.st != CB_SYNC_MOVE; i++)
			lk_run(0.02, 0.5);
		CHECK(cb_sy.st == CB_SYNC_MOVE);
		gc_reset(0x80003100);
		vi_set_field_hook(g_hook);
		g_video(V480I);
		b->id = -1;
		sched_add(1, a_block, 0);
		lk_run(0.2, 0.5);
		CHECK(!(b->reg >> 8 & 7) && lk_lock(12, 0.5) < 9.5);
		lk_run(1, 0.5);
		lk_zero();
		lk_run(3, 0.5);
		CHECK(!b->n_rep && !b->n_drop && !b->n_dry && !b->n_over && cb_sy.st == CB_SYNC_LOCK);
		lk_stop();
		delete b;
	}
	//a game a pixel a line off the standard : there are no trims on one side of it , not locked , nothing trimmed
	{
		lk_board* b = new lk_board;
		CHECK(lk_start(b, HDMI_GUEST, true, V480I));
		vi_write(VI_HTR0, 0x476901AE, 4);
		lk_run(4, 0.5);
		lk_zero();
		lk_run(1, 0.5);
		CHECK((b->reg >> 8 & 7) == 2 && cb_sy.st == CB_SYNC_OFF && !cb_sy.n_move && !cb_sy.n_trim && !avc_q);
		lk_stop();
		delete b;
	}
	//no counter : as before ; --av-lock off : its clock , no trims ; 1080p : its clock
	for (u32 k = 0; k < 3; k++)
	{
		lk_board* b = new lk_board;
		b->vid = -1e-6;
		b->caps = k ? CLIPPER_CAPS_AUD_CNT : 0;
		bool ok = lk_start(b, k == 2 ? HDMI_1080P : HDMI_GUEST, true, V480I);
		CHECK(ok && avc_on == (k != 0));
		if (!k)
			trec_time = lk_host;
		if (k == 1)
			gc_cfg.av_lock = false;
		if (k == 1)
			cb_sy.ht = 0;
		lk_run(3, 0.5);
		CHECK(cb_sy.st == CB_SYNC_OFF && !b->n_ht && !avc_q);
		if (k)
			lk_stop();
		else
		{
			trec_time = plat_time_us;
			lk_stop();
		}
		delete b;
	}
}

//the lock's arithmetic over days : the rounding of the two plls as they were fitted , -1.686 ppb , and 1000 times that
static void t_days()
{
	for (f64 ppb : { -1.686, 1686. })
	{
		cb_sync s = {};
		cb_sync_mode(&s, 858, 525, 9, true);
		cb_sync_in in = {};
		in.due = in.vs_ok = in.il = true;
		in.ht = 858;
		in.vt = 525;
		in.off = 12345;
		const s64 p = 8108100;
		const u32 n = LONG(60 * 86400 * 5u, 60 * 3600);
		//(from where they'd be w/o a drift , that is small)
		f64 dr = 5e6;
		s32 trim = 0, next = 0;
		u32 nt = 0, lk = 0;
		f64 far = 0;
		for (u32 i = 0; i < n; i++)
		{
			in.at = (u64)i * p;
			in.now = in.at + in.off + 1000 + rnd(500000);
			in.low = i & 1;
			//the last vsync before now
			dr += trim * 9450 - ppb * 1e-9 * p;
			trim = next;
			in.vs = (u64)(in.at + in.off + dr) / CB_SYNC_SF * CB_SYNC_SF + CB_SYNC_SF / 2;
			in.vs_low = i & 1;
			next = cb_sync_field(&s, &in);
			nt += next == 1 || next == -1;
			if (s.st == CB_SYNC_LOCK)
			{
				lk = lk ? lk : i;
				f64 e = fmod(dr - cb_sync_want(&s), p);
				e = e < -p / 2 ? e + p : e > p / 2 ? e - p
				                                   : e;
				far = fmax(far, fabs(e));
			}
		}
		const f64 want = fabs(ppb) * 1e-9 * p * n / 9450;
		printf("av_lock : %.1f h at %.3f ppb : locked in %.1f s , %u trims (%.1f by the drift) , off by %.0f us at most\n", n / 60. / 3600, ppb, lk / 60., nt, want, far / 486);
		CHECK(s.st == CB_SYNC_LOCK && !s.n_lost && far < 6 * CB_SYNC_SF && fabs(nt - want) < 6);
	}
}

static int av_lock()
{
	fails = 0;
	gc_config c0 = gc_cfg;
	t_clock();
	t_quantum();
	t_days();
	t_modes();
	t_slow();
	gc_cfg = c0;
	gc_reset(0x80003100);
	return fails;
}
UNIT_TEST(av_lock, av_lock);
#endif
