//gx unit test helpers , see gx_util.h
#include "gx_util.h"
#include "gc/gc.h"
#include "gc/mem/gpipe.h"
#include "gc/gc_config.h"
#include "gc/gc_context.h"
#include "gc/mem/mem.h"
#include "gc/gx/gx.h"

#define PIPE 0xCC008000
#define CP 0xCC000000

static u32 emitted;

void gxt_fifo(u32 base, u32 size)
{
	WriteMem32(0xCC00300C, base);
	WriteMem32(0xCC003010, base + size - 4);
	WriteMem32(0xCC003014, base);
	WriteMem16(CP + 0x02, 0);
	WriteMem32(CP + 0x20, (base & 0xFFFF) << 16 | base >> 16);
	u32 e = base + size - 4;
	WriteMem32(CP + 0x24, (e & 0xFFFF) << 16 | e >> 16);
	WriteMem32(CP + 0x34, (base & 0xFFFF) << 16 | base >> 16);
	WriteMem32(CP + 0x38, (base & 0xFFFF) << 16 | base >> 16);
	WriteMem32(CP + 0x30, 0);
	WriteMem16(CP + 0x02, 0x11);
	emitted = 0;
}

void gxt_mode(bool inl, u32 base, u32 size)
{
	gc_cfg.gx_inline = inl;
	gc_reset(0x80003100);
	gxt_fifo(base, size);
}

void gxt_u8(u32 v)
{
	WriteMem8(PIPE, (u8)v);
	emitted += 1;
}
void gxt_u16(u32 v)
{
	WriteMem16(PIPE, (u16)v);
	emitted += 2;
}
void gxt_u32(u32 v)
{
	WriteMem32(PIPE, v);
	emitted += 4;
}
void gxt_f32(f32 v)
{
	u32 w;
	memcpy(&w, &v, 4);
	gxt_u32(w);
}
void gxt_bp(u32 reg, u32 v)
{
	gxt_u8(GXC_LOAD_BP);
	gxt_u32(reg << 24 | (v & 0xFFFFFF));
}
void gxt_cp(u32 reg, u32 v)
{
	gxt_u8(GXC_LOAD_CP);
	gxt_u8(reg);
	gxt_u32(v);
}
void gxt_xf(u32 addr, u32 n, const u32* w)
{
	gxt_u8(GXC_LOAD_XF);
	gxt_u32((n - 1) << 16 | addr);
	for (u32 i = 0; i < n; i++)
		gxt_u32(w[i]);
}
void gxt_draw(u32 prim, u32 vat, u32 n)
{
	gxt_u8(GXC_DRAW | prim << 3 | vat);
	gxt_u16(n);
}
void gxt_flush()
{
	while (gp_part(gc_ctx()))
		gxt_u8(GXC_NOP);
	gx_sync();
}
u32 gxt_ofs()
{
	return emitted;
}

static u32 cp32(u32 off)
{
	return ReadMem16(CP + off) | (u32)ReadMem16(CP + off + 2) << 16;
}
u32 gxt_cp_rptr()
{
	return cp32(0x38);
}
u32 gxt_cp_wptr()
{
	return cp32(0x34);
}
u32 gxt_cp_dist()
{
	return cp32(0x30);
}
u16 gxt_cp_sr()
{
	return ReadMem16(CP);
}
void gxt_cp_cr(u16 v)
{
	WriteMem16(CP + 0x02, v);
}
