//--xf-fast : the transform unit in plain f32 (xf_fp.h) , the same source , and the choice between the two (per xf_init)
#define XF_FAST_TU 1
#include "xf.h"
bool xf_no_raw;
#include "xf.cpp"
#include "xf_prim.cpp"
#ifdef __ARM_NEON
#include "gc/gx/gx_stream.h"
#include "gc/gx/vtx/vtx.h"
#include "xf_dir.h"
#endif
#include "gc/gc_config.h"

bool xf_x_init();
void xf_x_reset();
void xf_x_fifo_reset();
void xf_x_changed(u32 addr, u32 n);
void xf_x_term();
void xf_x_draw(u32 prim, const gx_vtx* v, u32 n);

static bool fast;

bool xf_init()
{
	fast = gc_cfg.xf_fast;
	xf_f_changed(XF_LIGHTS, 1);
	xf_x_changed(XF_LIGHTS, 1);
	xf_f_changed(XF_REG_BASE, XF_REG_SIZE);
	xf_x_changed(XF_REG_BASE, XF_REG_SIZE);
#ifdef __ARM_NEON
	if (fast && !dir_init())
		return false;
#endif
	return fast ? xf_f_init() : xf_x_init();
}

void xf_reset()
{
	if (fast)
		xf_f_reset();
	else
		xf_x_reset();
}

void xf_fifo_reset()
{
	if (fast)
		xf_f_fifo_reset();
	else
		xf_x_fifo_reset();
}

void xf_term()
{
#ifdef __ARM_NEON
	if (fast)
		dir_term();
#endif
	if (fast)
		xf_f_term();
	else
		xf_x_term();
}

//the state is decoded at the next draw
void xf_changed(u32 addr, u32 n)
{
	if (fast)
		xf_f_changed(addr, n);
	else
		xf_x_changed(addr, n);
}

void xf_draw(u32 prim, const gx_vtx* v, u32 n)
{
	if (fast)
		xf_f_draw(prim, v, n);
	else
		xf_x_draw(prim, v, n);
}

u32 xf_open(u32 prim, const vtx_plan* p)
{
#ifdef __ARM_NEON
	if (fast)
		return dir_begin_draw(prim, p);
#endif
	return XF_WHOLE;
}

void xf_piece(const gx_vtx* v, u32 n, bool last)
{
#ifdef __ARM_NEON
	dir_vtx(v, n, last);
#endif
}

void xf_piece_raw(const gx_stream* s, u32 n, bool last)
{
#ifdef __ARM_NEON
	dir_raw(s, n, last);
#endif
}
