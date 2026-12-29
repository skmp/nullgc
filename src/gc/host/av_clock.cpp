//the sound's clock , av_clock.h
#include "av_clock.h"
#include "audio_out.h"
#include "time_rec.h"
#include <stdio.h>
#include <string.h>

#define ONE ((s64)1 << 32)
//a 48 khz frame is 1000000 / 48000 us , 65536ths
#define F_NUM (65536ull * 125)
#define F_DEN 6
//the host was away in the middle of a look
#define LATE 20
//off by more than that (frames , and 1/64 of what there should be) : not the counter's doing
#define OFF 96
#define BAD_N 3
//rate and slope : +- 1000 and 2000 ppm at most
#define R_MAX (ONE / 1000)
#define S_MAX (ONE / 500)

bool avc_on;
u64 avc_q;
void (*avc_log_hook)();
u64 (*avc_host)() = plat_time_us;
static avc_clk K;
static u32 (*rd_cnt)();

void avc_start(avc_clk* k, u64 h, u32 cnt)
{
	memset(k, 0, sizeof(*k));
	k->h0 = k->hn = h;
	k->t0 = k->b0 = h << 16;
	k->rate = k->slope = ONE;
	k->n = k->n0 = cnt;
}

u64 avc_at(const avc_clk* k, u64 h)
{
	u64 d = h > k->h0 ? h - k->h0 : 0;
	//(in two : a clock nobody asked for hours)
	return k->t0 + (d >> 16) * (u64)k->slope + ((d & 0xFFFF) * (u64)k->slope >> 16);
}

static u64 when(const avc_clk* k, u64 n)
{
	return k->b0 + (n - k->n0) * F_NUM / F_DEN;
}

u64 avc_when(const avc_clk* k, u32 cnt)
{
	u64 n = k->n + (s64)(s32)(cnt - (u32)k->n);
	return n > k->n0 ? when(k, n) : k->b0;
}

static s64 lim(s64 v, s64 m)
{
	return v < -m ? -m : v > m ? m
	                           : v;
}

void avc_read(avc_clk* k, u64 h1, u32 cnt, u64 h2)
{
	k->looks++;
	const u64 dt = h2 - k->hn, d = (u32)(cnt - (u32)k->n), want = dt * 48 / 1000, tol = OFF + want / 64;
	const u64 now = avc_at(k, h2);
	if (d + tol < want || d > want + tol)
	{
		if (++k->bad >= BAD_N)
			k->dead = true;
		k->slope = k->rate;
	}
	else
	{
		k->bad = 0;
		k->n += d;
		k->hn = h2;
		k->late += h2 - h1 > LATE;
		//where it is : from the counter's step to the next , and the look's own length (a long one : sure to be off all the same ,
		//where every read is one the clock would be nobody's otherwise)
		const u64 lo = when(k, k->n), hi = when(k, k->n + 1), a = avc_at(k, h1);
		const s64 e = now < lo ? (s64)(lo - now) : a > hi ? -(s64)(a - hi)
		                                                  : 0;
		//(e / 65536 us of AVC_LOOK)
		const s64 r = lim(e, 65536 * 200) * 65536 / AVC_LOOK;
		k->rate = ONE + lim(k->rate - ONE + r / 32, R_MAX);
		k->slope = k->rate + lim(e * (65536 / 2) / AVC_LOOK, S_MAX);
	}
	k->t0 = now;
	k->h0 = h2;
}

static void look(u64 h)
{
	if (K.dead)
	{
		//(the line's start goes along)
		if (h - K.h0 > 1000000)
		{
			K.t0 = avc_at(&K, h);
			K.h0 = h;
		}
		return;
	}
	if (h - K.h0 < AVC_LOOK)
		return;
	static u32 pc;
	const u32 oc = pc;
	u32 c = 0;
	u64 h2 = h;
	for (u32 i = 0; i < 3; i++)
	{
		h = i ? avc_host() : h;
		c = rd_cnt();
		h2 = avc_host();
		if (h2 - h <= LATE)
			break;
	}
	pc = c;
	avc_read(&K, h, c, h2);
	if (K.dead)
		printf("time : the board's sound counter %s (%u frames , %llu us) : the a9's timer alone is the clock from here on\n",
		       c == oc ? "stands still" : "jumped", c - (u32)K.n, (unsigned long long)(h2 - K.hn));
}

static u64 now_fx()
{
	u64 h = avc_host();
	look(h);
	return avc_at(&K, h > K.h0 ? h : K.h0);
}

u64 avc_us()
{
	return now_fx() >> 16;
}

u64 avc_cyc()
{
	return avc_us() * AVC_CYC;
}

u64 avc_cnt_cyc(u32 cnt)
{
	return (avc_when(&K, cnt) >> 16) * AVC_CYC + AVC_FRAME / 2;
}

bool avc_good()
{
	return avc_on && !K.dead;
}

s32 avc_ppb()
{
	return (s32)((K.rate - ONE) * 1000000000 / ONE);
}

void avc_open(u32 (*cnt)())
{
	rd_cnt = cnt;
	avc_start(&K, avc_host(), cnt());
	avc_on = true;
	avc_q = 0;
	trec_time = audio_time = avc_us;
}

void avc_close()
{
	if (!avc_on)
		return;
	avc_on = false;
	avc_q = 0;
	avc_log_hook = 0;
	trec_time = audio_time = plat_time_us;
}
