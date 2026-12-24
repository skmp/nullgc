//the board's sound , cb_audio.h
#include "cb_audio.h"
#include "clipper_drv.h"
#include "gc/host/audio_out.h"

#define AUD_FIFO 2048
#define AUD_RATE 48000
#define AUD_SPARE 8//never full : a write to a full queue holds the bus

static clipper_io* io;
static s16 pl, pr;//the input frame before
static u32 pos;//the next output frame's place after it , 16.16
static u32 cur_rate;

void cb_audio_push(const s16* lr, u32 frames, u32 rate)
{
	if (!io || !rate)
		return;
	if (rate != cur_rate)
	{
		cur_rate = rate;
		pos = 0;
	}
	u32 lvl = io->rd(CLIPPER_AUDIO_DATA) & 0xFFF;
	u32 room = lvl + AUD_SPARE < AUD_FIFO ? AUD_FIFO - AUD_SPARE - lvl : 0;
	u32 step = (u32)(((u64)rate << 16) / AUD_RATE);
	for (u32 i = 0; i < frames; i++)
	{
		s32 l = lr[i * 2], r = lr[i * 2 + 1];
		for (; pos < 0x10000; pos += step)
		{
			if (!room)
				continue;
			room--;
			s32 ol = pl + (s32)(((s64)(l - pl) * pos) >> 16), or_ = pr + (s32)(((s64)(r - pr) * pos) >> 16);
			io->wr(CLIPPER_AUDIO_DATA, (u32)(u16)ol | (u32)(u16)or_ << 16);
		}
		pos -= 0x10000;
		pl = (s16)l;
		pr = (s16)r;
	}
}

void cb_audio_open(clipper_io* i)
{
	io = i;
	pl = pr = 0;
	pos = cur_rate = 0;
	audio_sink_set(cb_audio_push);
}

void cb_audio_close()
{
	if (!io)
		return;
	audio_sink_set(0);
	//an empty queue repeats its last sample : silence
	if ((io->rd(CLIPPER_AUDIO_DATA) & 0xFFF) < AUD_FIFO - AUD_SPARE)
		io->wr(CLIPPER_AUDIO_DATA, 0);
	io = 0;
}
