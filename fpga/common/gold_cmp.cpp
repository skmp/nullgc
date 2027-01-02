//gold_cmp a.ngv b.ngv : the command streams of two golden vector files (GOLDEN.md) the same : their CMD and DDR records in
//file order , word for word . the rest (INIT , MEM , SEGINFO , the checks , END) is what the writer adds : the clipper
//backend's tape (--clipper-io tape:) vs the recorder's (--gx-golden) of the same run (docs/de10/BACKEND.md)
//gold_cmp -near a.ngv b.ngv : b's prims come from the xf's neon code (xf/xf_dir.h , xf/xc.h) , a's from the scalar one : the
//arenas aren't laid out alike and the float maths rounds another way . the commands word for word but for SEGMENT's sizes ;
//of a segment the tiles and in each the same prims in order w/ the same state : compact ones' boxes , x and y exact , records'
//boxes and edges (b's lists may leave out a prim w/o a covered pixel) ; z , colors , texcoords near . records of 8 triangles
//-tris : as -near , and nothing off , none left out (compact prims against records of the same kernels)
//(COMMANDS.md 5.4.2) triangle by triangle , w/ the box the core makes : either file may have them , against the other's compact prims too
//gold_cmp -mix a.ngv b.ngv out.ngv : a w/ b's commands and arenas : a's checks see what b's prims draw (gx_model , core_sim)
//  exit 0 the same , 1 they differ (the first difference printed) , 2 a file can't be read
#include "gold_read.h"
#include <string.h>
#include <math.h>
#include <map>
#include <vector>

static const char* P = "gold_cmp";

//the next CMD or DDR record , false at the end
static bool next(gold_file* g, gold_rec* r, uint32_t* n)
{
	while (gold_next(g, r))
		if (r->type == GV_CMD || r->type == GV_DDR)
		{
			(*n)++;
			return true;
		}
	return false;
}

//---- near
struct side
{
	gold_file g;
	gold_ddr d;
	gold_seg s;
};
static struct
{
	uint32_t segs, refs, prims, left, recs;//recs : of b's strip and list records
	double z, clr, st, w;
} nr;

static double fl(uint32_t w)
{
	float f;
	memcpy(&f, &w, 4);
	return f;
}
static bool state_same(const side* a, const side* b, uint32_t sa, uint32_t sb)
{
	static gold_state x, y;
	const char *ea = gold_state_get(&a->d, &a->s, sa, &x), *eb = gold_state_get(&b->d, &b->s, sb, &y);
	if (ea || eb)
	{
		printf("%s: %s\n", P, ea ? ea : eb);
		return false;
	}
	//where a map that isn't preloaded has its cache in tmem : the core has no such cache (COMMANDS.md 10.1)
	for (uint32_t n = 0; n < 8; n++)
	{
		const uint32_t i1 = 0x8C + (n & 3) + (n >> 2) * 0x20, i2 = i1 + 4;
		if (x.snap.bp[i1] >> 21 & 1 || y.snap.bp[i1] >> 21 & 1)
			continue;
		x.snap.bp[i1] &= ~0x7FFFu, y.snap.bp[i1] &= ~0x7FFFu;
		x.snap.bp[i2] &= ~0x7FFFu, y.snap.bp[i2] &= ~0x7FFFu;
	}
	return x.isp == y.isp && x.wmask == y.wmask && !memcmp(x.snap.bp, y.snap.bp, sizeof(x.snap.bp)) && !memcmp(x.snap.tevreg, y.snap.tevreg, sizeof(x.snap.tevreg));
}

static double st_val(uint32_t w)
{
	uint32_t g = w >> 28 & 7;
	return (double)((int32_t)(w << 5) >> 5) * (double)(1u << (g > 1 ? g : 1)) / 65536;
}
static double top(double* w, double v)
{
	*w = v > *w ? v : *w;
	return v;
}
static const char* compact_near(const side* a, const side* b, uint32_t ra, uint32_t rb, uint32_t* sa, uint32_t* sb)
{
	static gold_cprim x, y;
	//(w/ recs a reference is of one triangle here : gold_tile_tris)
	if (gold_tri(&a->d, &a->s, ra, a->s.recs ? (uint32_t)__builtin_ctz(ra | 256) : 0, &x) || gold_tri(&b->d, &b->s, rb, b->s.recs ? (uint32_t)__builtin_ctz(rb | 256) : 0, &y))
		return "a bad prim";
	nr.recs += y.own;
	*sa = x.p.st;
	*sb = y.p.st;
	if (x.p.x0 != y.p.x0 || x.p.y0 != y.p.y0 || x.p.x1 != y.p.x1 || x.p.y1 != y.p.y1)
		return "the box";
	if (x.d.ncol != y.d.ncol || x.d.ntex != y.d.ntex || x.d.ofs_x != y.d.ofs_x || x.d.ofs_y != y.d.ofs_y)
		return "the counts or the offset";
	const uint32_t tw = x.d.ncol == 2 ? 6 : 4, nt = x.d.ntex;
	for (uint32_t k = 0; k < 3; k++)
	{
		const uint32_t *v = x.v[k], *u = y.v[k];
		if (v[0] != u[0])
			return "x y";
		if (top(&nr.z, fabs((double)v[1] - (double)u[1]) / 2) > 64)
			return "z";
		for (uint32_t c = 0; c < x.d.ncol * 4; c++)
			if (top(&nr.clr, fabs((double)(v[c < 4 ? 2 : 4] >> (c & 3) * 8 & 255) - (double)(u[c < 4 ? 2 : 4] >> (c & 3) * 8 & 255))) > 2)
				return "a color";
		if (top(&nr.w, fabs(fl(v[3]) - fl(u[3])) / (fabs(fl(v[3])) + 1e-30)) > 1e-6)
			return "1/w";
		for (uint32_t i = 0; i < nt; i++)
		{
			double q = x.d.flags & SUC_QO ? fl(v[tw + nt * 2 + i]) : fl(v[3]), r = y.d.flags & SUC_QO ? fl(u[tw + nt * 2 + i]) : fl(u[3]);
			//(a texcoord the xf doesn't make is 0 0 w/ a q of 0 or 1)
			if (!(v[tw + i * 2] | v[tw + i * 2 + 1] | u[tw + i * 2] | u[tw + i * 2 + 1]))
				continue;
			if (top(&nr.w, fabs(q - r) / (fabs(q) + 1e-30)) > 1e-5)
				return "a texcoord's q";
			for (uint32_t j = 0; j < 2; j++)
			{
				double e = st_val(v[tw + i * 2 + j]), f = st_val(u[tw + i * 2 + j]);
				if (top(&nr.st, fabs(e - f) / (fabs(e) + 8)) > 1e-4)
					return "a texcoord";
			}
		}
	}
	return 0;
}

//the first covered pixel , false : there is none
static bool cover(const gx_prim* p, int32_t* px, int32_t* py)
{
	for (int32_t y = p->y0; y <= p->y1; y++)
		for (int32_t x = p->x0; x <= p->x1; x++)
		{
			int32_t e[3];
			for (uint32_t k = 0; k < 3; k++)
				e[k] = (int32_t)((uint32_t)p->e[k] + (uint32_t)p->dx[k] * (uint32_t)(x - p->x0) + (uint32_t)p->dy[k] * (uint32_t)(y - p->y0));
			if (gx_px_in(p, e))
			{
				*px = x;
				*py = y;
				return true;
			}
		}
	return false;
}
static bool edges_same(const gx_prim* p, const gx_prim* q)
{
	//(the box is all of the first 4 words)
	return !memcmp(p, q, 16) && !memcmp(p->e, q->e, sizeof(p->e)) && !memcmp(p->dx, q->dx, sizeof(p->dx)) && !memcmp(p->dy, q->dy, sizeof(p->dy)) && p->bias == q->bias;
}
//a plane's value at the quad of pixel x y
static double pl(const gx_pl* a, const gx_prim* p, int32_t x, int32_t y)
{
	return ((double)gx_s64(a->k) + 24.0 * (double)((x >> 1) - (p->x0 >> 1)) * (double)gx_s64(a->sx) + 24.0 * (double)((y >> 1) - (p->y0 >> 1)) * (double)gx_s64(a->sy)) / 32768;
}
static double plc(const gx_plc* a, const gx_prim* p, int32_t x, int32_t y)
{
	return ((double)a->k + 24.0 * ((x >> 1) - (p->x0 >> 1)) * a->sx + 24.0 * ((y >> 1) - (p->y0 >> 1)) * a->sy) / 32768;
}
static const char* record_near(const gx_prim* p, const gx_prim* q)
{
	//(GX_PF_TC0 : the scalar way sees that a texcoord is 0 at all 3 vertices , the xf only what its registers say)
	if ((p->flags ^ q->flags) & 0xFF)
		return "the counts";
	int32_t x, y;
	if (!cover(p, &x, &y))
		return 0;
	//(a sliver : what the vertices' z are off by , over its little area)
	const double zs = (fabs((double)gx_s64(p->z.sx)) + fabs((double)gx_s64(p->z.sy))) * 24 / 32768;
	if (top(&nr.z, fabs(pl(&p->z, p, x, y) - pl(&q->z, q, x, y))) > 64 + zs * 1e-3)
		return "z";
	const uint32_t nc = p->flags >> GX_PF_NCOL_SH & 3, nt = p->flags & GX_PF_NTEX;
	for (uint32_t c = 0; c < nc * 4; c++)
		if (top(&nr.clr, fabs(plc(&p->c[c >> 2][c & 3], p, x, y) - plc(&q->c[c >> 2][c & 3], q, x, y))) > 3)
			return "a color";
	for (uint32_t i = 0; i < nt; i++)
	{
		const uint32_t z0 = p->flags >> i & GX_PF_TC0, z1 = q->flags >> i & GX_PF_TC0;
		if (z0 | z1)
		{
			const gx_prim* o = z0 ? q : p;
			if (!(z0 && z1) && (fabs(pl(&o->t[i][0], o, x, y)) >= 1 || fabs(pl(&o->t[i][1], o, x, y)) >= 1))
				return "a texcoord of 0";
			continue;
		}
		double a = pl(&p->t[i][2], p, x, y), b = pl(&q->t[i][2], q, x, y);
		if (fabs(a) < 65536 || fabs(b) < 65536)
			continue;
		for (uint32_t j = 0; j < 2; j++)
		{
			//(K is a scale of the plane)
			double s = pl(&p->t[i][j], p, x, y) / a * pow(2, -(double)(p->tk[j] >> i * 4 & 15)), t = pl(&q->t[i][j], q, x, y) / b * pow(2, -(double)(q->tk[j] >> i * 4 & 15));
			if (top(&nr.st, fabs(s - t) / (fabs(s) + 1.0 / 128)) > 1e-2)
				return "a texcoord";
		}
	}
	return 0;
}

static bool seg_near(side* a, side* b)
{
	const char* bad = 0;
	uint32_t i = 0, k = 0, t = 0;
	std::map<uint32_t, uint32_t> done, st;
	if (a->s.compact != b->s.compact || a->s.ntiles != b->s.ntiles)
		bad = "the tiles";
	for (i = 0; i < a->s.ntiles && !bad; i++)
	{
		gold_tile x = gold_seg_tile(&a->d, &a->s, i), y = gold_seg_tile(&b->d, &b->s, i);
		std::vector<uint32_t> ra, rb;
		t = x.t;
		if (x.t != y.t || !gold_tile_tris(&a->d, &a->s, &x, &ra) || !gold_tile_tris(&b->d, &b->s, &y, &rb))
		{
			bad = "a tile's list";
			break;
		}
		size_t o = 0;
		for (k = 0; k < ra.size() && !bad; k++)
		{
			static gx_prim p, q;
			auto h = done.find(ra[k]);
			if (h != done.end() && (h->second == ~0u || (o < rb.size() && h->second == rb[o])))
			{
				o += h->second != ~0u;
				continue;
			}
			uint32_t sa = 0, sb = 0;
			nr.refs++;
			if (a->s.compact)
			{
				if (h != done.end() || o >= rb.size())
					bad = "a tile's list";
				else
					bad = compact_near(a, b, ra[k], rb[o], &sa, &sb);
			}
			else
			{
				if (!gold_prim(&a->d, &a->s, ra[k], &p) || (o < rb.size() && !gold_prim(&b->d, &b->s, rb[o], &q)))
					bad = "a bad record";
				else if (o >= rb.size() || !edges_same(&p, &q))
				{
					int32_t px, py;
					bad = cover(&p, &px, &py) ? "a record isn't there" : 0;
					done[ra[k]] = ~0u;
					nr.left++;
					continue;
				}
				else
				{
					bad = record_near(&p, &q);
					sa = p.st;
					sb = q.st;
				}
			}
			if (bad)
				break;
			auto e = st.find(sa);
			if (e == st.end() || e->second != sb)
			{
				if (!state_same(a, b, sa, sb))
					bad = "the state";
				st[sa] = sb;
			}
			done[ra[k]] = rb[o++];
			nr.prims++;
		}
		if (!bad && o != rb.size())
			bad = "a tile's list";
	}
	nr.segs++;
	if (bad)
		printf("%s: segment %u differs : tile %u , prim %u of its list : %s\n", P, nr.segs, t, k, bad);
	return !bad;
}

//the next command , the DDR before it into the image
static bool next_cmd(side* a, gold_rec* r)
{
	while (gold_next(&a->g, r))
	{
		if (r->type == GV_CMD)
			return true;
		if (r->type == GV_DDR)
			gold_ddr_write(&a->d, r->w[0], r->b + 8, r->w[1]);
	}
	return false;
}

//all : nothing may be off or left out
static int near_main(char** f, bool all)
{
	static side s[2];
	for (uint32_t i = 0; i < 2; i++)
		if (!gold_open(&s[i].g, f[i]))
		{
			gold_open_err(&s[i].g, P, f[i]);
			return 2;
		}
	uint32_t n = 0;
	int rc = 0;
	for (; !rc; n++)
	{
		gold_rec r[2];
		bool ha = next_cmd(&s[0], &r[0]), hb = next_cmd(&s[1], &r[1]);
		if (ha != hb)
		{
			printf("%s: %s ends first (after %u CMD records)\n", P, f[ha], n);
			rc = 1;
		}
		if (!ha || !hb)
			break;
		bool sg = r[0].w[0] >> 24 == GV_OP_SEGMENT;
		uint32_t k = 0;
		//(2 , 4 : a segment's prim and state bytes)
		while (k < r[0].n && k < r[1].n && (r[0].w[k] == r[1].w[k] || (sg && (k == 2 || k == 4))))
			k++;
		if (k < r[0].n || k < r[1].n)
		{
			printf("%s: CMD record %u differs : word %u : %08X vs %08X\n", P, n, k, k < r[0].n ? r[0].w[k] : 0, k < r[1].n ? r[1].w[k] : 0);
			rc = 1;
		}
		else if (sg)
		{
			if (!gold_seg_parse(r[0].w, r[0].n, &s[0].s, r[0].recs) || !gold_seg_parse(r[1].w, r[1].n, &s[1].s, r[1].recs) || !seg_near(&s[0], &s[1]))
				rc = 1;
		}
	}
	if (s[0].g.err || s[1].g.err)
	{
		printf("%s: a file ends inside a record\n", P);
		rc = 1;
	}
	if (!rc)
		printf("%s: near : %u CMD records , %u segments , %u prims (%u w/o a pixel left out , %u of strip or list records) , the most off : z %g color %g texcoord %g q %g\n", P, n, nr.segs, nr.prims, nr.left, nr.recs, nr.z, nr.clr, nr.st, nr.w);
	if (!rc && all && (nr.left || nr.z != 0 || nr.clr != 0 || nr.st != 0 || nr.w != 0))
	{
		printf("%s: not the same triangles\n", P);
		rc = 1;
	}
	return rc;
}

//---- mix
static void rec_put(FILE* f, const gold_rec* r)
{
	uint8_t h[8];
	const uint32_t w[2] = { r->type << 24 | r->flags, r->n };
	for (uint32_t i = 0; i < 8; i++)
		h[i] = (uint8_t)(w[i >> 2] >> (i & 3) * 8);
	fwrite(h, 1, 8, f);
	fwrite(r->b, 4, r->n, f);
}
static int mix_main(char** p)
{
	gold_file g[2];
	for (uint32_t i = 0; i < 2; i++)
		if (!gold_open(&g[i], p[i]))
		{
			gold_open_err(&g[i], P, p[i]);
			return 2;
		}
	FILE* f = fopen(p[2], "wb");
	if (!f)
	{
		printf("%s: can't write %s\n", P, p[2]);
		return 2;
	}
	for (uint32_t i = 0; i < 32; i++)
		fputc((int)(g[0].hdr[i >> 2] >> (i & 3) * 8 & 0xFF), f);
	gold_rec r, q;
	uint32_t n = 0;
	int rc = 0;
	std::vector<uint32_t> ow;
	//a's record w/ word i changed
	auto put_w = [&](uint32_t i, uint32_t v) {
		ow.assign(r.w, r.w + r.n);
		ow[i] = v;
		for (uint32_t k = 0; k < r.n * 4; k++)
			g[0].raw[k] = (uint8_t)(ow[k >> 2] >> (k & 3) * 8);
		rec_put(f, &r);
	};
	while (!rc && gold_next(&g[0], &r))
	{
		if (r.type == GV_DDR)
			continue;
		//b's segments may be of the other kind (GV_SI_RECS) : what it says , the rest is a's
		if (r.type == GV_SEGINFO && r.n >= 2)
		{
			while (gold_next(&g[1], &q) && q.type != GV_SEGINFO && q.type != GV_CMD)
				if (q.type == GV_DDR)
					rec_put(f, &q);
			if (q.type != GV_SEGINFO || q.n < 2)
			{
				rc = 1;
				break;
			}
			put_w(1, (r.w[1] & ~GV_SI_RECS) | (q.w[1] & GV_SI_RECS));
			continue;
		}
		//the lists' references are b's too
		if (r.type == GV_END && r.n >= GV_END_N)
		{
			while (gold_next(&g[1], &q) && q.type != GV_END)
			{
			}
			put_w(GV_END_REFS, q.type == GV_END && q.n >= GV_END_N ? q.w[GV_END_REFS] : r.w[GV_END_REFS]);
			continue;
		}
		if (r.type != GV_CMD)
		{
			rec_put(f, &r);
			continue;
		}
		do
		{
			if (!gold_next(&g[1], &q))
			{
				rc = 1;
				break;
			}
			if (q.type == GV_CMD || q.type == GV_DDR)
				rec_put(f, &q);
		}
		while (q.type != GV_CMD);
		rc = rc || q.w[0] != r.w[0];
		n++;
	}
	if (rc)
		printf("%s: CMD record %u isn't the same command\n", P, n);
	gold_close(&g[0]);
	gold_close(&g[1]);
	return fclose(f) ? 2 : rc;
}

int main(int argc, char** argv)
{
	if (argc == 4 && (!strcmp(argv[1], "-near") || !strcmp(argv[1], "-tris")))
		return near_main(argv + 2, argv[1][1] == 't');
	if (argc == 5 && !strcmp(argv[1], "-mix"))
		return mix_main(argv + 2);
	if (argc != 3)
	{
		fprintf(stderr, "usage: %s [-near|-tris] a.ngv b.ngv | -mix a.ngv b.ngv out.ngv\n", P);
		return 2;
	}
	gold_file a, b;
	if (!gold_open(&a, argv[1]))
	{
		gold_open_err(&a, P, argv[1]);
		return 2;
	}
	if (!gold_open(&b, argv[2]))
	{
		gold_open_err(&b, P, argv[2]);
		return 2;
	}
	uint32_t na = 0, nb = 0, ncmd = 0, nddr = 0;
	int rc = 0;
	for (;;)
	{
		gold_rec ra, rb;
		bool ha = next(&a, &ra, &na), hb = next(&b, &rb, &nb);
		if (!ha || !hb)
		{
			if (ha != hb)
			{
				printf("%s: %s ends first (after %u CMD / DDR records)\n", P, ha ? argv[2] : argv[1], ha ? nb : na);
				rc = 1;
			}
			break;
		}
		if (ra.recs != rb.recs)
		{
			printf("%s: CMD / DDR record %u differs : a SEGMENT w/ references of 8 triangles in %s only\n", P, na, ra.recs ? argv[1] : argv[2]);
			rc = 1;
			break;
		}
		if (ra.type != rb.type || ra.n != rb.n || memcmp(ra.w, rb.w, ra.n * 4))
		{
			uint32_t k = 0;
			while (k < ra.n && k < rb.n && ra.w[k] == rb.w[k])
				k++;
			printf("%s: CMD / DDR record %u differs : %s %u words vs %s %u words , word %u : %08X vs %08X\n", P, na,
			       gold_name(ra.type), ra.n, gold_name(rb.type), rb.n, k, k < ra.n ? ra.w[k] : 0, k < rb.n ? rb.w[k] : 0);
			rc = 1;
			break;
		}
		ncmd += ra.type == GV_CMD;
		nddr += ra.type == GV_DDR;
	}
	if (a.err || b.err)
	{
		printf("%s: %s ends inside a record\n", P, a.err ? argv[1] : argv[2]);
		rc = 1;
	}
	gold_close(&a);
	gold_close(&b);
	if (!rc)
		printf("%s: %u CMD , %u DDR records , the same\n", P, ncmd, nddr);
	return rc;
}
