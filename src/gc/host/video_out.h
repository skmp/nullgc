#pragma once
#include "types.h"

//video out , the vi posts one descriptor per field (emulation thread) , frontends take the latest one
//the xfb stays in guest ram (yuyv 4:2:2 , 2 bytes per pixel : y0 u y1 v) , vo_post snapshots the
//field's lines into a forward byte buffer , conversion happens on the frontend thread
//(phase 5 : the webgpu backend reads the same snapshot as a storage buffer)

#define VO_MAX_W 720
#define VO_MAX_H 576

struct vo_field
{
	u32 xfb;//physical address of the first pixel (x offset applied)
	u32 stride;//bytes from one line to the next in ram
	u32 width;//pixels , even , <= VO_MAX_W
	u32 height;//lines of this field , <= VO_MAX_H
	u32 field;//0 = top (odd lines) , 1 = bottom
	u32 interlaced;//1 : the frame is two fields , each line shown twice / woven
	u32 rate_mhz;//field rate in millihertz (59940 ntsc , 50000 pal) , pacing
	u32 xfb2;//interlaced : the other field's xfb as the registers are now , 0 none
	u32 low;//interlaced : this field's lines lie below the other's (the bottom field's , as VTO / VTE place them)
	u32 prog;//not interlaced , at 31 kHz (480p)
	s32 dx;//15 kHz : the picture's middle right of the 720 pixel line's , pixels (HTR1)
	u64 at;//the guest's time of its start (cycles)
	u32 ht, vt;//the vi's field as a progressive picture at 27 mhz (vi_raster) : pixels a line , lines (0 : not whole) ; ht 0 : the vi is off
};

//what a scan out of its own shows for a field (the clipper backend's board VI) : the field , or the whole frame
struct vo_scan
{
	u32 xfb, stride, width, height;//as vo_field's , height 0 : blank
	bool frame;//both fields' lines , height a frame's : never line doubled
	u32 lit;//VO_LIT_*
};
#define VO_LIT_ALL 0
#define VO_LIT_UP 1//alternating fields : the lines on the frame's even places , black between them
#define VO_LIT_LOW 3//the odd ones (crl_board's VI_XFB bits 0-1)
//more frame lines than vo_scan_out's max : their middle (1080p shows 540 lines 2x)
#define VO_SCAN_H 540
//a frame's lines on again after it went off : this many fields in one frame buffer first , twice as many each time it
//goes off again , up to _MAX (8.5 s) , from the start after _MAX fields on : an uneven flip rate can't keep it switching
#define VO_WEAVE_BACK 8
#define VO_WEAVE_BACK_MAX 512
//f's scan out , once per field (it keeps state from field to field , vo_reset clears it) . fields : alternating fields
//(the scan out can) , weave : 480i to 480p : two fields one line apart in one frame buffer are shown as the frame
void vo_scan_out(vo_scan* s, const vo_field* f, bool fields, bool weave, u32 max = VO_SCAN_H);

//as well for a scan out that is interlaced itself , at 15 kHz : what its upper and its lower field show . each kind of field
//has an address of its own there , so however the output's fields fall against the game's , and however often one is shown again
//(a slow game) , a field's lines are never on the other's places
struct vo_scan15
{
	u32 up, low;//the first lines
	u32 stride, width, height;//a field's , height 0 : blank
	s32 dx;
};
//an interlaced game's field goes to its own kind ; the other's address moves w/ it when the two are one line apart in one frame buffer ,
//else it stays the last one of its kind (the first field of a picture : what there is) . a progressive picture of more than 288 lines :
//every other line each , else all of them on both . max : a field's lines on the screen , the middle of more
void vo_scan_15k(vo_scan15* s, const vo_field* f, u32 max);

//emulation thread , once per field (also when the vi is blanked : width/height 0)
//also does --frame-crc / --dump-frame / --frames and the realtime pacing
void vo_post(const vo_field* f);
//called by vo_post first w/ the field (size clamped) , emulation thread : a backend w/ its own scan out (the clipper
//backend's board VI) , 0 none
extern void (*vo_post_hook)(const vo_field* f);
//fields posted since reset
u32 vo_field_count();

//frontend side
struct vo_frame
{
	vo_field f;
	u32 seq;//vo_field_count() when posted (1 = first field)
	u8* yuyv;//width*2 bytes per line , height lines , packed
};
//frontends w/ a window enable it before gc_start , else nothing is snapshot for them
void vo_enable(bool en);
//latest frame if a new one was posted since the last call , valid until the next call , else 0
const vo_frame* vo_take();
//realtime pacing to the field rate , on for windowed frontends unless --unthrottled
void vo_set_pacing(bool on);
bool vo_paced();
//the clock (av_clock.h) - the guest's time , cycles : a field is due at its 'at' + that . false : nothing holds the guest at real
//time , or not by that clock
bool vo_due_off(u64* o);

//bt.601 limited range yuyv -> host u32 0xFFRRGGBB , w even , src packed (w*2 per line)
void vo_yuyv_to_xrgb(u32* dst, const u8* src, u32 w, u32 h);
//crc32 (ieee , zlib's) of the packed yuyv lines , what --frame-crc prints
u32 vo_crc32(u32 crc, const u8* p, u32 n);

void vo_init();
void vo_reset();
void vo_term();
