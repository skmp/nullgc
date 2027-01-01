//tex_l1 [--iters n] [--seed s] [--stall p] [-v] : the texture l1 (fpga/rtl/tex_l1 , docs/fpga/RTL.md 6.5) vs the
//model's line cache (mdl_tex.cpp line_rd , mdl_tc_drop) . random tap words (sliding bilinear footprints , random
//strides , rgba8 pairs , tmem maps , random keep) over a random 64 mb guest ram and the tmem image , random
//invalidates of every kind , and copies : the bench waits for idle , rewrites a range of memory , invalidates it .
//the model runs the word's lines in its own order (mdl_tex.cpp fetch : tap by tap , a then a2) w/ the dut's geometry
//(32 kb , 2 way) , so every group , every fill (its address , in order) and the line data across kept / stale
//lines must be equal . a ddr3 model behind the master : random wait states , 20-200 clocks of latency , beats in
//order w/ random gaps ; fills in flight <= NFILL ; random back pressure on the output (--stall)
//tex_l1 --trace file.ngv [--fwd 0|1] : golden vectors through the model , the texture lines of every sample and every
//invalidate recorded (a span hook runs the tsp's quads w/ a recording sampler , mdl_hooks.tc_drop) , then fed to the
//dut : its fills must be the model's 32 kb 2 way misses , one for one
//tex_l1 --rate : the hit path's clocks a word ; tex_l1 --directed : stale lines and range invalidate ends
#include "Vcrl_tex_l1.h"
#include "gold_read.h"
#include "mdl_tex_l1.h"
#include "mdl_unit.h"
#include "tb.h"
#include <deque>
#include <vector>

#define NS 8
#define NFILL 8
#define RAM_BYTES 0x4000000u
#define GT 0x35800000u
#define TB 0x30000000u

template<class W>
static void wset(W& w, u32 lo, u32 n, u64 v)
{
	for (u32 i = 0; i < n; i++)
	{
		u32 b = lo + i;
		w[b / 32] = (w[b / 32] & ~(1u << (b % 32))) | (u32)((v >> i) & 1) << (b % 32);
	}
}
template<class W>
static u64 wget(const W& w, u32 lo, u32 n)
{
	u64 v = 0;
	for (u32 i = 0; i < n; i++)
	{
		u32 b = lo + i;
		v |= (u64)((w[b / 32] >> (b % 32)) & 1) << i;
	}
	return v;
}

struct tword
{
	u8 tv;//slot s = pixel * 4 + tap
	bool tm, two, keep;
	u8 fmt;
	u32 a[NS], a2[NS];
	u8 n[NS];
	u64 pl;
};

struct owant
{
	tword w;
	bool hi;
	u64 d[NS];
	u64 t0;//the clock the word went in
};

static u32 grp(u8 fmt, u8 n)
{
	switch (fmt)
	{
	case 0:
	case 8:
		return n >> 4 & 3;
	case 1:
	case 2:
	case 9:
		return n >> 3 & 3;
	case 14:
		return (n >> 5 & 1) << 1 | (n >> 2 & 1);
	default:
		return n >> 2 & 3;
	}
}

struct bench
{
	tb<Vcrl_tex_l1> t;
	tb_rng r;
	mdl* m;
	bool fwd = false, verbose = false;
	u32 stall = 25, waitp = 20, lat_lo = 20, lat_hi = 200;
	std::deque<owant> want;
	std::deque<u32> fills;//phys addresses the model missed , in order
	struct mreq
	{
		u32 a;
		u64 t;
		u32 beat;
	};
	std::deque<mreq> mq;
	u64 last_t = 0, n_stale = 0, n_out = 0, n_fill = 0, n_lines = 0, n_words = 0, n_inv = 0, n_copy = 0, idle_clk = 0;
	u32 fail = 0, max_out = 0, min_lat = ~0u;
	bool check = true;

	explicit bench(u32 seed) : r(seed)
	{
		m = new mdl;
		mdl_cfg cfg;
		mdl_cfg_default(&cfg);
		cfg.tex_kb = 32;
		cfg.tex_ways = 2;
		mdl_init(m, &cfg, RAM_BYTES);
		t.v->guest_top = GT;
		t.v->tmem_base = TB;
		t.v->guest_fwd = 0;
		t.v->t_v = 0;
		t.v->inv_v = 0;
		t.v->o_rdy = 1;
		t.v->m_wait = 0;
		t.v->m_rv = 0;
		t.v->eval();
	}
	~bench()
	{
		mdl_term(m);
		delete m;
	}
	void bad(const char* what)
	{
		if (fail++ < 10)
			printf("tex_l1: clock %llu : %s\n", (unsigned long long)t.clk, what);
	}
	u8 phys(u32 p) const
	{
		if (p - TB < MDL_TMEM)
			return m->tmem[p - TB];
		if (fwd && p - GT < RAM_BYTES)
			return m->ram[p - GT];
		if (!fwd && GT - 1 - p < RAM_BYTES)
			return m->ram[GT - 1 - p];
		return 0xEE;
	}
	u32 line_phys(bool tm, u32 la) const
	{
		return tm ? TB + (la & 0x7FFF) * 32 : fwd ? GT + la * 32
		                                          : GT - 32 - la * 32;
	}
	//the model's side of a word , in the model's order (fetch : tap by tap , a then a2 , every tap) : the groups of
	//each pass and the fills
	void model_word(const tword& w)
	{
		u8 buf[2][NS][32];
		u32 np = w.two ? 2 : 1;
		for (u32 s = 0; s < NS; s++)
			for (u32 ps = 0; ps < np && (w.tv >> s & 1); ps++)
			{
				u32 la = ps ? w.a2[s] : w.a[s];
				u64 miss = m->perf[P_TEX_MISS];
				mdl_tex_line(m, w.tm, la << 5, buf[ps][s], w.keep && !w.tm);
				if (m->perf[P_TEX_MISS] != miss)
					fills.push_back(line_phys(w.tm, la));
				//a kept line over a copy : old bytes
				else if (memcmp(buf[ps][s], w.tm ? &m->tmem[(la << 5) & (MDL_TMEM - 1)] : &m->ram[la << 5], 32))
					n_stale++;
				n_lines++;
			}
		for (u32 ps = 0; ps < np; ps++)
		{
			owant o;
			o.w = w;
			o.hi = ps != 0;
			for (u32 s = 0; s < NS; s++)
			{
				o.d[s] = 0;
				if (!(w.tv >> s & 1))
					continue;
				u32 g = grp(w.fmt, w.n[s]), pg = w.tm || fwd ? g : 3 - g;
				u64 v = 0;
				for (u32 j = 0; j < 8; j++)
				{
					u32 pj = pg * 8 + j;
					v |= (u64)buf[ps][s][w.tm || fwd ? pj : 31 - pj] << (8 * j);
				}
				o.d[s] = v;
			}
			o.t0 = t.clk;
			want.push_back(o);
		}
	}
	void drive(const tword& w)
	{
		auto* v = t.v;
		v->t_tv = w.tv;
		v->t_tm = w.tm;
		v->t_two = w.two;
		v->t_keep = w.keep;
		v->t_fmt = w.fmt;
		u64 nn = 0;
		for (u32 s = 0; s < NS; s++)
		{
			wset(v->t_a, s * 21, 21, w.a[s]);
			wset(v->t_a2, s * 21, 21, w.a2[s]);
			nn |= (u64)w.n[s] << (s * 6);
		}
		v->t_n = nn;
		v->t_pl = w.pl;
	}
	//one clock : the memory , the output , then the edge
	void clock()
	{
		auto* v = t.v;
		v->m_wait = r.pct(waitp);
		v->m_rv = 0;
		if (!mq.empty() && mq.front().t <= t.clk && r.pct(85))
		{
			mreq& q = mq.front();
			v->m_rv = 1;
			for (u32 i = 0; i < 16; i++)
				wset(v->m_rd_d, i * 8, 8, phys(q.a + q.beat * 16 + i));
			if (++q.beat == 2)
				mq.pop_front();
		}
		v->o_rdy = !r.pct(stall);
		v->eval();
		if (v->m_rd && !v->m_wait)
		{
			n_fill++;
			if (v->m_n != 2 || (v->m_a & 31))
				bad("bad burst");
			if (check)
			{
				//a round's misses go out in tag bank order , the model's in tap order : the same lines , a pass apart at most
				u32 k = 0;
				for (; k < fills.size() && k < 2 * NS && fills[k] != v->m_a; k++)
					;
				if (k == fills.size() || k == 2 * NS)
				{
					char e[96];
					snprintf(e, sizeof(e), "fill %08x , model %08x next", v->m_a, fills.empty() ? 0 : fills.front());
					bad(e);
				}
				else
					fills.erase(fills.begin() + k);
			}
			u64 tt = t.clk + lat_lo + r.u32n(lat_hi - lat_lo + 1);
			if (tt < last_t)
				tt = last_t;
			last_t = tt;
			mq.push_back({ v->m_a, tt, 0 });
		}
		//fills in flight : accepted and not all beats back (the one returning this clock counts)
		if (mq.size() > max_out)
			max_out = (u32)mq.size();
		if (mq.size() > NFILL)
			bad("more than NFILL fills in flight");
		if (v->o_v && v->o_rdy)
		{
			n_out++;
			if (idle_clk < t.clk)
				idle_clk = t.clk;
			if (want.empty())
				bad("an output the model doesn't have");
			else
			{
				owant& o = want.front();
				if (t.clk - o.t0 < min_lat)
					min_lat = (u32)(t.clk - o.t0);
				bool ok = v->o_hi == o.hi && v->o_tv == o.w.tv && v->o_tm == o.w.tm && v->o_two == o.w.two && v->o_keep == o.w.keep && v->o_fmt == o.w.fmt && v->o_pl == o.w.pl;
				for (u32 s = 0; s < NS; s++)
					ok = ok && (u32)(v->o_n >> (s * 6) & 63) == o.w.n[s];
				if (check)
					for (u32 s = 0; s < NS; s++)
						if (o.w.tv >> s & 1 && wget(v->o_d, s * 64, 64) != o.d[s])
						{
							char e[128];
							snprintf(e, sizeof(e), "word %llu hi %u slot %u line %06x : %016llx , model %016llx",
							         (unsigned long long)n_out, o.hi, s, o.hi ? o.w.a2[s] : o.w.a[s],
							         (unsigned long long)wget(v->o_d, s * 64, 64), (unsigned long long)o.d[s]);
							bad(e);
							ok = true;
						}
				if (!ok)
					bad("output fields");
				want.pop_front();
			}
		}
		t.tick();
		if (t.clk > idle_clk + 20000 && !want.empty())
		{
			bad("no output for 20000 clocks (deadlock)");
			idle_clk = t.clk;
		}
	}
	//send a word (random gaps)
	void send(const tword& w)
	{
		auto* v = t.v;
		drive(w);
		for (;;)
		{
			v->t_v = !r.pct(stall / 2);
			v->eval();
			bool go = v->t_v && v->t_rdy;
			if (go)
				model_word(w);
			clock();
			if (go)
				break;
			if (fail > 20)
				return;
		}
		v->t_v = 0;
		n_words++;
	}
	void inval(u32 kind, u32 lo, u32 hi)
	{
		auto* v = t.v;
		v->inv_v = 1;
		v->inv_kind = kind;
		v->inv_lo = lo;
		v->inv_hi = hi;
		for (;;)
		{
			v->eval();
			bool go = v->inv_rdy;
			if (go)
				mdl_tc_drop(m, kind, lo, hi);
			//(the range's walk , 4 lines a clock , is no deadlock)
			if (go && kind == 3 && hi > lo)
				idle_clk = t.clk + (hi - lo) / 128;
			clock();
			if (go)
				break;
		}
		v->inv_v = 0;
		n_inv++;
	}
	void drain()
	{
		auto* v = t.v;
		v->eval();
		for (u64 e = (t.clk > idle_clk ? t.clk : idle_clk) + 50000; !(v->idle && want.empty()) && t.clk < e;)
		{
			clock();
			v->eval();
		}
		if (!v->idle || !want.empty())
			bad("did not drain");
	}
};

//random maps and footprints
struct gen
{
	bool tm, two, keep;
	u8 fmt;
	u32 base, base2, pitch, bx, by, w, h;
};
static void new_map(bench& b, gen& g)
{
	static const u8 fmts[] = { 0, 1, 2, 3, 4, 5, 6, 8, 9, 10, 14 };
	tb_rng& r = b.r;
	g.fmt = fmts[r.u32n(sizeof(fmts))];
	g.two = g.fmt == 6;
	g.tm = r.pct(20);
	g.keep = r.pct(50);
	g.w = 1 + r.u32n(r.pct(50) ? 8 : 64);
	g.h = 1 + r.u32n(r.pct(50) ? 8 : 64);
	g.pitch = g.w + (r.pct(80) ? 0 : r.u32n(64));
	u32 lpb = g.two && !g.tm ? 2 : 1;
	//rows a set apart (16 kb) : a footprint's lines in one set (the dut's no dedup passes , the model's order)
	if (r.pct(12))
	{
		g.pitch = 512 / lpb;
		g.h = 1 + r.u32n(12);
		g.w = g.w > g.pitch ? g.pitch : g.w;
	}
	u32 span = (g.pitch * g.h + 2) * lpb + 4;
	if (g.tm)
	{
		g.base = r.u32n(0x8000 - span);
		//the odd lines (rgba8's gb) a multiple of 16 kb from the even ones , as the tmem halves (RTL.md 6.5 : two
		//words' a2 lines in the a lines' sets or in none of them)
		g.base2 = (r.u32n((0x8000 - span - (g.base & 511)) >> 9) << 9) + (g.base & 511);
	}
	else
	{
		//a few regions : 512 lines apart (the same sets) , the top of the space , the tmem lines' indices (the space
		//bit) and the same w/ line bit 20 (the tag's top bits)
		u32 reg = r.u32n(8);
		u32 top = (1u << 21) - span;
		g.base = reg == 0       ? top - r.u32n(64)
		         : reg == 1     ? (r.u32n(top >> 9) << 9)
		           : reg == 2   ? r.u32n(0x8000 - span)
		             : reg == 3 ? (1u << 20) + r.u32n(0x8000 - span)
		                        : reg * 0x9000 + r.u32n(256);
		if (g.base > top)
			g.base = top;
	}
	g.bx = r.u32n(g.w);
	g.by = r.u32n(g.h);
}
static tword make(bench& b, gen& g)
{
	tb_rng& r = b.r;
	tword w;
	memset(&w, 0, sizeof(w));
	w.tm = g.tm;
	w.two = g.two;
	w.keep = g.keep;
	w.fmt = g.fmt;
	w.pl = r.next();
	u32 lpb = g.two && !g.tm ? 2 : 1;
	//the footprint slides : mostly a step , sometimes a jump
	if (r.pct(10))
	{
		g.bx = r.u32n(g.w);
		g.by = r.u32n(g.h);
	}
	else
	{
		g.bx = (g.bx + r.u32n(3)) % g.w;
		if (r.pct(20))
			g.by = (g.by + 1) % g.h;
	}
	for (u32 p = 0; p < 2; p++)
	{
		u32 k = r.u32n(100);
		u32 tv = k < 70 ? 15 : k < 85   ? 1
		                       : k < 95 ? 0
		                                : r.u32n(16);
		u32 x0 = (g.bx + (p && r.pct(40) ? 1 : 0)) % g.w, y0 = g.by;
		u32 x1 = r.pct(35) ? (x0 + 1) % g.w : x0, y1 = r.pct(30) ? (y0 + 1) % g.h : y0;
		for (u32 t = 0; t < 4; t++)
		{
			u32 s = p * 4 + t, x = t & 1 ? x1 : x0, y = t & 2 ? y1 : y0;
			u32 blk = y * g.pitch + x;
			w.a[s] = g.base + blk * lpb;
			w.a2[s] = g.two ? (g.tm ? g.base2 + blk : w.a[s] + 1) : r.u32n(1 << 21);
			w.n[s] = (u8)r.u32n(64);
			if (g.tm)
			{
				w.a[s] &= 0x7FFF;
				w.a2[s] &= 0x7FFF;
			}
		}
		w.tv |= (u8)(tv << (p * 4));
	}
	//tmem rgba8 : no two lines of a pass in one set (they'd be 4 in a 2 way set w/ the a2 lines , RTL.md 6.5)
	for (u32 s = 0; s < NS && g.tm && g.two; s++)
		for (u32 j = 0; j < s; j++)
			if ((w.tv >> s & 1) && (w.tv >> j & 1) && w.a[s] != w.a[j] && !((w.a[s] ^ w.a[j]) & 511))
				w.tv &= (u8) ~(1u << s);
	return w;
}

//rewrite memory (a copy or a tmem load) , the bench idle
static void scribble(bench& b, bool tm, u32 lo, u32 n)
{
	for (u32 i = 0; i < n; i++)
	{
		if (tm)
			b.m->tmem[(lo + i) & (MDL_TMEM - 1)] = (u8)b.r.next();
		else if (lo + i < RAM_BYTES)
			b.m->ram[lo + i] = (u8)b.r.next();
	}
}

static int run_random(u32 iters, u32 seed, u32 stall, bool verbose)
{
	bench b(seed);
	b.stall = stall;
	b.verbose = verbose;
	for (u32 i = 0; i < RAM_BYTES; i += 8)
	{
		u64 x = b.r.next();
		memcpy(&b.m->ram[i], &x, 8);
	}
	for (u32 i = 0; i < MDL_TMEM; i++)
		b.m->tmem[i] = (u8)b.r.next();
	//the dut came out of reset running its kind 2 walk ; the model starts empty
	gen g[3];
	for (gen& x : g)
		new_map(b, x);
	gen* last = &g[0];
	for (u32 i = 0; i < iters && b.fail <= 20; i++)
	{
		u32 e = b.r.u32n(1000);
		if (e < 4)
		{
			//an invalidate between words , no memory change
			u32 k = b.r.u32n(5), lo = b.r.u32n(RAM_BYTES), hi = lo + b.r.u32n(1 << 16);
			//a long one now and then (the walk's upper bits)
			if (k == 3 && b.r.pct(20))
				hi = lo + b.r.u32n(RAM_BYTES);
			b.inval(k, lo, k == 3 && b.r.pct(5) ? 0 : hi);
		}
		else if (e < 7)
		{
			//an efb copy over guest ram : drain , write , drop the range (kept lines go stale) , sometimes the xfb copy
			b.drain();
			u32 lo, n;
			if (b.r.pct(70))
			{
				//over a map in use
				gen& x = g[b.r.u32n(3)];
				lo = (x.base + b.r.u32n(x.pitch * x.h + 1)) * 32;
				n = 32 * (1 + b.r.u32n(512));
			}
			else
			{
				lo = b.r.u32n(RAM_BYTES);
				n = 1 + b.r.u32n(1 << 14);
			}
			if (lo >= RAM_BYTES)
				lo = RAM_BYTES - 64;
			scribble(b, false, lo, n);
			b.inval(3, lo, lo + n);
			b.n_copy++;
			if (b.r.pct(40))
				b.inval(4, 0, 0);
		}
		else if (e < 8)
		{
			//a tmem load
			b.drain();
			u32 lo = b.r.u32n(MDL_TMEM), n = 32 * (1 + b.r.u32n(256));
			scribble(b, true, lo, n);
			b.inval(1, 0, 0);
		}
		else if (e < 9)
		{
			//guest ram changed by the cpu , a TEX_INVAL ; sometimes the byte order flips (w/ a drop of all)
			b.drain();
			scribble(b, false, b.r.u32n(RAM_BYTES - 4096), 4096);
			if (b.r.pct(30))
			{
				b.fwd = !b.fwd;
				b.t.v->guest_fwd = b.fwd;
				b.inval(2, 0, 0);
			}
			else
				b.inval(0, 0, 0);
		}
		if (b.r.pct(3))
			new_map(b, g[b.r.u32n(3)]);
		if (b.r.pct(15))
			last = &g[b.r.u32n(3)];
		b.send(make(b, *last));
		//bursts of output back pressure (the queue fills , the fills keep going)
		if (b.r.pct(1))
		{
			u32 s = b.stall;
			b.stall = 95;
			for (u32 k = 0; k < 200; k++)
				b.clock();
			b.stall = s;
		}
	}
	b.drain();
	if (!b.fills.empty())
		b.bad("fills the dut didn't make");
	printf("tex_l1: %u words , %llu passes , %llu lines , %llu fills (hit %.1f%%) , %llu stale lines read , %llu "
	       "invalidates , %llu copies , %llu clocks , latency %u min , %u fills in flight max , seed %u : %u failures\n",
	       iters, (unsigned long long)b.n_out, (unsigned long long)b.n_lines, (unsigned long long)b.n_fill,
	       b.n_lines ? 100.0 - 100.0 * (double)b.n_fill / (double)b.n_lines : 0.0, (unsigned long long)b.n_stale,
	       (unsigned long long)b.n_inv,
	       (unsigned long long)b.n_copy, (unsigned long long)b.t.clk, b.min_lat, b.max_out > NFILL ? NFILL : b.max_out, seed,
	       b.fail);
	return b.fail != 0;
}

//---------------------------------------------------------------------------------------------------- trace mode
//a span hook that runs the tsp's quads (mdl_tsp_span's loop) w/ a sampler that records the lines of every texel
//fetch (mdl_tex_sample's taps , texel() and fetch()) , then samples through the model (its cache counts the hits)
struct tev_rec
{
	std::vector<tword> words;
	struct inv
	{
		u32 at, kind, lo, hi;//before word at
	};
	std::vector<inv> invs;
};
static tev_rec* REC;
static mdl_att rec_at;
static u32 rec_prim = ~0u;
static const mdl_state* rec_st;

static void rec_texel(const mdl_map* mp, u32 l0, u32 k, s32 s, s32 t, bool lin, u32 pi, tword* w)
{
	u32 l = l0 + k, wd = mp->l[l].w, ht = mp->l[l].h;
	u32 xs[4], ys[4], nt;
	if (!lin)
	{
		xs[0] = mdl_tex_wrap(s >> (l + GX_TC_FRAC - 1), wd, mp->wrap_s);
		ys[0] = mdl_tex_wrap(t >> (l + GX_TC_FRAC - 1), ht, mp->wrap_t);
		nt = 1;
	}
	else
	{
		s32 u = k ? mdl_tex_lin_next(s, l0, mp->l[l0].w, mp->wrap_s) : mdl_tex_lin_pos(s, l);
		s32 v = k ? mdl_tex_lin_next(t, l0, mp->l[l0].h, mp->wrap_t) : mdl_tex_lin_pos(t, l);
		u32 x0 = mdl_tex_wrap(u >> 6, wd, mp->wrap_s), x1 = mdl_tex_wrap1(u >> 6, x0, wd, mp->wrap_s);
		u32 y0 = mdl_tex_wrap(v >> 6, ht, mp->wrap_t), y1 = mdl_tex_wrap1(v >> 6, y0, ht, mp->wrap_t);
		xs[0] = x0, xs[1] = x1, xs[2] = x0, xs[3] = x1;
		ys[0] = y0, ys[1] = y0, ys[2] = y1, ys[3] = y1;
		nt = 4;
	}
	for (u32 i = 0; i < nt; i++)
	{
		mdl_taddr ta;
		mdl_tex_addr(mp, l, xs[i], ys[i], &ta);
		if (!ta.ok)
			continue;
		u32 sl = pi * 4 + i;
		w->tv |= (u8)(1 << sl);
		w->a[sl] = ta.a >> 5;
		w->a2[sl] = ta.two ? ta.a2 >> 5 : 0;
		w->n[sl] = (u8)ta.n;
		w->tm = ta.tm;
		w->two = ta.two;
	}
}

static void rec_sampler(mdl* m, u32 map, const s32 st[4][2], u32 mask, u8 out[4][4])
{
	const mdl_map* mp = &rec_st->map[map & 7];
	if (mp->ok)
	{
		u32 l0, l1, f;
		bool lin = mdl_tex_pick(mp, st, &l0, &l1, &f);
		for (u32 row = 0; row < 2; row++)
			for (u32 k = 0; k < (f ? 2u : 1u); k++)
			{
				tword w;
				memset(&w, 0, sizeof(w));
				w.fmt = (u8)mp->fmt;
				w.keep = mp->keep;
				for (u32 pi = 0; pi < 2; pi++)
				{
					u32 i = row * 2 + pi;
					if (mask >> i & 1)
						rec_texel(mp, l0, k, st[i][0] >> 1, st[i][1] >> 1, lin, pi, &w);
				}
				if (w.tv)
					REC->words.push_back(w);
			}
	}
	mdl_tex_sample(m, mp, st, mask, out);
}

static bool rec_span(mdl* m, const mdl_span* sp)
{
	const mdl_prim* pr = &m->prims[sp->prim];
	const mdl_state* s = pr->s;
	rec_st = s;
	s32 X0 = (s32)(m->tile % MDL_TX) * MDL_TS, Y0 = (s32)(m->tile / MDL_TX) * MDL_TS;
	if (rec_prim != sp->prim)
	{
		mdl_att_start(&rec_at, &pr->p, X0, Y0);
		rec_prim = sp->prim;
	}
	for (u32 qx = 0; qx < 16; qx++)
	{
		u32 lo = (u32)(sp->mask >> (qx * 2)) & 3, hi = (u32)(sp->mask >> (32 + qx * 2)) & 3, mask = lo | hi << 2;
		if (!mask)
			continue;
		gx_quad q;
		memset(&q, 0, sizeof(q));
		q.x = X0 + (s32)qx * 2;
		q.y = Y0 + (s32)sp->row * 2;
		u32 fm = (u32)(sp->fm >> (qx * 4)) & 15;
		bool zt = s->zop == 1 || s->zop == 2;
		q.mask = s->fog.type && zt ? fm : mask;
		mdl_att_quad(&rec_at, &pr->p, qx, sp->row, mask, &q);
		gx_quad_out o;
		mdl_tev_shade(&s->tv, m, rec_sampler, &q, &o);
	}
	return true;
}

static int run_trace(const char* path, u32 seed, u32 stall, bool fwd)
{
	gold_file g;
	if (!gold_open(&g, path))
	{
		gold_open_err(&g, "tex_l1", path);
		return 2;
	}
	mdl_cfg cfg;
	mdl_cfg_default(&cfg);
	cfg.tex_kb = 32;
	cfg.tex_ways = 2;
	mdl* m = new mdl;
	if (!mdl_init(m, &cfg, g.hdr[2]))
		return 2;
	static mdl_hooks hk = {};
	hk.tile_begin = [](mdl*) { rec_prim = ~0u; };
	hk.isp_z = [](mdl*, u32, u32, u32, bool, bool) {};
	hk.pe_px = [](mdl*, const mdl_state*, u32, u32, const u8*, u32, u32, bool) {};
	hk.tile_end = [](mdl*) {};
	hk.span = rec_span;
	hk.tc_drop = [](mdl*, u32 k, u32 lo, u32 hi) { REC->invs.push_back({ (u32)REC->words.size(), k, lo, hi }); };
	m->hk = &hk;
	tev_rec rec;
	REC = &rec;
	gold_rec rr;
	while (gold_next(&g, &rr) && !m->err)
	{
		if (rr.type == GV_INIT)
			mdl_init_efb(m, rr.w, gold_init_tmem(&rr), gold_init_ring(&rr));
		else if (rr.type == GV_MEM && mdl_ram_ok(m, rr.w[0], rr.w[1]))
			memcpy(&m->ram[rr.w[0]], rr.b + 8, rr.w[1]);
		else if (rr.type == GV_DDR)
			gold_ddr_write(&m->ddr, rr.w[0], rr.b + 8, rr.w[1]);
		else if (rr.type == GV_CMD)
			mdl_cmd(m, rr.w, rr.n, rr.recs);
	}
	gold_close(&g);
	double mh = m->perf[P_TEX_LINES] ? 100.0 - 100.0 * (double)m->perf[P_TEX_MISS] / (double)m->perf[P_TEX_LINES] : 0;
	u64 mlines = m->perf[P_TEX_LINES], mmiss = m->perf[P_TEX_MISS];
	//the dut over the recorded lines and invalidates (every kind , the copies' ranges) , w/ the bench's model in the
	//model's order (its own image : the hit rate and the fills are the point)
	bench b(seed);
	b.stall = stall;
	b.fwd = fwd;
	b.t.v->guest_fwd = fwd;
	u32 ii = 0, nk[5] = {};
	for (u32 i = 0; i <= rec.words.size() && b.fail == 0; i++)
	{
		for (; ii < rec.invs.size() && rec.invs[ii].at == i; ii++)
		{
			const tev_rec::inv& x = rec.invs[ii];
			b.inval(x.kind, x.lo, x.hi);
			nk[x.kind < 5 ? x.kind : 0]++;
		}
		if (i < rec.words.size())
			b.send(rec.words[i]);
	}
	b.drain();
	if (!b.fills.empty())
		b.bad("fills the dut didn't make");
	double dh = b.n_lines ? 100.0 - 100.0 * (double)b.n_fill / (double)b.n_lines : 0;
	//the same lines in the model's order : the same misses
	bool ok = b.fail == 0 && b.n_lines == mlines && b.n_fill == mmiss;
	printf("tex_l1 trace: %s : %zu words , %llu passes , %llu lines (model %llu) , invalidates %u %u %u %u %u (kinds 0-4) , "
	       "%llu stale lines read , %llu clocks , hit %.2f%% (%llu fills) , model 32 kb 2 way %.2f%% (%llu) : %u failures\n",
	       path, rec.words.size(), (unsigned long long)b.n_out, (unsigned long long)b.n_lines, (unsigned long long)mlines,
	       nk[0], nk[1], nk[2], nk[3], nk[4], (unsigned long long)b.n_stale, (unsigned long long)b.t.clk, dh,
	       (unsigned long long)b.n_fill, mh, (unsigned long long)mmiss, ok ? 0u : b.fail + 1);
	mdl_term(m);
	delete m;
	return ok ? 0 : 1;
}

//---------------------------------------------------------------------------------------------------- directed
//what the random stream rarely does : a kept line over a copy , hit while stale , then the xfb copy (kind 4) drops it ;
//range invalidates (kind 3) w/ their ends at every place in a line and in the tag walk's 4 line groups (an extra or
//a missing drop shows as a fill the model doesn't make or old bytes)
static tword line_word(u32 la, bool keep, u8 tv)
{
	tword w;
	memset(&w, 0, sizeof(w));
	w.fmt = 4;
	w.keep = keep;
	w.tv = tv;
	for (u32 s = 0; s < NS; s++)
	{
		w.a[s] = la + (s & 1) * 512 * (tv == 0x03);//tv 3 : two lines in a set
		w.n[s] = (u8)(s * 9 & 63);
	}
	return w;
}
static int run_directed(u32 seed)
{
	bench b(seed);
	b.stall = 0;
	for (u32 i = 0; i < RAM_BYTES; i += 8)
	{
		u64 x = b.r.next();
		memcpy(&b.m->ram[i], &x, 8);
	}
	u32 n = 0;
	//stale : read (kept) , copy over it , a hit (stale , old bytes) , kind 4 , a read (new bytes) ; also w/ a second line
	//of the set read between , w/ the stale hits not kept (keep cleared , the line stays stale : kind 4 still drops it)
	//and w/ a second stale hit (a hit keeps the stale bit)
	for (u32 k = 0; k < 16; k++)
	{
		u32 x = 0x1234 + k * 0x40;
		bool sk = !(k & 4);
		b.send(line_word(x, true, k & 1 ? 0x03 : 0x01));
		b.drain();
		scribble(b, false, x * 32, 32);
		b.inval(3, x * 32, x * 32 + 32);
		b.send(line_word(x, sk, 0x01));
		if (k & 2)
			b.send(line_word(x + 512, false, 0x01));
		if (k & 8)
			b.send(line_word(x, sk, 0x01));
		b.drain();
		b.inval(4, 0, 0);
		b.send(line_word(x, true, 0x01));
		b.drain();
		n++;
	}
	if (b.n_stale < 24)
		b.bad("no stale reads");
	//ranges : lines c - 5 .. c + 6 cached (kept or not) , a copy over [lo , hi) , the lines read again
	static const s32 dl[] = { -33, -32, -31, -1, 0, 1, 31, 32 };
	for (u32 al = 0; al < 4; al++)
		for (s32 a : dl)
			for (s32 h : dl)
				for (u32 len = 0; len < 3; len++)
				{
					u32 c = 0x2000 + al + n * 16, lo = c * 32 + a, hi = (c + len * 2 + 1) * 32 + h;
					bool keep = n & 1;
					if (hi <= lo)
						continue;
					for (u32 l = c - 5; l < c + 7; l++)
						b.send(line_word(l, keep, 0x01));
					b.drain();
					scribble(b, false, lo, hi - lo);
					b.inval(3, lo, hi);
					if (n % 3 == 0)
						b.inval(4, 0, 0);
					for (u32 l = c - 5; l < c + 7; l++)
						b.send(line_word(l, keep, 0x01));
					b.drain();
					n++;
				}
	if (!b.fills.empty())
		b.bad("fills the dut didn't make");
	printf("tex_l1 directed: %u cases , %llu stale lines read , %llu fills : %u failures\n", n,
	       (unsigned long long)b.n_stale, (unsigned long long)b.n_fill, b.fail);
	return b.fail != 0;
}

//---------------------------------------------------------------------------------------------------- rate
//the hit path's rate (RTL.md 6.5 : 2 px , 8 taps a clock) : words over a map that fits , warmed up , no stalls , no
//wait states , clocks a word in the steady state . 16 bit 4 x 4 blocks , pitch p lines a block row :
//  0 one pixel's 2 x 2 lines (u , v = 3 , 4 : a block corner) , 1 two pixels , the same 2 x 2 lines
//  2 a magnified bilinear walk (pixel p at u = i % 8 + p) , 3 a 2x minified walk , 4 one line , 5 rgba8 (2 words)
static double rate_one(u32 mode, u32 pitch, u32 iters, u32 seed, u32& fail)
{
	bench b(seed);
	b.stall = 0;
	b.waitp = 0;
	for (u32 i = 0; i < RAM_BYTES; i += 8)
	{
		u64 x = b.r.next();
		memcpy(&b.m->ram[i], &x, 8);
	}
	auto mk = [&](u32 i) {
		tword w;
		memset(&w, 0, sizeof(w));
		w.fmt = mode == 5 ? 6 : 4;
		w.two = mode == 5;
		w.pl = i;
		w.tv = mode == 0 ? 0x0F : 0xFF;
		u32 lpb = w.two ? 2 : 1;
		for (u32 s = 0; s < NS; s++)
		{
			u32 p = s >> 2, t = s & 3, u, v;
			if (mode <= 1 || mode == 5)
				u = 3 + (t & 1), v = 3 + (t >> 1);
			else if (mode == 4)
				u = t & 1, v = t >> 1;
			else
			{
				u32 k = mode == 3 ? 2 : 1;
				u = k * (i % 8 + p) + (t & 1), v = (i / 8) % 8 + (t >> 1);
			}
			w.a[s] = 0x1000 + ((v >> 2) * pitch + (u >> 2)) * lpb;
			w.a2[s] = w.a[s] + 1;
			w.n[s] = (u8)((v & 3) * 4 + (u & 3));
		}
		return w;
	};
	for (u32 i = 0; i < 64; i++)
		b.send(mk(i));
	b.drain();
	u64 c0 = b.t.clk;
	auto* v = b.t.v;
	for (u32 i = 0; i < iters; i++)
	{
		tword w = mk(i);
		b.drive(w);
		for (;;)
		{
			v->t_v = 1;
			v->eval();
			bool go = v->t_rdy;
			if (go)
				b.model_word(w);
			b.clock();
			if (go)
				break;
		}
	}
	v->t_v = 0;
	u64 c1 = b.t.clk;
	b.drain();
	fail += b.fail;
	return (double)(c1 - c0) / iters;
}
static int run_rate(u32 seed)
{
	//clocks a word at most : a pass a clock when its lines fall in distinct tag banks (crl_tex_l1_tag's hb) and its
	//groups in distinct data banks , else a round a bank conflict (RTL.md 6.5) . the fill credits must not limit it
	//(a corner w/ its 4 lines in 4 banks : a word a clock)
	static const u32 pitches[] = { 1, 2, 3, 16, 17, 64 };
	u32 fail = 0, bad = 0;
	for (u32 mode = 0; mode < 6; mode++)
		for (u32 p : pitches)
		{
			bool fit = p == 1 || p == 2 || p == 64;
			double mx = mode == 2 || mode == 3 ? 1.2 : mode == 4   ? 1.05
			                                           : mode == 5 ? (p >= 16 ? 2.05 : 4.05)
			                                             : fit     ? 1.05
			                                                       : 2.05;
			double c = rate_one(mode, p, 2000, seed, fail);
			printf("tex_l1 rate: mode %u pitch %u : %.2f clocks a word%s\n", mode, p, c, c > mx ? " , too slow" : "");
			bad += c > mx;
		}
	printf("tex_l1 rate: %u too slow , %u failures\n", bad, fail + bad);
	return fail + bad != 0;
}

int main(int argc, char** argv)
{
	Verilated::commandArgs(argc, argv);
	tb_args a;
	a.iters = 20000;
	const char* trace = 0;
	bool rate = false, dir = false, fwd = true;
	for (int i = 1; i < argc; i++)
	{
		if (!strcmp(argv[i], "-v"))
			a.verbose = true;
		else if (i + 1 < argc && !strcmp(argv[i], "--iters"))
			a.iters = (u32)strtoul(argv[++i], 0, 0);
		else if (i + 1 < argc && !strcmp(argv[i], "--seed"))
			a.seed = (u32)strtoul(argv[++i], 0, 0);
		else if (i + 1 < argc && !strcmp(argv[i], "--stall"))
			a.stall = (u32)strtoul(argv[++i], 0, 0);
		else if (i + 1 < argc && !strcmp(argv[i], "--trace"))
			trace = argv[++i];
		else if (i + 1 < argc && !strcmp(argv[i], "--fwd"))
			fwd = atoi(argv[++i]) != 0;
		else if (!strcmp(argv[i], "--rate"))
			rate = true;
		else if (!strcmp(argv[i], "--directed"))
			dir = true;
		else if (!strncmp(argv[i], "+verilator+", 11))
		{
			tb_argc = argc;
			tb_argv = argv;
		}
		else
		{
			fprintf(stderr, "usage: %s [--iters n] [--seed s] [--stall pct] [--trace file.ngv [--fwd 0|1]] [--rate] [--directed] [-v]\n", argv[0]);
			return 2;
		}
	}
	if (trace)
		return run_trace(trace, a.seed, a.stall, fwd);
	if (rate)
		return run_rate(a.seed);
	if (dir)
		return run_directed(a.seed);
	return run_random(a.iters, a.seed, a.stall, a.verbose);
}
