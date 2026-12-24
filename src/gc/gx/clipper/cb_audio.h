#pragma once
#include "types.h"

struct clipper_io;

//the board's sound : the audio sink's frames into crl_board's AUDIO_DATA queue (2048 at 48 khz , out over hdmi) .
//opened w/ the board's io (be_clipper.cpp) , closed before it goes
void cb_audio_open(clipper_io* io);
void cb_audio_close();
//the sink (emulation thread) : 'rate' to 48 khz , linear . never waits : what the queue has no room for is dropped
void cb_audio_push(const s16* lr, u32 frames, u32 rate);
