#include "ai_stream.h"
#include "ai.h"
#include "gc/cpu_if.h"
#include "gc/di/di.h"
#include "gc/gc_context.h"
#include "gc/host/audio_out.h"
#include "gc/sched.h"

#define ais (gc_ctx()->ais)

#define AIS_TICK_BLOCKS 8
#define AIS_TICK_FRAMES (AIS_TICK_BLOCKS * AIS_BLOCK_FRAMES)

//read ahead , as the drive reads it
#define AIS_BUF 0x8000
static u8 buf[AIS_BUF];
static u32 buf_ofs, buf_n;

//the ai dma's frames at the stream's rate , ahead of the track's by up to a push of them
#define MIX_N 4096
#define MIX_LEAD 512
static s16 mix[MIX_N * 2];
static u32 mix_r, mix_n;
static s16 mix_l[2];//the input frame before
static u32 mix_pos, mix_irate;//the next output frame's place after it , 16.16
static u32 out_rate;//0 : no track plays

void ais_decode(const u8* b, ais_hist* h, s16* lr)
{
	static const s32 k1[4] = { 0, 60, 115, 98 }, k2[4] = { 0, 0, -52, -55 };
	for (u32 c = 0; c < 2; c++)
	{
		u32 f = b[c] >> 4 & 3, sh = b[c] & 15;
		s32 s1 = h[c].s1, s2 = h[c].s2;
		for (u32 i = 0; i < AIS_BLOCK_FRAMES; i++)
		{
			s32 n = c ? b[4 + i] >> 4 : b[4 + i] & 15;
			s32 v = ((s32)(s16)(n << 12) >> sh) * 64;
			s32 p = (s1 * k1[f] + s2 * k2[f] + 32) >> 6;
			//the predictor's range
			p = p < -0x200000 ? -0x200000 : p > 0x1FFFFF ? 0x1FFFFF
			                                             : p;
			v += p;
			s2 = s1;
			s1 = v;
			v = (v + 32) >> 6;
			lr[i * 2 + c] = (s16)(v < -32768 ? -32768 : v > 32767 ? 32767
			                                                      : v);
		}
		h[c].s1 = s1;
		h[c].s2 = s2;
	}
}

//the next block , false : the track is over and nothing follows
static bool next_block(u8* b)
{
	if (ais.pos + AIS_BLOCK > ais.len)
	{
		if (ais.stop || ais.nlen < AIS_BLOCK)
			return false;
		ais.start = ais.nstart;
		ais.len = ais.nlen;
		ais.pos = 0;
	}
	u32 o = ais.start + ais.pos;
	if (o < buf_ofs || o + AIS_BLOCK > buf_ofs + buf_n)
	{
		buf_ofs = o;
		buf_n = AIS_BUF;
		if (!di_disc_read(o, buf, AIS_BUF))
		{
			//past the disc's end , or close to it
			buf_n = AIS_BLOCK;
			if (!di_disc_read(o, buf, AIS_BLOCK))
				memset(buf, 0, AIS_BLOCK);
		}
	}
	memcpy(b, buf + (o - buf_ofs), AIS_BLOCK);
	ais.pos += AIS_BLOCK;
	return true;
}

static void mix_put(s16 l, s16 r)
{
	if (mix_n == MIX_N)
		return;
	u32 w = (mix_r + mix_n++) % MIX_N;
	mix[w * 2] = l;
	mix[w * 2 + 1] = r;
}

void ais_dma_push(const s16* lr, u32 frames, u32 rate)
{
	if (!out_rate)
	{
		audio_sink_push(lr, frames, rate);
		return;
	}
	if (!mix_n)
	{
		//the first ones , or after a pause : a lead , so that it doesn't run dry between two pushes
		for (u32 i = 0; i < MIX_LEAD; i++)
			mix_put(0, 0);
		mix_l[0] = mix_l[1] = 0;
		mix_pos = 0;
	}
	if (rate != mix_irate)
		mix_pos = 0;
	mix_irate = rate;
	u32 step = (u32)(((u64)rate << 16) / out_rate);
	for (u32 i = 0; i < frames; i++, lr += 2)
	{
		for (; mix_pos < 0x10000; mix_pos += step)
			mix_put((s16)(mix_l[0] + (s32)(((s64)(lr[0] - mix_l[0]) * mix_pos) >> 16)),
			        (s16)(mix_l[1] + (s32)(((s64)(lr[1] - mix_l[1]) * mix_pos) >> 16)));
		mix_pos -= 0x10000;
		mix_l[0] = lr[0];
		mix_l[1] = lr[1];
	}
}

//adds the dma's frames to n of the track's
static void mix_add(s16* lr, u32 n)
{
	for (u32 i = 0; i < n && mix_n; i++, mix_n--, mix_r = (mix_r + 1) % MIX_N)
		for (u32 c = 0; c < 2; c++)
		{
			s32 v = lr[i * 2 + c] + mix[mix_r * 2 + c];
			lr[i * 2 + c] = (s16)(v < -32768 ? -32768 : v > 32767 ? 32767
			                                                      : v);
		}
}

//no track any more : what is left of the dma's goes out , the next ones go out on their own
static void mix_end()
{
	while (out_rate && mix_n)
	{
		s16 t[AIS_TICK_FRAMES * 2] = {};
		u32 n = mix_n < AIS_TICK_FRAMES ? mix_n : AIS_TICK_FRAMES;
		mix_add(t, n);
		audio_sink_push(t, n, out_rate);
	}
	out_rate = 0;
	mix_n = 0;
}

static u64 tick_cyc()
{
	//(exact at both rates)
	return (u64)AIS_TICK_FRAMES * GEKKO_CLOCK / out_rate;
}

static void ais_tick(u32 param, u32 late)
{
	ais.ev = 0;
	s16 t[AIS_TICK_FRAMES * 2] = {};
	bool end = false;
	for (u32 i = 0; i < AIS_TICK_BLOCKS && !end; i++)
	{
		u8 b[AIS_BLOCK];
		end = !next_block(b);
		if (!end)
			ais_decode(b, ais.h, t + i * AIS_BLOCK_FRAMES * 2);
	}
	//left the low byte , 0xFF is all of it
	u32 vr = ai_volume();
	for (u32 c = 0; c < 2; c++)
	{
		s32 v = vr >> (c * 8) & 0xFF;
		v += v >> 7;
		for (u32 i = 0; i < AIS_TICK_FRAMES; i++)
			t[i * 2 + c] = (s16)((t[i * 2 + c] * v) >> 8);
	}
	mix_add(t, AIS_TICK_FRAMES);
	audio_sink_push(t, AIS_TICK_FRAMES, out_rate);
	if (end)
		ais_stop();
	else
		ais.ev = sched_add(sched_now() - late + tick_cyc(), ais_tick, 0);
}

void ais_update()
{
	u32 r = ais.on && ai_stream_playing() ? ai_stream_rate() : 0;
	if (r == out_rate)
		return;
	sched_cancel(ais.ev);
	ais.ev = 0;
	mix_end();
	out_rate = r;
	if (r)
		ais.ev = sched_in(tick_cyc(), ais_tick, 0);
}

void ais_play(u32 start, u32 len)
{
	ais.nstart = start;
	ais.nlen = len;
	ais.stop = 0;
	if (ais.on)
		return;
	ais.start = start;
	ais.len = len;
	ais.pos = 0;
	memset(ais.h, 0, sizeof(ais.h));
	buf_n = 0;
	ais.on = len >= AIS_BLOCK;
	ais_update();
}

void ais_stop_at_end()
{
	ais.stop = ais.on;
}

void ais_stop()
{
	ais.on = ais.stop = 0;
	ais_update();
}

u32 ais_status(u32 sub)
{
	switch (sub)
	{
	case 0:
		return ais.on;
	case 1:
		//by the 32 kb it reads at a time
		return ais.on ? ((ais.start + ais.pos) & ~0x7FFFu) >> 2 : 0;
	case 2:
		return ais.on ? ais.start >> 2 : 0;
	case 3:
		return ais.on ? ais.len : 0;
	}
	return 0;
}

void ais_reset()
{
	//(the state was zeroed)
	out_rate = mix_n = mix_pos = mix_irate = buf_n = 0;
}

void ais_term()
{
	mix_end();
}
