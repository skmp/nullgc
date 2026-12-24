#pragma once
#include "types.h"

//audio sink , the emulation thread pushes interleaved stereo s16 frames (l , r , host endian)
//at 'rate' hz (32000 / 48000) , the ai/dsp feed it at the emulated rate
void audio_sink_push(const s16* lr, u32 frames, u32 rate);

//frontend sink , called from audio_sink_push on the emulation thread , 0 = null sink
//(it must not block for long : queue and return)
typedef void audio_sink_fn(const s16* lr, u32 frames, u32 rate);
//full : its queue has no room for much more (a register read on the board , don't ask often) , 0 = never
typedef bool audio_full_fn();
void audio_sink_set(audio_sink_fn* fn, audio_full_fn* full = 0);
bool audio_sink_full();

//--wav file : the pushed stream is also written there (rate of the first push)
bool audio_out_init();
void audio_out_reset();
void audio_out_term();
