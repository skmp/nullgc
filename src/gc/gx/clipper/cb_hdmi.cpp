#include "cb_hdmi.h"
#include "clipper_drv.h"

static void std_total(cb_hdmi* h)
{
	h->ht = h->mode == CLIPPER_576P ? 864 : 858;
	h->vt = h->mode == CLIPPER_576P ? 625 : 525;
}

void cb_hdmi_init(cb_hdmi* h, u32 mode)
{
	*h = {};
	h->mode = mode;
	std_total(h);
}

bool cb_hdmi_field(cb_hdmi* h, u32 ht, u32 vt, u32 rate_mhz)
{
	h->change = h->odd = false;
	if (!ht)
		return false;
	if (ht != h->wht || vt != h->wvt)
	{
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
	if (!clipper_hdmi_total(h->mode, ht, vt))
	{
		h->odd = true;
		std_total(h);
	}
	h->change = h->mode != o.mode || h->ht != o.ht || h->vt != o.vt;
	return h->change || h->odd;
}
