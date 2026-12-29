#include "audio_out.h"
#include "audio_stretch.h"
#include "av_clock.h"
#include "time_rec.h"
#include "video_out.h"
#include "gc/cpu_if.h"
#include "gc/gc_config.h"
#include "gc/sched.h"
#include "platform/plat.h"

static audio_sink_fn* sink;
static audio_full_fn* sink_full;
static bool stretch;
static u64 pump_us;
u64 audio_pump_at = ~0ull;
u64 (*audio_time)() = plat_time_us;
static plat_file* wav;
static u64 wav_bytes;
static u32 wav_rate;

static void wr_le32(u8* p, u32 v)
{
	p[0] = (u8)v;
	p[1] = (u8)(v >> 8);
	p[2] = (u8)(v >> 16);
	p[3] = (u8)(v >> 24);
}

//44 byte pcm header , sizes patched at close
static void wav_header()
{
	u8 h[44];
	u32 len = wav_bytes > 0xFFFFFFD3ull ? 0xFFFFFFD3u : (u32)wav_bytes;
	memcpy(h, "RIFF", 4);
	wr_le32(h + 4, 36 + len);
	memcpy(h + 8, "WAVEfmt ", 8);
	wr_le32(h + 16, 16);
	wr_le32(h + 20, 1 | (2 << 16));//pcm , 2 channels
	wr_le32(h + 24, wav_rate);
	wr_le32(h + 28, wav_rate * 4);
	wr_le32(h + 32, 4 | (16 << 16));//block align , bits
	memcpy(h + 36, "data", 4);
	wr_le32(h + 40, len);
	plat_file_write(wav, 0, h, 44);
}

//the guest is held at real time
static bool limited()
{
	return trec_on || vo_paced();
}

//its clock is the sound's : the frames it's behind
static s32 behind(u64 us)
{
	u64 o;
	if (!vo_due_off(&o))
		return AST_NO_LATE;
	return (s32)((s64)(us * AVC_CYC - o - sched_now()) / AVC_FRAME);
}

void audio_sink_push(const s16* lr, u32 frames, u32 rate)
{
	if (wav)
	{
		if (wav_rate == 0)
		{
			wav_rate = rate;
			wav_header();
		}
		else if (rate != wav_rate)
		{
			static bool warned;
			if (!warned)
				printf("audio: rate %u -> %u , the wav keeps %u\n", wav_rate, rate, wav_rate);
			warned = true;
		}
		u8 buf[1024];
		u32 n = frames * 2;
		for (u32 i = 0; i < n;)
		{
			u32 k = 0;
			for (; k < sizeof(buf) && i < n; k += 2, i++)
			{
				buf[k] = (u8)lr[i];
				buf[k + 1] = (u8)((u16)lr[i] >> 8);
			}
			wav_bytes += plat_file_write(wav, 44 + wav_bytes, buf, k);
		}
	}
	if (stretch)
	{
		pump_us = audio_time();
		ast_push(lr, frames, rate, pump_us, sched_now(), limited(), behind(pump_us));
	}
	else if (sink)
		sink(lr, frames, rate);
}

void audio_pump()
{
	u64 us = audio_time();
	//(the waits come by more often , the speed may have been guessed too high)
	if (us - pump_us >= AUDIO_LOOK_US / 2)
	{
		pump_us = us;
		ast_pump(us, sched_now(), limited(), behind(us));
	}
	u64 d = (u64)ast_speed() * (AUDIO_LOOK_US * (GEKKO_CLOCK / 1000000)) >> 16;
	audio_pump_at = sched_now() + (d < 16384 ? 16384 : d);
}

void audio_sink_set(audio_sink_fn* fn, audio_full_fn* full, audio_level_fn* level, u32 lo)
{
	sink = fn;
	sink_full = full;
	stretch = fn && level && gc_cfg.audio_stretch;
	audio_pump_at = stretch ? 0 : ~0ull;
	if (stretch)
		ast_open(fn, level, lo);
}

bool audio_sink_full()
{
	return stretch ? ast_full() : sink_full && sink_full();
}

bool audio_out_init()
{
	if (!gc_cfg.wav_file)
		return true;
	wav = plat_file_open(gc_cfg.wav_file, PLAT_FILE_CREATE);
	if (!wav)
		printf("audio: can't write %s\n", gc_cfg.wav_file);
	return wav != 0;
}

void audio_out_reset()
{
	//(the guest's clock starts again)
	if (stretch)
	{
		ast_reset();
		audio_pump_at = 0;
	}
}

void audio_out_term()
{
	if (!wav)
		return;
	if (wav_rate == 0)
		wav_rate = 32000;
	wav_header();
	plat_file_close(wav);
	wav = 0;
}
