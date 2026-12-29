#pragma once
#include "types.h"

//audio sink , the emulation thread pushes interleaved stereo s16 frames (l , r , host endian)
//at 'rate' hz (32000 / 48000) , the ai/dsp feed it at the emulated rate
//(no 'lr' as a name here : spr.h has a macro of it)
void audio_sink_push(const s16* s, u32 frames, u32 rate);

//frontend sink , called from audio_sink_push on the emulation thread , 0 = null sink
//(it must not block for long : queue and return)
typedef void audio_sink_fn(const s16* s, u32 frames, u32 rate);
//full : its queue has no room for much more (a register read on the board , don't ask often) , 0 = never
typedef bool audio_full_fn();
//level , lo : its queue can be looked at , --audio-stretch works w/ it (audio_stretch.h , ast_open) , the sink is called at
//48 khz then , from audio_pump too
typedef u32 audio_level_fn();
void audio_sink_set(audio_sink_fn* fn, audio_full_fn* full = 0, audio_level_fn* level = 0, u32 lo = 0);
bool audio_sink_full();

//--audio-stretch : the sink wants more than the guest's pushes . cpu thread , between runs (cpu_events) and in the waits
//for the gx : the clock is looked at there every AUDIO_LOOK_US or so
#define AUDIO_LOOK_US 2000
void audio_pump();
extern u64 audio_pump_at;//the guest's time of the next one , ~0 : never
static INLINE void audio_wait()
{
	if (audio_pump_at != ~0ull)
		audio_pump();
}
//the clock , the tests have their own
extern u64 (*audio_time)();

//--wav file : the pushed stream is also written there (rate of the first push)
bool audio_out_init();
void audio_out_reset();
void audio_out_term();
