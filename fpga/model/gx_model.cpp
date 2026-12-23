//gx_model file.ngv [options] : runs golden vectors (docs/fpga/GOLDEN.md) through the c model of the tile engine
//(docs/fpga/MODEL.md) and compares every expected output : tiles after each segment / clear / at the end , guest
//ram after each copy , tmem after each load , cpu efb reads . prints the mismatches , then cycles , stalls , memory
//traffic and the perf counters
//exit 0 : every comparable check matched (INEXACT / SPLIT segments are reported , not failed , and resynced)
#include "mdl.h"
#include <stdlib.h>

static u32 n_bad, n_chk, n_soft;
static bool quiet, verbose;
static u32 near_n;//--near : words of a tile , and bytes in each 256 of a copy , that may differ (prims of other float maths than the recorder's , gold_cmp -mix)

static void bad(const char* what)
{
	n_bad++;
	if (n_bad <= 20)
		printf("gx_model: %s\n", what);
}

static void usage()
{
	printf("usage: gx_model --fuzz n [--seed n] [-v] : setup , planes , tev , fog , the texture unit , pe and copy unit vs the sw renderer\n");
	printf("usage: gx_model --mults : multipliers of the setup unit , the isp and the tsp\n");
	printf("usage: gx_model file.ngv [-q] [-v] [--perf] [--cov] [--frames] [--tex-kb n] [--tex-ways n] [--tex-q n] [--tex-out n]\n"
	       "       [--ddr-lat n] [--sdram-bpc x] [--tev-par n] [--batch-max n] [--spanq n] [--state-slots n] [--mhz x] [--near n]\n");
}

int main(int argc, char** argv)
{
	const char* path = 0;
	bool perf = false, frames = false, cov = false;
	u32 fuzz = 0, seed = 1;
	mdl_cfg cfg;
	mdl_cfg_default(&cfg);
	for (int i = 1; i < argc; i++)
	{
		const char* a = argv[i];
		const char* v = i + 1 < argc ? argv[i + 1] : 0;
		if (!strcmp(a, "-q"))
			quiet = true;
		else if (!strcmp(a, "-v"))
			verbose = true;
		else if (!strcmp(a, "--perf"))
			perf = true;
		else if (!strcmp(a, "--frames"))
			frames = true;
		else if (!strcmp(a, "--mults"))
		{
			mdl_mults();
			return 0;
		}
		else if (!strcmp(a, "--cov"))
			cov = true;
		else if (a[0] == '-' && a[1] == '-' && v)
		{
			i++;
			if (!strcmp(a, "--tex-kb"))
				cfg.tex_kb = (u32)atoi(v);
			else if (!strcmp(a, "--tex-ways"))
				cfg.tex_ways = (u32)atoi(v);
			else if (!strcmp(a, "--tex-q"))
				cfg.tex_q = (u32)atoi(v);
			else if (!strcmp(a, "--tex-out"))
				cfg.tex_out = (u32)atoi(v);
			else if (!strcmp(a, "--ddr-lat"))
				cfg.ddr_lat = (u32)atoi(v);
			else if (!strcmp(a, "--sdram-bpc"))
				cfg.sdram_bpc = atof(v);
			else if (!strcmp(a, "--tev-par"))
				cfg.tev_par = (u32)atoi(v);
			else if (!strcmp(a, "--batch-max"))
				cfg.batch_max = (u32)atoi(v);
			else if (!strcmp(a, "--spanq"))
				cfg.spanq_px = (u32)atoi(v);
			else if (!strcmp(a, "--state-slots"))
				cfg.state_slots = (u32)atoi(v);
			else if (!strcmp(a, "--near"))
				near_n = (u32)atoi(v);
			else if (!strcmp(a, "--mhz"))
				cfg.core_mhz = atof(v);
			else if (!strcmp(a, "--fuzz"))
				fuzz = (u32)atoi(v);
			else if (!strcmp(a, "--seed"))
				seed = (u32)atoi(v);
			else
			{
				usage();
				return 2;
			}
		}
		else if (a[0] != '-')
			path = a;
		else
		{
			usage();
			return 2;
		}
	}
	if (fuzz)
		return mdl_fuzz(fuzz, seed, verbose) ? 1 : 0;
	if (!path || !cfg.tex_kb || !cfg.sdram_bpc || cfg.core_mhz <= 0)
	{
		usage();
		return 2;
	}
	gold_file g;
	if (!gold_open(&g, path))
	{
		gold_open_err(&g, "gx_model", path);
		return 2;
	}
	if (g.hdr[3] != MDL_EFB_W || g.hdr[4] != MDL_EFB_H || g.hdr[5] != MDL_TS || g.hdr[2] > 0x4000000 || (g.hdr[2] & 31))
	{
		printf("gx_model: unexpected header (ram %u , efb %ux%u , tile %u)\n", g.hdr[2], g.hdr[3], g.hdr[4], g.hdr[5]);
		return 2;
	}
	mdl* m = new mdl;
	if (!mdl_init(m, &cfg, g.hdr[2]))
	{
		printf("gx_model: init failed\n");
		return 2;
	}
	gold_rec r;
	u32 si_flags = 0, n_rec = 0, n_frames = 0, n_seg = 0, n_refs0 = 0;
	bool init = false, end = false, last_seg = false;
	std::vector<double> fclk;
	double fclk0 = 0;
	static u32 tc[1024], tz[1024];
	while (gold_next(&g, &r) && !m->err)
	{
		n_rec++;
		bool after_seg = last_seg;
		last_seg = false;
		if (verbose)
			printf("%6u %-11s flags %06X words %u\n", n_rec, gold_name(r.type), r.flags, r.n);
		switch (r.type)
		{
		case GV_INIT:
			if (r.n != GV_TILES * 2048 + MDL_TMEM / 4 + GV_RING_BYTES / 4)
			{
				bad("bad INIT");
				break;
			}
			mdl_init_efb(m, r.w, gold_init_tmem(&r), gold_init_ring(&r));
			init = true;
			break;
		case GV_MEM: {
			u32 pa = r.w[0], n = r.w[1];
			if ((pa & 31) || (n & 31) || !mdl_ram_ok(m, pa, n) || r.n < 2 + n / 4)
			{
				bad("bad MEM record");
				break;
			}
			memcpy(&m->ram[pa], r.b + 8, n);
			break;
		}
		case GV_DDR:
			if (r.n < 2 + r.w[1] / 4)
			{
				bad("bad DDR record");
				break;
			}
			gold_ddr_write(&m->ddr, r.w[0], r.b + 8, r.w[1]);
			break;
		case GV_SEGINFO:
			si_flags = r.n >= 2 ? r.w[1] : 0;
			break;
		case GV_CMD: {
			u32 op = r.w[0] >> 24;
			if (op == GV_OP_SEGMENT)
			{
				n_seg++;
				last_seg = true;
			}
			if (op == GV_OP_MARK && r.n == 2 && ((r.w[0] >> 16) & GV_MARK_EOF))
			{
				n_frames++;
				double t = m->now > m->sd_t ? m->now : m->sd_t;
				fclk.push_back(t - fclk0);
				fclk0 = t;
			}
			mdl_cmd(m, r.w, r.n);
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
				if (t.t >= MDL_TILES)
				{
					bad("CHECK_TILES : tile out of range");
					continue;
				}
				n_chk++;
				bool zc = !(t.flags & GV_CT_ZDEAD);
				mdl_tile_get(m, t.t, tc, tz);
				u32 rows = t.t / MDL_TX == 16 ? 16 : 32, nb = 0;
				for (u32 k = 0; k < rows * 32; k++)
					nb += (tc[k] != t.c[k]) + (zc && tz[k] != t.z[k]);
				if (nb <= near_n)
					continue;
				char msg[160];
				snprintf(msg, sizeof(msg), "tile %u (%u , %u) : %u words differ (check kind %u , record %u)%s", t.t,
				         (t.t % MDL_TX) * 32, (t.t / MDL_TX) * 32, nb, r.flags, n_rec, soft ? " , inexact segment" : "");
				if (soft)
				{
					n_soft++;
					if (!quiet)
						printf("gx_model: %s\n", msg);
					mdl_tile_set(m, t.t, t.c, zc ? t.z : 0);
				}
				else
					bad(msg);
			}
			if (seg)
				si_flags = 0;
			break;
		}
		case GV_CHECK_RAM: {
			u32 pa = r.w[0], n = r.w[1], nb = 0;
			if (!mdl_ram_ok(m, pa, n) || r.n < 2 + n / 4)
			{
				bad("bad CHECK_RAM");
				break;
			}
			n_chk++;
			for (u32 i = 0; i < n; i++)
				nb += m->ram[pa + i] != r.b[8 + i];
			if (nb > (u64)n * near_n / 256)
			{
				char msg[96];
				snprintf(msg, sizeof(msg), "copy to 0x%08X (%u bytes) : %u bytes differ", pa, n, nb);
				bad(msg);
			}
			break;
		}
		case GV_CHECK_TMEM: {
			u32 a = r.w[0], n = r.w[1], nb = 0;
			if (n > MDL_TMEM || r.n < 2 + n / 4)
			{
				bad("bad CHECK_TMEM");
				break;
			}
			n_chk++;
			for (u32 i = 0; i < n; i++)
				nb += m->tmem[(a + i) & MDL_TMEM_MASK] != r.b[8 + i];
			if (nb)
			{
				char msg[96];
				snprintf(msg, sizeof(msg), "tmem 0x%05X (%u bytes) : %u bytes differ", a, n, nb);
				bad(msg);
			}
			break;
		}
		case GV_PEEK:
		case GV_POKE: {
			u32 x = r.w[0], y = r.w[1];
			bool z = r.w[2] != 0;
			if (x >= MDL_EFB_W || y >= MDL_EFB_H)
				break;
			m->cov[r.type == GV_POKE ? C_POKE : C_PEEK]++;
			if (r.type == GV_POKE)
				mdl_efb_wr(m, x, y, z, r.w[3]);
			else
			{
				n_chk++;
				if (mdl_efb_rd(m, x, y, z) != r.w[3])
					bad("peek value differs");
			}
			break;
		}
		case GV_END:
			end = true;
			if (r.n < GV_END_N || r.w[GV_END_SEGMENTS] != n_seg || r.w[GV_END_REFS] != m->perf[P_REFS] - n_refs0)
				bad("END totals don't match the stream");
			break;
		}
	}
	if (m->err)
	{
		char msg[200];
		snprintf(msg, sizeof(msg), "stopped at record %u , %s", n_rec, m->errs);
		bad(msg);
	}
	else if (g.err)
		bad("file ends inside a record");
	if (!init)
		bad("no INIT record");
	if (!end && !m->err)
		bad("no END record");
	gold_close(&g);

	const u64* p = m->perf;
	double clk = m->now > m->sd_t ? m->now : m->sd_t;
	double nf = n_frames ? n_frames : 1;
	printf("gx_model: %s : %u records , %u segments , %llu tiles , %llu prim refs , %u frames , %u checks : %u mismatches , %u in inexact segments\n",
	       path, n_rec, n_seg, (unsigned long long)p[P_TILES], (unsigned long long)p[P_REFS], n_frames, n_chk, n_bad, n_soft);
	if (!quiet)
	{
		printf("  clocks %.0f (%.2f ms at %.0f MHz) , per frame %.0f (%.2f ms) , busy %llu\n", clk, clk / (cfg.core_mhz * 1000), cfg.core_mhz,
		       clk / nf, clk / nf / (cfg.core_mhz * 1000), (unsigned long long)p[P_BUSY]);
		printf("  isp stall %llu , tsp texture wait %llu , pe stall %llu , late z drains %llu\n", (unsigned long long)p[P_ISP_STALL],
		       (unsigned long long)p[P_TEX_STALL_CLK], (unsigned long long)p[P_PE_STALL], (unsigned long long)p[P_LATEZ_DRAINS]);
		u64 bpx = p[P_BATCH_PX], spx = p[P_SHADED_PX];
		printf("  pixels : isp %llu , shaded %llu , written %llu ; batch pixels before hsr %llu\n", (unsigned long long)p[P_ISP_PX],
		       (unsigned long long)spx, (unsigned long long)p[P_PX_WRITTEN], (unsigned long long)bpx);
		u64 lk = p[P_TEX_LINES] ? p[P_TEX_LINES] : 1;
		printf("  texture : %llu requests , %llu line lookups , %llu misses (hit rate %.2f%%) , %llu fill bytes\n", (unsigned long long)p[P_TEX_REQ],
		       (unsigned long long)p[P_TEX_LINES], (unsigned long long)p[P_TEX_MISS], 100.0 * (1.0 - (double)p[P_TEX_MISS] / lk),
		       (unsigned long long)p[P_TEX_BYTES]);
		printf("  bytes per frame : sdram rd %.0f wr %.0f , ddr3 rd %.0f wr %.0f (prims %.0f , states %.0f , texture %.0f)\n",
		       p[P_SD_RD] / nf, p[P_SD_WR] / nf, p[P_DDR_RD] / nf, p[P_DDR_WR] / nf, p[P_PRIM_BYTES] / nf, p[P_STATE_BYTES] / nf,
		       p[P_TEX_BYTES] / nf);
		if (frames)
			for (size_t i = 0; i < fclk.size(); i++)
				printf("  frame %zu : %.0f clocks\n", i, fclk[i]);
		if (cov)
			for (u32 i = 0; i < C_N; i++)
			{
				char b[64];
				if (*mdl_cov_name(i, b, sizeof(b)))
					printf("  cov %-40s %llu\n", b, (unsigned long long)m->cov[i]);
			}
		if (perf)
		{
			for (u32 i = 0; i < P_N; i++)
				printf("  %-30s %llu\n", mdl_perf_name[i], (unsigned long long)p[i]);
			const mdl_mstat* s = &mdl_ms;
			printf("  products (18x18 + 27x27) : isp start %llu + %llu , tsp start %llu + %llu , divide %llu + %llu ; %u didn't fit\n",
			       (unsigned long long)s->n[MU_ISP][0], (unsigned long long)s->n[MU_ISP][1], (unsigned long long)s->n[MU_ATT][0],
			       (unsigned long long)s->n[MU_ATT][1], (unsigned long long)s->n[MU_DIV][0], (unsigned long long)s->n[MU_DIV][1], s->wide);
			printf("  products , units w/o a fixed rate : texture %llu + %llu , indirect %llu , tev %llu , fog factor %llu , pe %llu , copies %llu\n",
			       (unsigned long long)s->n[MU_TEX][0], (unsigned long long)s->n[MU_TEX][1], (unsigned long long)s->n[MU_IND][0],
			       (unsigned long long)s->n[MU_TEV][0], (unsigned long long)s->n[MU_FOG][0], (unsigned long long)s->n[MU_PE][0],
			       (unsigned long long)s->n[MU_CP][0]);
			for (u32 k = 0; k < 2; k++)
				printf("  divides , %s pixels : %llu , %llu in two passes\n", k ? "uncovered" : "covered",
				       (unsigned long long)(s->div[k][0] + s->div[k][1]), (unsigned long long)s->div[k][1]);
		}
	}
	mdl_term(m);
	delete m;
	return n_bad ? 1 : 0;
}
