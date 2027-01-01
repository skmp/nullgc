//su : crl_su (docs/fpga/SETUP.md) vs gx_prim_setup : compact prims and vertices as the arm would write them (mdl_suc.cpp) in a
//ddr3 model , every word of the record the readers can look at compared when the prim's last quad comes , and none after it .
//random stalls on the jobs , the memory and the output . random triangles (the fuzz's : slivers , huge and scissored ones ,
//every count of colors and texcoords) that share vertices ; --suv file : a program's (su_rec) , once for each tile they touch ,
//in the tile lists' order ; --rate : clocks a prim by kind ; --stat file : what a program's take in ddr3
#include "tb.h"
#include "su_vec.h"
#include "Vcrl_su.h"
#include <deque>

#define NS 64//setup slots
#define VBASE 0x0C00010u
#ifndef STRIPS
#define STRIPS 0
#endif
struct tjob
{
	bool tz;
	//STRIPS : the box is the unit's to make (sc : the scissor) ; the tile , not one of its (bad) , or there is no box at all (none)
	bool nw, bad, none;
	u32 sc[4], tx, ty;
	suc_draw d;
	suc_prim p;
	gx_prim ref;
	u32 id;
};
struct tslot
{
	bool on;
	tjob j;
	u32 w[GX_PRIM_WORDS];
	u64 wr[3];
};

struct su_dut
{
	tb<Vcrl_su> t;
	tb_rng r;
	u32 stall, lat;
	std::vector<u32> mem;//from VBASE , words
	std::deque<tjob> in;
	tslot s[NS];
	std::deque<std::pair<u64, u32>> beats;//when , address
	u32 sn = 0, live = 0, done = 0, fails = 0, vfill = 0;
	u64 words = 0, mbeats = 0, last = 0, first = 0;
	bool jv = false, told = false;
	std::deque<u32> berr;//b_errd of the jobs whose box misses the tile
	u32 nnw = 0, nbad = 0, nnone = 0;

	explicit su_dut(u32 seed, u32 st) : t([](Vcrl_su* v) { v->j_v = v->rv_v = v->o_rdy = v->rq_rdy = v->inval = v->j_new = v->j_xy = 0; v->vbase = VBASE; }), r(seed ^ 0x5E7u), stall(st), lat(20)
	{
		memset((void*)s, 0, sizeof(s));
	}
	void fail(const tjob* j, const char* what, u32 w, u32 a, u32 b)
	{
		if (fails++ < 10)
			printf("su: prim %u (%u colors %u texcoords) : %s , word %u : gx_prim_setup %08X unit %08X\n", j->id, j->d.ncol, j->d.ntex, what, w, a, b);
	}
	//words that a reader never looks at (SETUP.md 2.4)
	static bool none(const gx_prim* p, u32 w)
	{
		u32 nc = p->flags >> GX_PF_NCOL_SH & 3, nt = p->flags & GX_PF_NTEX;
		if (w < GX_PRIM_W_C)
			return false;
		if (w < GX_PRIM_W_TK)
			return (w - GX_PRIM_W_C) / 12 >= nc;
		if (w < GX_PRIM_W_T)
			return !nt;
		u32 t = (w - GX_PRIM_W_T) / 18, i = (w - GX_PRIM_W_T) % 18 / 6;
		return t >= nt || (p->flags & GX_PF_TC0 << t) || (i == 2 && (p->flags & GX_PF_TCA << t));
	}
	//the model on the same words : where the unit and gx_prim_setup differ , is it the design or the rtl ?
	bool model_ok(const tjob* j)
	{
		const u32* v[3];
		for (u32 i = 0; i < 3; i++)
			v[i] = &mem[j->p.v[i] * 2];
		gx_prim o, r = j->ref;
		suc_setup(&j->d, &j->p, v, &o);
		suc_ref(&r);
		if (j->tz)
			o.flags |= 1 | GX_PF_TC0;
		return !memcmp(&o, &r, sizeof(o));
	}
	void out()
	{
		Vcrl_su* v = t.v;
		tslot* o = &s[v->o_slot];
		if (!o->on)
		{
			tjob n;
			memset((void*)&n, 0, sizeof(n));
			fail(&n, "a quad for a slot w/o a prim", v->o_slot * 1000u + v->o_q, 0, 0);
			return;
		}
		for (u32 i = 0; i < 4; i++)
			if (v->o_we >> (i / 2) & 1)
			{
				u32 w = v->o_q * 4u + i;
				o->w[w] = v->o_d[i];
				o->wr[w >> 6] |= 1ull << (w & 63);
			}
		if (!v->o_last)
			return;
		const u32* ref = (const u32*)&o->j.ref;
		for (u32 w = 0; w < GX_PRIM_WORDS && !o->j.none; w++)
		{
			if (none(&o->j.ref, w))
				continue;
			words++;
			if (!(o->wr[w >> 6] >> (w & 63) & 1))
				fail(&o->j, "never written", w, ref[w], 0);
			else if (o->w[w] != ref[w])
				fail(&o->j, "differs", w, ref[w], o->w[w]);
		}
		if (fails && !told)
		{
			told = true;
			printf("su: the c++ model of that prim is %s\n", model_ok(&o->j) ? "right" : "wrong too");
		}
		o->on = false;
		live--;
		done++;
		last = t.clk;
		first = first ? first : t.clk;
	}
	void clock()
	{
		Vcrl_su* v = t.v;
		//a prim
		if (!jv && !in.empty() && !s[sn].on && !r.pct(stall))
		{
			const tjob* j = &in.front();
			suc_prim p = j->p;
			if (j->nw)
				p.x0 = j->sc[0], p.y0 = j->sc[1], p.x1 = j->sc[2], p.y1 = j->sc[3];
			suc_pack(&p, &v->j_p[0]);
			v->j_new = j->nw;
			v->j_xy = (u16)(j->ty << 5 | j->tx);
			v->j_slot = (u8)sn;
			v->j_nc = (u8)j->d.ncol;
			v->j_nt = (u8)j->d.ntex;
			v->j_tz = j->tz;
			v->j_qo = j->d.flags & SUC_QO ? 1 : 0;
			v->j_ox = (u16)j->d.ofs_x;
			v->j_oy = (u16)j->d.ofs_y;
			jv = true;
		}
		v->j_v = jv;
		v->rq_rdy = !r.pct(stall);
		v->o_rdy = !r.pct(stall);
		//a word offered stays
		if (!v->rv_v && !beats.empty() && beats.front().first <= t.clk && !r.pct(stall))
		{
			u32 a = (beats.front().second - VBASE) / 4;
			v->rv_v = 1;
			for (u32 i = 0; i < 4; i++)
				v->rv_d[i] = a + i < mem.size() ? mem[a + i] : 0xDEADBEEF;
		}
		else if (!v->rv_v)
			for (u32 i = 0; i < 4; i++)
				v->rv_d[i] = (u32)r.next();
		v->eval();
		if (v->j_v && v->j_rdy)
		{
			tslot* o = &s[sn];
			o->on = true;
			o->j = in.front();
			memset(o->wr, 0, sizeof(o->wr));
			if (o->j.bad)
				berr.push_back(o->j.p.st << 10 | o->j.ty << 5 | o->j.tx);
			nnw += o->j.nw, nbad += o->j.bad, nnone += o->j.none;
			in.pop_front();
			live++;
			sn = (sn + 1) % NS;
			jv = false;
		}
		if (v->rq_v && v->rq_rdy)
		{
			vfill++;
			for (u32 i = 0; i < v->rq_n; i++)
				beats.push_back({ t.clk + lat + (stall ? r.u32n(40) : 0), v->rq_a + i * 16 });
			mbeats += v->rq_n;
		}
		if (v->b_err)
		{
			if (berr.empty() || berr.front() != v->b_errd)
				fails++, printf("su: a box out of its tile , %07X , expected %07X\n", v->b_errd, berr.empty() ? 0 : berr.front());
			if (!berr.empty())
				berr.pop_front();
		}
		bool rv = v->rv_v && v->rv_rdy;
		if (v->o_v && v->o_rdy)
			out();
		t.tick();
		if (rv)
		{
			beats.pop_front();
			v->rv_v = 0;
		}
	}
	//everything out ; false : it hangs
	bool drain(size_t to)
	{
		u64 c = t.clk;
		u32 d = done;
		while (in.size() > to || (!to && (live || !t.v->idle)))
		{
			clock();
			if (done != d)
				d = done, c = t.clk;
			if (t.clk - c > 20000)
			{
				printf("su: hangs at prim %u\n", done);
				fails++;
				return false;
			}
		}
		if (!to && !berr.empty())
		{
			fails++, printf("su: %zu boxes out of their tiles not seen\n", berr.size());
			berr.clear();
		}
		return true;
	}
	//a new segment : the vertices start over
	void inval()
	{
		mem.clear();
		t.v->j_v = t.v->rv_v = t.v->o_rdy = 0;
		t.v->inval = 1;
		t.tick();
		t.v->inval = 0;
	}
	u32 vput(const gx_rs* rs, const suc_draw* d, const gx_svtx* v)
	{
		u32 w[SUC_VMAX], o = (u32)mem.size() / 2;
		suc_vtx(rs, d, v, w);
		mem.insert(mem.end(), w, w + suc_vwords(d));
		return o;
	}
};

static bool job(const gx_rs* rs, const suc_draw* d, const gx_tri* t, const u32 at[3], u32 st, u32 id, tjob* j)
{
	memset((void*)&j->ref, 0, sizeof(j->ref));
	bool ok = gx_prim_setup(rs, t, &j->ref);
	if (ok != suc_box(rs, t, &j->p))
	{
		printf("su: the box and gx_prim_setup differ\n");
		exit(1);
	}
	j->nw = j->bad = j->none = false;
	j->tx = j->ty = 0;
	if (STRIPS && !rs->aa)
	{
		static tb_rng q(99);
		const gx_svtx* v = t->v;
		s32 x[3] = { v[0].x, v[1].x, v[2].x }, y[3] = { v[0].y, v[1].y, v[2].y };
		const u32 s[4] = { (u32)rs->sc_x0, (u32)rs->sc_y0, (u32)rs->sc_x1, (u32)rs->sc_y1 };
		memcpy(j->sc, s, 16);
		j->nw = q.pct(80);
		if (!ok)
		{
			//no box : an error , whatever the tile
			if (!((x[1] - x[0]) * (y[2] - y[0]) - (x[2] - x[0]) * (y[1] - y[0])) || gx_su_lost(rs, x, y))
				return false;
			j->nw = j->bad = j->none = ok = true;
			j->tx = q.u32n(20), j->ty = q.u32n(17);
		}
		else
		{
			j->tx = j->p.x0 / 32 + q.u32n(j->p.x1 / 32 - j->p.x0 / 32 + 1), j->ty = j->p.y0 / 32 + q.u32n(j->p.y1 / 32 - j->p.y0 / 32 + 1);
			if (q.pct(10))
				j->tx = q.u32n(20), j->ty = q.u32n(17);
			else if (q.pct(10))
				(q.pct(50) ? j->tx : j->ty) += q.pct(50) ? 1 : 31;//next to it
			j->tx &= 31, j->ty &= 31;
			j->bad = j->nw && (j->tx < j->p.x0 / 32 || j->tx > j->p.x1 / 32 || j->ty < j->p.y0 / 32 || j->ty > j->p.y1 / 32);
		}
	}
	if (!ok)
		return false;
	j->d = *d;
	j->p.st = st;
	memcpy(j->p.v, at, 12);
	j->ref.st = st;
	//the state wants a coordinate , the prim has none
	j->tz = !rs->ntex && (id & 1);
	if (j->tz)
		j->ref.flags |= 1 | GX_PF_TC0;
	j->id = id;
	return true;
}

static u32 n_kind[3][9], n_tc0, n_tca, n_neg, n_one, n_qo;
static void count(const tjob* j)
{
	n_kind[j->d.ncol][j->d.ntex]++;
	n_tc0 += (j->ref.flags >> 8 & 0xFF) != 0;
	n_tca += (j->ref.flags >> 16 & 0xFF) != 0;
	n_neg += j->ref.e[0] < 0 || j->ref.e[1] < 0 || j->ref.e[2] < 0;
	n_one += j->ref.x0 == j->ref.x1 && j->ref.y0 == j->ref.y1;
	n_qo += j->d.flags & SUC_QO ? 1 : 0;
}
static int report(const char* what, su_dut* d)
{
	printf("su: %s : %u prims , %llu words compared , %llu clocks (%.1f a prim) , %u vertices read (%.2f a prim)\n", what, d->done, (unsigned long long)d->words,
	       (unsigned long long)d->t.clk, (f64)d->t.clk / (d->done ? d->done : 1), d->vfill, (f64)d->vfill / (d->done ? d->done : 1));
	printf("su: by colors , 0-8 texcoords :");
	for (u32 c = 0; c < 3; c++)
	{
		printf("%s %uc", c ? " ," : "", c);
		for (u32 t = 0; t < 9; t++)
			printf(" %u", n_kind[c][t]);
	}
	printf(" ; w/ a zero texcoord %u , w/ no divide %u , a w for each %u , the box in 1 pixel %u\n", n_tc0, n_tca, n_qo, n_one);
	if (STRIPS)
		printf("su: %u boxes made by the unit , %u not in their tiles , %u empty\n", d->nnw, d->nbad, d->nnone);
	printf("su: %u failures\n", d->fails);
	return d->fails || !d->done;
}

static int random(const tb_args* a)
{
	su_dut d(a->seed, a->stall);
	mdl_fuzz_seed(a->seed);
	tb_rng r(a->seed + 77);
	u32 id = 0;
	while (id < a->iters && d.fails < 10)
	{
		//a draw of 1 or 2 triangles' vertices and up to 6 prims of them
		gx_tri t[2];
		gx_rs rs, r2;
		bool ext = r.pct(15);//the ends of every range
		(ext ? mdl_fuzz_ext : mdl_fuzz_tri)(&t[1], &r2);
		(ext ? mdl_fuzz_ext : mdl_fuzz_tri)(&t[0], &rs);
		u32 nt = r.pct(50) ? 1 : 2;
		if (r.pct(10))//texcoords of 0 : TC0 , next to others
			for (u32 c = r.u32n(256), i = 0; i < 48; i++)
				if (c >> (i & 7) & 1)
					t[i / 24].v[i / 8 % 3].tex[i & 7][0] = t[i / 24].v[i / 8 % 3].tex[i & 7][1] = 0, t[i / 24].v[i / 8 % 3].tex[i & 7][2] = 1, t[i / 24].v[i / 8 % 3].w = 1;
		suc_draw dr;
		suc_draw_get(&rs, t, nt, &dr);
		dr.flags |= r.pct(5) ? SUC_QO : 0;
		if (d.mem.size() > 1 << 21 || r.pct(1))
		{
			if (!d.drain(0))
				break;
			d.inval();
		}
		u32 at[6], ix[3] = { 0, 1, 2 };
		for (u32 i = 0; i < nt * 3; i++)
			at[i] = d.vput(&rs, &dr, &t[i / 3].v[i % 3]);
		for (u32 n = 1 + r.u32n(6), k = 0; k < n; k++)
		{
			gx_tri g;
			memset((void*)&g, 0, sizeof(g));
			u32 v[3];
			for (u32 i = 0; i < 3; i++)
			{
				g.v[i] = t[ix[i] / 3].v[ix[i] % 3];
				v[i] = at[ix[i]];
				ix[i] = r.u32n(nt * 3);
			}
			tjob j;
			if (!job(&rs, &dr, &g, v, r.u32n(1 << 15), id, &j))
				continue;
			count(&j);
			id++;
			d.in.push_back(j);
		}
		if (!d.drain(4))
			break;
	}
	d.drain(0);
	return report("random", &d);
}

static int program(const char* path, const tb_args* a)
{
	FILE* f = suv_open(path);
	if (!f)
	{
		printf("su: %s : not a su_rec file\n", path);
		return 1;
	}
	su_dut d(a->seed, a->stall);
	static std::vector<tjob> tl[GX_TILES];
	suv_ev e;
	bool bad = false, ok = true;
	u32 id = 0, st = 0;
	while (ok && suv_next(f, &e, &bad))
	{
		if (e.type == SUV_DRAW)
		{
			suc_draw dr;
			suc_draw_get(&e.rs, e.t.data(), (u32)e.t.size(), &dr);
			std::vector<std::pair<gx_svtx, u32>> win;
			st = (st + 1) & 0x7FFF;
			for (const gx_tri& t : e.t)
			{
				u32 at[3];
				for (u32 k = 0; k < 3; k++)
				{
					size_t i = win.size(), l = i > 32 ? i - 32 : 0;
					while (i > l && memcmp((const void*)&win[i - 1].first, (const void*)&t.v[k], sizeof(gx_svtx)))
						i--;
					if (i == l)
					{
						win.push_back({ t.v[k], d.vput(&e.rs, &dr, &t.v[k]) });
						i = win.size();
					}
					at[k] = win[i - 1].second;
				}
				tjob j;
				if (!job(&e.rs, &dr, &t, at, st, id, &j))
					continue;
				id++;
				for (u32 y = j.p.y0 / 32; y <= j.p.y1 / 32; y++)
					for (u32 x = j.p.x0 / 32; x <= j.p.x1 / 32; x++)
						tl[y * GX_TILES_X + x].push_back(j);
			}
			continue;
		}
		for (u32 t = 0; t < GX_TILES && ok; t++)
		{
			for (const tjob& j : tl[t])
			{
				count(&j);
				d.in.push_back(j);
			}
			tl[t].clear();
			ok = d.drain(4);
		}
		ok = ok && d.drain(0);
		d.inval();
	}
	fclose(f);
	d.fails += bad;
	return report(path, &d);
}

//clocks a prim , nothing waits : a strip , a new vertex a prim
static int rate()
{
	static const u8 kinds[][4] = { { 1, 0, 1, 0 }, { 0, 1, 1, 0 }, { 1, 1, 0, 0 }, { 1, 1, 1, 0 }, { 1, 2, 0, 0 }, { 1, 2, 1, 0 }, { 2, 1, 1, 0 }, { 2, 8, 1, 0 }, { 2, 8, 1, 1 } };
	u32 bad = 0;
	for (const u8* k : kinds)
	{
		su_dut d(1, 0);
		gx_rs rs;
		memset((void*)&rs, 0, sizeof(rs));
		rs.ofs_x = rs.ofs_y = 342;
		rs.sc_x1 = GX_EFB_W - 1;
		rs.sc_y1 = GX_EFB_H - 1;
		rs.bx0 = rs.by0 = 342;
		rs.bx1 = 342 + rs.sc_x1;
		rs.by1 = 342 + rs.sc_y1;
		rs.ncol = k[0];
		rs.ntex = k[1];
		for (u32 i = 0; i < 16; i++)
			rs.tcs[i >> 1][i & 1] = 64;
		suc_draw dr = { rs.ncol, rs.ntex, k[3] ? SUC_QO : 0u, rs.ofs_x, rs.ofs_y };
		gx_svtx v[256];
		u32 at[256], n = 0;
		memset((void*)v, 0, sizeof(v));
		for (u32 i = 0; i < 256; i++)
		{
			v[i].x = 342 * 12 + 100 + (s32)i * 25;
			v[i].y = 342 * 12 + 300 + (i & 1 ? 200 : 0);
			v[i].z = (f32)(i * 1000);
			v[i].w = k[2] ? 1.0f + (f32)i * 0.01f : 1.0f;
			for (u32 c = 0; c < 8; c++)
				v[i].clr[c >> 2][c & 3] = (f32)(i * (c + 1) % 256);
			for (u32 c = 0; c < 8; c++)
				v[i].tex[c][0] = (f32)i * 0.1f + 0.1f, v[i].tex[c][1] = (f32)(i & 1) + 0.2f, v[i].tex[c][2] = 1;
			at[i] = d.vput(&rs, &dr, &v[i]);
		}
		for (u32 i = 0; i + 2 < 256; i++)
		{
			gx_tri t;
			memset((void*)&t, 0, sizeof(t));
			for (u32 c = 0; c < 3; c++)
				t.v[c] = v[i + c];
			tjob j;
			if (job(&rs, &dr, &t, &at[i], 1, n, &j))
				d.in.push_back(j), n++;
		}
		d.drain(0);
		printf("su rate: %uc%ut%s%s : %.2f clocks a prim , the first after %llu , %.2f vertex beats a prim\n", k[0], k[1], !k[1] ? "" : k[2] ? " , divide"
		                                                                                                                                     : " , w equal",
		       k[3] ? " , a w for each" : "", (f64)(d.last - d.first) / (d.done - 1), (unsigned long long)d.first, (f64)d.mbeats / d.done);
		bad += d.fails || d.done != n;
	}
	printf("su rate: %u failures\n", bad);
	return bad != 0;
}

int main(int argc, char** argv)
{
	const char* suv = 0;
	std::vector<char*> av;
	bool rt = false;
	for (int i = 0; i < argc; i++)
	{
		if (i + 1 < argc && !strcmp(argv[i], "--stat"))
			return suv_stat(argv[i + 1]);
		if (i + 1 < argc && !strcmp(argv[i], "--suv"))
			suv = argv[++i];
		else if (!strcmp(argv[i], "--rate"))
			rt = true;
		else
			av.push_back(argv[i]);
	}
	tb_args a;
	if (!tb_parse(&a, (int)av.size(), av.data()))
		return 2;
	return rt ? rate() : suv ? program(suv, &a)
	                         : random(&a);
}
