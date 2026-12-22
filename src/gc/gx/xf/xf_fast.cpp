//--xf-fast : the transform unit in plain f32 (xf_fp.h) , the same source , and the choice between the two (per xf_init)
#define XF_FAST_TU 1
#include "xf.cpp"
#include "xf_prim.cpp"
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
	if (fast)
		xf_f_term();
	else
		xf_x_term();
}

//the state is decoded at each draw , but for the lights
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
