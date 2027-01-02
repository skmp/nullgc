//the board's sound , cb_audio.h
#include "cb_audio.h"
#include "clipper_drv.h"
#include "gc/gc_config.h"
#include "gc/host/audio_out.h"
#include "gc/host/audio_stretch.h"
#include "gc/host/av_clock.h"
#include "gc/host/video_out.h"

#define AUD_FIFO 2048
#define AUD_RATE 48000
#define AUD_HIGH 1536//32 ms : --time-rec audio stops its clock there
#define AUD_SPARE 32//never full : a write to a full queue holds the bus . w/ what is on its way still (posted : the store buffers' and the bridge's , 20 or so) when the level is read
#define AUD_LOW 288//6 ms : --audio-stretch looks every 2 ms or so
//w/o --audio-stretch and w/ the guest on this queue's own clock (av_clock.h) : what is in it when the sound starts stays in it .
//so it starts w/ 10 ms , of the sample the empty queue repeats anyway ; at a gap again , not more often than each second
#define AUD_LEAD 480
//there what a stall left too much (the repeats) goes above AUD_HIGH : the guest isn't held for it , its time is the picture's
static_assert(AUD_LOW + AST_FILL <= AUD_HIGH, "the stretched sound fits");

static clipper_io* io;
static s16 pl, pr;//the input frame before
static u32 pos;//the next output frame's place after it , 16.16
static u32 cur_rate;
static u32 last, since;//the last frame written , frames since the last lead
//a line in the log every 10 s of sound
#define AUD_LOG (AUD_RATE * 10)
static u32 n_out, n_drop, n_dry, peak;

static void aud_line()
{
	printf("audio : %u ms sent , %u ms dropped (queue full) , ran dry %u times , peak %u%s", n_out / (AUD_RATE / 1000),
	       n_drop / (AUD_RATE / 1000), n_dry, peak, peak ? "" : " (silence)");
	u32 lo, hi;
	if (gc_cfg.audio_stretch && ast_range(&lo, &hi))
		printf(" , tempo %u-%u%%", lo, hi);
	printf("\n");
	n_out = n_drop = n_dry = peak = 0;
}

//(the frames are posted : the last few of a push may not be in it right after one)
static u32 aud_level()
{
	return io->rd(CLIPPER_AUDIO_DATA) & 0xFFF;
}

//the guest is held at real time by this queue's clock , w/o --audio-stretch
static bool aud_own()
{
	u64 o;
	return !gc_cfg.audio_stretch && avc_good() && vo_due_off(&o);
}

void cb_audio_push(const s16* lr, u32 frames, u32 rate)
{
	if (!io || !rate)
		return;
	if (rate != cur_rate)
	{
		cur_rate = rate;
		pos = 0;
	}
	u32 lvl = aud_level();
	n_dry += !lvl;
	if (!lvl && avc_on && !gc_cfg.audio_stretch && since >= AUD_RATE)
	{
		for (; lvl < AUD_LEAD; lvl++)
			io->wr_post(CLIPPER_AUDIO_DATA, last);
		since = 0;
	}
	const u32 top = aud_own() ? AUD_HIGH : AUD_FIFO - AUD_SPARE;
	u32 room = lvl < top ? top - lvl : 0;
	const u32 o0 = n_out;
	u32 step = (u32)(((u64)rate << 16) / AUD_RATE);
	for (u32 i = 0; i < frames; i++)
	{
		s32 l = lr[i * 2], r = lr[i * 2 + 1];
		for (; pos < 0x10000; pos += step)
		{
			if (!room)
			{
				n_drop++;
				continue;
			}
			room--;
			n_out++;
			s32 ol = pl + (s32)(((s64)(l - pl) * pos) >> 16), or_ = pr + (s32)(((s64)(r - pr) * pos) >> 16);
			u32 a = ol < 0 ? -ol : ol, b = or_ < 0 ? -or_ : or_;
			peak = a > peak ? a : peak;
			peak = b > peak ? b : peak;
			last = (u32)(u16)ol | (u32)(u16)or_ << 16;
			io->wr_post(CLIPPER_AUDIO_DATA, last);
		}
		pos -= 0x10000;
		pl = (s16)l;
		pr = (s16)r;
	}
	since = since + n_out - o0 < AUD_RATE ? since + n_out - o0 : AUD_RATE;
	if (n_out + n_drop >= AUD_LOG)
		aud_line();
}

static bool aud_full()
{
	return !aud_own() && aud_level() > AUD_HIGH;
}

void cb_audio_open(clipper_io* i)
{
	io = i;
	pl = pr = 0;
	pos = cur_rate = 0;
	n_out = n_drop = n_dry = peak = 0;
	last = 0;
	since = AUD_RATE;
	audio_sink_set(cb_audio_push, aud_full, aud_level, AUD_LOW);
}

void cb_audio_close()
{
	if (!io)
		return;
	audio_sink_set(0);
	if (n_out + n_drop)
		aud_line();
	//an empty queue repeats its last sample : silence
	if (aud_level() < AUD_FIFO - AUD_SPARE)
		io->wr(CLIPPER_AUDIO_DATA, 0);
	io = 0;
}
