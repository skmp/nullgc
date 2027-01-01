//crl_sim file.ngv [-q] [-v] : runs golden vectors (docs/fpga/GOLDEN.md) through the c model of the tile engine
//(docs/fpga/MODEL.md) w/ the dut (fpga/rtl/pe/crl_tpe.sv) as its tile buffer and pe : every tile the model runs is loaded
//into the dut (FILL , or BEGIN w/ a clear for pending tiles) , every isp depth test and every shaded pixel is sent
//to it , and at the tile's end the dut's store replaces the model's tile buffer . the tiles the model then stores ,
//copies and checks are the dut's : the golden checks (gx_model's) test the dut end to end ; the dut's tile is also
//compared w/ the model's right away (where it went wrong)
//crl_sim --fuzz n [--seed n] [-v] : random ops vs the model's pe (sim_fuzz.cpp)
//exit 0 : every comparable check matched , the dut's tiles equal the model's
#include "sim.h"
#include <stdlib.h>

static u32 n_bad, n_chk, n_soft, n_dut_tiles, n_dut_words;
static bool quiet, verbose;
static dut* D;
//the pe state the dut holds (bp 0x40 - 0x43 , 0xF2 , wmask) , ~0 : not sent
static u32 sh_bp[256], sh_wmask;
static u64 sh_seg;
static u32 sh_hdr;
static u64 n_px, n_zisp, n_fill, n_clr;

static void bad(const char* what)
{
	n_bad++;
	if (n_bad <= 20)
		printf("crl_sim: %s\n", what);
}

static void send_bp(u32 reg, u32 v)
{
	v &= 0xFFFFFF;
	if (sh_bp[reg] == v)
		return;
	sh_bp[reg] = v;
	dut_cmd c = dut_op(OP_BP);
	c.w[0] = reg << 24 | v;
	dut_push(D, &c);
}

static void hk_tile_begin(mdl* m)
{
	const mdl_tst* s = &m->ts[m->tile];
	bool cc = s->cpend && s->cmask == 0xFFFFFF, cz = s->zpend;
	dut_cmd b = dut_op(OP_BEGIN);
	dut_set(&b, 0, 24, s->cval);
	dut_set(&b, 24, 24, s->zval);
	dut_set(&b, 48, 1, cc);
	dut_set(&b, 49, 1, cz);
	dut_push(D, &b);
	n_clr += cc + cz;
	if (cc && cz)
		return;
	for (u32 k = 0; k < 1024; k++)
	{
		dut_cmd f = dut_op(OP_FILL);
		dut_set(&f, 0, 10, k);
		dut_set(&f, 10, 1, !cc);
		dut_set(&f, 11, 1, !cz);
		dut_set(&f, 12, 24, m->tb_c[k]);
		dut_set(&f, 36, 24, m->tb_z[k]);
		dut_push(D, &f);
	}
	n_fill++;
}

static void hk_isp_z(mdl*, u32 k, u32 z, u32 func, bool upd, bool z16)
{
	dut_cmd c = dut_zisp(k, z, func, upd, z16);
	dut_push(D, &c);
	n_zisp++;
}

static void hk_pe_px(mdl* m, const mdl_state* s, u32 x, u32 y, const u8* c, u32 z, u32 f, bool pez)
{
	//the pe group of the prim's state (raw bp words , COMMANDS.md 5.5) and its WMASK , when they changed
	if (sh_seg != m->perf[P_SEGS] || sh_hdr != s->hdr)
	{
		gold_state gs;
		if (gold_state_get(&m->ddr, &m->seg, s->hdr, &gs))
		{
			bad("state header unreadable");
			return;
		}
		for (u32 i = 0; i < GV_PE_WORDS; i++)
			if (gv_pe_regs[i] != GV_PAD)
				send_bp(gv_pe_regs[i], gs.snap.bp[gv_pe_regs[i]]);
		if (sh_wmask != gs.wmask)
		{
			sh_wmask = gs.wmask;
			dut_cmd w = dut_op(OP_WMASK);
			dut_set(&w, 0, 24, gs.wmask);
			dut_push(D, &w);
		}
		sh_seg = m->perf[P_SEGS];
		sh_hdr = s->hdr;
	}
	dut_cmd p = dut_px((y & 31) * 32 + (x & 31), c, z, f, pez);
	dut_push(D, &p);
	n_px++;
}

static void hk_tile_end(mdl* m)
{
	static u32 c[1024], z[1024];
	u32 st = dut_store(D, c, z);
	if (st == ~0u)
	{
		bad("dut : no store");
		return;
	}
	u32 nb = 0;
	for (u32 k = 0; k < 1024; k++)
		nb += (c[k] != m->tb_c[k]) + (z[k] != m->tb_z[k]);
	bool fl = ((st & 1) != 0) != m->tb_cw || ((st & 2) != 0) != m->tb_zw;
	if (nb || fl)
	{
		n_dut_tiles++;
		n_dut_words += nb;
		if (n_dut_tiles <= 20)
			printf("crl_sim: dut tile %u (%u , %u) : %u words differ from the model , written c %u z %u (model %u %u)\n", m->tile,
			       (m->tile % MDL_TX) * 32, (m->tile / MDL_TX) * 32, nb, st & 1, (st >> 1) & 1, m->tb_cw, m->tb_zw);
	}
	//the dut's tile is what gets stored
	memcpy(m->tb_c, c, 4096);
	memcpy(m->tb_z, z, 4096);
	m->tb_cw = st & 1;
	m->tb_zw = (st >> 1) & 1;
}

static mdl_hooks hooks = { hk_tile_begin, hk_isp_z, hk_pe_px, hk_tile_end, 0, 0 };

static void usage()
{
	printf("usage: crl_sim file.ngv [-q] [-v]\n       crl_sim --fuzz n [--seed n] [-v]\n");
}

int main(int argc, char** argv)
{
	const char* path = 0;
	u32 fuzz = 0, seed = 1;
	for (int i = 1; i < argc; i++)
	{
		const char* a = argv[i];
		if (!strcmp(a, "-q"))
			quiet = true;
		else if (!strcmp(a, "-v"))
			verbose = true;
		else if (!strcmp(a, "--fuzz") && i + 1 < argc)
			fuzz = (u32)atoi(argv[++i]);
		else if (!strcmp(a, "--seed") && i + 1 < argc)
			seed = (u32)atoi(argv[++i]);
		else if (a[0] != '-')
			path = a;
		else
		{
			usage();
			return 2;
		}
	}
	D = dut_new();
	if (fuzz)
	{
		u32 nf = sim_fuzz(D, fuzz, seed, verbose);
		printf("crl_sim fuzz: %u rounds , seed %u , %llu dut clocks : %u failures\n", fuzz, seed, (unsigned long long)dut_clocks(D), nf);
		dut_free(D);
		return nf ? 1 : 0;
	}
	if (!path)
	{
		usage();
		return 2;
	}
	gold_file g;
	if (!gold_open(&g, path))
	{
		gold_open_err(&g, "crl_sim", path);
		return 2;
	}
	if (g.hdr[3] != MDL_EFB_W || g.hdr[4] != MDL_EFB_H || g.hdr[5] != MDL_TS || g.hdr[2] > 0x4000000 || (g.hdr[2] & 31))
	{
		printf("crl_sim: unexpected header\n");
		return 2;
	}
	mdl_cfg cfg;
	mdl_cfg_default(&cfg);
	mdl* m = new mdl;
	if (!mdl_init(m, &cfg, g.hdr[2]))
	{
		printf("crl_sim: init failed\n");
		return 2;
	}
	m->hk = &hooks;
	memset(sh_bp, 0xFF, sizeof(sh_bp));
	sh_wmask = ~0u;
	sh_seg = ~0ull;
	gold_rec r;
	u32 si_flags = 0, n_rec = 0, n_seg = 0;
	bool init = false, end = false, last_seg = false;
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
		case GV_CMD:
			if (r.w[0] >> 24 == GV_OP_SEGMENT)
			{
				n_seg++;
				last_seg = true;
			}
			mdl_cmd(m, r.w, r.n, r.recs);
			break;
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
				if (!nb)
					continue;
				char msg[160];
				snprintf(msg, sizeof(msg), "tile %u (%u , %u) : %u words differ (check kind %u , record %u)%s", t.t,
				         (t.t % MDL_TX) * 32, (t.t / MDL_TX) * 32, nb, r.flags, n_rec, soft ? " , inexact segment" : "");
				if (soft)
				{
					n_soft++;
					if (!quiet)
						printf("crl_sim: %s\n", msg);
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
			if (nb)
				bad("copy destination bytes differ");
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
				bad("tmem bytes differ");
			break;
		}
		case GV_PEEK:
		case GV_POKE: {
			u32 x = r.w[0], y = r.w[1];
			bool z = r.w[2] != 0;
			if (x >= MDL_EFB_W || y >= MDL_EFB_H)
				break;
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
			if (r.n < GV_END_N || r.w[GV_END_SEGMENTS] != n_seg)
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
	u64 clk = dut_clocks(D);
	printf("crl_sim: %s : %u records , %u segments , %llu tiles , %u checks : %u mismatches , %u dut tiles differ from the model , %u in inexact segments\n",
	       path, n_rec, n_seg, (unsigned long long)m->perf[P_TILES], n_chk, n_bad + n_dut_tiles, n_dut_tiles, n_soft);
	if (!quiet)
	{
		u64 nt = m->perf[P_TILES] ? m->perf[P_TILES] : 1;
		printf("  dut : %llu clocks (%.0f a tile) , ops : %llu pixels , %llu isp depth tests , %llu fills , %llu bp , %llu wmask , %llu begin , %llu end\n",
		       (unsigned long long)clk, (double)clk / nt, (unsigned long long)n_px, (unsigned long long)n_zisp,
		       (unsigned long long)dut_ops(D, OP_FILL), (unsigned long long)dut_ops(D, OP_BP), (unsigned long long)dut_ops(D, OP_WMASK),
		       (unsigned long long)dut_ops(D, OP_BEGIN), (unsigned long long)dut_ops(D, OP_END));
		printf("  tiles loaded w/ FILL %llu , plane clears (BEGIN) %llu ; dut words differing from the model %u\n", (unsigned long long)n_fill,
		       (unsigned long long)n_clr, n_dut_words);
	}
	mdl_term(m);
	delete m;
	dut_free(D);
	return n_bad + n_dut_tiles ? 1 : 0;
}
