//crl_tex_addr : coordinates in , requests and tap words out , lockstep vs the model (docs/fpga/RTL.md 6.4) . random
//state slots through the state port (TEX words as mdl_fuzz's texture rounds : every format , bad ones too , sizes
//non-2^n , wraps , filters , mips , lod bias , min > max , levels outside ram , tmem maps ; TEV / indirect words as
//its tev rounds) , random quads of coordinates (smooth quads over a wide range of lods , random and extreme ones) .
//every quad runs through mdl_tev_shade w/ a recording sampler that returns random indirect texels : its calls are
//the requests , compared in order (map , 4 x 2 coordinates , mask , indirect) as the dut makes them ; the same
//indirect texels go back on itx . every tap word is compared w/ mdl_tex_pick , lin_pos / lin_next , wrap / wrap1 ,
//mdl_tex_addr (level , filter , mip fraction , weights , every tap's lines , n , bx , by) . random gaps on the
//coordinates , random back pressure on the taps , credits and indirect texels returned late and in bursts . a slot
//is loaded again only when none of its quads is left in the dut . idle must be low while a request taken has words
//to come , and the tags in flight TAGS at most (a build w/ TAGS 6 : 16 are more than the stages hold)
#include "mdl.h"
#include "mdl_num.h"
#include "mdl_unit.h"
#include "tb.h"
#include "Vcrl_tex_addr.h"
#include "Vcrl_tex_addr___024root.h"
#include <deque>
#include <type_traits>
#include <vector>

#ifndef TA_PIPES
#define TA_PIPES 2
#endif
#ifndef TA_TAGS
#define TA_TAGS 16
#endif
#define TA_NG (4 / TA_PIPES)
#define TA_RAM (24u << 20)

template<std::size_t N>
static void wset(VlWide<N>& w, u32 pos, u32 wd, u64 v)
{
	for (u32 i = 0; i < wd; i++)
	{
		u32 b = pos + i;
		w[b >> 5] = (w[b >> 5] & ~(1u << (b & 31))) | (u32)((v >> i) & 1) << (b & 31);
	}
}
template<std::size_t N>
static u32 wget(const VlWide<N>& w, u32 pos, u32 wd)
{
	u32 r = 0;
	for (u32 i = 0; i < wd; i++)
		r |= ((w[(pos + i) >> 5] >> ((pos + i) & 31)) & 1) << i;
	return r;
}
static u32 bits(u32 v, u32 pos, u32 wd)
{
	return v >> pos & ((1u << wd) - 1);
}

//a tap word as the dut sends it (crl_tex_addr_pkg tpc_t , tpp_t)
struct pxw
{
	u32 pv, px, fu, fv;
	u32 la[4], la2[4], n[4], bx[4], by[4];
};
struct word
{
	u32 slot, mi, ind, last, k, lv, ok, lin, f, fmt, tm, two, keep;
	u32 mok;//the map is good : the word's fields past ok are compared
	pxw p[TA_PIPES];
	u32 nt;//taps to compare (0 : the map is bad , 1 : nearest , 4 : bilinear)
};

//a request : the sampler's call , its words
struct req
{
	u32 slot, mi, ind, mask, quad;
	s32 st[4][2];
	u32 it[4];//indirect texel , a b g (it[3] it[2] it[1])
	mdl_map mp;//the map as the request saw it
	std::vector<word> w;
};

static tb_rng* rng;
static u32 rn(u32 n)
{
	return n ? rng->u32n(n) : 0;
}
static u32 rnd()
{
	return (u32)(rng->next() >> 32);
}

//the words of a request (crl_tex_addr's order : pixel groups w/ a mask bit , each level 0 then , trilinear , 1)
static void mk_words(req* r, const mdl_map* mp)
{
	word w;
	memset(&w, 0, sizeof(w));
	w.slot = r->slot;
	w.mi = r->mi;
	w.ind = r->ind;
	if (!mp->ok)
	{
		w.last = 1;
		for (u32 i = 0; i < TA_PIPES; i++)
			w.p[i].px = i;
		r->w.push_back(w);
		return;
	}
	u32 l0, l1, f;
	bool lin = mdl_tex_pick(mp, r->st, &l0, &l1, &f);
	std::vector<u32> gs;
	for (u32 g = 0; g < TA_NG; g++)
		if (r->mask >> (g * TA_PIPES) & ((1 << TA_PIPES) - 1))
			gs.push_back(g);
	if (gs.empty())
		gs.push_back(0);
	for (u32 gi = 0; gi < gs.size(); gi++)
		for (u32 k = 0; k <= (f ? 1u : 0u); k++)
		{
			u32 l = l0 + k;
			w.mok = 1;
			w.k = k;
			w.lv = l;
			w.ok = mp->l[l].ok;
			w.lin = lin;
			w.f = f;
			w.fmt = mp->fmt;
			w.tm = mp->tmem;
			w.two = mp->fmt == 6;
			w.keep = mp->keep;
			w.last = gi == gs.size() - 1 && k == (f ? 1u : 0u);
			w.nt = !w.ok ? 0 : lin ? 4
			                       : 1;
			for (u32 i = 0; i < TA_PIPES; i++)
			{
				pxw* p = &w.p[i];
				memset(p, 0, sizeof(*p));
				p->px = gs[gi] * TA_PIPES + i;
				p->pv = r->mask >> p->px & 1;
				if (!p->pv || !w.ok)
					continue;
				//the texels as the model's texel() takes them , st >> 1 as mdl_tex_sample passes it
				u32 x[2], y[2];
				mdl_tex_taps(mp, l0, k, r->st[p->px][0] >> 1, r->st[p->px][1] >> 1, lin, x, y, &p->fu, &p->fv);
				for (u32 j = 0; j < 4; j++)
				{
					mdl_taddr ta;
					mdl_tex_addr(mp, l, x[j & 1], y[j >> 1], &ta);
					p->la[j] = ta.a >> 5;
					p->la2[j] = (ta.a2 >> 5) & 0x1FFFFF;
					p->n[j] = ta.n;
					p->bx[j] = ta.bx;
					p->by[j] = ta.by;
				}
			}
			r->w.push_back(w);
		}
}

//the recording sampler : the first nind calls of a quad are its indirect fetches
static std::vector<req>* rec;
static u32 rec_n, rec_nind, rec_slot, rec_quad;
static void smp_rec(mdl*, u32 map, const s32 st[4][2], u32 mask, u8 out[4][4])
{
	req r;
	memset(&r.mp, 0, sizeof(r.mp));
	r.slot = rec_slot;
	r.mi = map;
	r.ind = rec_n < rec_nind;
	r.mask = mask;
	r.quad = rec_quad;
	memcpy(r.st, st, sizeof(r.st));
	memset(out, 0, 16);
	for (u32 p = 0; p < 4; p++)
	{
		r.it[p] = 0;
		if (!r.ind)
			continue;
		for (u32 c = 1; c < 4; c++)
			out[p][c] = (u8)(rn(4) ? rnd() : rn(2) * 255);
		r.it[p] = (u32)out[p][3] << 16 | (u32)out[p][2] << 8 | out[p][1];
	}
	rec_n++;
	rec->push_back(r);
}

//texture maps (mdl_fuzz's fuzz_tex)
static void gen_map(gx_snap* st, u32 n)
{
	static const u8 fm[] = { 0, 1, 2, 3, 4, 5, 6, 8, 9, 10, 14, 7, 11, 15 };
	u32 fmt = fm[rn(100) < 95 ? rn(11) : 11 + rn(3)];
	u32 w = rn(8) ? 1 + rn(rn(4) ? 64 : 300) : 1 << rn(8), h = rn(8) ? 1 + rn(rn(4) ? 64 : 300) : 1 << rn(8);
	u32 bias = rn(4) ? rn(64) - 32 : rn(256);
	bool full = !rn(16);
	if (full)
		w = rn(2) ? 1024 : 512 + rn(513), h = rn(2) ? 1024 : 512 + rn(513);
	u32 m0 = rn(4) | rn(4) << 2 | rn(2) << 4 | rn(8) << 5 | rn(2) << 8 | (bias & 0xFF) << 9;
	u32 lo = rn(4) ? 0 : rn(160), hi = rn(3) ? rn(176) : 0xFF;
	if (full && rn(2))
		lo = 0, hi = 160, m0 = (m0 & ~0xE0u) | (rn(2) ? 6 : 5) << 5, m0 = rn(2) ? (m0 & ~0x1FE00u) | 0x80 << 9 : m0;
	u32 tm = rn(3) == 0;
	u32 pa = rn(8) ? rn(TA_RAM) & ~31u : rn(2) ? TA_RAM - (rn(64) << 5)
	                                           : rnd() & 0x3FFFFE0;
	u32 ce = rn(4) ? 0 : rnd() & 0x1F8000, co = rn(4) ? 0 : rnd() & 0x38000;
	u32 adv = rn(8);
	if (adv == 0)
	{
		//the keep bit's edges : chained levels whose address wraps past 2^26 (the model's huge end) , cache regions
		//as large as they go (the cap's compare) , mipmapped
		pa = (0x4000000u - (rn(rn(2) ? 0x8000 : 0x400) << 5)) & 0x3FFFFE0;
		fmt = rn(7);
		tm = 0;
		m0 = (m0 & ~0xE0u) | (rn(2) ? 6 : 5) << 5;
		hi = rn(2) ? 0xFF : hi;
		ce = (u32)(3 + rn(3)) << 15;
		co = (u32)(3 + rn(3)) << 15;
	}
	else if (adv == 1)
	{
		//sizes at the ends , the last levels at ram's end (inside or just past it)
		w = rn(2) ? 1024 : 1 + rn(4);
		h = rn(2) ? 1024 : 1 + rn(4);
		pa = rn(2) ? TA_RAM - (rn(4096) << 5) : rn(2) ? 0x3FFFFE0 - (rn(64) << 5)
		                                              : 0;
		m0 = rn(2) ? (m0 & ~0xE0u) | (rn(2) ? 6 : 5) << 5 : m0;
	}
	st->bp[BP_TX(BP_TX_MODE0, n)] = m0;
	st->bp[BP_TX(BP_TX_MODE1, n)] = lo | hi << 8;
	st->bp[BP_TX(BP_TX_IMAGE0, n)] = (w - 1) | (h - 1) << 10 | fmt << 20;
	st->bp[BP_TX(BP_TX_IMAGE1, n)] = rn(0x8000) | tm << 21 | ce;
	st->bp[BP_TX(BP_TX_IMAGE2, n)] = rn(0x8000) | co;
	st->bp[BP_TX(BP_TX_IMAGE3, n)] = pa >> 5;
	st->bp[BP_TX(BP_TX_TLUT, n)] = rn(0x400) | rn(4) << 10;
}

//tev and indirect words (mdl_fuzz's fuzz_tev) ; often simple (direct stages , no indirect)
static void gen_tev(gx_snap* st)
{
	u32 kind = rn(4);
	st->bp[BP_GENMODE] = rn(rn(2) ? 4 : 16) << 10 | (kind == 0 ? 0 : rn(6)) << 16;
	for (u32 i = 0; i < 16; i++)
	{
		u32 v = (rnd() ^ rnd() << 12) & 0x1FFFFF;
		if (kind == 0 || rn(2))
			v &= rn(2) ? 0 : 0x1FF;
		else if (kind == 1 && rn(2))
			v &= 0x1FFF;//no wraps , no add
		st->bp[BP_IND_CMD + i] = v;
	}
	for (u32 i = 0; i < 9; i++)
		st->bp[BP_IND_MTX + i] = (rnd() ^ rnd() << 12) & 0xFFFFFF;
	if (!rn(3))
		for (u32 i = 0; i < 9; i++)
			st->bp[BP_IND_MTX + i] = (st->bp[BP_IND_MTX + i] & 0x3FFFFF) | (i % 3 == 2 ? 1u : rn(4)) << 22;
	if (!rn(4))
		for (u32 i = 0; i < 9; i++)
			st->bp[BP_IND_MTX + i] = (st->bp[BP_IND_MTX + i] & 0xC00000) | (rn(8) ? 0x3FF : 0x400) | (rn(2) ? 0x3FF : 0x400) << 11;
	for (u32 i = 0; i < 2; i++)
		st->bp[BP_IND_SCALE0 + i] = rn(3) ? (rnd() & 0xFFFF) : 0;
	st->bp[BP_IND_REF] = rnd() & 0xFFFFFF;
	for (u32 i = 0; i < 8; i++)
		st->bp[BP_TEV_ORDER + i] = (rnd() ^ rnd() << 12) & 0xFFFFFF;
	st->bp[BP_FIELD_MODE] = rn(4);
}

//a quad's coordinate : smooth (a quad over some lod) , random (as fuzz_tev) , extremes
static void gen_tc(s32 c[4][2])
{
	u32 k = rn(9);
	if (k == 8)
	{
		//a smooth quad just around a multiple of 2^17 .. 2^24 (crl_tex_addr_px takes st >> 1 >> l as its low 18 bits
		//and the sign / zero of the rest)
		s32 sc = 1 << rn(12), b[2];
		for (u32 j = 0; j < 2; j++)
			b[j] = (s32)((rn(64) - 32) << (17 + rn(8))) + (s32)rn(1024) - 512;
		for (u32 i = 0; i < 4; i++)
		{
			c[i][0] = cuts(b[0] + (s32)(i & 1) * sc, 25);
			c[i][1] = cuts(b[1] + (s32)(i >> 1) * sc, 25);
		}
	}
	else if (k < 4)
	{
		s32 sc = rn(4) ? 1 << rn(13) : (s32)rn(1 << 20);
		s32 bs = (s32)rn(1 << 17) - (1 << 16), bt = (s32)rn(1 << 17) - (1 << 16);
		if (!rn(8))
			bs *= 128, bt *= 128;
		bool ext = !rn(8);
		if (ext)
			sc = (s32)(1024u << GX_TC_FRAC >> rn(3)) - (s32)rn(3);
		bool d = rn(2);
		for (u32 i = 0; i < 4; i++)
		{
			c[i][0] = cuts(bs + (s32)(i & 1) * sc + (s32)rn(1 + sc / 4) * !ext + (d ? (s32)(i >> 1) * (sc >> 2) : 0), 25);
			c[i][1] = cuts(bt + (s32)(i >> 1) * sc + (s32)rn(1 + sc / 4) * !ext, 25);
		}
	}
	else if (k < 6)
	{
		u32 sh = rn(20);
		for (u32 i = 0; i < 4; i++)
			for (u32 j = 0; j < 2; j++)
				c[i][j] = cuts((s32)(rnd() ^ rnd() << 16), 25) >> sh;
	}
	else if (k == 6)
	{
		for (u32 i = 0; i < 4; i++)
			for (u32 j = 0; j < 2; j++)
				c[i][j] = rn(2) ? cuts((1 << 24) - (s32)rn(2), 25) : rn(2) ? -(1 << 24)
				                                                           : cuts((s32)(rnd() << 9), 25);
	}
	else
		for (u32 i = 0; i < 4; i++)
			for (u32 j = 0; j < 2; j++)
				c[i][j] = (s32)rn(1024) - 512;
}

//the words a slot's state cares about
static void slot_addrs(std::vector<u32>* a, bool tev, u32 maps)
{
	if (tev)
	{
		a->push_back(BP_GENMODE);
		for (u32 i = 0; i < 9; i++)
			a->push_back(BP_IND_MTX + i);
		for (u32 i = 0; i < 16; i++)
			a->push_back(BP_IND_CMD + i);
		a->push_back(BP_IND_SCALE0);
		a->push_back(BP_IND_SCALE0 + 1);
		a->push_back(BP_IND_REF);
		for (u32 i = 0; i < 8; i++)
			a->push_back(BP_TEV_ORDER + i);
		a->push_back(BP_FIELD_MODE);
	}
	for (u32 n = 0; n < 8; n++)
		if (maps >> n & 1)
			for (u32 r = BP_TX_MODE0; r <= BP_TX_TLUT; r += 4)
				a->push_back(BP_TX(r, n));
}

//the dut's input jobs : a state word , a coordinate word
struct job
{
	u32 kind;//0 bp , 1 coordinate , 2 wait for the slot to empty
	u32 slot, d, h;
	u32 i, last, prim, sm, quad;
	s32 tc[4][2];
};

struct slot_t
{
	gx_snap st;
	mdl_map mp[8];
	mdl_tev tv;
};

int main(int argc, char** argv)
{
	tb_args a;
	if (!tb_parse(&a, argc, argv))
		return 2;
	tb_rng r(a.seed);
	rng = &r;
	mdl_cfg cfg;
	mdl_cfg_default(&cfg);
	mdl* m = new mdl;
	mdl_init(m, &cfg, TA_RAM);
	//cd_v up in the reset's last clock : verilator 5.032 puts cb_rcv's bit after the reset's clear of it
	tb<Vcrl_tex_addr> t([](Vcrl_tex_addr* v) {
		v->bp_v = v->cd_v = 0;
		v->itx_v = v->cr_v = 0;
		v->tp_rdy = 0;
	});
	Vcrl_tex_addr* v = t.v;
	Vcrl_tex_addr___024root* rp = v->rootp;

	static slot_t sl[4];
	memset(sl, 0, sizeof(sl));
	bool loaded[4] = {};
	std::deque<job> jobs;
	std::deque<req> exp;//requests the dut has yet to make
	std::deque<req> tq;//requests made , their words not out yet
	std::deque<u32> fed;//quads in the dut (slot) , released in order
	u32 made[4] = {}, done[4] = {};//per slot : quads and requests made , quads released and requests done
	std::deque<std::pair<u64, u32>> itxq;//indirect texels due (clock , pixel texels index)
	std::vector<u32> itxd;
	std::deque<u64> crq;//credits due
	u32 fail = 0, quads = 0, nreq = 0, nind = 0, nwords = 0, ntri = 0, nlin = 0, nbad = 0, ntm = 0, nnop = 0, loads = 0;
	u32 cr_hold = 0, gap = 0;
	//a request's wait for its map's levels : the build under way , then its own (crl_tex_addr_lvl : 11 + 14 a level ,
	//11 levels at most) , w/ the map a request waits for built next
	u32 bwait = 0, bwmax = 0;
	const u32 bwlim = 2 * (11 + 14 * 11) + 8;
	//the indirect chain : steps , and the clocks it holds steps (issuing or draining) w/o a stop for a request that
	//can't leave
	u64 csteps = 0, cbusy = 0;
	u64 last_prog = 0;
	u32 tgmax = 0;
#define err(...)                                         \
	do                                                   \
	{                                                    \
		if (fail++ < 20 || a.verbose)                    \
		{                                                \
			printf("clk %llu : ", (unsigned long long)t.clk); \
			printf(__VA_ARGS__);                         \
			printf("\n");                                \
		}                                                \
	} while (0)

	//a state load and its quads at a time , queued ahead
	auto gen = [&]() {
		u32 s = rn(4);
		slot_t* S = &sl[s];
		std::vector<u32> ad;
		job j;
		memset(&j, 0, sizeof(j));
		j.kind = 2;
		j.slot = s;
		j.d = made[s];
		jobs.push_back(j);
		u32 what = !loaded[s] ? 3 : 1 + rn(3);//1 tev , 2 some maps , 3 all
		u32 maps = what & 2 ? (what == 3 ? 0xFF : rn(256)) : 0;
		if (what & 1)
			gen_tev(&S->st);
		for (u32 n = 0; n < 8; n++)
			if (maps >> n & 1)
				gen_map(&S->st, n);
		loaded[s] = true;
		slot_addrs(&ad, what & 1, maps);
		for (u32 i = ad.size(); i > 1; i--)
			std::swap(ad[i - 1], ad[rn(i)]);
		for (u32 i = 0; i < ad.size(); i++)
		{
			j.kind = 0;
			if (!rn(16))//header words and words for no one here
			{
				j.h = rn(2);
				static const u8 other[] = { 0x01, 0x20, 0x41, 0x45, 0x49, 0x60, 0x98, 0xB8, 0xC0, 0xE0, 0xF0, 0xFE };
				j.d = (j.h ? (u32)rn(64) : other[rn(sizeof(other))]) << 24 | (rnd() & 0xFFFFFF);
				jobs.push_back(j);
			}
			j.h = 0;
			j.d = ad[i] << 24 | (S->st.bp[ad[i]] & 0xFFFFFF);
			jobs.push_back(j);
		}
		loads++;
		mdl_tev_setup(&S->tv, &S->st);
		for (u32 n = 0; n < 8; n++)
			mdl_tex_setup(&S->mp[n], &S->st, n, m);
		u32 nq = 1 + rn(12);
		for (u32 q = 0; q < nq && quads < a.iters; q++)
		{
			gx_quad gq;
			memset(&gq, 0, sizeof(gq));
			u32 ntc = 1 + rn(8);
			for (u32 i = 0; i < ntc; i++)
				gen_tc(gq.tc[i]);
			if (!rn(4))//one coordinate for every stage
				for (u32 i = 1; i < ntc; i++)
					memcpy(gq.tc[i], gq.tc[0], sizeof(gq.tc[0]));
			gq.mask = rn(10) ? 1 + rn(15) : rn(2) ? 15
			                                      : 0;
			nnop += gq.mask == 0;
			std::vector<req> rs;
			rec = &rs;
			rec_n = 0;
			rec_nind = S->tv.nind;
			rec_slot = s;
			rec_quad = quads;
			gx_quad_out o;
			mdl_tev_shade(&S->tv, m, smp_rec, &gq, &o);
			for (u32 i = 0; i < rs.size(); i++)
			{
				rs[i].mp = S->mp[rs[i].mi];
				mk_words(&rs[i], &rs[i].mp);
				exp.push_back(rs[i]);
			}
			made[s] += 1 + rs.size();
			for (u32 i = 0; i < ntc; i++)
			{
				j.kind = 1;
				j.slot = s;
				j.i = i;
				j.last = i == ntc - 1;
				j.prim = rn(64);
				j.sm = gq.mask;
				j.quad = quads;
				memcpy(j.tc, gq.tc[i], sizeof(j.tc));
				jobs.push_back(j);
			}
			quads++;
		}
	};

	while (true)
	{
		while (jobs.size() < 64 && quads < a.iters)
			gen();
		if (jobs.empty() && exp.empty() && tq.empty() && itxq.empty())
			break;
		if (t.clk - last_prog > 200000)
		{
			err("stuck : %u requests to make , %u in flight , %u jobs", (u32)exp.size(), (u32)tq.size(), (u32)jobs.size());
			break;
		}
		//inputs
		v->bp_v = 0;
		v->bp_h = 0;
		v->cd_v = 0;
		bool cd_hold = false;
		if (!jobs.empty())
		{
			job* j = &jobs.front();
			if (j->kind == 2)
			{
				if (done[j->slot] == j->d)
				{
					jobs.pop_front();
					last_prog = t.clk;
				}
			}
			else if (j->kind == 0)
			{
				if (!r.pct(a.stall / 2))
				{
					v->bp_v = 1;
					v->bp_h = j->h;
					v->bp_slot = j->slot;
					v->bp_d = j->d;
				}
			}
			else if (gap)
				gap--;
			else
			{
				cd_hold = true;
				v->cd_v = 1;
				for (u32 p = 0; p < 4; p++)
					for (u32 c = 0; c < 2; c++)
						wset(v->cd_tc, (p * 2 + c) * 25, 25, (u32)j->tc[p][c]);
				v->cd_i = j->i;
				v->cd_last = j->last;
				v->cd_prim = j->prim;
				v->cd_slot = j->slot;
				v->cd_sm = j->sm;
			}
		}
		v->itx_v = 0;
		if (!itxq.empty() && itxq.front().first <= t.clk)
		{
			v->itx_v = 1;
			for (u32 p = 0; p < 4; p++)
				wset(v->itx_d, p * 24, 24, itxd[itxq.front().second + p]);
			itxq.pop_front();
		}
		//credits : late , sometimes held back a while
		if (cr_hold)
			cr_hold--;
		else if (!rn(400))
			cr_hold = rn(300);
		v->cr_v = 0;
		if (!cr_hold && !crq.empty() && crq.front() <= t.clk)
		{
			v->cr_v = 1;
			crq.pop_front();
		}
		v->tp_rdy = !r.pct(a.stall);
		v->eval();
		bool bp_f = v->bp_v, cd_f = cd_hold && v->cd_rdy;
		bool rq_f = rp->crl_tex_addr__DOT__rq_v && rp->crl_tex_addr__DOT__rq_take;
		bool tp_f = v->tp_v && v->tp_rdy;
		bool rel = rp->crl_tex_addr__DOT__u_plan__DOT__rel;
		csteps += rp->crl_tex_addr__DOT__u_plan__DOT__s_go;
		cbusy += rp->crl_tex_addr__DOT__u_plan__DOT__en && (rp->crl_tex_addr__DOT__u_plan__DOT__f_n || rp->crl_tex_addr__DOT__u_plan__DOT__s_go);
		if (rp->crl_tex_addr__DOT__rq_v && rp->crl_tex_addr__DOT__busy0)
		{
			if (++bwait == bwlim)
				err("a request waits %u clocks for its map's levels", bwlim);
			bwmax = std::max(bwmax, bwait);
		}
		else
			bwait = 0;
		if (v->idle && !tq.empty())
			err("idle w/ %u requests in flight", (u32)tq.size());
		if (tq.size() > tgmax && (tgmax = tq.size()) > TA_TAGS)
			err("%u tags in flight , %u at most", tgmax, TA_TAGS);
		//the request
		if (rq_f)
		{
			last_prog = t.clk;
			if (exp.empty())
				err("a request w/o one expected");
			else
			{
				req* e = &exp.front();
				u32 ms = rp->crl_tex_addr__DOT__rq_mi, sls = rp->crl_tex_addr__DOT__rq_slot;
				u32 ind = rp->crl_tex_addr__DOT__rq_ind, mk = rp->crl_tex_addr__DOT__rq_mask;
				bool bad = ms != e->mi || sls != e->slot || ind != e->ind || mk != e->mask;
				s32 got[4][2];
				for (u32 p = 0; p < 4; p++)
					for (u32 c = 0; c < 2; c++)
					{
						got[p][c] = cuts((s32)wget(rp->crl_tex_addr__DOT__rq_st, (p * 2 + c) * 25, 25), 25);
						bad |= got[p][c] != e->st[p][c];
					}
				if (bad)
				{
					err("request %u (quad %u) : map %u slot %u ind %u mask %X st %d %d %d %d , expected map %u slot %u ind %u mask %X st %d %d %d %d",
					    nreq, e->quad, ms, sls, ind, mk, got[0][0], got[0][1], got[3][0], got[3][1], e->mi, e->slot, e->ind, e->mask, e->st[0][0],
					    e->st[0][1], e->st[3][0], e->st[3][1]);
					for (u32 p = 0; p < 4 && a.verbose; p++)
						printf("  px %u : %d %d , expected %d %d\n", p, got[p][0], got[p][1], e->st[p][0], e->st[p][1]);
				}
				if (a.verbose)
					printf("clk %llu : request %u quad %u map %u ind %u mask %X , %u words\n", (unsigned long long)t.clk, nreq, e->quad, e->mi, e->ind, e->mask,
					       (u32)e->w.size());
				nreq++;
				nind += e->ind;
				tq.push_back(*e);
				exp.pop_front();
			}
		}
		//a tap word
		if (tp_f)
		{
			last_prog = t.clk;
			u32 c = v->tp_c;
			word g;
			memset(&g, 0, sizeof(g));
			g.keep = bits(c, 0, 1);
			g.two = bits(c, 1, 1);
			g.tm = bits(c, 2, 1);
			g.fmt = bits(c, 3, 4);
			g.f = bits(c, 7, 5);
			g.lin = bits(c, 12, 1);
			g.ok = bits(c, 13, 1);
			g.lv = bits(c, 14, 4);
			g.k = bits(c, 18, 1);
			g.last = bits(c, 19, 1);
			g.ind = bits(c, 20, 1);
			g.mi = bits(c, 21, 3);
			g.slot = bits(c, 24, 2);
			for (u32 i = 0; i < TA_PIPES; i++)
			{
				u32 b = i * 231;
				pxw* p = &g.p[i];
				p->pv = wget(v->tp_p, b + 230, 1);
				p->px = wget(v->tp_p, b + 228, 2);
				p->fu = wget(v->tp_p, b + 222, 6);
				p->fv = wget(v->tp_p, b + 216, 6);
				for (u32 j = 0; j < 4; j++)
				{
					u32 tb = b + j * 54;
					p->by[j] = wget(v->tp_p, tb, 3);
					p->bx[j] = wget(v->tp_p, tb + 3, 3);
					p->n[j] = wget(v->tp_p, tb + 6, 6);
					p->la2[j] = wget(v->tp_p, tb + 12, 21);
					p->la[j] = wget(v->tp_p, tb + 33, 21);
				}
			}
			if (a.verbose)
				printf("clk %llu : word slot %u map %u ind %u last %u k %u lv %u ok %u lin %u f %u fmt %u px %u/%u\n", (unsigned long long)t.clk, g.slot,
				       g.mi, g.ind, g.last, g.k, g.lv, g.ok, g.lin, g.f, g.fmt, g.p[0].px, g.p[0].pv);
			if (tq.empty())
				err("a tap word w/o a request");
			else
			{
				req* e = &tq.front();
				u32 wi = 0;
				while (wi < e->w.size() && e->w[wi].slot == 0xFFFFFFFF)
					wi++;
				if (wi >= e->w.size())
					err("request %u : more words than expected", e->quad);
				else
				{
					word* x = &e->w[wi];
					bool bad = g.slot != x->slot || g.mi != x->mi || g.ind != x->ind || g.last != x->last || g.k != x->k || g.ok != x->ok;
					if (x->mok)
						bad |= g.lv != x->lv || g.lin != x->lin || g.f != x->f || g.fmt != x->fmt || g.tm != x->tm || g.two != x->two || g.keep != x->keep;
					if (bad && x->mok && (a.verbose || fail < 20))
					{
						const mdl_map* mp = &e->mp;
						printf("  map : lod %d bias %d min %u mag %u lod %u .. %u nlev %u diag %u field %u\n", mdl_tex_lod(mp, e->st), mp->bias, mp->min, mp->mag,
						       mp->minlod, mp->maxlod, mp->nlev, mp->diag, mp->field);
						for (u32 p = 0; p < 4; p++)
							printf("  st %u : %d %d\n", p, e->st[p][0], e->st[p][1]);
					}
					if (bad)
						err("quad %u map %u word %u : slot %u map %u ind %u last %u k %u lv %u ok %u lin %u f %u fmt %u tm %u two %u keep %u , expected %u %u %u %u %u %u %u %u %u %u %u %u %u",
						    e->quad, e->mi, wi, g.slot, g.mi, g.ind, g.last, g.k, g.lv, g.ok, g.lin, g.f, g.fmt, g.tm, g.two, g.keep, x->slot, x->mi, x->ind,
						    x->last, x->k, x->lv, x->ok, x->lin, x->f, x->fmt, x->tm, x->two, x->keep);
					for (u32 i = 0; i < TA_PIPES; i++)
					{
						pxw *p = &g.p[i], *q = &x->p[i];
						bool pb = p->pv != q->pv || (x->ok && p->px != q->px);
						bool tb2 = false;
						if (q->pv && x->nt)
						{
							pb |= p->fu != q->fu || p->fv != q->fv;
							for (u32 j = 0; j < x->nt; j++)
							{
								tb2 |= p->la[j] != q->la[j] || p->n[j] != q->n[j] || p->bx[j] != q->bx[j] || p->by[j] != q->by[j];
								tb2 |= (x->two || x->tm) && p->la2[j] != q->la2[j];
							}
						}
						if (pb || tb2)
						{
							const mdl_map* mp = &e->mp;
							err("quad %u map %u (fmt %u %ux%u wrap %u %u tm %u) word %u k %u lv %u lin %u px %u : pv %u px %u fu %u fv %u , expected %u %u %u %u",
							    e->quad, e->mi, mp->fmt, mp->l[0].w, mp->l[0].h, mp->wrap_s, mp->wrap_t, mp->tmem, wi, x->k, x->lv, x->lin, q->px, p->pv,
							    p->px, p->fu, p->fv, q->pv, q->px, q->fu, q->fv);
							for (u32 j = 0; j < x->nt && (a.verbose || fail < 20); j++)
								printf("  tap %u : la %06X la2 %06X n %u bx %u by %u , expected %06X %06X %u %u %u\n", j, p->la[j], p->la2[j], p->n[j], p->bx[j],
								       p->by[j], q->la[j], q->la2[j], q->n[j], q->bx[j], q->by[j]);
						}
					}
					x->slot = 0xFFFFFFFF;
					nwords++;
					ntri += x->k;
					nlin += x->lin && !x->k && x->ok;
					nbad += !x->ok;
					ntm += x->tm && !x->k && x->ok;
				}
				if (g.last)
				{
					if (wi + 1 != e->w.size())
						err("quad %u map %u : %u words , expected %u", e->quad, e->mi, wi + 1, (u32)e->w.size());
					//the request's texel word : a credit back , an indirect one's texels to itx
					crq.push_back(t.clk + rn(rn(8) ? 8 : 120));
					if (e->ind)
					{
						u64 due = (itxq.empty() ? t.clk : std::max<u64>(t.clk, itxq.back().first)) + rn(rn(4) ? 6 : 80);
						itxq.push_back(std::make_pair(due, (u32)itxd.size()));
						for (u32 p = 0; p < 4; p++)
							itxd.push_back(e->it[p]);
					}
					done[e->slot]++;
					tq.pop_front();
				}
			}
		}
		t.tick();
		if (bp_f || cd_f)
		{
			job j = jobs.front();
			jobs.pop_front();
			if (cd_f)
			{
				if (j.last)
					fed.push_back(j.slot);
				if (!rn(3))
					gap = rn(rn(4) ? 3 : 40);
			}
		}
		if (rel)
		{
			if (fed.empty())
				err("a quad released w/o one in the dut");
			else
			{
				done[fed.front()]++;
				fed.pop_front();
			}
		}
	}
	for (u32 i = 0; i < 100 && !v->idle; i++)
	{
		v->bp_v = v->cd_v = v->itx_v = v->cr_v = 0;
		v->tp_rdy = 1;
		t.tick();
		v->eval();
	}
	if (!v->idle)
		err("not idle at the end");
	if (!exp.empty() || !tq.empty())
		err("%u requests not made , %u not done", (u32)exp.size(), (u32)tq.size());
	//a chain step is 9 clocks when the next one is ready (its components overlap the last one's drain) ; a lone step ,
	//or one waiting for its indirect texels , more : about 11.5 on these quads (13 + 1 w/o the overlap)
	if (csteps > 1000 && cbusy > csteps * 25 / 2)
		err("the chain takes %.2f clocks a step", (double)cbusy / csteps);
	printf("tex_addr: %u quads (%u w/o a mask) , %u state loads , %u requests (%u indirect) , %u words (%u bilinear , %u trilinear second , %u tmem , %u bad) , %llu clocks , %u tags in flight at most , level wait <= %u , %llu chain steps %.2f clocks a step : %u failures\n",
	       quads, nnop, loads, nreq, nind, nwords, nlin, ntri, ntm, nbad, (unsigned long long)t.clk, tgmax, bwmax, (unsigned long long)csteps,
	       csteps ? (double)cbusy / csteps : 0.0, fail);
	mdl_term(m);
	delete m;
	return fail != 0;
}
