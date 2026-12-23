#pragma once
#include "types.h"

//the clipper VI's stats band (crl_board_vi , VI_BAND : 640 x 30 yuyv over the output's lines 0-59 , docs/fpga/BOARD.md
//9.5) : the text and its pixels . after minicast's mister stats line (speed , vblanks , renders , waits) ; the 8x8 font
//(5x7 glyphs : digits , upper case , % . / : - ( ) ; lower case drawn upper) is nullGC's own
#define CB_BAND_W 640
#define CB_BAND_H 30

//a second's numbers
struct cb_stats
{
	f64 speed;//% of the field rate
	f64 fields;//vi fields / s
	f64 copies;//xfb copies / s
	f64 busy;//core busy % (PERF 0 against the core clock)
	f64 wait_ms;//the arm's longest wait on the core (idle , ring room)
	f64 frame_ms;//the most core busy time in a field
	f64 mhz;//the core clock
	bool oc;//the overclock
	const char* cpu;//the cpu core's name
	//% of the time (gx_act.h) : the cpu thread waits for the gx thread , the gx thread has nothing to do , is at the core
	f64 cpu_wait, gx_idle, gx_core;
};

//the three text lines (n bytes each)
void cb_stats_lines(const cb_stats* s, char* l0, char* l1, char* l2, u32 n);
//the band : a dark ground , l0 - l2 white (yuyv in guest order y0 u y1 v , CB_BAND_W * 2 bytes a line)
void cb_stats_band(const char* l0, const char* l1, const char* l2, u8* yuyv);
//a glyph's row (bit 4 the left pixel) , 0 for a char w/o one ; r 0-6
u32 cb_stats_glyph(char c, u32 r);
