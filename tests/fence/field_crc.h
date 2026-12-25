#pragma once
//the crc of every field the vi posts , as --frame-crc prints them ("vi: field N crc 0x........") : that option makes a run
//sync , this doesn't . NGC_FIELD_CRC set ; included once by a binary's own file , after the backend's init (it may take
//the hook for itself)
#include "gc/gx/backend.h"
#include "gc/host/video_out.h"
#include "gc/mem/gmem.h"
#include <stdio.h>
#include <stdlib.h>
#include <vector>

static void (*fc_next)(const vo_field* f);
static bool (*fc_init0)();

static void fc_field(const vo_field* f)
{
	std::vector<u8> b(f->width * 2 * f->height + 1);
	for (u32 y = 0; y < f->height; y++)
		if (f->xfb + y * f->stride + f->width * 2 <= RAM_SIZE)
			g_copy_out(&b[y * f->width * 2], f->xfb + y * f->stride, f->width * 2);
	printf("vi: field %u crc 0x%08X\n", vo_field_count(), vo_crc32(0, b.data(), f->width * 2 * f->height));
	if (fc_next)
		fc_next(f);
}

static bool fc_init()
{
	if (!fc_init0())
		return false;
	fc_next = vo_post_hook;
	vo_post_hook = fc_field;
	return true;
}

//at start up , before the backend's init
static void field_crc_on()
{
	if (!getenv("NGC_FIELD_CRC"))
		return;
	fc_init0 = gx_be_clipper.init;
	gx_be_clipper.init = fc_init;
}
