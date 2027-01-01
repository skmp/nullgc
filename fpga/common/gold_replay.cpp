//gold_replay file [-v] [-q] : runs golden vectors (--gx-golden , docs/fpga/GOLDEN.md) through the reference
//functions the fpga must match (COMMANDS.md 13) the way the fpga runs them : SEGMENT tile by tile from the
//tile table , prims from the chunk chains , state rebuilt from the state groups alone ; COPY / PRELOAD /
//TLUT_LOAD / TEX_INVAL from their raw bp words , guest ram only from GV_MEM . then compares every expected
//output . it checks the vectors (and the arm side packing / binning of sw_gold.cpp) are complete and exact :
//what the c model and the rtl get is enough to reproduce the sw renderer bit for bit
//
//not a model : no lazy clears , no batching , whole efb in memory (the c model in fpga/model/ does those)
//exit 0 : every comparable check matched ; GV_SI_INEXACT / GV_SI_SPLIT segments are reported , not failed
#include "gold_read.h"
#include "mdl_suc.h"
#include "gc/gc.h"
#include "gc/gc_config.h"
#include "gc/gx/sw/sw_int.h"
#include "gc/gx/tex/tex_int.h"
#include "gc/mem/gmem.h"
#include <string.h>

static u32 n_bad, n_chk, n_inexact_bad, n_seg, n_prim, n_ref, n_tiles, n_cmd;
static bool verbose, quiet;

static void bad(const char* what)
{
	n_bad++;
	if (n_bad <= 20)
		printf("gold_replay: %s\n", what);
}

//compares the sw efb tile w/ the expected one , returns mismatching words
static u32 cmp_tile(const gold_ctile* t, bool zcmp)
{
	u32 x0 = (t->t % GV_TILES_X) * 32, y0 = (t->t / GV_TILES_X) * 32, nb = 0;
	for (u32 y = 0; y < 32 && y0 + y < SW_EFB_H; y++)
		for (u32 x = 0; x < 32; x++)
		{
			u32 i = (y0 + y) * SW_EFB_W + x0 + x;
			if (sw_efb[i] != t->c[y * 32 + x])
				nb++;
			if (zcmp && SW_EFB_Z[i] != t->z[y * 32 + x])
				nb++;
		}
	return nb;
}

static void run_segment(const gold_ddr* d, const u32* w, u32 n, bool recs)
{
	gold_seg s;
	if (!gold_seg_parse(w, n, &s, recs))
	{
		bad("bad SEGMENT command");
		return;
	}
	n_seg++;
	bool seen[GV_TILES] = {};
	std::vector<u32> refs;
	u32 cur = ~0u;
	static u32 seq;
	for (u32 i = 0; i < s.ntiles; i++)
	{
		gold_tile t = gold_seg_tile(d, &s, i);
		if (t.t >= GV_TILES || seen[t.t])
		{
			bad("tile table : tile out of range or listed twice");
			continue;
		}
		seen[t.t] = true;
		if (!gold_tile_tris(d, &s, &t, &refs))
		{
			bad("bad tile list chunk chain");
			continue;
		}
		n_tiles++;
		n_ref += t.n;
		for (u32 r : refs)
		{
			gx_prim p;
			if (!gold_prim(d, &s, r, &p))
			{
				bad("prim reference outside the arena");
				continue;
			}
			n_prim++;
			if (p.st != cur)
			{
				gold_state gs;
				const char* e = gold_state_get(d, &s, p.st, &gs);
				if (e)
				{
					bad(e);
					continue;
				}
				gs.snap.seq = ++seq;
				tex_setup(sw_tex, &gs.snap);
				tev_setup(sw_tev, &gs.snap);
				sw_pe_setup(&gs.snap);
				sw_raster_setup(&gs.snap);
				cur = p.st;
			}
			//the prim must touch the tile (gx_bin rule)
			s32 tx = (s32)(t.t % GV_TILES_X), ty = (s32)(t.t / GV_TILES_X);
			if (tx < p.x0 / 32 || tx > p.x1 / 32 || ty < p.y0 / 32 || ty > p.y1 / 32)
				bad("prim listed in a tile its bbox doesn't touch");
			sw_raster_tile(&p, t.t);
		}
	}
}

int main(int argc, char** argv)
{
	const char* path = 0;
	gold_su = suc_setup;
	for (int i = 1; i < argc; i++)
	{
		if (!strcmp(argv[i], "-v"))
			verbose = true;
		else if (!strcmp(argv[i], "-q"))
			quiet = true;
		else
			path = argv[i];
	}
	if (!path)
	{
		printf("usage: gold_replay file.ngv [-v] [-q]\n");
		return 2;
	}
	gold_file g;
	if (!gold_open(&g, path))
	{
		gold_open_err(&g, "gold_replay", path);
		return 2;
	}
	gc_config_init(&gc_cfg);
	gc_cfg.gx_inline = true;
	gc_set_cpu_core(GC_CPU_INTERPRETER);
	if (!gc_init())
	{
		printf("gold_replay: gc_init failed\n");
		return 2;
	}
	gc_reset(0x80003100);
	if (g.hdr[2] != RAM_SIZE || g.hdr[3] != SW_EFB_W || g.hdr[4] != SW_EFB_H || g.hdr[5] != GX_TILE)
	{
		printf("gold_replay: header doesn't match this build (ram %u , efb %ux%u , tile %u)\n", g.hdr[2], g.hdr[3], g.hdr[4], g.hdr[5]);
		return 2;
	}

	gold_ddr ddr;
	gold_rec r;
	u32 si_flags = 0, n_rec = 0, n_frames = 0;
	bool last_seg = false, init = false, end = false;
	u32 cnt[GV_END + 1] = {};
	while (gold_next(&g, &r))
	{
		n_rec++;
		if (r.type <= GV_END)
			cnt[r.type]++;
		if (verbose)
			printf("%6u %-11s flags %06X words %u\n", n_rec, gold_name(r.type), r.flags, r.n);
		bool after_seg = last_seg;
		last_seg = false;
		switch (r.type)
		{
		case GV_INIT: {
			if (r.n != GV_TILES * 2048 + TEX_TMEM_SIZE / 4 + GV_RING_BYTES / 4)
			{
				bad("bad INIT");
				break;
			}
			tex_reset();
			for (u32 t = 0; t < GV_TILES; t++)
			{
				const u32* p = gold_init_tile(&r, t);
				u32 x0 = (t % GV_TILES_X) * 32, y0 = (t / GV_TILES_X) * 32;
				for (u32 y = 0; y < 32 && y0 + y < SW_EFB_H; y++)
					for (u32 x = 0; x < 32; x++)
					{
						sw_efb[(y0 + y) * SW_EFB_W + x0 + x] = p[y * 32 + x];
						SW_EFB_Z[(y0 + y) * SW_EFB_W + x0 + x] = p[1024 + y * 32 + x];
					}
			}
			const u8* tm = gold_init_tmem(&r);
			for (u32 i = 0; i < TEX_TMEM_SIZE / 4; i++)
				tex_tmem[i] = (u32)tm[i * 4] << 24 | (u32)tm[i * 4 + 1] << 16 | (u32)tm[i * 4 + 2] << 8 | tm[i * 4 + 3];
			sw_copy_ring(0, gold_init_ring(&r));
			init = true;
			break;
		}
		case GV_MEM: {
			u32 pa = r.w[0], n = r.w[1];
			if ((pa & 31) || (n & 31) || pa + (u64)n > RAM_SIZE || r.n < 2 + n / 4)
			{
				bad("bad MEM record");
				break;
			}
			for (u32 i = 0; i < n; i++)
				g_w8(pa + i, r.b[8 + i]);
			break;
		}
		case GV_DDR:
			if (r.n < 2 + r.w[1] / 4)
			{
				bad("bad DDR record");
				break;
			}
			gold_ddr_write(&ddr, r.w[0], r.b + 8, r.w[1]);
			break;
		case GV_SEGINFO:
			si_flags = r.n >= 2 ? r.w[1] : 0;
			break;
		case GV_CMD: {
			n_cmd++;
			u32 op = r.w[0] >> 24, nw = r.w[0] & 0xFFFF;
			if (nw + 1 != r.n)
			{
				bad("command NW doesn't match the record");
				break;
			}
			gx_snap st;
			memset(&st, 0, sizeof(st));
			switch (op)
			{
			case GV_OP_SEGMENT:
				run_segment(&ddr, r.w, r.n, r.recs);
				last_seg = true;
				break;
			case GV_OP_COPY: {
				static const u8 cr[14] = { BP_COPY_SRC, BP_COPY_SIZE, BP_COPY_DST, BP_COPY_STRIDE, BP_COPY_YSCALE, BP_CLEAR_AR,
				                           BP_CLEAR_GB, BP_CLEAR_Z, BP_COPY_FILTER0, BP_COPY_FILTER1, BP_PE_CTRL, BP_BLEND, BP_ZMODE, BP_COPY };
				if (nw != 14 || !gold_bp(r.w + 1, cr, 14, &st))
				{
					bad("bad COPY");
					break;
				}
				sw_copy(&st);
				break;
			}
			case GV_OP_PRELOAD: {
				static const u8 pr[4] = { BP_PRELOAD_ADDR, BP_PRELOAD_EVEN, BP_PRELOAD_ODD, BP_PRELOAD };
				if (nw != 4 || !gold_bp(r.w + 1, pr, 4, &st))
				{
					bad("bad PRELOAD");
					break;
				}
				tex_preload(&st);
				break;
			}
			case GV_OP_TLUT_LOAD: {
				static const u8 tr[2] = { BP_TLUT_ADDR, BP_TLUT_LOAD };
				if (nw != 2 || !gold_bp(r.w + 1, tr, 2, &st))
				{
					bad("bad TLUT_LOAD");
					break;
				}
				tex_tlut_load(&st);
				break;
			}
			case GV_OP_TEX_INVAL: {
				static const u8 ir[1] = { BP_TEX_INVAL };
				if (nw != 1 || !gold_bp(r.w + 1, ir, 1, &st))
				{
					bad("bad TEX_INVAL");
					break;
				}
				tex_invalidate(&st);
				break;
			}
			case GV_OP_EFB_RESET:
				memset(sw_efb, 0, SW_EFB_PIX * 8);
				tex_reset();
				break;
			case GV_OP_MARK:
				n_frames += (r.w[0] >> 16) & GV_MARK_EOF;
				break;
			case GV_OP_FENCE:
			case GV_OP_NOP:
			case GV_OP_JUMP:
				break;
			default:
				bad("unknown command");
				break;
			}
			break;
		}
		case GV_CHECK_TILES: {
			bool seg = r.flags == GV_CK_SEGMENT;
			if (seg && !after_seg)
				bad("segment tile check not right after a SEGMENT");
			bool soft = seg && (si_flags & (GV_SI_INEXACT | GV_SI_SPLIT));
			u32 n = gold_ctiles(&r);
			if (r.n != 1 + n * 2049)
			{
				bad("bad CHECK_TILES");
				break;
			}
			for (u32 i = 0; i < n; i++)
			{
				gold_ctile t = gold_ctile_get(&r, i);
				n_chk++;
				u32 nb = cmp_tile(&t, !(t.flags & GV_CT_ZDEAD));
				if (!nb)
					continue;
				char m[160];
				snprintf(m, sizeof(m), "tile %u (%u , %u) : %u words differ (check kind %u , record %u)%s", t.t,
				         (t.t % GV_TILES_X) * 32, (t.t / GV_TILES_X) * 32, nb, r.flags, n_rec, soft ? " , inexact segment" : "");
				if (soft)
				{
					//the sw renderer's tiles from here on (the difference would carry into later checks)
					n_inexact_bad++;
					if (!quiet)
						printf("gold_replay: %s\n", m);
					u32 x0 = (t.t % GV_TILES_X) * 32, y0 = (t.t / GV_TILES_X) * 32;
					for (u32 y = 0; y < 32 && y0 + y < SW_EFB_H; y++)
						for (u32 x = 0; x < 32; x++)
						{
							sw_efb[(y0 + y) * SW_EFB_W + x0 + x] = t.c[y * 32 + x];
							if (!(t.flags & GV_CT_ZDEAD))
								SW_EFB_Z[(y0 + y) * SW_EFB_W + x0 + x] = t.z[y * 32 + x];
						}
				}
				else
					bad(m);
			}
			if (seg)
				si_flags = 0;
			break;
		}
		case GV_CHECK_RAM: {
			u32 pa = r.w[0], n = r.w[1], nb = 0;
			if (pa + (u64)n > RAM_SIZE || r.n < 2 + n / 4)
			{
				bad("bad CHECK_RAM");
				break;
			}
			n_chk++;
			for (u32 i = 0; i < n; i++)
				nb += g_r8(pa + i) != r.b[8 + i];
			if (nb)
			{
				char m[96];
				snprintf(m, sizeof(m), "copy to 0x%08X (%u bytes) : %u bytes differ", pa, n, nb);
				bad(m);
			}
			break;
		}
		case GV_CHECK_TMEM: {
			u32 a = r.w[0], n = r.w[1], nb = 0;
			if (n > TEX_TMEM_SIZE || r.n < 2 + n / 4)
			{
				bad("bad CHECK_TMEM");
				break;
			}
			n_chk++;
			for (u32 i = 0; i < n; i++)
			{
				u32 o = (a + i) & TEX_TMEM_MASK;
				nb += (u8)(tex_tmem[o >> 2] >> (24 - (o & 3) * 8)) != r.b[8 + i];
			}
			if (nb)
			{
				char m[96];
				snprintf(m, sizeof(m), "tmem 0x%05X (%u bytes) : %u bytes differ", a, n, nb);
				bad(m);
			}
			break;
		}
		case GV_PEEK:
		case GV_POKE: {
			u32 x = r.w[0], y = r.w[1], z = r.w[2], v = r.w[3];
			if (x >= SW_EFB_W || y >= SW_EFB_H)
				break;
			u32* p = (z ? SW_EFB_Z : sw_efb) + y * SW_EFB_W + x;
			if (r.type == GV_POKE)
				*p = v & 0xFFFFFF;
			else
			{
				n_chk++;
				if (*p != v)
					bad("peek value differs");
			}
			break;
		}
		case GV_END:
			end = true;
			if (r.n < GV_END_N || r.w[GV_END_SEGMENTS] != n_seg || r.w[GV_END_REFS] != n_ref)
				bad("END totals don't match the stream");
			break;
		}
	}
	if (g.err)
		bad("file ends inside a record");
	if (!init)
		bad("no INIT record");
	if (!end)
		bad("no END record");
	gold_close(&g);
	gc_term();
	printf("gold_replay: %u records , %u commands , %u segments , %u tiles run , %u prim refs , %u frames , %u checks : %u mismatches , %u in inexact segments\n",
	       n_rec, n_cmd, n_seg, n_tiles, n_prim, n_frames, n_chk, n_bad, n_inexact_bad);
	if (!quiet)
		for (u32 t = 1; t <= GV_END; t++)
			printf("  %-11s %u\n", gold_name(t), cnt[t]);
	return n_bad ? 1 : 0;
}
