#pragma once
#include "types.h"
#include "gx_regs.h"
#include "gx_types.h"

//gx command processor , runs on the gx thread (or inline on the cpu thread , --gx-inline)
//register storage for the modules (read only for them) , command decode , draw pipeline

//cp regs (LOAD_CP_REG)
struct gx_cp_regs
{
	u32 matidx[2];//CPR_MATIDX_A/B
	u32 vcd[2];//lo , hi
	u32 vat[8][3];//a , b , c per vat
	u32 array_base[16];//physical , as written
	u32 array_stride[16];
	u32 arr_gen;//writes of these two that changed them
};

//xf memory + regs (LOAD_XF_REG , LOAD_INDX_*) , floats stored as their bits
struct gx_xf_regs
{
	u32 mem[XF_MEM_SIZE];//0x000-0x7FF
	u32 reg[XF_REG_SIZE];//0x1000-0x10FF
};

//the live state , gx thread only
extern gx_cp_regs gx_cpr;
extern gx_xf_regs gx_xf;
extern gx_snap gx_bp;
//bp regs a draw found changed since the clipper encoder looked , a bit each (gx/clipper/crl_enc.cpp clears them)
extern u32 gx_bp_chg[8];
//before a draw (gx_cp_exec's do it themselves) : gx_bp.seq , gx_bp_chg and the xf (xf_changed) get the regs that differ from
//what they were at the last one
void gx_draw_state();
extern bool gx_all_new;//(tests) each draw : all of it is new

static INLINE f32 gx_xf_f32(u32 addr)
{
	u32 v = addr >= XF_REG_BASE ? gx_xf.reg[(addr - XF_REG_BASE) & (XF_REG_SIZE - 1)] : gx_xf.mem[addr & (XF_MEM_SIZE - 1)];
	f32 f;
	memcpy(&f, &v, 4);
	return f;
}
static INLINE u32 gx_xf_reg(u32 addr)
{
	return gx_xf.reg[(addr - XF_REG_BASE) & (XF_REG_SIZE - 1)];
}

//bytes one vertex of vat takes in the stream (current vcd/vat) , 0..
u32 gx_vtx_size(u32 vat);

//triangle sink for the xf : a slot in the current batch , flushed to the backend when full or
//before any bp write that changes state (the batch was set up w/ the old one)
gx_tri* gx_tri_new(u32 ntex);//texcoords 0 .. ntex - 1 are the caller's to fill , the rest are 0 already
void gx_tri_flush();

//guest ram reads for the modules (arrays , textures , tluts , dls) , pa physical , out of ram reads 0 (warn once)
//addresses are masked w/ GX_PA_MASK first
#define GX_PA_MASK 0x03FFFFFF
bool gx_ram_ok(u32 pa, u32 n);

//command processor , called by the fifo consumer (gx_fifo.cpp)
bool gx_cp_init();
void gx_cp_reset();
void gx_cp_term();

//debug/test counters , gx thread , read them after gx_sync
struct gx_stats_t
{
	u32 cmds;//commands executed (fifo + dl)
	u32 bp_writes;
	u32 xf_words;
	u32 draws;
	u32 vertices;
	u32 dl_calls;
	u32 tris;//sent to the backend
	u32 tris_rej, tris_clip, tris_cull;//xf : beyond the view volume (or cull all) , through the clipper , culled / no area
};
extern gx_stats_t gx_stats;
