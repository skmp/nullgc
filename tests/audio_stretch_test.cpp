//--audio-stretch (gc/host/audio_stretch.h) : a guest and a host's queue on a clock of our own
#include "unit.h"
#include "gc/host/audio_stretch.h"
#include "gc/cpu_if.h"
#include <math.h>
#include <vector>

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d : %s\n",__FILE__,__LINE__,#c); } } while(0)
#define PI_ 3.14159265358979

//---- the signals , by the guest's frame ----
static u32 sig;
static const f64 mix_f[3] = { 220, 554.4, 1318.5 };
static void frame(u32 i, s16* o)
{
	f64 t = i / (f64)WS_RATE;
	f64 l = 0, r = 0;
	if (sig == 1)
	{
		for (u32 k = 0; k < 3; k++)
		{
			l += 5000 * sin(2 * PI_ * mix_f[k] * t);
			r += 5000 * sin(2 * PI_ * mix_f[k] * t + 1);
		}
	}
	else if (sig == 2)
		//told apart , frame by frame
		l = (f64)(s32)((i * 7919) % 60000) - 30000, r = -l;
	else
	{
		l = 12000 * sin(2 * PI_ * sig * t);
		r = 12000 * sin(2 * PI_ * sig * t + 1);
	}
	o[0] = (s16)lrint(l);
	o[1] = (s16)lrint(r);
}

//---- the host's queue ----
static u32 q_max;
static std::vector<s16> out;//what was heard , l r
static std::vector<s16> q;
static u32 q_rd, n_dry;
static u32 lvl()
{
	return (u32)(q.size() / 2) - q_rd;
}
static void wr(const s16* lr, u32 n, u32 rate)
{
	CHECK(rate == WS_RATE);
	q.insert(q.end(), lr, lr + n * 2);
	q_max = lvl() > q_max ? lvl() : q_max;
}
static f64 q_frac;
static void drain(u32 us)
{
	for (q_frac += us * (WS_RATE / 1e6); q_frac >= 1; q_frac--)
	{
		if (lvl())
		{
			out.push_back(q[q_rd * 2]);
			out.push_back(q[q_rd * 2 + 1]);
			q_rd++;
		}
		else
		{
			//(the board repeats the last one)
			n_dry += ast_ws()->play;
			out.push_back(out.empty() ? 0 : out[out.size() - 2]);
			out.push_back(out.size() < 2 ? 0 : out[out.size() - 2]);
		}
	}
}

//---- the guest ----
#define TICK 50//us
static u64 us, look;
static f64 cyc;
static u32 n_in, block, rate = WS_RATE;
static f64 push_at;
static bool limit;
static u32 t_lo, t_hi;
static u64 t_sum, t_n;

static void sim_start(u32 s, u32 b, bool lim)
{
	sig = s;
	block = b;
	limit = lim;
	us = 1000000;
	cyc = push_at = q_frac = 0;
	look = 0;
	q.clear();
	out.clear();
	q_rd = q_max = n_in = n_dry = 0;
	ast_open(wr, lvl, 288);
}
static void t_clear()
{
	t_lo = ~0u;
	t_hi = t_sum = t_n = 0;
	n_dry = 0;
	out.clear();
}
static void pump()
{
	ast_pump(us, (u64)cyc, limit);
	look = us + 2000;
}
static void tempo_seen()
{
	u32 lo, hi;
	if (!ast_range(&lo, &hi))
		return;
	t_lo = lo < t_lo ? lo : t_lo;
	t_hi = hi > t_hi ? hi : t_hi;
	t_sum += (lo + hi) / 2;
	t_n++;
}
//ms of wall clock . speed : the guest's . mode : smooth , paced (a field at 3 times the speed , then asleep) , heavy (a
//frame of 80 ms : half of it the cpu , then a wait for the gx) . sound : false : its dma is off
enum
{
	SMOOTH,
	PACED,
	HEAVY
};
static void sim(u32 ms, f64 speed, u32 mode = SMOOTH, bool sound = true)
{
	for (u32 n = 0; n < ms * 1000 / TICK; n++)
	{
		us += TICK;
		drain(TICK);
		f64 v = speed;
		bool sleeps = false;
		if (mode == PACED)
		{
			sleeps = cyc >= (floor((us - 1000000) * 6e-5) + 1) * (GEKKO_CLOCK / 60) * speed;
			v = sleeps ? 0 : speed * 3;
		}
		if (mode == HEAVY)
			v = us % 80000 < 40000 ? speed * 2 : 0;
		cyc += v * TICK * 486;
		if (!sound)
			push_at = cyc;
		while (cyc - push_at >= (f64)block * GEKKO_CLOCK / rate)
		{
			push_at += (f64)block * GEKKO_CLOCK / rate;
			std::vector<s16> b(block * 2);
			for (u32 i = 0; i < block; i++)
				frame(n_in++, &b[i * 2]);
			ast_push(b.data(), block, rate, us, (u64)cyc, limit);
		}
		if (!sleeps && us >= look)
			pump();
		tempo_seen();
	}
}

//---- what is heard ----
//the frequency (rising zero crossings , placed between the frames)
static f64 freq(u32 c)
{
	f64 a = -1, b = -1;
	u32 n = 0;
	for (u32 i = 1; i < out.size() / 2; i++)
	{
		s32 x = out[i * 2 - 2 + c], y = out[i * 2 + c];
		if (x < 0 && y >= 0)
		{
			b = i - (f64)y / (y - x);
			if (a < 0)
				a = b;
			else
				n++;
		}
	}
	return n ? n * WS_RATE / (b - a) : 0;
}
//a tone's part of the sound (0 .. 1 of its power)
static f64 power(f64 f, u32 c)
{
	//in pieces of 50 ms : the jumps move its phase
	f64 p = 0;
	u32 n = 2400, k = 0;
	for (; (k + 1) * n <= out.size() / 2; k++)
	{
		f64 re = 0, im = 0;
		for (u32 i = 0; i < n; i++)
		{
			f64 h = 1 - cos(2 * PI_ * i / n), v = out[(k * n + i) * 2 + c] * h;
			re += v * cos(2 * PI_ * f * i / WS_RATE);
			im += v * sin(2 * PI_ * f * i / WS_RATE);
		}
		p += (re * re + im * im) * 4 / ((f64)n * n);
	}
	return k ? p / k : 0;
}
static u32 step_max()
{
	u32 m = 0;
	for (u32 i = 2; i < out.size(); i++)
	{
		u32 d = (u32)abs(out[i] - out[i - 2]);
		m = d > m ? d : m;
	}
	return m;
}

//no jump in the sound : no step from frame to frame larger than the signal's own (5% , and the rounding)
static void t_smooth(f64 amp, f64 f)
{
	u32 m = step_max(), w = (u32)(amp * 2 * PI_ * f / WS_RATE * 1.05) + 14;
	CHECK(m <= w);
	if (m > w)
		printf("  a step of %u , at most %u\n", m, w);
}

//tones at tempos from the lowest to the highest
static void t_tones()
{
	static const u32 fs[4] = { 60, 440, 1000, 5000 };
	static const f64 sp[8] = { 0.25, 0.35, 0.5, 0.8, 0.95, 1.3, 2, 2.9 };
	for (u32 f : fs)
		for (f64 s : sp)
		{
			sim_start(f, 240, s < 1);
			sim(1500, s);
			t_clear();
			u32 g = ast_ws()->n_gap, n0 = n_in;
			sim(3000, s);
			for (u32 c = 0; c < 2; c++)
				CHECK(fabs(freq(c) - f) < f * (f < 100 ? 0.01 : 0.002));
			//(60 hz : the search has hardly a period to choose from)
			t_smooth(12000, f < 100 ? f * 1.3 : f);
			//all of it is heard , in the time it took
			CHECK(!n_dry && ast_ws()->n_gap == g && !ast_ws()->n_cut);
			f64 avg = (f64)t_sum / t_n / 100;
			CHECK(fabs(avg - s) < 0.05 * s + 0.01 && fabs((n_in - n0) / 144000. - s) < 0.01);
			CHECK(q_max <= 1536);
		}
}

//a mix : each tone keeps its place and its power , left and right the same
static void t_mix()
{
	for (f64 s : { 0.25, 0.5, 0.75, 1.5, 2.5 })
	{
		sim_start(1, 240, s < 1);
		sim(1500, s);
		t_clear();
		sim(3000, s);
		CHECK(!n_dry);
		t_smooth(5000, mix_f[0] + mix_f[1] + mix_f[2]);
		for (f64 f : mix_f)
		{
			f64 a = power(f, 0) / 25e6, b = power(f, 1) / 25e6;
			CHECK(a > 0.88 && a < 1.05 && fabs(a - b) < 0.02);
			CHECK(power(f * 1.3, 0) / 25e6 < 0.03);
		}
	}
}

//at the console's speed : bit for bit , paced by the field too . the first piece fades in
static void t_same()
{
	for (u32 mode : { SMOOTH, PACED })
		for (bool lim : { true, false })
		{
			sim_start(2, 160, lim);
			sim(4000, 1, mode);
			t_clear();
			sim(3000, 1, mode);
			u32 at = 0;
			s16 o[2];
			for (; at < n_in; at++)
			{
				frame(at, o);
				if (o[0] == out[0] && o[1] == out[1] && at + 60000 > n_in - 144000)
					break;
			}
			bool same = true;
			for (u32 i = 0; i < out.size() / 2; i++)
			{
				frame(at + i, o);
				same &= o[0] == out[i * 2] && o[1] == out[i * 2 + 1];
			}
			CHECK(same && !n_dry && t_lo == 100 && t_hi == 100);
			//what waits , just after a push : the latency
			CHECK(lvl() + ws_avail(ast_ws()) < 45 * 48);
		}
}

//paced , ntsc and pal , nothing looks while the guest sleeps and it wakes up to 8 ms late : nothing is stretched once it
//has settled , what waits stays small (a sleep isn't taken for a slow guest : each time that added to it)
static void t_paced()
{
	for (f64 hz : { 59.94, 50. })
	{
		sim_start(440, 240, true);
		f64 end = 0, wait = 0;
		u32 n = 0, r = 1;
		for (u32 f = 1; f <= hz * 40; f++)
		{
			r = r * 1103515245 + 12345;
			f64 to = 1000000 + f * 1e6 / hz + (r >> 16) % 8000;
			for (end += GEKKO_CLOCK / hz; us < to || cyc < end;)
			{
				us += TICK;
				drain(TICK);
				if (cyc < end)
				{
					cyc = fmin(cyc + TICK * 486. * 1.5, end);
					for (; cyc >= push_at; push_at += 240. * GEKKO_CLOCK / WS_RATE)
					{
						s16 b[240 * 2];
						for (u32 i = 0; i < 240; i++)
							frame(n_in++, b + i * 2);
						ast_push(b, 240, WS_RATE, us, (u64)cyc, true);
					}
					if (us >= look)
						pump();
				}
				tempo_seen();
				wait += lvl() + ws_avail(ast_ws());
				n++;
			}
			if (f == (u32)(hz * 10))
			{
				t_clear();
				wait = n = 0;
			}
		}
		CHECK(!n_dry && t_lo == 100 && wait / n < 40 * 48);
	}
}

//32 khz comes out right , at 1.0 and slower , and a change on the way
static void t_rate()
{
	for (f64 s : { 0.4, 1. })
	{
		//(the tones are by the guest's frame : 3 / 2 of it is heard as it was at 48 khz)
		rate = 32000;
		sim_start(600, 160, true);
		sim(1500, s);
		t_clear();
		sim(2000, s);
		CHECK(fabs(freq(0) - 400) < 1 && fabs(freq(1) - 400) < 1 && !n_dry);
		t_smooth(12000, 400);
		rate = WS_RATE;
		sim(500, s);
		t_clear();
		sim(2000, s);
		CHECK(fabs(freq(0) - 600) < 1 && fabs(freq(1) - 600) < 1 && !n_dry);
		t_smooth(12000, 600);
	}
}

static u32 heard()
{
	u32 n = 0;
	for (u32 i = 0; i < out.size(); i++)
		if (abs(out[i]) > 50)
			n = i / 2;
	return n / 48;
}

//a stall : 0.1 s and what waited , faded out , silence , and back w/o a click . the sound's end : less than that
static void t_stall()
{
	sim_start(440, 240, true);
	sim(1000, 1);
	t_clear();
	sim(1000, 0);
	CHECK(heard() > 60 && heard() < 160 && !ast_ws()->play);
	CHECK(!out[out.size() - 1] && !out[out.size() - 2]);
	t_smooth(12000, 440 * 1.1);
	t_clear();
	sim(2000, 1);
	t_smooth(12000, 440 * 1.1);
	//(limited : no faster to catch up)
	CHECK(t_hi == 100 && ast_ws()->play && !n_dry);
	t_clear();
	sim(500, 1, SMOOTH, false);
	CHECK(heard() < 150 && !ast_ws()->play);
	t_smooth(12000, 440 * 1.1);
}

//the speed goes up and down , in steps and by chance : no gaps from a quarter up , limited never over 1.0
static void t_steps()
{
	for (bool lim : { true, false })
	{
		sim_start(440, 240, lim);
		sim(1000, 1);
		t_clear();
		for (u32 i = 0; i < 6; i++)
		{
			sim(500, 0.4);
			sim(500, i & 1 ? 1.5 : 1);
			CHECK(lvl() + ws_avail(ast_ws()) < 120 * 48);
		}
		u32 r = 1;
		for (u32 i = 0; i < 100; i++)
		{
			r = r * 1103515245 + 12345;
			sim(17 + (r >> 16) % 30, 0.3 + 0.7 * ((r >> 8) % 100) / 100);
		}
		CHECK(!n_dry && !ast_ws()->n_gap);
		CHECK(lim ? t_hi == 100 : t_hi > 100);
		CHECK(fabs(freq(0) - 440) < 1);
		t_smooth(12000, 440);
		CHECK(q_max <= 1536);
	}
}

//slow frames : a wait of 40 ms in each , the ai's blocks from 3 to 20 ms
static void t_heavy()
{
	for (u32 b : { 160, 960 })
		for (f64 s : { 0.25, 0.5, 0.7 })
		{
			sim_start(440, b, true);
			sim(1500, s, HEAVY);
			t_clear();
			u32 g = ast_ws()->n_gap;
			sim(4000, s, HEAVY);
			CHECK(!n_dry && ast_ws()->n_gap == g && t_hi <= 100);
			t_smooth(12000, 440);
			CHECK(fabs((f64)t_sum / t_n / 100 - s) < 0.05);
		}
}

//slower than the lowest tempo : gaps , faded , few . faster than the highest : crossfaded over
static void t_beyond()
{
	sim_start(440, 160, true);
	sim(1000, 0.1);
	t_clear();
	u32 g = ast_ws()->n_gap;
	sim(6000, 0.1);
	g = ast_ws()->n_gap - g;
	CHECK(g > 2 && g < 15 && t_lo == 20 && !n_dry);
	t_smooth(12000, 440 * 1.1);
	for (f64 s : { 4., 20. })
	{
		sim_start(440, 160, false);
		sim(1000, s);
		t_clear();
		sim(2000, s);
		CHECK(t_hi == 300 && !n_dry && !ast_ws()->n_gap && ast_ws()->n_cut && q_max <= 1536);
		CHECK(fabs(freq(0) - 440) < 1);
		t_smooth(12000, 440);
	}
}

static int audio_stretch_tests()
{
	fails = 0;
	t_tones();
	t_mix();
	t_same();
	t_paced();
	t_rate();
	t_stall();
	t_steps();
	t_heavy();
	t_beyond();
	return fails;
}
UNIT_TEST(audio_stretch, audio_stretch_tests);
