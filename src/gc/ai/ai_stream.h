#pragma once
#include "types.h"

//dvd streaming audio : the drive reads a track of adpcm on its own (0xE1) and the ai plays it , w/ AIVR's volume , over the
//ai dma's samples . 32 byte blocks of 28 stereo frames : a header byte a channel (shift , filter) , twice , then a byte a
//frame (left the low nibble)
//the track moves only while AICR's PSTAT is set

#define AIS_BLOCK 32
#define AIS_BLOCK_FRAMES 28

//adpcm state of a channel : the last two samples , << 6
struct ais_hist
{
	s32 s1, s2;
};

//in gc_context (gc_ctx()->ais) , byte offsets on the disc
struct ais_state
{
	u32 on;//a track plays (or waits for PSTAT)
	u32 stop;//ends w/ the track , else 'next' follows (the same one again : a loop)
	u32 start, len, pos;
	u32 nstart, nlen;
	ais_hist h[2];
	u64 ev;
};

//the drive's commands (the track on the disc , di.cpp checks it) : play (the next one while one plays) , stop at the track's end , stop now
void ais_play(u32 start, u32 len);
void ais_stop_at_end();
void ais_stop();
//0xE2 : playing , where it is , the track's start / length
u32 ais_status(u32 sub);

//AICR's PSTAT / rate changed
void ais_update();
//the ai dma's frames (l , r) , out at 48 khz w/ the track's added , and its stop
void ais_dma_push(const s16* lr, u32 frames, u32 rate);
void ais_dma_stop();

//a block -> 28 frames (l , r)
void ais_decode(const u8* b, ais_hist* h, s16* lr);

void ais_reset();
void ais_term();
