#pragma once
#include "types.h"

//--hdmi-mode guest : the board's HDMI out as the game's video interface runs , 576p at 50 Hz , 480p at 60 , w/ its totals
//(vi_raster : what makes the rates the same) . a field at a time
//a change is taken when CB_HDMI_N fields in a row have had the same timing (0.13 - 0.16 s) : the sdk writes the vi's registers
//one by one over a retrace , games switch it off and on around it , and a TV is black for seconds over a mode it was given by
//mistake . the fields of a vi that is off say nothing : they neither count nor start the count again
//guest15 : the same at 15 kHz , 480i / 576i for an interlaced game (and a 480p one , whose frame it's made of) , 240p / 288p for a progressive
//one of that rate ; conv (--interlaced progressive) : the interlaced ones and 480p as 480p / 576p , as guest does
#define CB_HDMI_N 8
//the game's kind of video
#define CB_HDMI_I 0//interlaced
#define CB_HDMI_P 1//progressive , 15 kHz
#define CB_HDMI_P31 2//progressive , 31 kHz
struct cb_hdmi
{
	u32 mode, ht, vt;//what runs (CLIPPER_480P .. , its totals)
	u32 wht, wvt, wk, n;//the game's last timing , fields in a row w/ it (stops at CB_HDMI_N)
	bool change;//cb_hdmi_field : mode , ht , vt are new
	bool odd;//the game's totals aren't near a standard's : the standard's instead
	bool g15, conv;
};
void cb_hdmi_init(cb_hdmi* h, u32 mode, bool g15 = false, bool conv = false);
//a field's totals , rate (vo_field's) and kind (guest15's) . true : something to do or say (change , odd)
bool cb_hdmi_field(cb_hdmi* h, u32 ht, u32 vt, u32 rate_mhz, u32 kind = CB_HDMI_I);
