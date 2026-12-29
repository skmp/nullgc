#pragma once
#include "types.h"
#include "video_out.h"

//screenshots (--screenshot-dir) : what the vi scans out at the next field start as a png , <dir>/<date>_<time>-<id>.png (id :
//the disc's game id , or the dol's name ; -2 , -3 .. behind it when the name is taken) . the picture is the xfb , at the
//game's own size : both fields' lines when they are in one frame buffer (not w/ --deinterlace off) , else the field's lines
//twice , as a progressive picture of at most 288 lines . no --scanlines black lines . the stats band , when it's shown , is put
//above it (30 lines more ; a picture less than 640 wide gets black sides)
//a request makes a thread , low priority , for the one picture : it gets the memory , the emulation thread copies the xfb's
//bytes (at its next field , no wait for the core ; for the gx thread's lock once , only w/ the clipper's mirror) , the thread converts , packs and writes them (.tmp , then the
//name) . one at a time , a request before that's done is dropped . the guest's cycles don't change

//any thread ; false : not taken (no --screenshot-dir , the last one still being written)
bool shot_request();

//emulation thread (vo_post) , every field : one is waiting for its picture , or the --input script asks for one
#define SHOT_ARMED 2
extern u32 shot_st;
extern u32 pad_shots;
static INLINE bool shot_due()
{
	return __atomic_load_n(&shot_st, __ATOMIC_RELAXED) == SHOT_ARMED || pad_shots;
}
void shot_field(const vo_field* f, u32 n);
//a backend whose copies may not be in gmem . lock : around a picture's rows , false : all of it is in gmem , no row is asked
//for and no unlock comes . row , locked : guest ram [pa , pa + n) into d , the host's byte order (gptr's) , false : it is
extern bool (*shot_lock_hook)(bool on);
extern bool (*shot_row_hook)(u8* d, u32 pa, u32 n);
//the stats band on the screen now (cb_stats_band's yuyv) , 0 : none ; the emulation thread's
extern const u8* shot_band;

//the picture for a field , pure : lines of width pixels from xfb on , each rep times ; lines 0 : the video is off .
//false : the two fields aren't in one frame buffer now , look at the next field (the other one's address may be a frame
//behind , vo_weave) , not w/ last
struct shot_pic
{
	u32 xfb, stride, width, lines, rep;
};
bool shot_pick(shot_pic* p, const vo_field* f, bool weave, bool last);
//the board's yuyv -> rgb triples (crl_board_yuv.sv) , src guest order , w even
void shot_board_rgb(u8* rgb, const u8* yuyv, u32 w);

//waits for the one being written , if any (tests)
void shot_wait();
void shot_init();
//one that has its picture is written , one w/o is dropped
void shot_term();
