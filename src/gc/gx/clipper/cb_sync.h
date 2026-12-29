#pragma once
#include "types.h"

//--av-lock : one field of the game is one of the screen's , and stays it . the guest's time is the sound's (host/av_clock.h) and is left
//alone ; the raster follows : a frame w/ a pixel a line more or less is 0.93 of a 48 khz frame longer or shorter in 480p and 480i (1.11 in 576p ,
//576i) . only the pixels are trimmed : the lines stay , so 15 khz stays 15 khz and interlaced interlaced
//only where the two have the same nominal length (Match Guest , 480p w/ an ntsc game ..) : what is left is the rounding of the FPGA's two
//plls , -1.7 ppb , a trim every few hours
//
//where to : the field is due (its registers written , cb_vi) CB_SYNC_EARLY before the screen takes them , at the first blank line of the frame before :
//as long may the host be late w/ one . both fields apart (15 khz , interlaced both) : the game's upper one on the upper
//to get there , at the start and after a change of mode : two pixels a line , 9 s at most (half of two fields away)
//a host too slow : time_rec and the pacing give up whole fields (avc_q) , so nothing moves , and nothing is trimmed till it keeps up again
#define CB_SYNC_EARLY (3 * 486000)//3 ms
#define CB_SYNC_SF 10125//a 48 khz frame , guest cycles
//fields in a row at full speed first , fields a look at the phase takes (AUD_VS is in whole 48 khz frames) , fields a trim needs to be seen
#define CB_SYNC_OK 30
#define CB_SYNC_N 16
#define CB_SYNC_SKIP 4
//48 khz frames : near enough at the start (after a trim) , to be trimmed when locked , not locked any more
#define CB_SYNC_IN (CB_SYNC_SF * 3 / 2)
#define CB_SYNC_OUT (CB_SYNC_SF * 4)
#define CB_SYNC_LOST (CB_SYNC_SF * 24)
//moved by two pixels a line down to that
#define CB_SYNC_NEAR (CB_SYNC_SF * 5)

#define CB_SYNC_OFF 0//not at the same rate , or no limit
#define CB_SYNC_WAIT 1//not at full speed (yet)
#define CB_SYNC_MOVE 2//on its way
#define CB_SYNC_LOCK 3

struct cb_sync
{
	//the raster : pixels a line , lines a frame (15 khz : half lines a field) , 0 : none to lock to ; lines (half lines) from the picture's end to
	//vsync
	u32 ht, vt, fp;
	bool il;//its fields are interlaced
	//
	u32 st;
	u64 q;//the unit time may be given up by (a field , or two) , 0 : not at the same rate
	u64 off;//the clock - the guest's time , at the last field
	u32 ok, skip;//fields at full speed , fields not looked at
	s32 dir;//CB_SYNC_MOVE : the trim's sign
	u32 n;//the look : fields so far , the first one's , the others' to it
	s64 e0, sum;
	s64 err;//the last look's , cycles : > 0 : the vsync comes too late
	//counted
	u32 n_trim, n_move, n_late, n_lost, n_slip;//single trims , frames on the way , fields late when locked , locks lost , times time was given up
};
//the board's
extern cb_sync cb_sy;
//what is known at a field of the guest's
struct cb_sync_in
{
	bool due;//it's held at real time , by the counter
	u64 off, at, now;//vo_due_off , the field's (vo_field) , the clock
	bool vs_ok, vs_low;//the last vsync's : known , of the lower field
	u64 vs;//when , by the clock
	u32 ht, vt;//the field's (vo_field)
	bool il, low;
};
//the raster is a new one (or another field rate's : ht 0)
void cb_sync_mode(cb_sync* s, u32 ht, u32 vt, u32 fp, bool il);
//in's vs_ok , vs_low , vs by the board's registers : vs AUD_VS by the clock , vi VI_STATUS (15 khz) , same : no vsync in between
void cb_sync_vs(const cb_sync* s, cb_sync_in* in, u64 vs, u32 vi, bool same);
//a field : the pixels a line more than ht from the next frame on
s32 cb_sync_field(cb_sync* s, const cb_sync_in* in);
//from the field's time to the vsync that shows it , as wanted , cycles
u64 cb_sync_want(const cb_sync* s);
const char* cb_sync_name(const cb_sync* s);
