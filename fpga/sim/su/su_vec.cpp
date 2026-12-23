//the recorded triangles (su_vec.h) and what they take in ddr3 : prim records now , compact prims and shared vertices w/ the
//unit (docs/fpga/SETUP.md 7)
#include "su_vec.h"

FILE* suv_open(const char* path)
{
	FILE* f = fopen(path, "rb");
	u32 m = 0;
	if (f && (fread(&m, 4, 1, f) != 1 || m != SUV_MAGIC))
	{
		fclose(f);
		f = 0;
	}
	return f;
}

bool suv_next(FILE* f, suv_ev* e, bool* bad)
{
	u32 n;
	if (fread(&e->type, 4, 1, f) != 1)
		return false;
	*bad = true;
	if (e->type == SUV_COPY)
	{
		if (fread(&n, 4, 1, f) != 1)
			return false;
		e->xfb = n != 0;
		*bad = false;
		return true;
	}
	if (e->type != SUV_DRAW || fread(&e->rs, sizeof(e->rs), 1, f) != 1 || fread(&n, 4, 1, f) != 1 || n > 1 << 24)
		return false;
	e->t.assign(n, gx_tri{});
	for (u32 i = 0; i < n * 3; i++)
	{
		gx_svtx* v = &e->t[i / 3].v[i % 3];
		if (fread((void*)v, 16, 1, f) != 1 || fread(v->clr, 16, e->rs.ncol, f) != e->rs.ncol || fread(v->tex, 12, e->rs.ntex, f) != e->rs.ntex)
			return false;
	}
	*bad = false;
	return true;
}

struct sprim
{
	u32 o, nw;//the record : word offset , words
	u32 v[3], nb;//vertices : 8 byte units , size
};
struct svc
{
	const char* name;
	u32 n;
	bool direct;
	u32 tag[256], wp;
	u64 miss, beats;
};

int suv_stat(const char* path)
{
	FILE* f = suv_open(path);
	if (!f)
	{
		printf("su_stat : %s : not a su_rec file\n", path);
		return 1;
	}
	std::vector<sprim> pr;
	static std::vector<u32> tl[GX_TILES];
	static svc vc[] = { { "4", 4, false, {}, 0, 0, 0 }, { "8", 8, false, {}, 0, 0, 0 }, { "16", 16, false, {}, 0, 0, 0 }, { "32", 32, false, {}, 0, 0, 0 }, { "16 direct", 16, true, {}, 0, 0, 0 }, { "32 direct", 32, true, {}, 0, 0, 0 }, { "64 direct", 64, true, {}, 0, 0, 0 } };
	for (svc& c : vc)
		c.wp = 0, c.miss = c.beats = 0;
	u32 po = 0, vo = 0, frames = 0;
	u64 in = 0, np = 0, nv = 0, nr = 0, rw = 0, vw = 0, rb = 0, nseg = 0, hist[3][9] = {};
	suv_ev e;
	bool bad = false;
	while (suv_next(f, &e, &bad))
	{
		if (e.type == SUV_DRAW)
		{
			suc_draw d;
			suc_draw_get(&e.rs, e.t.data(), (u32)e.t.size(), &d);
			u32 nw = suc_vwords(&d);
			//the last vertices written , by what they hold : what the arm's window of indices gives
			struct
			{
				u32 at, w[SUC_VMAX];
			} win[32];
			memset(win, 0xFF, sizeof(win));
			u32 wn = 0;
			in += e.t.size();
			for (size_t i = 0; i < e.t.size(); i++)
			{
				suc_prim c;
				if (!suc_box(&e.rs, &e.t[i], &c))
					continue;
				sprim s;
				s.o = po;
				s.nw = 21 + 12 * d.ncol + 18 * d.ntex;
				s.nb = nw / 2;
				po += s.nw;
				rw += s.nw;
				hist[d.ncol][d.ntex]++;
				for (u32 k = 0; k < 3; k++)
				{
					u32 w[SUC_VMAX], j = 0;
					suc_vtx(&e.rs, &d, &e.t[i].v[k], w);
					while (j < 32 && (win[j].at == ~0u || memcmp(win[j].w, w, nw * 4)))
						j++;
					if (j == 32)
					{
						j = wn++ & 31;
						memcpy(win[j].w, w, nw * 4);
						win[j].at = vo;
						vo += nw / 2;
						vw += nw;
						nv++;
					}
					s.v[k] = win[j].at;
				}
				np++;
				for (u32 y = c.y0 / 32; y <= c.y1 / 32; y++)
					for (u32 x = c.x0 / 32; x <= c.x1 / 32; x++)
						tl[y * GX_TILES_X + x].push_back((u32)pr.size());
				pr.push_back(s);
			}
			continue;
		}
		frames += e.xfb;
		nseg++;
		//the segment's tiles
		for (u32 t = 0; t < GX_TILES; t++)
		{
			for (u32 i : tl[t])
			{
				const sprim* s = &pr[i];
				nr++;
				//the two header beats , then the record
				rb += 2 + (s->o + s->nw + 3) / 4 - s->o / 4;
				for (svc& c : vc)
					for (u32 v : s->v)
					{
						bool hit = false;
						for (u32 k = c.direct ? v % c.n : 0; k < (c.direct ? v % c.n + 1 : c.n); k++)
							hit = hit || c.tag[k] == v + 1;
						if (hit)
							continue;
						c.tag[c.direct ? v % c.n : c.wp++ % c.n] = v + 1;
						c.miss++;
						c.beats += (v + s->nb + 1) / 2 - v / 2;
					}
			}
			tl[t].clear();
		}
		pr.clear();
		po = vo = 0;
		for (svc& c : vc)
			memset(c.tag, 0, sizeof(c.tag));
	}
	fclose(f);
	if (bad || !frames || !np)
	{
		printf("su_stat : %s : %s\n", path, bad ? "a broken file" : "no frames or no triangles");
		return 1;
	}
	f64 fr = frames, p = (f64)np, r = (f64)nr;
	printf("su_stat: %s : %u frames , %llu copies , a frame : %.0f triangles in , %.0f prims , %.0f vertices (%.2f a prim) , %.0f refs (%.2f a prim)\n", path, frames,
	       (unsigned long long)nseg, (f64)in / fr, p / fr, (f64)nv / fr, (f64)nv / p, r / fr, r / p);
	printf("  prims by colors , texcoords :");
	for (u32 c = 0; c < 3; c++)
		for (u32 t = 0; t < 9; t++)
			if (hist[c][t])
				printf(" %uc%ut %.1f %%", c, t, 100.0 * (f64)hist[c][t] / p);
	printf("\n  written by the arm : records %.1f bytes a prim , %.1f KB a frame ; compact %.1f bytes a prim (16 + %.1f of vertices) , %.1f KB\n", 4.0 * (f64)rw / p,
	       4.0 * (f64)rw / fr / 1024, 16 + 4.0 * (f64)vw / p, 4.0 * (f64)vw / p, (16 * p + 4.0 * (f64)vw) / fr / 1024);
	printf("  read by the cp : records %.1f beats a ref , %.1f KB a frame\n", (f64)rb / r, 16.0 * (f64)rb / fr / 1024);
	for (svc& c : vc)
		printf("  a vertex cache of %-9s : %.2f vertices a ref missed , %.1f beats a ref w/ the prim's , %.1f KB a frame\n", c.name, (f64)c.miss / r, 1 + (f64)c.beats / r,
		       16.0 * (r + (f64)c.beats) / fr / 1024);
	return 0;
}
