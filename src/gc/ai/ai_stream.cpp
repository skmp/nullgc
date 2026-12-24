#include "ai_stream.h"
#include "ai.h"
#include "gc/cpu_if.h"
#include "gc/di/di.h"
#include "gc/dsp/dsp.h"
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

//all of it goes out at 48 khz . a 32 khz input is 3 frames for 2 , on the line between them
#define OUT_RATE 48000
struct ais_rs
{
	s32 l, r;//the input frame before
	u32 pos;//the next output frame's place after it , in thirds
};

//the track's frames (at 48 khz) , AIS_LEAD of them behind : the ai dma's come up to 384 at a time and take as many of
//these w/ them . w/o a dma the tick sends what is over the lead
#define MIX_N 4096
#define AIS_LEAD 768
static s16 mix[MIX_N * 2];
static u32 mix_r, mix_n;
static ais_rs rs_dma, rs_ais;
static u32 cur_rate;//the track's , 0 : none plays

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
			v >>= 6;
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
	if (o < buf_ofs || (u64)o + AIS_BLOCK > (u64)buf_ofs + buf_n)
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

//-> 48 khz , up to 3 frames for 2 and one
static u32 resample(ais_rs* s, const s16* lr, u32 n, u32 rate, s16* out)
{
	if (rate == OUT_RATE)
	{
		memcpy(out, lr, n * 4);
		if (n)
		{
			s->l = lr[n * 2 - 2];
			s->r = lr[n * 2 - 1];
		}
		s->pos = 0;
		return n;
	}
	u32 k = 0;
	for (; n; n--, lr += 2)
	{
		for (; s->pos < 3; s->pos += 2, k++)
		{
			out[k * 2] = (s16)(s->l + (lr[0] - s->l) * (s32)s->pos / 3);
			out[k * 2 + 1] = (s16)(s->r + (lr[1] - s->r) * (s32)s->pos / 3);
		}
		s->pos -= 3;
		s->l = lr[0];
		s->r = lr[1];
	}
	return k;
}

static void mix_put(const s16* lr, u32 n)
{
	for (; n && mix_n < MIX_N; n--, mix_n++)
	{
		u32 w = (mix_r + mix_n) % MIX_N;
		mix[w * 2] = lr ? *lr++ : 0;
		mix[w * 2 + 1] = lr ? *lr++ : 0;
	}
}

//adds up to n of the track's frames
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

//the track's frames on their own , down to 'keep' of them
static void mix_send(u32 keep)
{
	while (mix_n > keep)
	{
		s16 t[256 * 2] = {};
		u32 n = mix_n - keep < 256 ? mix_n - keep : 256;
		mix_add(t, n);
		audio_sink_push(t, n, OUT_RATE);
	}
}

void ais_dma_push(const s16* lr, u32 frames, u32 rate)
{
	while (frames)
	{
		s16 t[(256 * 3 / 2 + 1) * 2];
		u32 n = frames < 256 ? frames : 256;
		u32 k = resample(&rs_dma, lr, n, rate, t);
		mix_add(t, k);
		audio_sink_push(t, k, OUT_RATE);
		lr += n * 2;
		frames -= n;
	}
}

void ais_dma_stop()
{
	if (!cur_rate)
		mix_send(0);
}

static u64 tick_cyc()
{
	//(exact at both rates)
	return (u64)AIS_TICK_FRAMES * GEKKO_CLOCK / cur_rate;
}

static void ais_tick(u32 param, u32 late)
{
	ais.ev = 0;
	s16 t[AIS_TICK_FRAMES * 2] = {}, o[(AIS_TICK_FRAMES * 3 / 2 + 1) * 2];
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
	u32 k = resample(&rs_ais, t, AIS_TICK_FRAMES, cur_rate, o);
	mix_put(o, k);
	if (!dsp_aid_runs())
		mix_send(AIS_LEAD);
	if (end)
		ais_stop();
	else
		ais.ev = sched_add(sched_now() - late + tick_cyc(), ais_tick, 0);
}

void ais_update()
{
	u32 r = ais.on && ai_stream_playing() ? ai_stream_rate() : 0;
	if (r == cur_rate)
		return;
	sched_cancel(ais.ev);
	ais.ev = 0;
	cur_rate = r;
	if (r)
	{
		rs_ais = {};
		if (mix_n < AIS_LEAD)
			mix_put(0, AIS_LEAD - mix_n);
		ais.ev = sched_in(tick_cyc(), ais_tick, 0);
	}
	else if (!dsp_aid_runs())
		mix_send(0);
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
		return ais.on ? ((ais.start + (ais.pos ? ais.pos - AIS_BLOCK : 0)) & ~0x7FFFu) >> 2 : 0;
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
	cur_rate = mix_n = buf_n = 0;
	rs_dma = rs_ais = {};
}

void ais_term()
{
	mix_send(0);
	cur_rate = 0;
}
