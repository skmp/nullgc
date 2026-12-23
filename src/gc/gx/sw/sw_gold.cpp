//golden vectors (sw_gold.h , format docs/fpga/GOLDEN.md) : the arm half of docs/fpga/COMMANDS.md run next to the
//sw renderer , plus what the fpga must give back
//
//arm side : the ring / arena encoder (gx/clipper/crl_enc.h , shared w/ the clipper backend) , this file is its sink
//(the records) plus what only the vectors have : guest ram (MEM) , the checks , the file , the frame window
//
//guest ram : the model starts w/o guest ram , GV_MEM records give it the bytes the commands read , diffed
//against what it already has (whole 32 byte lines) : ram textures when the sw cache decodes them (the bytes
//the renderer used) , tmem load sources , and copy destinations before the copy (so the expected bytes of
//the whole destination range are comparable) . texture images the cache decoded before recording started
//are sent from the bytes they were decoded from . a ram line a texture still cached (or used by the open
//segment) was read from that changes later marks segments GV_SI_INEXACT (COMMANDS.md 10.4)
//
//expected : the efb tiles of every segment right after it (the sw efb then , every draw of the segment done) ,
//the copy destination after a COPY , the tiles a clear touched , the tmem a load wrote , every tile at the end
//threads : the gx thread , peek/poke from the cpu thread while the gx side is idle (backend.h)
#include "sw_int.h"
#include "sw_gold.h"
#include "gc/gc_config.h"
#include "gc/gx/gx_cp.h"
#include "gc/gx/clipper/crl_enc.h"
#include "gc/gx/tex/tex_int.h"
#include "gc/mem/gmem.h"

bool sw_gold;

static FILE* g_f;
static u8 g_buf[1 << 20];
static u32 g_n;
static bool g_rec, g_done;
static u32 g_skip, g_count, g_xfb;
static u32 g_records, g_frames;

//guest ram the model has : bytes , a bit per 32 byte line it was sent
static u8* g_shadow;
static u8* g_sent;
//ram ranges of the textures in the sw cache (decoded since the last invalidate) , and those invalidated while
//the open segment used them
struct g_range
{
	u32 lo, hi;
};
static g_range* g_live;
static u32 g_nlive, g_clive;
static g_range* g_dead;
static u32 g_ndead, g_cdead;
static bool g_stale;

//output
static void flush()
{
	if (g_n && fwrite(g_buf, 1, g_n, g_f) != g_n)
		EMUWARN("gx golden: write failed");
	g_n = 0;
}

static INLINE void put(u32 v)
{
	if (g_n + 4 > sizeof(g_buf))
		flush();
	u8* p = g_buf + g_n;
	p[0] = (u8)v;
	p[1] = (u8)(v >> 8);
	p[2] = (u8)(v >> 16);
	p[3] = (u8)(v >> 24);
	g_n += 4;
}

static void put_bytes(const u8* b, u32 n)
{
	for (u32 i = 0; i < n; i += 4)
	{
		u32 v = 0;
		for (u32 k = 0; k < 4 && i + k < n; k++)
			v |= (u32)b[i + k] << (k * 8);
		put(v);
	}
}

static void rec(u32 type, u32 flags, u32 n)
{
	put(type << 24 | flags);
	put(n);
	g_records++;
}

//guest ram line (32 bytes , guest order)
static void ram_line(u32 pa, u8* o)
{
	for (u32 i = 0; i < 8; i++)
	{
		u32 v = g_r32(pa + i * 4);
		o[i * 4] = (u8)(v >> 24);
		o[i * 4 + 1] = (u8)(v >> 16);
		o[i * 4 + 2] = (u8)(v >> 8);
		o[i * 4 + 3] = (u8)v;
	}
}

static INLINE bool sent(u32 l)
{
	return g_sent[l >> 3] >> (l & 7) & 1;
}

static bool overlaps(const g_range* r, u32 n, u32 lo, u32 hi)
{
	for (u32 i = 0; i < n; i++)
		if (r[i].lo < hi && lo < r[i].hi)
			return true;
	return false;
}

static void range_add(g_range** r, u32* n, u32* cap, u32 lo, u32 hi)
{
	for (u32 i = 0; i < *n; i++)
		if ((*r)[i].lo == lo && (*r)[i].hi == hi)
			return;
	if (*n == *cap)
	{
		u32 c = *cap * 2 + 64;
		g_range* m = (g_range*)realloc(*r, c * sizeof(g_range));
		if (!m)
			return;
		*r = m;
		*cap = c;
	}
	(*r)[(*n)++] = { lo, hi };
}

//[lo , hi) clipped to ram , line aligned
static bool clip(u32* lo, u32* hi)
{
	if (*hi > RAM_SIZE)
		*hi = RAM_SIZE;
	if (*lo >= *hi)
		return false;
	*lo &= ~31u;
	*hi = (*hi + 31) & ~31u;
	return true;
}

static void mem_rec(u32 pa, u32 n)
{
	rec(GV_MEM, 0, 2 + n / 4);
	put(pa);
	put(n);
	put_bytes(g_shadow + pa, n);
}

//sends the lines of [lo , hi) the model doesn't have (or has older bytes of) , from guest ram now
static void mem_sync(u32 lo, u32 hi)
{
	if (!clip(&lo, &hi))
		return;
	u32 run = 0, rn = 0;
	for (u32 pa = lo; pa < hi; pa += 32)
	{
		u8 b[32];
		ram_line(pa, b);
		u32 l = pa >> 5;
		bool was = sent(l);
		if (was && !memcmp(g_shadow + pa, b, 32))
		{
			if (rn)
				mem_rec(run, rn);
			rn = 0;
			continue;
		}
		if (was)
		{
			//a line a texture was read from changed
			if (overlaps(g_live, g_nlive, pa, pa + 32))
			{
				g_stale = true;
				crl_enc_flag(GV_SI_INEXACT);
			}
			if (overlaps(g_dead, g_ndead, pa, pa + 32))
				crl_enc_flag(GV_SI_INEXACT);
		}
		memcpy(g_shadow + pa, b, 32);
		g_sent[l >> 3] |= (u8)(1 << (l & 7));
		if (!rn)
			run = pa;
		rn += 32;
	}
	if (rn)
		mem_rec(run, rn);
}

//the sw cache decoded a ram texture from [lo , hi)
static void tex_read(u32 lo, u32 hi)
{
	if (!g_rec)
	{
		//not recording : keep the bytes it used , sent when recording starts
		u32 a = lo, b = hi;
		if (clip(&a, &b))
			for (u32 pa = a; pa < b; pa += 32)
				ram_line(pa, g_shadow + pa);
	}
	else
		mem_sync(lo, hi);
	range_add(&g_live, &g_nlive, &g_clive, lo, hi);
}

//efb tile t -> 1024 color then 1024 z words
static void put_tile(u32 t)
{
	u32 x0 = (t % GV_TILES_X) * 32, y0 = (t / GV_TILES_X) * 32;
	for (u32 p = 0; p < 2; p++)
		for (u32 y = 0; y < 32; y++)
			for (u32 x = 0; x < 32; x++)
				put(y0 + y < SW_EFB_H ? sw_efb[p * SW_EFB_PIX + (y0 + y) * SW_EFB_W + x0 + x] : 0);
}

//expected tiles : those in list (n) , flags per tile in fl (0 : none)
static void check_tiles(u32 kind, const u16* list, const u8* fl, u32 n)
{
	rec(GV_CHECK_TILES, kind, 1 + n * 2049);
	put(n);
	for (u32 i = 0; i < n; i++)
	{
		put(list[i] | (fl ? fl[i] : 0) << 16);
		put_tile(list[i]);
	}
}

//the encoder's sink : the records
static void k_seginfo(u32 id, u32 flags, u32 nprim, u32 ndraw, u32 nref, u32 nstate)
{
	rec(GV_SEGINFO, 0, 6);
	put(id);
	put(flags);
	put(nprim);
	put(ndraw);
	put(nref);
	put(nstate);
}

static void k_ddr(u32 phys, const u32* w, u32 n)
{
	rec(GV_DDR, 0, 2 + n);
	put(phys);
	put(n * 4);
	for (u32 i = 0; i < n; i++)
		put(w[i]);
}

static void k_cmd(const u32* w, u32 n)
{
	rec(GV_CMD, 0, n);
	for (u32 i = 0; i < n; i++)
		put(w[i]);
}

//the expected tiles of the segment just written
static void k_closed(const u16* tl, const u8* tf, u32 nt)
{
	check_tiles(GV_CK_SEGMENT, tl, tf, nt);
}

static u32 k_close_flags()
{
	return g_stale ? GV_SI_INEXACT : 0;
}

static void k_cleared()
{
	g_ndead = 0;
}

static const crl_sink g_sink = { k_seginfo, k_ddr, k_cmd, k_closed, k_close_flags, k_cleared, 0, 0 };

//rgb565_z16 (format 2) : sw renders 3 samples a pixel in the wii's layout , the fpga model doesn't (docs/fpga/MODEL.md) ,
//its tiles won't match the model
static bool g_f2_warn;

void sw_gold_draw(const gx_snap* st, const gx_tri* t, u32 n)
{
	if (!g_rec)
		return;
	if (sw_fmt(st) == SW_PF_RGB565 && !g_f2_warn)
	{
		printf("gx golden : an rgb565_z16 draw (format 2) , the fpga model doesn't model it , expect mismatches\n");
		g_f2_warn = true;
	}
	crl_enc_draw(st, t, n, crl_tex_use(sw_tev, sw_tex));
}

static void check_tmem(u32 a, u32 n)
{
	static u8 b[TEX_TMEM_SIZE];
	if (n > TEX_TMEM_SIZE)
		n = TEX_TMEM_SIZE;
	for (u32 i = 0; i < n; i++)
	{
		u32 o = (a + i) & TEX_TMEM_MASK;
		b[i] = (u8)(tex_tmem[o >> 2] >> (24 - (o & 3) * 8));
	}
	rec(GV_CHECK_TMEM, 0, 2 + (n + 3) / 4);
	put(a & TEX_TMEM_MASK);
	put(n);
	put_bytes(b, n);
}

//recording starts : the efb , tmem , and the ram textures the sw cache holds
static void start()
{
	rec(GV_INIT, 0, GV_TILES * 2048 + TEX_TMEM_SIZE / 4 + GV_RING_BYTES / 4);
	for (u32 t = 0; t < GV_TILES; t++)
		put_tile(t);
	for (u32 i = 0; i < TEX_TMEM_SIZE / 4; i++)
	{
		u32 v = tex_tmem[i];
		put(v >> 24 | (v >> 8 & 0xFF00) | (v << 8 & 0xFF0000) | v << 24);
	}
	u8 ring[GV_RING_BYTES];
	sw_copy_ring(ring, 0);
	put_bytes(ring, GV_RING_BYTES);
	for (u32 i = 0; i < g_nlive; i++)
	{
		u32 lo = g_live[i].lo, hi = g_live[i].hi;
		if (!clip(&lo, &hi))
			continue;
		u32 run = 0, rn = 0;
		for (u32 pa = lo; pa <= hi; pa += 32)
		{
			if (pa < hi && !sent(pa >> 5))
			{
				g_sent[pa >> 8] |= (u8)(1 << ((pa >> 5) & 7));
				if (!rn)
					run = pa;
				rn += 32;
				continue;
			}
			if (rn)
				mem_rec(run, rn);
			rn = 0;
		}
	}
}

static void finish()
{
	crl_enc_close(0);
	static u16 tl[GV_TILES];
	for (u32 t = 0; t < GV_TILES; t++)
		tl[t] = (u16)t;
	check_tiles(GV_CK_FINAL, tl, 0, GV_TILES);
	rec(GV_END, 0, GV_END_N);
	const crl_tot* et = crl_enc_tot();
	u32 tot[GV_END_N] = { g_records, et->segments, et->prims, et->refs, et->copies, et->fences, et->inexact, g_frames };
	for (u32 i = 0; i < GV_END_N; i++)
		put(tot[i]);
	flush();
	fflush(g_f);
	g_rec = false;
	g_done = true;
}

//recording iff the window holds the current frame
static void window()
{
	if (g_done || !g_f)
		return;
	bool on = g_xfb >= g_skip && (!g_count || g_xfb < g_skip + g_count);
	if (on && !g_rec)
	{
		g_rec = true;
		start();
	}
	else if (!on && g_rec)
		finish();
}

void sw_gold_open(const char* file, u32 skip, u32 count)
{
	g_f = fopen(file, "wb");
	g_shadow = (u8*)calloc(RAM_SIZE, 1);
	g_sent = (u8*)calloc(RAM_SIZE / 256, 1);
	if (!g_f || !g_shadow || !g_sent)
	{
		EMUWARN("gx golden: can't write %s", file);
		if (g_f)
			fclose(g_f);
		g_f = 0;
		return;
	}
	sw_gold = true;
	tex_ram_read_hook = tex_read;
	g_skip = skip;
	g_count = count;
	g_xfb = g_nlive = g_ndead = g_records = g_frames = 0;
	g_rec = g_done = g_stale = false;
	crl_enc_init(&g_sink, gc_cfg.gx_compact);
	u32 h[8] = { GV_MAGIC, GV_VERSION, RAM_SIZE, SW_EFB_W, SW_EFB_H, GX_TILE, skip, count };
	for (u32 i = 0; i < 8; i++)
		put(h[i]);
	window();
}

void sw_gold_close()
{
	if (!g_f)
		return;
	if (g_rec)
		finish();
	flush();
	fclose(g_f);
	g_f = 0;
	sw_gold = false;
	tex_ram_read_hook = 0;
	free(g_shadow);
	free(g_sent);
	free(g_live);
	free(g_dead);
	crl_enc_term();
	g_shadow = g_sent = 0;
	g_live = g_dead = 0;
	g_nlive = g_clive = g_ndead = g_cdead = 0;
}

void sw_gold_reset()
{
	g_nlive = 0;
	g_stale = false;
	if (!g_rec)
		return;
	crl_enc_efb_reset();
}

void sw_gold_op(const gx_snap* st, u32 reg, bool post)
{
	const u32* bp = st->bp;
	if (reg == BP_COPY)
	{
		u32 ctrl = bp[BP_COPY], lo, hi;
		bool rng = crl_copy_range(st, &lo, &hi);
		if (!post)
		{
			if (!g_rec)
				return;
			s32 zr[4];
			crl_enc_close(crl_enc_zdead(st, zr) ? zr : 0);
			if (rng)
				mem_sync(lo, hi);
			crl_enc_copy(st);
			return;
		}
		if (rng)
		{
			//sw dropped the cached images the copy overwrote
			for (u32 i = 0; i < g_nlive;)
				if (g_live[i].lo < hi && lo < g_live[i].hi)
					g_live[i] = g_live[--g_nlive];
				else
					i++;
		}
		if (g_rec)
		{
			if (rng)
			{
				u32 n = hi - lo;
				rec(GV_CHECK_RAM, 0, 2 + (n + 3) / 4);
				put(lo);
				put(n);
				for (u32 i = 0; i < n; i += 4)
				{
					u32 v = 0;
					for (u32 k = 0; k < 4 && i + k < n; k++)
						v |= (u32)g_r8(lo + i + k) << (k * 8);
					put(v);
				}
				//the model has these lines now (its own copy + the bytes sent before)
				u32 a = lo, e = hi;
				clip(&a, &e);
				for (u32 pa = a; pa < e; pa += 32)
				{
					ram_line(pa, g_shadow + pa);
					g_sent[pa >> 8] |= (u8)(1 << ((pa >> 5) & 7));
				}
			}
			if ((ctrl >> 11) & 1)
			{
				//the tiles the clear touched
				s32 x0 = (s32)(bp[BP_COPY_SRC] & 0x3FF), y0 = (s32)((bp[BP_COPY_SRC] >> 10) & 0x3FF);
				s32 x1 = x0 + (s32)((bp[BP_COPY_SIZE] & 0x3FF) | 3), y1 = y0 + (s32)((bp[BP_COPY_SIZE] >> 10) & 0x3FF);
				x0 = x0 < SW_EFB_W - 1 ? x0 : SW_EFB_W - 1;
				y0 = y0 < SW_EFB_H - 1 ? y0 : SW_EFB_H - 1;
				x1 = x1 < SW_EFB_W - 1 ? x1 : SW_EFB_W - 1;
				y1 = y1 < SW_EFB_H - 1 ? y1 : SW_EFB_H - 1;
				static u16 tl[GV_TILES];
				u32 nt = 0;
				for (s32 ty = y0 / 32; ty <= y1 / 32; ty++)
					for (s32 tx = x0 / 32; tx <= x1 / 32; tx++)
						tl[nt++] = (u16)(ty * GV_TILES_X + tx);
				check_tiles(GV_CK_CLEAR, tl, 0, nt);
			}
		}
		if ((ctrl >> 14) & 1)
		{
			if (g_rec)
				crl_enc_mark_eof(g_xfb);
			g_frames += g_rec;
			g_xfb++;
			window();
		}
		return;
	}
	if (reg == BP_TEX_INVAL)
	{
		if (post)
			return;
		//the sw cache drops every ram image , the open segment may still have used them
		if (g_rec && crl_enc_prims())
			for (u32 i = 0; i < g_nlive; i++)
				range_add(&g_dead, &g_ndead, &g_cdead, g_live[i].lo, g_live[i].hi);
		g_nlive = 0;
		g_stale = false;
		if (g_rec)
			crl_enc_tex_inval(st);
		return;
	}
	if ((reg != BP_PRELOAD && reg != BP_TLUT_LOAD) || !g_rec)
		return;
	bool pre = reg == BP_PRELOAD;
	u32 v = bp[reg];
	if (!post)
	{
		crl_enc_tmem_close();
		u32 lo, hi;
		if (crl_tmem_src(st, reg, &lo, &hi))
			mem_sync(lo, hi);
		crl_enc_tmem(st, reg);
		return;
	}
	if (pre)
	{
		u32 n = (v & 0x7FFF) * 32;
		check_tmem((bp[BP_PRELOAD_EVEN] & 0x7FFF) << 5, n);
		if (((v >> 15) & 3) == 3)
			check_tmem((bp[BP_PRELOAD_ODD] & 0x7FFF) << 5, n);
	}
	else
	{
		//the tlut lines written (tex_tlut_load) , wrapping in the odd half
		u32 n = (v >> 10) & 0x7FF, l0 = (v & 0x3FF) << 4;
		n = n ? (((n - 1) & 0x3FF) + 1) * 16 : 0;
		u32 n0 = n < TEX_TLUT_LINES - l0 ? n : TEX_TLUT_LINES - l0;
		if (n0)
			check_tmem(TEX_TLUT_BASE + l0 * 32, n0 * 32);
		if (n > n0)
			check_tmem(TEX_TLUT_BASE, (n - n0) * 32);
	}
}

void sw_gold_sync()
{
	if (!g_rec)
		return;
	crl_enc_fence();
}

void sw_gold_efb(u32 x, u32 y, bool z, bool w, u32 raw_v, u32 v)
{
	if (!g_rec)
		return;
	crl_enc_close(0);
	if (crl_enc_unfenced())
		sw_gold_sync();
	rec(w ? GV_POKE : GV_PEEK, 0, 5);
	put(x);
	put(y);
	put(z);
	put(raw_v);
	put(v);
}
