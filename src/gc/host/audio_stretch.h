#pragma once
#include "types.h"

//--audio-stretch : the guest's sound at the speed it comes in , the pitch stays (wsola : waveform similarity overlap add) ,
//between audio_sink_push and the host's queue (audio_out.cpp) . cpu thread only , no thread of its own
//the input plays on as it is . every WS_SEG frames : is it more than half of WS_SEEK away from where the tempo wants it ,
//it goes on from there , at the place that looks most like what would have come next , crossfaded over WS_OV . so at
//1.0 nothing is changed , both channels move together , and WS_OV frames wait here (8 ms) for what comes after them
#define WS_RATE 48000
#define WS_N 16384//ring , frames
#define WS_OV 384//8 ms
#define WS_SEG 1920//40 ms
#define WS_SEEK 960//20 ms : a period of 50 hz fits in
#define WS_FADE 240//5 ms , in and out of silence
#define WS_REP 4800//0.1 s : a stall goes on that long , then fades out
#define WS_ONE 0x10000

//tempos , 16.16 . lowest : each piece is heard 5 times , the grains are WS_SEG long at any low tempo , so slower only repeats
//the same more often (a buzz at 25 hz) : below that there are gaps . highest : a third of the sound is left , faster
//ones leave out larger parts
#define WS_MIN (WS_ONE / 5)
#define WS_MAX (WS_ONE * 3)

//the stretcher alone , no clock
struct wsola
{
	s16 in[WS_N * 2];
	s16 tail[WS_OV * 2];//cut : what would have come next
	u32 first, wr, rd;//frames since the start : the oldest one , the next to come in , to go out
	s64 want;//rd as the tempo has it , 16.16
	u32 seg;//frames out since the last look
	s32 rep;//that many may be repeated : 4 for each that came in , up to WS_REP
	u32 fade;//frames to go of the fade in
	bool play, cut;
	u32 n_jump, n_cut, n_gap;//tests
};
void ws_reset(wsola* w);
//n < WS_OV frames in . more than cap of them waiting : only the last keep stay , crossfaded
void ws_in(wsola* w, const s16* lr, u32 n, u32 cap, u32 keep);
static INLINE u32 ws_avail(const wsola* w)
{
	return w->wr - w->rd;
}
//up to n frames out (n >= WS_OV) . dry : the host is about to run out , go on w/ what is here (repeat some of it , then fade
//out) , stop : the sound ended , fade out now
u32 ws_out(wsola* w, s16* out, u32 n, u32 tempo, bool dry, bool stop);

//the host's side
typedef void ast_write_fn(const s16* lr, u32 frames, u32 rate);
typedef u32 ast_level_fn();
//level : the frames in its queue , under lo of them it may run dry before the next look , filled up to lo + AST_FILL
#define AST_FILL 1248
void ast_open(ast_write_fn* write, ast_level_fn* level, u32 lo);
void ast_reset();
//us : the wall clock , cyc : the guest's , limit : the guest is held at real time , the tempo stays <= 1.0
//late : the guest is held at real time by this very queue's clock (av_clock.h) and is that many frames behind now (< 0 ahead) : these come yet ,
//so what waits is told to the frame , a stall that is made up doesn't count as too little . what a longer one left too much of (its
//repeats) is played off a little faster , the guest isn't held for it : its time is the picture's
#define AST_NO_LATE 0x7FFFFFFF
void ast_push(const s16* lr, u32 frames, u32 rate, u64 us, u64 cyc, bool limit, s32 late = AST_NO_LATE);
void ast_pump(u64 us, u64 cyc, bool limit, s32 late = AST_NO_LATE);
//--time-rec audio : enough is waiting
bool ast_full();
//the guest's speed , 16.16
u32 ast_speed();
//the tempos since the last call , in % . false : nothing played
bool ast_range(u32* lo, u32* hi);
//tests
const wsola* ast_ws();
