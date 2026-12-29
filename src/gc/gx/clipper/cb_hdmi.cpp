#include "cb_hdmi.h"
#include "clipper_drv.h"

//p : 240p , 288p
static void std_total(cb_hdmi* h, bool p)
{
	const bool pal = h->mode == CLIPPER_576P || h->mode == CLIPPER_576I;
	h->ht = pal ? 864 : 858;
	h->vt = pal ? 625 - p : 525 + p;
}

void cb_hdmi_init(cb_hdmi* h, u32 mode, bool g15, bool conv)
{
	*h = {};
	h->mode = mode;
	h->g15 = g15;
	h->conv = conv;
	std_total(h, false);
}

bool cb_hdmi_field(cb_hdmi* h, u32 ht, u32 vt, u32 rate_mhz, u32 kind)
{
	h->change = h->odd = false;
	if (!ht)
		return false;
	if (!h->g15)
		kind = CB_HDMI_I;
	if (ht != h->wht || vt != h->wvt || kind != h->wk)
	{
		h->wk = kind;
		h->wht = ht;
		h->wvt = vt;
		h->n = 0;
	}
	if (h->n == CB_HDMI_N || ++h->n < CB_HDMI_N)
		return false;
	cb_hdmi o = *h;
	h->mode = clipper_hdmi_total(CLIPPER_480P, ht, vt) ? CLIPPER_480P : clipper_hdmi_total(CLIPPER_576P, ht, vt) || rate_mhz < 55000 ? CLIPPER_576P
	                                                                                                                                 : CLIPPER_480P;
	h->ht = ht;
	h->vt = vt;
	//15 kHz : an odd number of half lines is what makes it interlaced
	const bool p = kind == CB_HDMI_P;
	bool ok = clipper_hdmi_total(h->mode, ht, vt);
	if (h->g15 && (p || !h->conv))
	{
		h->mode += CLIPPER_480I - CLIPPER_480P;
		ok = ok && (vt & 1) == !p;
	}
	if (!ok)
	{
		h->odd = true;
		std_total(h, h->g15 && p);
	}
	h->change = h->mode != o.mode || h->ht != o.ht || h->vt != o.vt;
	return h->change || h->odd;
}
