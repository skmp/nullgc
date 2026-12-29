#pragma once
#include "types.h"

//--hdmi-mode guest : the board's HDMI out as the game's video interface runs , 576p at 50 Hz , 480p at 60 , w/ its totals
//(vi_raster : what makes the rates the same) . a field at a time
//a change is taken when CB_HDMI_N fields in a row have had the same timing (0.13 - 0.16 s) : the sdk writes the vi's registers
//one by one over a retrace , games switch it off and on around it , and a TV is black for seconds over a mode it was given by
//mistake . the fields of a vi that is off say nothing : they neither count nor start the count again
#define CB_HDMI_N 8
struct cb_hdmi
{
	u32 mode, ht, vt;//what runs (CLIPPER_480P / _576P , its totals)
	u32 wht, wvt, n;//the game's last timing , fields in a row w/ it (stops at CB_HDMI_N)
	bool change;//cb_hdmi_field : mode , ht , vt are new
	bool odd;//the game's totals aren't near a standard's : the standard's instead
};
void cb_hdmi_init(cb_hdmi* h, u32 mode);
//a field's totals and rate (vo_field's) . true : something to do or say (change , odd)
bool cb_hdmi_field(cb_hdmi* h, u32 ht, u32 vt, u32 rate_mhz);
