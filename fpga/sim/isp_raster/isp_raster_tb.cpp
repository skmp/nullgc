//isp_raster [--iters n] [--seed s] [--stall p] [-v] : crl_isp_raster vs mdl_walk_start / mdl_walk_row / mdl_walk_next
//w/ mdl_isp_prim's bbox cut (docs/fpga/RTL.md 6.1) . refs of random prims in tile lists : the setup fuzz's triangles
//through mdl_su_prim (slivers , lines , huge , the width worst cases , scissor boxes) moved by even pixel counts onto
//random tiles , and raw records (random edges , bias , steps at their widths , 46 bit z planes) ; every block's m and
//its 8 z , prim / slot / tile , the first / last / eot flags and the order , w/ random gaps on the ref stream and random
//back pressure on the block stream . blocks w/ m 0 may be left out , covered ones not . flush refs at random places
//(a word of their own) . a run stops checking at its first mismatch (no cascade) and then must go idle ; no word may
//come after the last ref's . --lat n : the first block of a ref taken w/ nothing in flight must come n clocks after
//the ref (the least seen)
//isp_raster --gold file.ngv : the same for the prims of every tile the model runs on a golden vector (the tile_end
//hook , m->prims)
#include "tb.h"
#include "mdl.h"
#include "mdl_isp_raster.h"
#include "Vcrl_isp_raster.h"
#include <deque>
#include <vector>

#ifndef PR_LAT
#define PR_LAT 2
#endif
#if PR_LAT < 1
#error "PR_LAT >= 1 (crl_isp_raster)"
#endif

struct blk
{
	u32 r, bx, m, z[8];
};
struct ref
{
	gx_prim p;
	u32 tile;//tx | ty << 5
	u32 s;//setup slot
	bool eot, fl, empty;
	std::vector<blk> b;
};

static tb_args A;
static u32 small;//--blocks n : every prim a raw one of n blocks in one quad row (the walker's rate)
static u32 lat_want, lat_min = ~0u;//--lat n , the least first block latency seen
static u32 n_flush;
static u32 n_fail, n_refs, n_empty, n_blk, n_px, n_words, n_tiles, n_walk;
static u64 n_clk;

static void fail(const char* what)
{
	if (n_fail++ < 10)
		printf("isp_raster: %s\n", what);
}

//the model's blocks of prim p in tile t : the walk of mdl_isp_prim (from the cut bbox's first row) , plus the rows
//of the first and last quad rows outside the cut (a walk started there) for those pixels' z
static void expect(ref* f)
{
	const gx_prim* p = &f->p;
	s32 X0 = (s32)(f->tile & 31) * 32, Y0 = (s32)(f->tile >> 5) * 32;
	s32 x0 = p->x0 > X0 ? p->x0 : X0, x1 = p->x1 < X0 + 31 ? p->x1 : X0 + 31;
	s32 y0 = p->y0 > Y0 ? p->y0 : Y0, y1 = p->y1 < Y0 + 31 ? p->y1 : Y0 + 31;
	f->b.clear();
	f->empty = x0 > x1 || y0 > y1;
	n_walk++;
	if (f->empty)
		return;
	n_walk--;
	static u32 in[32], zz[32][32];
	mdl_walk w;
	mdl_walk_start(&w, p, X0, y0);
	for (s32 y = y0; y <= y1; y++, mdl_walk_next(&w))
		in[y - Y0] = mdl_walk_row(&w, zz[y - Y0]);
	if (y0 & 1)
	{
		mdl_walk_start(&w, p, X0, y0 - 1);
		in[y0 - 1 - Y0] = mdl_walk_row(&w, zz[y0 - 1 - Y0]);
	}
	if (!(y1 & 1))
	{
		mdl_walk_start(&w, p, X0, y1 + 1);
		in[y1 + 1 - Y0] = mdl_walk_row(&w, zz[y1 + 1 - Y0]);
	}
	for (s32 r = (y0 - Y0) >> 1; r <= (y1 - Y0) >> 1; r++)
		for (s32 bx = (x0 - X0) >> 2; bx <= (x1 - X0) >> 2; bx++)
		{
			blk b = { (u32)r, (u32)bx, 0, {} };
			for (u32 i = 0; i < 8; i++)
			{
				s32 x = bx * 4 + (s32)(i & 3), y = r * 2 + (s32)(i >> 2);
				bool c = X0 + x >= x0 && X0 + x <= x1 && Y0 + y >= y0 && Y0 + y <= y1 && (in[y] >> x & 1);
				b.m |= (u32)c << i;
				b.z[i] = zz[y][x];
				n_px += c;
			}
			f->b.push_back(b);
			n_walk++;
		}
}

static tb<Vcrl_isp_raster>* T;
static tb_rng* R;
static u32 st_w[64][192];

//refs through the dut : setup slot = ref number % 64 (the dut has read slot n - 64 long before ref n) , state slot
//and prim id from it ; every word compared as it leaves
static void run(std::vector<ref>& refs)
{
	Vcrl_isp_raster* v = T->v;
	std::deque<std::pair<u64, std::pair<u32, u32>>> rd;//due clock , slot , quad
	std::deque<u32> q;//refs in flight (indices)
	size_t nx = 0;
	bool hold = false, lost = false;
	u32 ptr = 0, nw = 0, still = 0;//block index , words of the front ref , clocks w/o a word after the last ref
	u64 c0 = T->clk, t_in = 0;//t_in : the clock the front ref was taken w/ nothing in flight , else 0
	char e[512];
	while (nx < refs.size() || !q.empty() || still < 64)
	{
		if (T->clk - c0 > 1000 + refs.size() * 2000ull)
		{
			fail("timeout");
			break;
		}
		if (!hold && nx < refs.size() && !R->pct(A.stall))
		{
			ref* f = &refs[nx];
			u32 s = n_refs % 64;
			memset(st_w[s], 0, sizeof(st_w[s]));
			memcpy(st_w[s], &f->p, sizeof(gx_prim));
			hold = true;
		}
		u32 s = n_refs % 64;
		v->pf_v = hold;
		v->pf_prim = s;
		v->pf_slot = s & 3;
		v->pf_tile = hold ? refs[nx].tile : 0;
		v->pf_eot = hold && refs[nx].eot;
		v->pf_flush = hold && refs[nx].fl;
		v->rb_rdy = !R->pct(A.stall);
		//the port's data PR_LAT clocks after the read , garbage between
		if (!rd.empty() && rd.front().first == T->clk)
		{
			for (u32 i = 0; i < 4; i++)
				v->pr_d[i] = st_w[rd.front().second.first][rd.front().second.second * 4 + i];
			rd.pop_front();
		}
		else
			for (u32 i = 0; i < 4; i++)
				v->pr_d[i] = (u32)R->next();
		v->eval();
		bool in = v->pf_v && v->pf_rdy, out = v->rb_v && v->rb_rdy;
		if (v->pr_re)
			rd.push_back({ T->clk + PR_LAT, { v->pr_slot, v->pr_q } });
		u32 o_m = v->rb_m, o_r = v->rb_r, o_bx = v->rb_bx, o_tile = v->rb_tile, o_prim = v->rb_prim, o_slot = v->rb_slot;
		bool o_first = v->rb_first, o_last = v->rb_last, o_eot = v->rb_eot, o_fl = v->rb_flush;
		u32 o_z[8];
		for (u32 i = 0; i < 8; i++)
			o_z[i] = (u32)((v->rb_z[i * 24 / 32] >> (i * 24 % 32)) | (i * 24 % 32 > 8 ? (u64)v->rb_z[i * 24 / 32 + 1] << (32 - i * 24 % 32) : 0)) & 0xFFFFFF;
		T->tick();
		if (in)
		{
			if (q.empty() && !lost && !refs[nx].eot && !refs[nx].fl)
				t_in = T->clk;
			q.push_back((u32)nx);
			refs[nx].s = n_refs % 64;
			nx++;
			n_refs++;
			hold = false;
		}
		bool done = nx == refs.size() && q.empty();
		still = done && !v->rb_v ? still + 1 : 0;
		if (!out || lost)
			continue;
		n_words++;
		if (q.empty())
		{
			fail("a word w/o a ref");
			lost = true;
			continue;
		}
		ref* f = &refs[q.front()];
		const char* bad = 0;
		if (t_in)
		{
			u32 l = (u32)(T->clk - t_in);
			lat_min = l < lat_min ? l : lat_min;
			t_in = 0;
		}
		bool ctl = f->eot || f->fl;
		if (o_eot != f->eot || o_fl != f->fl || o_tile != f->tile || (!ctl && (o_prim != f->s || o_slot != (f->s & 3))))
			bad = "ref fields";
		else if (ctl || f->empty)
		{
			if (o_m || o_first != !ctl || o_last != !ctl)
				bad = f->eot ? "eot word" : f->fl ? "flush word"
				                                  : "empty prim word";
		}
		else
		{
			//covered blocks may not be skipped
			while (ptr < f->b.size() && (f->b[ptr].r != o_r || f->b[ptr].bx != o_bx) && !f->b[ptr].m)
				ptr++;
			if (ptr == f->b.size() || f->b[ptr].r != o_r || f->b[ptr].bx != o_bx)
				bad = "block order";
			else
			{
				const blk* b = &f->b[ptr];
				if (b->m != o_m)
					bad = "m";
				for (u32 i = 0; i < 8 && !bad; i++)
					if (b->z[i] != o_z[i])
						bad = "z";
				if (!bad && o_first != (nw == 0))
					bad = "first";
				if (!bad)
				{
					n_blk++;
					ptr++;
					if (o_last)
						for (u32 k = ptr; k < f->b.size(); k++)
							if (f->b[k].m)
								bad = "last before a covered block";
				}
			}
		}
		if (bad)
		{
			const gx_prim* p = &f->p;
			snprintf(e, sizeof(e),
			         "ref %u (tile %u,%u%s) : %s : word r %u bx %u m %02X z0 %06X first %u last %u eot %u flush %u ; bbox %d %d %d %d e %d %d %d d %d %d %d , %d %d %d bias %u",
			         q.front(), f->tile & 31, f->tile >> 5, f->eot ? " eot" : f->fl ? " flush"
			                                                                        : "",
			         bad, o_r, o_bx, o_m, o_z[0], o_first, o_last, o_eot, o_fl,
			         p->x0, p->y0, p->x1, p->y1, p->e[0], p->e[1], p->e[2], p->dx[0], p->dx[1], p->dx[2], p->dy[0], p->dy[1], p->dy[2], p->bias);
			fail(e);
			if (A.verbose && ptr < f->b.size())
			{
				const blk* b = &f->b[ptr];
				printf("   expected r %u bx %u m %02X z", b->r, b->bx, b->m);
				for (u32 i = 0; i < 8; i++)
					printf(" %06X/%06X", b->z[i], o_z[i]);
				printf("\n");
			}
		}
		nw++;
		if (bad)
		{
			//the rest of this run unchecked : the refs taken , then the dut idle
			lost = true;
			q.clear();
			t_in = 0;
		}
		else if (ctl || f->empty || o_last)
		{
			q.pop_front();
			ptr = 0;
			nw = 0;
		}
	}
	n_clk += T->clk - c0;
}

//a prim of the setup fuzz moved (even pixel counts , so the z plane's quads stay) to put one of its pixels in tile t
static bool fuzz_prim(gx_prim* p, u32 t)
{
	gx_tri tri;
	gx_rs rs;
	mdl_fz_tri(&tri, &rs);
	if (!mdl_su_prim(&rs, &tri, p))
		return false;
	if (!R->pct(10))
	{
		s32 X0 = (s32)(t & 31) * 32, Y0 = (s32)(t >> 5) * 32;
		s32 px = p->x0 + (s32)R->u32n((u32)(p->x1 - p->x0 + 1)), py = p->y0 + (s32)R->u32n((u32)(p->y1 - p->y0 + 1));
		//a tile corner , an edge or inside
		s32 tx = R->pct(30) ? (R->pct(50) ? 0 : 31) : (s32)R->u32n(32), ty = R->pct(30) ? (R->pct(50) ? 0 : 31) : (s32)R->u32n(32);
		s32 dx = (X0 + tx - px) & ~1, dy = (Y0 + ty - py) & ~1;
		p->x0 += dx;
		p->x1 += dx;
		p->y0 += dy;
		p->y1 += dy;
	}
	return true;
}

//a raw record : the widths' corners (edges 26 bits after / 12 and the s32 ends , steps of either sign up to 17 bits
/// 12 or not a multiple of 12 , every bias , 46 bit z planes)
static void raw_prim(gx_prim* p, u32 t)
{
	memset(p, 0, sizeof(*p));
	s32 X0 = (s32)(t & 31) * 32, Y0 = (s32)(t >> 5) * 32;
	s32 w = 1 + (s32)R->u32n(R->pct(50) ? 8 : 700), h = 1 + (s32)R->u32n(R->pct(50) ? 8 : 540);
	p->x0 = X0 - (s32)R->u32n((u32)w) + (s32)R->u32n(32);
	p->y0 = Y0 - (s32)R->u32n((u32)h) + (s32)R->u32n(32);
	if (small)
	{
		w = (s32)small * 4;
		h = 2;
		p->x0 = X0 + 4 * (s32)R->u32n(9 - small);
		p->y0 = Y0 + 2 * (s32)R->u32n(16);
	}
	p->x1 = p->x0 + w - 1;
	p->y1 = p->y0 + h - 1;
	//the edges close (dx[0] / 12 + dx[1] / 12 + dx[2] / 12 = 0 , dy too) as every setup prim's : the third edge's start
	//is the other two's . the steps / 12 within +-65535 , the third's within 18 bits (the dut's ports ; setup gives 16)
	for (u32 k = 0; k < 3; k++)
	{
		s32* d[2] = { &p->dx[k], &p->dy[k] };
		for (u32 j = 0; j < 2; j++)
		{
			s32 a = R->pct(10) ? (R->pct(50) ? 65535 : -65535) : (s32)(R->next() >> 32) >> (15 + R->u32n(17));
			a = a < -65535 ? -65535 : a;
			if (k == 2)
				a = -(j ? p->dy[0] / 12 + p->dy[1] / 12 : p->dx[0] / 12 + p->dx[1] / 12);
			s32 o = R->pct(20) ? (s32)R->u32n(12) : 0;
			*d[j] = a * 12 + (a < 0 ? -o : o);
		}
		//e : small (bias cases on the edge) , wide (26 bits after the divide , up to 31) or the s32 ends
		u32 r = R->u32n(5);
		if (r == 0)
			p->e[k] = (s32)R->u32n(25) - 12;
		else if (r == 1)
			p->e[k] = (s32)(R->next() >> 32);
		else if (r == 2)
			p->e[k] = (s32)(R->u32n(2) ? 0x80000000u + R->u32n(14) : 0x7FFFFFFFu - R->u32n(14));
		else
			p->e[k] = (s32)(R->next() >> 33) >> R->u32n(8);
	}
	p->bias = R->u32n(8);
	u64 k = R->next(), sx = R->next(), sy = R->next();
	u32 zs = R->u32n(3);
	if (zs)
	{
		sx = (u64)((s64)sx >> (18 + R->u32n(30)));
		sy = (u64)((s64)sy >> (18 + R->u32n(30)));
	}
	k = (u64)((s64)(k << 18) >> 18);
	sx = (u64)((s64)(sx << 18) >> 18);
	sy = (u64)((s64)(sy << 18) >> 18);
	p->z.k[0] = (u32)k, p->z.k[1] = (u32)(k >> 32);
	p->z.sx[0] = (u32)sx, p->z.sx[1] = (u32)(sx >> 32);
	p->z.sy[0] = (u32)sy, p->z.sy[1] = (u32)(sy >> 32);
}

static u32 rtile()
{
	return R->u32n(20) | R->u32n(17) << 5;
}

static void fuzz()
{
	u32 done = 0;
	while (done < A.iters)
	{
		std::vector<ref> refs;
		for (u32 l = 0; l < 8; l++)
		{
			u32 t = rtile(), n = 1 + R->u32n(R->pct(20) ? 40 : 10);
			for (u32 i = 0; i < n; i++)
			{
				ref f = {};
				f.tile = t;
				if (R->pct(5))
				{
					//a flush before this prim
					f.fl = true;
					refs.push_back(f);
					n_flush++;
					f.fl = false;
				}
				if (small || R->pct(15))
					raw_prim(&f.p, t);
				else
					while (!fuzz_prim(&f.p, t))
						;
				expect(&f);
				n_empty += f.empty;
				refs.push_back(f);
			}
			ref f = {};
			f.tile = t;
			f.eot = true;
			refs.push_back(f);
			n_tiles++;
			done += n;
		}
		run(refs);
	}
	if (lat_want && lat_min != lat_want)
	{
		char e[64];
		snprintf(e, sizeof(e), "first block latency %u , not %u", lat_min, lat_want);
		fail(e);
	}
	printf("isp_raster: %u refs (%u empty , %u flushes) , %u tiles , seed %u , stall %u : %u blocks walked , %u covered (%u px) in %u words , %llu clocks , first block latency %u : %u failures\n",
	       n_refs - n_tiles - n_flush, n_empty, n_flush, n_tiles, A.seed, A.stall, n_walk, n_blk, n_px, n_words, (unsigned long long)n_clk, lat_min,
	       n_fail);
}

//golden : every tile the model runs , its prims in list order
static void hk_tile_end(mdl* m)
{
	std::vector<ref> refs;
	u32 t = (m->tile % MDL_TX) | (m->tile / MDL_TX) << 5;
	for (const mdl_prim& pr : m->prims)
	{
		ref f = {};
		f.p = pr.p;
		f.tile = t;
		expect(&f);
		n_empty += f.empty;
		refs.push_back(f);
	}
	ref f = {};
	f.tile = t;
	f.eot = true;
	refs.push_back(f);
	n_tiles++;
	run(refs);
}

//the model calls every hook but span
static void hk_tile_begin(mdl*)
{
}
static void hk_isp_z(mdl*, u32, u32, u32, bool, bool)
{
}
static void hk_pe_px(mdl*, const mdl_state*, u32, u32, const u8*, u32, u32, bool)
{
}

static int gold(const char* path)
{
	gold_file g;
	if (!gold_open(&g, path))
	{
		gold_open_err(&g, "isp_raster", path);
		return 2;
	}
	mdl_cfg cfg;
	mdl_cfg_default(&cfg);
	mdl* m = new mdl;
	if (!mdl_init(m, &cfg, g.hdr[2]))
	{
		printf("isp_raster: init failed\n");
		return 2;
	}
	static mdl_hooks hk = { hk_tile_begin, hk_isp_z, hk_pe_px, hk_tile_end, 0 };
	m->hk = &hk;
	gold_rec r;
	while (gold_next(&g, &r) && !m->err)
	{
		switch (r.type)
		{
		case GV_INIT:
			if (r.n == GV_TILES * 2048 + MDL_TMEM / 4 + GV_RING_BYTES / 4)
				mdl_init_efb(m, r.w, gold_init_tmem(&r), gold_init_ring(&r));
			break;
		case GV_MEM:
			if (!(r.w[0] & 31) && !(r.w[1] & 31) && mdl_ram_ok(m, r.w[0], r.w[1]) && r.n >= 2 + r.w[1] / 4)
				memcpy(&m->ram[r.w[0]], r.b + 8, r.w[1]);
			break;
		case GV_DDR:
			if (r.n >= 2 + r.w[1] / 4)
				gold_ddr_write(&m->ddr, r.w[0], r.b + 8, r.w[1]);
			break;
		case GV_CMD:
			mdl_cmd(m, r.w, r.n, r.recs);
			break;
		default:
			break;
		}
	}
	if (m->err)
		fail(m->errs);
	gold_close(&g);
	printf("isp_raster gold %s: %u refs (%u empty) , %u tiles : %u blocks walked , %u covered (%u px) in %u words , %llu clocks : %u failures\n",
	       path, n_refs - n_tiles, n_empty, n_tiles, n_walk, n_blk, n_px, n_words, (unsigned long long)n_clk, n_fail);
	mdl_term(m);
	delete m;
	return n_fail != 0;
}

int main(int argc, char** argv)
{
	const char* path = 0;
	std::vector<char*> av;
	av.push_back(argv[0]);
	for (int i = 1; i < argc; i++)
		if (!strcmp(argv[i], "--gold") && i + 1 < argc)
			path = argv[++i];
		else if (!strcmp(argv[i], "--blocks") && i + 1 < argc)
			small = (u32)atoi(argv[++i]);
		else if (!strcmp(argv[i], "--lat") && i + 1 < argc)
			lat_want = (u32)atoi(argv[++i]);
		else
			av.push_back(argv[i]);
	if (!tb_parse(&A, (int)av.size(), av.data()))
		return 2;
	tb<Vcrl_isp_raster> t;
	tb_rng r(A.seed);
	T = &t;
	R = &r;
	mdl_fz_seed(0x9E3779B97F4A7C15ull ^ A.seed);
	if (path)
		return gold(path);
	fuzz();
	return n_fail != 0;
}
