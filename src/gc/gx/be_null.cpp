//null backend : drops everything , efb reads 0 , the bounding box is what was written
#include "backend.h"
#include "gx_bbox.h"

static u32 null_bb[4];

static bool null_init()
{
	return true;
}

static void null_reset()
{
	null_bb[0] = null_bb[2] = 0x3FE;
	null_bb[1] = null_bb[3] = 0;
}

static void null_term()
{
}

static void null_draw(const gx_snap* st, const gx_tri* t, u32 n)
{
}

static void null_op(const gx_snap* st, u32 reg)
{
}

static void null_sync()
{
}

static u32 null_peek(u32 x, u32 y, bool z)
{
	return 0;
}

static void null_poke(u32 x, u32 y, bool z, u32 v)
{
}

static void null_bbox_set(u32 i, u32 lo, u32 hi)
{
	null_bb[i * 2] = lo;
	null_bb[i * 2 + 1] = hi;
}

static void null_bbox_get(u16 v[4])
{
	gx_bbox_out(null_bb, v);
}

gx_backend gx_be_null = {
	"null",
	null_init,
	null_reset,
	null_term,
	null_draw,
	null_op,
	null_sync,
	null_peek,
	null_poke,
	null_bbox_set,
	null_bbox_get,
};

//the draws' vertices aren't even looked at (gx_cp.cpp) : what the cpu side alone can do
gx_backend gx_be_nodraw = {
	"nodraw",
	null_init,
	null_reset,
	null_term,
	null_draw,
	null_op,
	null_sync,
	null_peek,
	null_poke,
	null_bbox_set,
	null_bbox_get,
	0,
	0,
	0,
	true,
};
