//command processor : opcode decode , cp/xf/bp register storage , indexed xf loads , display lists ,
//draws (vertex loader -> xf -> backend) , pe finish/token
#include "gx_cp.h"
#include "gx.h"
#include "gx_fifo.h"
#include "gx_act.h"
#include "gx_note.h"
#include "backend.h"
#include "vtx/vtx.h"
#include "xf/xf.h"
#include "gc/pe/pe.h"
#include "gc/pe/pe_gate.h"
#include "prof/prf.h"
#include "meas/gx_rec.h"
#include "meas/gx_count.h"
#include "gx_bbox.h"
#include <stdint.h>

gx_cp_regs gx_cpr;
gx_xf_regs gx_xf;
gx_snap gx_bp;
u32 gx_bp_chg[8];
gx_stats_t gx_stats;

static u32 bp_mask;

//the draw in progress , vertices decoded so far go to vbuf (XF_WHOLE)
#define GX_MAX_VTX 65536
static gx_vtx* vbuf;//32 byte aligned , in vmem
static void* vmem;
static struct
{
	bool on;
	u32 prim, vat;
	u32 count, done;
	u32 vsz;
	u32 skips;//vtx_stats.skipped at the start
	u32 how;//xf_open's
	bool lag;//decoding w/ the old vat a (vl) , the new one goes back at the end
} dr;

//a vat a write lands one command late (measured , wii) : a draw right after it (no byte in between) decodes all
//its vertices w/ the old value , any other command (a nop too) lets it land first
static struct
{
	bool on;
	u32 vat;
	u32 old;
} vl;

//triangle batch
#define GX_TRI_BATCH 256
static gx_tri tbuf[GX_TRI_BATCH];
static u8 tntex[GX_TRI_BATCH];//texcoords written in each , the rest are 0
static u32 tcount;

//what changed since the last draw : its regs a bit each , what they were then . a game loads the same object's state again and again ,
//w/ other values in between (a channel set twice , a texture's tmem regions from the sdk's ring of them) : a draw looks at what is left
//of it (gx_draw_state) , not at the writes
static struct
{
	u32 seq, top;//gx_bp's at the last draw , the last one given out (never one twice)
	u32 bp[8], xf[XF_REG_SIZE / 32];
	u32 bp_was[256], tev_was[2][8], xf_was[XF_REG_SIZE];
} dw;

static bool warn_op, warn_cp, warn_xf, warn_dl, warn_nest, warn_ram;

//texcoord fields , tex0 in vat a , 1-3 + tex4 fmt/cnt in b , tex4 shift + 5-7 in c
u32 vat_tex_cnt(const u32* vat, u32 i)
{
	static const u8 w[8] = { 0, 1, 1, 1, 1, 2, 2, 2 };
	static const u8 b[8] = { 21, 0, 9, 18, 27, 5, 14, 23 };
	return (vat[w[i]] >> b[i]) & 1;
}
u32 vat_tex_fmt(const u32* vat, u32 i)
{
	static const u8 w[8] = { 0, 1, 1, 1, 1, 2, 2, 2 };
	static const u8 b[8] = { 22, 1, 10, 19, 28, 6, 15, 24 };
	return (vat[w[i]] >> b[i]) & 7;
}
u32 vat_tex_shift(const u32* vat, u32 i)
{
	static const u8 w[8] = { 0, 1, 1, 1, 2, 2, 2, 2 };
	static const u8 b[8] = { 25, 4, 13, 22, 0, 9, 18, 27 };
	return (vat[w[i]] >> b[i]) & 31;
}

//component bytes per format (5-7 aren't defined , taken as 4) , color bytes per color format
static const u8 comp_size[8] = { 1, 1, 2, 2, 4, 4, 4, 4 };
static const u8 clr_size[8] = { 2, 3, 4, 2, 3, 4, 4, 4 };

static INLINE u32 idx_size(u32 t)
{
	return t == GX_VA_INDEX8 ? 1 : t == GX_VA_INDEX16 ? 2
	                                                  : 0;
}

u32 gx_vtx_size(u32 vat)
{
	u32 lo = gx_cpr.vcd[0], hi = gx_cpr.vcd[1];
	const u32* v = gx_cpr.vat[vat & 7];
	u32 sz = VCD_PNMTXIDX(lo);
	for (u32 i = 0; i < 8; i++)
		sz += VCD_TEXMTXIDX(lo, i);
	u32 t = VCD_POS(lo);
	if (t == GX_VA_DIRECT)
		sz += (VAT_POS_CNT(v[0]) ? 3 : 2) * comp_size[VAT_POS_FMT(v[0])];
	else
		sz += idx_size(t);
	t = VCD_NRM(lo);
	if (t == GX_VA_DIRECT)
		sz += (VAT_NRM_CNT(v[0]) ? 9 : 3) * comp_size[VAT_NRM_FMT(v[0])];
	else
		sz += idx_size(t) * ((VAT_NRM_CNT(v[0]) && VAT_NRM_IDX3(v[0])) ? 3 : 1);
	for (u32 c = 0; c < 2; c++)
	{
		t = c ? VCD_CLR1(lo) : VCD_CLR0(lo);
		sz += t == GX_VA_DIRECT ? clr_size[VAT_CLR_FMT(v[0], c)] : idx_size(t);
	}
	for (u32 i = 0; i < 8; i++)
	{
		t = VCD_TEX(hi, i);
		sz += t == GX_VA_DIRECT ? (vat_tex_cnt(v, i) ? 2 : 1) * comp_size[vat_tex_fmt(v, i)] : idx_size(t);
	}
	return sz;
}

bool gx_ram_ok(u32 pa, u32 n)
{
	if (pa <= RAM_SIZE && n <= RAM_SIZE - pa)
		return true;
	if (!warn_ram)
		printf("gx: read of 0x%08X (%u bytes) outside ram\n", pa, n);
	warn_ram = true;
	return false;
}

gx_tri* gx_tri_new(u32 ntex)
{
	if (tcount == GX_TRI_BATCH)
		gx_tri_flush();
	gx_tri* t = &tbuf[tcount];
	//coords the last user of the slot wrote and this one won't
	u8* n = &tntex[tcount++];
	if (*n > ntex)
		for (u32 i = 0; i < 3; i++)
			memset(t->v[i].tex[ntex], 0, (*n - ntex) * sizeof(t->v[i].tex[0]));
	*n = (u8)ntex;
	return t;
}

void gx_tri_flush()
{
	if (!tcount)
		return;
	u64 c0 = gx_prf ? gx_prf_clk() : 0;
	gx_be->draw(&gx_bp, tbuf, tcount);
	if (gx_prf)
		gx_prf_be_clk += gx_prf_clk() - c0;
	gx_stats.tris += tcount;
	tcount = 0;
}

//gx_src_get , in place inline
static INLINE bool src_get(gx_src* s, u32 off, u32 n, gx_stream* out)
{
	if (off + n <= s->avail && s->pos + off + n <= s->top)
	{
		out->init_ram(s->pos + off, n);
		return true;
	}
	return gx_src_get(s, off, n, out);
}

static void cp_reg(u32 reg, u32 v)
{
	GXC(gxc_cp(reg));
	switch (reg & 0xF0)
	{
	case CPR_MATIDX_A:
		gx_cpr.matidx[0] = v;
		break;
	case CPR_MATIDX_B:
		gx_cpr.matidx[1] = v;
		break;
	case CPR_VCD_LO:
		gx_cpr.vcd[0] = v;
		break;
	case CPR_VCD_HI:
		gx_cpr.vcd[1] = v;
		break;
	case CPR_VAT_A:
		gx_cpr.vat[reg & 7][0] = v;
		break;
	case CPR_VAT_B:
		gx_cpr.vat[reg & 7][1] = v;
		break;
	case CPR_VAT_C:
		gx_cpr.vat[reg & 7][2] = v;
		break;
	case CPR_ARRAY_BASE:
		gx_cpr.arr_gen += gx_cpr.array_base[reg & 15] != v;
		gx_cpr.array_base[reg & 15] = v;
		break;
	case CPR_ARRAY_STRIDE:
		//8 bits (measured : 256 acts as 0 , 0x1234 as 0x34)
		gx_cpr.arr_gen += gx_cpr.array_stride[reg & 15] != (v & 0xFF);
		gx_cpr.array_stride[reg & 15] = v & 0xFF;
		break;
	case 0x20:
		//written (0) by the sdk's init , no documented meaning , ignored
		return;
	default:
		if (!warn_cp)
			printf("gx: unknown cp reg 0x%02X <- 0x%08X\n", reg, v);
		warn_cp = true;
		return;
	}
	vtx_cp_changed(reg);
}

//n words from a on changed (the regs : a draw says it , gx_draw_state)
static INLINE void xf_new(u32 a, u32 n)
{
	if (a < XF_REG_BASE)
		xf_changed(a, n);
}
//reg i was o
static INLINE void xf_reg_new(u32 i, u32 o)
{
	const u32 b = 1u << (i & 31);
	if (dw.xf[i >> 5] & b)
		return;
	dw.xf[i >> 5] |= b;
	dw.xf_was[i] = o;
}

//nz if it changed
static INLINE u32 xf_store(u32 a, u32 w)
{
	a &= 0xFFFF;
	u32* p;
	if (a < XF_MEM_SIZE)
		p = &gx_xf.mem[a];
	else if (a >= XF_REG_BASE && a < XF_REG_BASE + XF_REG_SIZE)
		p = &gx_xf.reg[a - XF_REG_BASE];
	else
	{
		if (!warn_xf)
			printf("gx: xf write to 0x%04X , nothing there\n", a);
		warn_xf = true;
		return 0;
	}
	u32 o = *p ^ w;
	if (o && a >= XF_REG_BASE)
		xf_reg_new(a - XF_REG_BASE, *p);
	*p = w;
	return o;
}

//LOAD_INDX_A-D : n words from array 12-15 [index] into xf memory
static void xf_indexed(u32 op, u32 v)
{
	u32 arr = GX_ARR_XF_A + ((op - GXC_LOAD_INDX_A) >> 3);
	u32 idx = v >> 16;
	u32 n = ((v >> 12) & 15) + 1;
	u32 addr = v & 0xFFF;
	u32 pa = (gx_cpr.array_base[arr] + idx * gx_cpr.array_stride[arr]) & GX_PA_MASK;
	bool ok = gx_ram_ok(pa, n * 4);
	GXR(gxr_mem(pa, pa + n * 4));
	u32 ch = 0;
	for (u32 i = 0; i < n; i++)
		ch |= xf_store(addr + i, ok ? g_r32(pa + i * 4) : 0);
	gx_stats.xf_words += n;
	GXC(gxc_xf(addr, n));
	if (ch)
		xf_new(addr, n);
}

static void bp_write(u32 v)
{
	u32 reg = v >> 24;
	u32 val = v & 0xFFFFFF;
	gx_stats.bp_writes++;
	if (reg == BP_MASK)
	{
		bp_mask = val;
		gx_bp.bp[reg] = val;
		return;
	}
	u32 old = gx_bp.bp[reg];
	u32 nv = (old & ~bp_mask) | (val & bp_mask);
	bp_mask = 0xFFFFFF;
	bool op = reg == BP_DRAW_DONE || reg == BP_TOKEN || reg == BP_TOKEN_INT || reg == BP_COPY || reg == BP_PRELOAD || reg == BP_TLUT_LOAD || reg == BP_TEX_INVAL;
	//queued triangles were set up w/ the old state
	if (op || nv != old)
		gx_tri_flush();
	gx_bp.bp[reg] = nv;
	if (nv != old)
	{
		gx_bp.seq = ++dw.top;
		const u32 b = 1u << (reg & 31);
		if (!(dw.bp[reg >> 5] & b))
		{
			if ((reg & 0xF8) == BP_TEV_REG_LO && !(dw.bp[7] & 0xFF))
				memcpy(dw.tev_was, gx_bp.tevreg, sizeof(dw.tev_was));
			dw.bp[reg >> 5] |= b;
			dw.bp_was[reg] = old;
		}
	}
	//color/konst regs share these addresses , the snapshot keeps both
	if ((reg & 0xF8) == BP_TEV_REG_LO)
		gx_bp.tevreg[(nv >> 23) & 1][reg & 7] = nv;
	if (op && gx_prf)
		gx_prf_bp(&gx_bp, reg);
	GXC(gxc_bp(reg));
	switch (reg)
	{
	case BP_DRAW_DONE:
		if (gx_fence(GXF_FINISH, 0))
			break;
		gx_be->sync();
		pe_draw_done();
		break;
	case BP_TOKEN:
		if (gx_fence(GXF_TOKEN, nv))
			break;
		gx_be->sync();
		pe_set_token((u16)nv);
		break;
	case BP_TOKEN_INT:
		//the interrupt , PE_TOKEN keeps what the last BP_TOKEN wrote (measured)
		if (gx_fence(GXF_TOKEN_INT, 0))
			break;
		gx_be->sync();
		pe_raise_token();
		break;
	case BP_BBOX0:
	case BP_BBOX1:
		gx_bbox_bp(reg, nv);
		break;
	case BP_COPY:
		//to the xfb
		if (nv & 0x4000)
		{
			pe_gate_xfb();
			//(one writer)
			gx_act_set(&gx_n_xfb, gx_n_xfb + 1);
		}
		gx_be->op(&gx_bp, reg);
#if NGC_GX_REC
		gxr_xfb = gxr_xfb || (nv & 0x4000);
#endif
		if (nv & 0x4000)
			GXC(gxc_frame());
		break;
	case BP_PRELOAD:
	case BP_TLUT_LOAD:
	case BP_TEX_INVAL:
		gx_be->op(&gx_bp, reg);
		break;
	}
}

//where n words from xf address a on go , all of them one after the other (xf_load_addr) , 0 : not so
static INLINE u32* xf_plain(u32 a, u32 n)
{
	const u32 l = a + n;
	if (l <= XF_MEM_SIZE && (l > 0x100 || !((a & 3) | (n & 1))))
		return &gx_xf.mem[a];
	if (a >= XF_REG_BASE && l <= XF_REG_BASE + XF_REG_SIZE)
		return &gx_xf.reg[a - XF_REG_BASE];
	return 0;
}
//register writes in a row : xf loads that go where they say (xf_load_addr) , bp ones that start nothing , cp ones , whole and in one piece
//in what there is . most of a game's write what is there already , so that's what is looked for first . the bytes done , 0 : it isn't one
//of these (gx_cp_exec has the rest)
#define REGS_BYTES 1024//at once , the consumer publishes after it
//ops , the bounding box
static const u32 bp_act[8] = { 0, 0, 1u << (BP_DRAW_DONE & 31) | 1u << (BP_TOKEN & 31) | 1u << (BP_TOKEN_INT & 31) | 1u << (BP_COPY & 31) | 1u << (BP_BBOX0 & 31) | 1u << (BP_BBOX1 & 31),
                               1u << (BP_PRELOAD & 31) | 1u << (BP_TLUT_LOAD & 31) | 1u << (BP_TEX_INVAL & 31), 0, 0, 0, 1u << (BP_MASK & 31) };
static u32 cp_regs(const gx_src* s)
{
	u32 e = s->top - s->pos;
	e = s->lim < e ? s->lim : e;
	e = e < REGS_BYTES ? e : REGS_BYTES;
	gx_stream st;
	st.init_ram(s->pos, 0);
	u32 o = 0, k = 0, nb = 0, nx = 0;
	bool vset = false;
	while (o + 6 <= e)
	{
		gx_stream t = st;
		const u32 op = t.r8();
		if (op == GXC_LOAD_BP)
		{
			const u32 v = t.r32(), reg = v >> 24;
			if (bp_act[reg >> 5] >> (reg & 31) & 1)
				break;
			//(the snapshot of a color / konst reg has it too)
			if (bp_mask == 0xFFFFFF && gx_bp.bp[reg] == (v & 0xFFFFFF))
			{
				nb++;
				GXC(gxc_bp(reg));
			}
			else
				bp_write(v);
			o += 5;
			vset = false;
		}
		else if (op == GXC_LOAD_XF)
		{
			const u32 h = t.r32(), n = (h >> 16 & 15) + 1, a = h & 0xFFFF;
			if (o + 5 + n * 4 > e)
				break;
			u32* p = xf_plain(a, n);
			if (!p)
				break;
			nx += n;
			GXC(gxc_xf(a, n));
			if (a >= XF_REG_BASE)
			{
				for (u32 i = 0; i < n; i++)
				{
					const u32 w = t.r32();
					if (p[i] == w)
						continue;
					xf_reg_new(a - XF_REG_BASE + i, p[i]);
					p[i] = w;
				}
			}
			else
			{
				u32 ch = 0;
				for (u32 i = 0; i < n; i++)
				{
					const u32 w = t.r32();
					ch |= p[i] ^ w;
					p[i] = w;
				}
				if (ch)
					xf_changed(a, n);
			}
			o += 5 + n * 4;
			vset = false;
		}
		else if (op == GXC_LOAD_CP)
		{
			const u32 reg = t.r8(), v = t.r32();
			vset = (reg & 0xF0) == CPR_VAT_A;
			if (vset)
			{
				vl.vat = reg & 7;
				vl.old = gx_cpr.vat[reg & 7][0];
			}
			cp_reg(reg, v);
			o += 6;
		}
		else
			break;
		st = t;
		k++;
	}
	if (!k)
		return 0;
	gx_stats.cmds += k;
	gx_stats.bp_writes += nb;
	gx_stats.xf_words += nx;
	vl.on = vset;
	return o;
}

//the vat a write a draw decoded around goes in
static void lag_end()
{
	if (!dr.lag)
		return;
	dr.lag = false;
	gx_cpr.vat[dr.vat][0] = vl.old;
	vtx_cp_changed(CPR_VAT_A + dr.vat);
}

static void draw_end()
{
	gx_stats.draws++;
	gx_stats.vertices += dr.count;
	dr.on = false;
	GXC(gxc_draw_end());
	lag_end();
}

//vertices w/ an all ones position index are skipped (measured on points : not drawn) , the rest of vbuf's n close up , how
//many
static u32 skip_close(u32 n)
{
	u32 o = 0;
	for (u32 i = 0; i < n; i++)
		if (!vbuf[i].skip)
			vbuf[o++] = vbuf[i];
	return o;
}

//all of the draw's vertices are in vbuf
static void draw_xf()
{
	u32 n = vtx_stats.skipped != dr.skips ? skip_close(dr.count) : dr.count;
	u32 t0 = gx_stats.tris + tcount;
	//the xf's own time : w/o the backend draws of the batches it filled
	u64 c0 = gx_prf ? gx_prf_clk() - gx_prf_be_clk : 0;
	xf_draw(dr.prim, vbuf, n);
	if (gx_prf)
		gx_prf_draw(dr.prim, dr.vat, dr.count, dr.vsz, gx_stats.tris + tcount - t0, gx_prf_clk() - gx_prf_be_clk - c0);
}

//the next run of vertices : whole vertices only , in place up to the ring end , one through the bounce buffer
static u32 draw_more(gx_src* s)
{
	u32 vsz = dr.vsz;
	u32 k = dr.count - dr.done, nb = k * vsz;
	if (gx_be->nodraw)
	{
		//as many as may start , across the ring end too
		u32 a = s->avail / vsz, l = (s->lim + vsz - 1) / vsz;
		k = a < k ? a : k;
		k = l < k ? l : k;
		dr.done += k;
		if (k && dr.done == dr.count)
			draw_end();
		return k * vsz;
	}
	gx_stream st;
	//all of them in one piece , mostly
	if (nb <= s->lim && nb <= s->avail && s->pos + nb <= s->top)
		st.init_ram(s->pos, nb);
	else
	{
		u32 a = s->avail / vsz;
		if (a < k)
			k = a;
		u32 l = (s->lim + vsz - 1) / vsz;
		if (l < k)
			k = l;
		if (!k)
			return 0;
		u32 c = gx_src_contig(s, 0) / vsz;
		if (!c)
			k = 1;
		else if (c < k)
			k = c;
		verify(gx_src_get(s, 0, k * vsz, &st));
	}
	GXR(gxr_arrays(vtx_plan_of(dr.vat), &st, k));
	GXC(gxc_piece(&st, k));
	dr.done += k;
	bool last = dr.done == dr.count;
	gx_nt_key = s->nt ? s->pos + s->lap : 0;
	if (dr.how == XF_RAW)
		xf_piece_raw(&st, k, last);
	else if (dr.how == XF_LOADED)
	{
		for (u32 i = 0; i < k;)
		{
			u32 m = k - i < XF_CHUNK ? k - i : XF_CHUNK, n = m, sk = vtx_stats.skipped;
			vtx_load(dr.vat, &st, m, vbuf);
			i += m;
			if (vtx_stats.skipped != sk)
				n = skip_close(m);
			xf_piece(vbuf, n, last && i == k);
		}
	}
	else
	{
		vtx_load(dr.vat, &st, k, vbuf + dr.done - k);
		if (last)
			draw_xf();
	}
	if (last)
		draw_end();
	return k * vsz;
}

//bp reg r isn't what it was at the last draw , as far as a draw can tell
static INLINE bool bp_differs(u32 r)
{
	if ((r & 0xF8) == BP_TEV_REG_LO)
		return gx_bp.tevreg[0][r & 7] != dw.tev_was[0][r & 7] || gx_bp.tevreg[1][r & 7] != dw.tev_was[1][r & 7];
	u32 x = gx_bp.bp[r] ^ dw.bp_was[r];
	//where a map that isn't preloaded (bit 21 of IMAGE1) has its cache in tmem : nobody has such a cache (docs/fpga/COMMANDS.md 10.1)
	const u32 k = r & 0xDC;
	if ((k == BP_TX_IMAGE1 && !(gx_bp.bp[r] & 1u << 21)) || (k == BP_TX_IMAGE2 && !(gx_bp.bp[r - 4] & 1u << 21)))
		x &= ~0x7FFFu;
	return x != 0;
}
//a draw : who keeps something made from the regs hears of the ones that differ from the last draw's
bool gx_all_new;//.. of all of them (tests)
void gx_draw_state()
{
	if (__builtin_expect(gx_all_new, 0))
	{
		memset(gx_bp_chg, 0xFF, sizeof(gx_bp_chg));
		gx_bp.seq = dw.seq = ++dw.top;
		memset(dw.bp, 0, sizeof(dw.bp));
		memset(dw.xf, 0, sizeof(dw.xf));
		xf_changed(0, XF_MEM_SIZE);
		xf_changed(XF_REG_BASE, XF_REG_SIZE);
		return;
	}
	if (gx_bp.seq != dw.seq)
	{
		u32 any = 0;
		for (u32 i = 0; i < 8; i++)
		{
			u32 c = 0;
			for (u32 m = dw.bp[i]; m; m &= m - 1)
				c |= bp_differs(i * 32 + (u32)__builtin_ctz(m)) ? m & (0 - m) : 0;
			gx_bp_chg[i] |= c;
			any |= c;
			dw.bp[i] = 0;
		}
		if (any)
			dw.seq = gx_bp.seq;
		else
			gx_bp.seq = dw.seq;
	}
	for (u32 i = 0; i < XF_REG_SIZE / 32; i++)
		if (dw.xf[i])
		{
			for (u32 m = dw.xf[i]; m; m &= m - 1)
			{
				const u32 r = i * 32 + (u32)__builtin_ctz(m);
				if (gx_xf.reg[r] != dw.xf_was[r])
					xf_changed(XF_REG_BASE + r, 1);
			}
			dw.xf[i] = 0;
		}
}

//count : not 0
static void draw_begin(u32 op, u32 count, bool lag)
{
	dr.prim = (op >> 3) & 7;
	dr.vat = op & 7;
	dr.count = count;
	dr.done = 0;
	dr.skips = vtx_stats.skipped;
	gx_draw_state();
	//right after a vat a write to this vat : its old value for the whole draw (the size too)
	if (lag && vl.vat == dr.vat)
	{
		u32 nv = gx_cpr.vat[dr.vat][0];
		gx_cpr.vat[dr.vat][0] = vl.old;
		vl.old = nv;
		dr.lag = true;
		vtx_cp_changed(CPR_VAT_A + dr.vat);
	}
	const vtx_plan* p = vtx_plan_of(dr.vat);
	dr.vsz = p->size;
	dr.on = true;
	if (gx_be->nodraw)
	{
		if (!dr.vsz)
			draw_end();
		return;
	}
	vtx_begin(dr.vat);
	GXC(gxc_draw(dr.prim, dr.vat, count, vtx_plan_of(dr.vat)));
	//(records don't come from a draw w/o vertex data)
	dr.how = dr.vsz || gx_be->cbegin ? xf_open(dr.prim, p) : XF_WHOLE;
	vtx_stats.raw += dr.how == XF_RAW;
	//no vertex data at all : all there already
	if (!dr.vsz)
	{
		gx_stream st;
		st.init_host((u8*)vbuf, 0);
		if (dr.how == XF_RAW)
		{
			xf_piece_raw(&st, count, true);
			draw_end();
			return;
		}
		vtx_load(dr.vat, &st, count, vbuf);
		dr.done = count;
		draw_xf();
		draw_end();
	}
}

//a draw's first vertices , right behind its command op (s is there) : w/ the draws behind it (xf_join) , or its own
static u32 draw_first(const gx_src* s, u32 op)
{
	gx_src v = *s;
	v.pos += 3;
	if (v.pos >= v.top)
	{
		v.pos -= v.top - v.base;
		v.lap += 1u << NT_LAP;
	}
	v.avail -= 3;
	v.lim = v.lim > 3 ? v.lim - 3 : 0;
	if (dr.how != XF_RAW || dr.lag || gx_be->nodraw)
		return draw_more(&v);
	u32 b = v.top - v.pos;
	b = v.avail < b ? v.avail : b;
	xf_run r;
	r.op = op;
	r.bytes = v.lim < b ? v.lim : b;
	gx_stream st;
	st.init_ram(v.pos, 0);
	gx_nt_key = v.nt ? v.pos + v.lap : 0;
	u32 n = xf_join(&st, dr.count, &r);
	if (!n)
		return draw_more(&v);
#if NGC_GX_REC
	//each draw's own
	for (u32 o = 0, k = dr.count; gxr_on && o < n;)
	{
		gxr_arrays(vtx_plan_of(dr.vat), &st, k);
		st.skip(k * dr.vsz);
		o += k * dr.vsz;
		for (k = 0; o < n && !k; o += 3)
		{
			st.skip(1);
			k = st.r16();
		}
	}
#endif
	gx_stats.draws += r.draws;
	gx_stats.vertices += r.verts;
	gx_stats.cmds += r.draws - 1 + r.empty;
	vtx_stats.raw += r.draws - 1;
	dr.on = false;
	return n;
}

static void run_dl(u32 addr, u32 size);

u32 gx_cp_exec(gx_src* s)
{
	if (dr.on)
		return draw_more(s);
	if (!s->lim)
		return 0;
	if (u32 r = cp_regs(s))
		return r;
	gx_stream st;
	if (!src_get(s, 0, 1, &st))
		return 0;
	u32 op = st.r8();
	u32 n = 1;
	//a vat a write right before this command (used by a draw) , it lands once this one ran
	bool lag = vl.on, vset = false;
	switch (op)
	{
	case GXC_NOP:
		break;
	case GXC_LOAD_CP: {
		n = 6;
		if (!src_get(s, 1, 5, &st))
			return 0;
		u32 reg = st.r8();
		u32 v = st.r32();
		if ((reg & 0xF0) == CPR_VAT_A)
		{
			vset = true;
			vl.vat = reg & 7;
			vl.old = gx_cpr.vat[reg & 7][0];
		}
		cp_reg(reg, v);
		break;
	}
	case GXC_LOAD_XF: {
		if (!src_get(s, 1, 4, &st))
			return 0;
		u32 h = st.r32();
		u32 cnt = ((h >> 16) & 15) + 1;
		n = 5 + cnt * 4;
		if (!src_get(s, 5, cnt * 4, &st))
			return 0;
		u32 ch = 0;
		for (u32 i = 0; i < cnt; i++)
		{
			u32 w = st.r32(), a = xf_load_addr(h & 0xFFFF, cnt, i);
			if (a != ~0u)
				ch |= xf_store(a, w);
		}
		gx_stats.xf_words += cnt;
		GXC(gxc_xf(h & 0xFFFF, cnt));
		if (ch)
			xf_new(h & 0xFFFF, cnt);
		break;
	}
	case GXC_LOAD_INDX_A:
	case GXC_LOAD_INDX_B:
	case GXC_LOAD_INDX_C:
	case GXC_LOAD_INDX_D:
		n = 5;
		if (!src_get(s, 1, 4, &st))
			return 0;
		xf_indexed(op, st.r32());
		break;
	case GXC_CALL_DL: {
		n = 9;
		if (!src_get(s, 1, 8, &st))
			return 0;
		u32 addr = st.r32();
		u32 size = st.r32();
		//dls can't call dls on the hw , the call is dropped
		if (s->dl)
		{
			if (!warn_nest)
				printf("gx: display list calls a display list (0x%08X) , ignored\n", addr);
			warn_nest = true;
		}
		else
		{
			//the call's bytes come between a vat a write and the list's first command
			vl.on = false;
			run_dl(addr, size);
		}
		break;
	}
	case GXC_INVAL_VTX:
		vtx_inval();
		break;
	case GXC_LOAD_BP:
		n = 5;
		if (!src_get(s, 1, 4, &st))
			return 0;
		bp_write(st.r32());
		break;
	default:
		if (op >= GXC_DRAW && op < GXC_DRAW + 0x40)
		{
			n = 3;
			if (!src_get(s, 1, 2, &st))
				return 0;
			u32 cnt = st.r16();
			//(nothing , whatever the state)
			if (!cnt)
				break;
			draw_begin(op, cnt, lag);
			if (dr.on)
				n += draw_first(s, op);
			break;
		}
		//not a command : skipped a byte at a time (the hw behaviour isn't documented)
		if (!warn_op)
			printf("gx: unknown cp opcode 0x%02X , skipped\n", op);
		warn_op = true;
		break;
	}
	vl.on = vset;
	gx_stats.cmds++;
	return n;
}

bool gx_cp_draw_pending()
{
	return dr.on;
}

//fifo abort : a draw still waiting for vertices is dropped , the next byte is a command again
//(the triangles already assembled are kept , they were whole)
void gx_cp_abort()
{
	GXR(gxr_abort());
	gx_tri_flush();
	if (dr.on)
		lag_end();
	dr.on = false;
	xf_fifo_reset();
}

//a display list : commands in ram , addr/size 32 byte units like the fifo
static void run_dl(u32 addr, u32 size)
{
	addr &= GX_PA_MASK & ~31u;
	size &= ~31u;
	gx_stats.dl_calls++;
	if (!size || !gx_ram_ok(addr, size))
		return;
	GXR(gxr_mem(addr, addr + size));
	gx_src s;
	s.pos = addr;
	s.base = addr;
	s.top = addr + size;
	s.avail = size;
	s.lim = size;
	s.dl = true;
	s.nt = false;
	s.lap = 0;
	while (s.avail)
	{
		u32 n = gx_cp_exec(&s);
		if (!n)
			break;
		s.pos += n;
		s.avail -= n;
		s.lim -= n;
	}
	if (s.avail || dr.on)
	{
		if (!warn_dl)
			printf("gx: display list 0x%08X ends inside a command , dropped\n", addr);
		warn_dl = true;
		if (dr.on)
			lag_end();
		dr.on = false;
	}
}

bool gx_cp_init()
{
	vmem = calloc(GX_MAX_VTX * sizeof(gx_vtx) + 32, 1);
	verify(vmem != 0);
	vbuf = (gx_vtx*)(((uintptr_t)vmem + 31) & ~(uintptr_t)31);
	vtx_init();
	vtx_buf(vbuf, GX_MAX_VTX);
	return xf_init();
}

void gx_cp_reset()
{
	memset(&gx_cpr, 0, sizeof(gx_cpr));
	memset(&gx_xf, 0, sizeof(gx_xf));
	memset(&gx_bp, 0, sizeof(gx_bp));
	memset(gx_bp_chg, 0xFF, sizeof(gx_bp_chg));
	memset(&gx_stats, 0, sizeof(gx_stats));
	memset(&dr, 0, sizeof(dr));
	memset(&vl, 0, sizeof(vl));
	memset(&dw, 0, sizeof(dw));
	bp_mask = 0xFFFFFF;
	tcount = 0;
	warn_op = warn_cp = warn_xf = warn_dl = warn_nest = warn_ram = false;
	vtx_reset();
	xf_reset();
}

#if NGC_GX_REC
//between two commands
void gx_cp_save(gxr_state* s)
{
	s->cpr = gx_cpr;
	s->xf = gx_xf;
	s->bp = gx_bp;
	s->bp_mask = bp_mask;
	s->vl_on = vl.on;
	s->vl_vat = vl.vat;
	s->vl_old = vl.old;
}

//everything derived from it is made again (another seq , arr_gen)
void gx_cp_load(const gxr_state* s)
{
	gx_tri_flush();
	dr.on = dr.lag = false;
	const u32 q = dw.top > s->bp.seq ? dw.top : s->bp.seq, g = gx_cpr.arr_gen > s->cpr.arr_gen ? gx_cpr.arr_gen : s->cpr.arr_gen;
	gx_cpr = s->cpr;
	gx_cpr.arr_gen = g + 1;
	gx_xf = s->xf;
	gx_bp = s->bp;
	memset(&dw, 0, sizeof(dw));
	gx_bp.seq = dw.seq = dw.top = q + 1;
	memset(gx_bp_chg, 0xFF, sizeof(gx_bp_chg));
	bp_mask = s->bp_mask;
	vl.on = s->vl_on != 0;
	vl.vat = s->vl_vat;
	vl.old = s->vl_old;
	vtx_cp_changed(CPR_VCD_LO);
	xf_changed(0, XF_MEM_SIZE);
	xf_changed(XF_REG_BASE, XF_REG_SIZE);
}
#endif

void gx_cp_term()
{
	xf_term();
	vtx_term();
	vtx_buf(0, 0);
	free(vmem);
	vmem = 0;
	vbuf = 0;
}
