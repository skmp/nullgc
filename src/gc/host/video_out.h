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
};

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

//bt.601 limited range yuyv -> host u32 0xFFRRGGBB , w even , src packed (w*2 per line)
void vo_yuyv_to_xrgb(u32* dst, const u8* src, u32 w, u32 h);
//crc32 (ieee , zlib's) of the packed yuyv lines , what --frame-crc prints
u32 vo_crc32(u32 crc, const u8* p, u32 n);

void vo_init();
void vo_reset();
void vo_term();
