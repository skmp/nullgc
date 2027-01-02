//--xf-fast : the transform unit in plain f32 (xf_fp.h) , the same source , and the choice between the two (per xf_init)
#define XF_FAST_TU 1
#include "xf.h"
bool xf_no_raw, xf_no_join, xf_no_reuse;
#include "xf.cpp"
#include "xf_prim.cpp"
#ifdef __ARM_NEON
#include "gc/gx/gx_stream.h"
#include "gc/gx/gx_note.h"
#include "gc/gx/meas/gx_count.h"
#include "gc/gx/vtx/vtx.h"
#include "xf_dir.h"
#if HOST_BIG_ENDIAN
#error the kernels read the stream as le hosts have it
#endif
#include "xk.h"
#include "xc.h"
#include "xc_rd.h"
#include "xc_pos.h"
#include "xc_lit.h"
#include "xc_tg.h"
#include "xc_tri.h"
#include "xc_clip.h"
#include "xc_list.h"
#include "xc_sel.h"
#endif
#include "gc/gc_config.h"

bool xf_x_init();
void xf_x_reset();
void xf_x_fifo_reset();
void xf_x_changed(u32 addr, u32 n);
void xf_x_term();
void xf_x_draw(u32 prim, const gx_vtx* v, u32 n);

static bool fast;
#ifdef __ARM_NEON
static bool f_xc;//the draw goes to compact prims (xc.h)
#endif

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
	x1_reset();
	if (fast && !xk_init())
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

#if NGC_GX_REC
void xf_x_save(u8 o[160]);
void xf_x_load(const u8 o[160]);
void xf_save(u8 o[160])
{
	fast ? xf_f_save(o) : xf_x_save(o);
}
void xf_load(const u8 o[160])
{
	fast ? xf_f_load(o) : xf_x_load(o);
}
#endif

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
	{
		dir_term();
		x1_log();
		xk_term();
		x1_reset();
	}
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
	{
		f_xc = xc_ok();
		return f_xc ? xc_open(prim, p) : dir_begin_draw(prim, p);
	}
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
	//(a short one alone : the search costs more than it finds)
	if (f_xc && xw_d.prim <= GX_PRIM_TRIS && xo.find && !xf_no_reuse && !(last && n < XQ_MIN && !xw_d.kn))
		xc_list(s, n, last);
	else if (f_xc)
		xc_piece(s, n, last);
	else
		dir_raw(s, n, last);
#endif
}

u32 xf_join(const gx_stream* s, u32 n, xf_run* r)
{
#ifdef __ARM_NEON
	if (f_xc && !xf_no_join)
		return xc_join(s, n, r);
#endif
	return 0;
}
