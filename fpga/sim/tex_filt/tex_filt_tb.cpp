//crl_tex_filt : texel groups in , texel words out , lockstep vs the model (docs/fpga/RTL.md 6.6) . two kinds of rounds :
//  dec : random lines , formats (all of them , bad ones too) , tmem or not , texel places , tlut formats and
//        contents , weights (extremes often) : every tap through mdl_tex_dec , every pixel through mdl_tex_lerp
//        (texel()'s two rows and column , then the 5-bit mip blend)
//  map : random maps from random TEX words (as mdl_fuzz's texture rounds) over random ram / tmem , random quads :
//        the bench is tex_addr + tex_l1 (mdl_tex_pick , lin_pos / lin_next , wrap / wrap1 , mdl_tex_addr , the line
//        bytes) and every request is compared w/ mdl_tex_sample
//requests go in tex_l1's word shapes : pixels 2 a word (or 1) , either pipe , levels k-major or pixel-major , rgba8
//words twice (hi 0 the ar groups , 1 the gb ones) , guest ram groups byte reversed (GUEST_FWD 0 , COMMANDS.md 3.3)
//or not , a round each ; indirect ones checked on itx too (its own order) . random gaps on the input , random back
//pressure on the output (w/ the output fifo) . the TLUT and the state words change between rounds (drained) ; after
//the last round nothing more may come out . CI14X2 isn't supported (r0) : skipped . the TLUT holds 4096 entries , the
//palette lines of tmem alias every 4096 (what the cp writes on tl_a)
#include "mdl.h"
#include "mdl_unit.h"
#include "tb.h"
#include "Vcrl_tex_filt.h"
#include <deque>
#include <type_traits>
#include <vector>

#ifndef TF_PIPES
#define TF_PIPES 2
#endif
#ifndef TF_FLG
#define TF_FLG 0//the output fifo (0 : none , o_rdy not looked at , the tev's credits)
#endif

template<std::size_t N>
static void wset(VlWide<N>& w, u32 pos, u32 wd, u64 v)
{
	for (u32 i = 0; i < wd; i++)
	{
		u32 b = pos + i;
		w[b >> 5] = (w[b >> 5] & ~(1u << (b & 31))) | (u32)((v >> i) & 1) << (b & 31);
	}
}
template<class I>
static typename std::enable_if<std::is_integral<I>::value>::type wset(I& w, u32 pos, u32 wd, u64 v)
{
	u64 m = (wd >= 64 ? ~0ull : (1ull << wd) - 1) << pos;
	w = (I)(((u64)w & ~m) | ((v << pos) & m));
}
template<std::size_t N>
static u32 wget(const VlWide<N>& w, u32 pos, u32 wd)
{
	u32 r = 0;
	for (u32 i = 0; i < wd; i++)
		r |= ((w[(pos + i) >> 5] >> ((pos + i) & 31)) & 1) << i;
	return r;
}

struct tap
{
	u64 g0, g1;//rgba8 : the ar group , the gb group
	u32 n;
};
struct pxw
{
	bool v;
	u32 pi, fu, fv;
	tap t[4];
};
struct word
{
	u32 slot, map, fmt, f;
	bool tm, ok, lin, k, last, ind, hi;
	pxw p[TF_PIPES];
};
struct expw
{
	bool ind;
	u8 c[4][4];
	u32 req, fmt, kind;
};
//a group as tex_l1 returns a guest ram one w/ GUEST_FWD 0 : group 3 - g of the reversed line , i.e. the bytes reversed
static u64 rev8(u64 v)
{
	return __builtin_bswap64(v);
}
//one pixel of one level , before packing
struct item
{
	u32 i, k, fu, fv;
	bool ok;
	tap t[4];
};

static u32 blk_wl(u32 f)
{
	return f == 0 || f == 8 || f == 1 || f == 9 || f == 2 || f == 14 ? 3 : 2;
}
static u32 blk_hl(u32 f)
{
	return f == 0 || f == 8 || f == 14 ? 3 : 2;
}
//the 8 byte group of the line that holds texel n (tex_l1's choice)
static u32 grp_of(u32 fmt, u32 n)
{
	switch (fmt)
	{
	case 0:
	case 8:
		return n >> 4;
	case 1:
	case 2:
	case 9:
		return n >> 3;
	case 14:
		return (n >> 5 & 1) * 2 + (n >> 2 & 1);
	default:
		return (n >> 2) & 7;
	}
}
static u64 grp(const u8* l, u32 g)
{
	u64 v = 0;
	for (u32 j = 0; j < 8; j++)
		v |= (u64)l[g * 8 + j] << (j * 8);
	return v;
}

struct bench
{
	tb<Vcrl_tex_filt> t;
	tb_rng r;
	tb_args a;
	mdl* m;
	u16 tlut[4096];
	u32 tst[4][8];//BP_TX_TLUT of each slot's map
	std::deque<word> in;
	std::deque<expw> ex, exi;//texel words , itx words
	bool fwd = true;//GUEST_FWD
	u32 fails = 0, reqs = 0, words = 0, outs = 0, itxs = 0, revs = 0;
	u64 cov[2][16] = {}, nz[2][16] = {}, tri = 0, two = 0;//requests by round kind and format , w/ a texel != 0 ; mip ; ci w/ both pipes
	bench(const tb_args& aa) : r(aa.seed), a(aa)
	{
		m = new mdl;
		mdl_cfg c;
		mdl_cfg_default(&c);
		mdl_init(m, &c, 4 << 20);
		for (auto& b : m->ram)
			b = (u8)r.next();
		for (u32 i = 0; i < MDL_TMEM; i++)
			m->tmem[i] = (u8)r.next();
		memset(tst, 0, sizeof(tst));
	}
	~bench()
	{
		mdl_term(m);
		delete m;
	}
	void idle()
	{
		auto* v = t.v;
		v->i_v = 0;
		v->tl_we = 0;
		v->bp_v = 0;
		v->o_rdy = 1;
		v->guest_fwd = fwd;
	}
	//the TLUT : all of it or a few entries ; tmem's palette lines w/ the entry 16 times (a tlut load) , 4 aliases
	void tlut_set(bool all)
	{
		u32 n = all ? 4096 : 1 + r.u32n(64);
		for (u32 j = 0; j < n; j++)
		{
			u32 e = all ? j : r.u32n(4096);
			u16 v = (u16)(r.pct(10) ? (r.pct(50) ? 0 : 0xFFFF) : r.next());
			tlut[e] = v;
			idle();
			t.v->tl_we = 1;
			t.v->tl_a = e;
			t.v->tl_d = v;
			t.tick();
			for (u32 al = 0; al < 4; al++)
				for (u32 i = 0; i < 16; i++)
				{
					u8* d = &m->tmem[0x80000 + (al * 4096 + e) * 32 + i * 2];
					d[0] = (u8)(v >> 8);
					d[1] = (u8)v;
				}
		}
		//a tlut load drops the model's tmem lines (its cache holds the bytes the map rounds compare w/)
		mdl_tc_drop(m, 1);
		idle();
		t.tick();
	}
	//state words : the TLUT words of a slot , w/ other BP words between them (ignored)
	void state_set(u32 slot)
	{
		for (u32 n = 0; n < 8; n++)
		{
			u32 v = (u32)r.next() & 0xFFFFFF;
			tst[slot][n] = v & 0xFFF;
			idle();
			t.v->bp_v = 1;
			t.v->bp_slot = slot;
			t.v->bp_d = (u32)BP_TX(BP_TX_TLUT, n) << 24 | v;
			t.tick();
			if (r.pct(30))
			{
				u32 ad;
				do
					ad = r.u32n(256);
				while ((ad & 0xDC) == 0x98);
				t.v->bp_d = ad << 24 | ((u32)r.next() & 0xFFFFFF);
				t.v->bp_slot = r.u32n(4);
				t.tick();
			}
		}
		idle();
		t.tick();
	}
	void map_tlut(mdl_map* mp, u32 slot, u32 map)
	{
		u32 tl = tst[slot][map];
		mp->tlut = 0x80000 + ((tl & 0x3FF) << 9);
		mp->tlut_fmt = (tl >> 10) & 3;
	}
	//pack a request's items into words (same k a word , 1 or PIPES pixels , random pipes)
	void pack(std::vector<item>& it, const word& h, bool kmajor)
	{
		std::vector<item> o;
		if (kmajor)
		{
			for (u32 k = 0; k < 2; k++)
				for (auto& x : it)
					if (x.k == k)
						o.push_back(x);
		}
		else
			o = it;
		size_t n0 = in.size();
		for (size_t i = 0; i < o.size();)
		{
			word w = h;
			w.k = o[i].k;
			w.ok = o[i].ok;
			w.last = false;
			for (u32 p = 0; p < TF_PIPES; p++)
				w.p[p].v = false;
			u32 np = TF_PIPES == 1 || r.pct(25) ? 1 : TF_PIPES;
			u32 p0 = r.u32n(TF_PIPES);
			for (u32 j = 0; j < np && i < o.size() && o[i].k == w.k; j++, i++)
			{
				pxw& p = w.p[(p0 + j) % TF_PIPES];
				p.v = true;
				p.pi = o[i].i;
				p.fu = o[i].fu;
				p.fv = o[i].fv;
				memcpy(p.t, o[i].t, sizeof(p.t));
			}
			in.push_back(w);
			if (h.fmt == 6)
			{
				//rgba8 : the gb word , the same payload
				in.back().hi = false;
				w.hi = true;
				in.push_back(w);
			}
		}
		if (in.size() == n0)
		{
			//a request w/o pixels : one empty word
			word w = h;
			w.k = false;
			w.ok = true;
			for (u32 p = 0; p < TF_PIPES; p++)
				w.p[p].v = false;
			w.hi = false;
			in.push_back(w);
			if (h.fmt == 6)
			{
				w.hi = true;
				in.push_back(w);
			}
		}
		in.back().last = true;
		if (h.fmt == 6)
			in[in.size() - 2].last = true;
		for (size_t i = n0; i < in.size(); i++)
		{
			u32 np = 0;
			for (u32 p = 0; p < TF_PIPES; p++)
				np += in[i].p[p].v;
			two += np > 1 && in[i].lin && (h.fmt == 8 || h.fmt == 9);
		}
		tri += h.f != 0;
		//unused taps of a word carry junk (the dut must not look at them)
		for (size_t i = n0; i < in.size(); i++)
			for (u32 p = 0; p < TF_PIPES; p++)
			{
				pxw& x = in[i].p[p];
				if (!x.v)
				{
					x.pi = r.u32n(4);
					x.fu = r.u32n(64), x.fv = r.u32n(64);
					for (u32 j = 0; j < 4; j++)
						x.t[j] = { r.next(), r.next(), r.u32n(64) };
				}
				else if (!in[i].lin)
					for (u32 j = 1; j < 4; j++)
						x.t[j] = { r.next(), r.next(), r.u32n(64) };
			}
	}
	u32 rw()//a weight , the ends often
	{
		u32 c = r.u32n(8);
		return c == 0 ? 0 : c == 1 ? 63
		                           : r.u32n(64);
	}
	//dec round : one request of random groups
	void req_dec(u32 slot)
	{
		static const u8 fm[] = { 0, 1, 2, 3, 4, 5, 6, 8, 9, 14, 7, 11, 12, 13, 15 };
		word h;
		memset(&h, 0, sizeof(h));
		h.slot = slot;
		h.map = r.u32n(8);
		h.fmt = fm[r.pct(95) ? r.u32n(10) : 10 + r.u32n(5)];
		h.tm = r.pct(40);
		h.lin = r.pct(70);
		h.ind = r.pct(15);
		u32 f = r.pct(40) ? 0 : r.pct(20) ? 31
		                                  : 1 + r.u32n(31);
		h.f = f;
		mdl_map mp;
		memset(&mp, 0, sizeof(mp));
		mp.fmt = h.fmt;
		mp.tmem = h.tm;
		map_tlut(&mp, slot, h.map);
		u32 mask = r.pct(2) ? 0 : 1 + r.u32n(15);
		bool ok[2] = { !r.pct(5), !r.pct(5) };
		std::vector<item> it;
		expw e;
		memset(&e, 0, sizeof(e));
		e.ind = h.ind;
		e.req = reqs;
		e.fmt = h.fmt;
		e.kind = 0;
		u32 wl = blk_wl(h.fmt), hl = blk_hl(h.fmt);
		for (u32 i = 0; i < 4; i++)
		{
			if (!(mask >> i & 1))
				continue;
			u32 lv[2][4];
			for (u32 k = 0; k < (f ? 2u : 1u); k++)
			{
				item x;
				x.i = i;
				x.k = k;
				x.fu = rw();
				x.fv = rw();
				x.ok = ok[k];
				u8 p[4][4];
				for (u32 j = 0; j < 4; j++)
				{
					u8 l[32], l2[32];
					bool flat = r.pct(10);
					for (u32 b = 0; b < 32; b++)
						l[b] = flat ? (u8)(r.pct(50) ? 0 : 0xFF) : (u8)r.next(), l2[b] = (u8)r.next();
					mdl_taddr ta;
					memset(&ta, 0, sizeof(ta));
					ta.bx = r.u32n(1 << wl);
					ta.by = r.u32n(1 << hl);
					ta.n = ta.by << wl | ta.bx;
					ta.tm = h.tm;
					ta.ok = x.ok;
					u32 g = grp_of(h.fmt, ta.n);
					x.t[j] = { grp(l, g), grp(l2, g), ta.n };
					if (x.ok)
						mdl_tex_dec(m, &mp, &ta, ta.bx, ta.by, l, l2, p[j]);
					else
						memset(p[j], 0, 4);
				}
				for (u32 c = 0; c < 4; c++)
					lv[k][c] = h.lin ? mdl_tex_lerp(mdl_tex_lerp(p[0][c], p[1][c], x.fu, 6), mdl_tex_lerp(p[2][c], p[3][c], x.fu, 6), x.fv, 6) : p[0][c];
				it.push_back(x);
			}
			for (u32 c = 0; c < 4; c++)
				e.c[i][c] = (u8)(f ? mdl_tex_lerp(lv[0][c], lv[1][c], f, 5) : lv[0][c]);
		}
		pack(it, h, r.pct(50));
		ex.push_back(e);
		if (e.ind)
			exi.push_back(e);
		reqs++;
	}
	//map round : one map , requests of random quads , the bench as tex_addr + tex_l1
	void map_new(gx_snap* st, u32 n, mdl_map* mp, u32 slot)
	{
		static const u8 fm[] = { 0, 1, 2, 3, 4, 5, 6, 8, 9, 14, 7, 11, 15 };
		u32 rsz = (u32)m->ram.size();
		memset(st, 0, sizeof(*st));
		u32 fmt = fm[r.pct(95) ? r.u32n(10) : 10 + r.u32n(3)];
		u32 w = r.u32n(8) ? 1 + r.u32n(r.u32n(4) ? 64 : 300) : 1 << r.u32n(8), hh = r.u32n(8) ? 1 + r.u32n(r.u32n(4) ? 64 : 300) : 1 << r.u32n(8);
		u32 bias = r.u32n(4) ? r.u32n(64) - 32 : r.u32n(256);
		u32 m0 = r.u32n(4) | r.u32n(4) << 2 | r.u32n(2) << 4 | r.u32n(8) << 5 | r.u32n(2) << 8 | (bias & 0xFF) << 9;
		u32 lo = r.u32n(4) ? 0 : r.u32n(160), hi = r.u32n(3) ? r.u32n(176) : 0xFF;
		u32 tm = r.u32n(3) == 0;
		u32 pa = r.u32n(8) ? r.u32n(rsz) & ~31u : rsz - (r.u32n(64) << 5);
		st->bp[BP_TX(BP_TX_MODE0, n)] = m0;
		st->bp[BP_TX(BP_TX_MODE1, n)] = lo | hi << 8;
		st->bp[BP_TX(BP_TX_IMAGE0, n)] = (w - 1) | (hh - 1) << 10 | fmt << 20;
		st->bp[BP_TX(BP_TX_IMAGE1, n)] = r.u32n(0x8000) | tm << 21;
		st->bp[BP_TX(BP_TX_IMAGE2, n)] = r.u32n(0x8000);
		st->bp[BP_TX(BP_TX_IMAGE3, n)] = pa >> 5;
		st->bp[BP_TX(BP_TX_TLUT, n)] = tst[slot][n];
		st->bp[BP_FIELD_MODE] = r.u32n(4);
		mdl_tex_setup(mp, st, n, m);
	}
	void req_map(const mdl_map* mp, u32 slot, u32 n)
	{
		s32 c[4][2];
		s32 sc = r.u32n(4) ? 1 << r.u32n(12) : (s32)r.u32n(1 << 20);
		s32 bs = (s32)r.u32n(1 << 17) - (1 << 16), bt = (s32)r.u32n(1 << 17) - (1 << 16);
		if (!r.u32n(8))
			bs *= 128, bt *= 128;
		u32 ext = r.u32n(16);
		for (u32 i = 0; i < 4; i++)
		{
			c[i][0] = bs + (s32)(i & 1) * sc + (s32)r.u32n(1 + sc / 4);
			c[i][1] = bt + (s32)(i >> 1) * sc + (s32)r.u32n(1 + sc / 4);
			if (ext == 2)
				c[i][0] = i == 1 ? (1 << 24) - 1 : -(1 << 24), c[i][1] = bt;
			else if (!ext)
				for (u32 j = 0; j < 2; j++)
					c[i][j] = r.u32n(2) ? cuts((1 << 24) - (s32)r.u32n(2), 25) : cuts((s32)((u32)r.next() << 9), 25);
		}
		u32 mask = r.pct(2) ? 0 : 1 + r.u32n(15);
		word h;
		memset(&h, 0, sizeof(h));
		h.slot = slot;
		h.map = n;
		h.fmt = mp->fmt;
		h.tm = mp->tmem;
		h.ind = r.pct(15);
		u32 l0, l1, f;
		h.lin = mdl_tex_pick(mp, c, &l0, &l1, &f);
		h.f = f;
		std::vector<item> it;
		for (u32 i = 0; i < 4; i++)
		{
			if (!(mask >> i & 1))
				continue;
			s32 s = c[i][0] >> 1, tt = c[i][1] >> 1;
			for (u32 k = 0; k < (f ? 2u : 1u); k++)
			{
				u32 l = l0 + k, w = mp->l[l].w, hh = mp->l[l].h;
				u32 x[2], y[2];
				item it1;
				it1.i = i;
				it1.k = k;
				if (!h.lin)
				{
					x[0] = x[1] = mdl_tex_wrap(s >> (l + GX_TC_FRAC - 1), w, mp->wrap_s);
					y[0] = y[1] = mdl_tex_wrap(tt >> (l + GX_TC_FRAC - 1), hh, mp->wrap_t);
					it1.fu = r.u32n(64), it1.fv = r.u32n(64);//nearest : junk weights
				}
				else
				{
					s32 u = k ? mdl_tex_lin_next(s, l0, mp->l[l0].w, mp->wrap_s) : mdl_tex_lin_pos(s, l);
					s32 v = k ? mdl_tex_lin_next(tt, l0, mp->l[l0].h, mp->wrap_t) : mdl_tex_lin_pos(tt, l);
					it1.fu = u & 63;
					it1.fv = v & 63;
					x[0] = mdl_tex_wrap(u >> 6, w, mp->wrap_s);
					x[1] = mdl_tex_wrap1(u >> 6, x[0], w, mp->wrap_s);
					y[0] = mdl_tex_wrap(v >> 6, hh, mp->wrap_t);
					y[1] = mdl_tex_wrap1(v >> 6, y[0], hh, mp->wrap_t);
				}
				for (u32 j = 0; j < 4; j++)
				{
					mdl_taddr ta;
					mdl_tex_addr(mp, l, x[j & 1], y[j >> 1], &ta);
					it1.ok = ta.ok;
					u8 l1b[32] = {}, l2b[32] = {};
					if (ta.ok)
					{
						const u8* s1 = ta.tm ? &m->tmem[ta.a & MDL_TMEM_MASK & ~31u] : &m->ram[ta.a & ~31u];
						memcpy(l1b, s1, 32);
						if (ta.two)
							memcpy(l2b, ta.tm ? &m->tmem[ta.a2 & MDL_TMEM_MASK & ~31u] : &m->ram[ta.a2 & ~31u], 32);
					}
					u32 g = grp_of(mp->fmt, ta.n);
					it1.t[j] = { grp(l1b, g), grp(l2b, g), ta.n };
				}
				it.push_back(it1);
			}
		}
		pack(it, h, r.pct(50));
		expw e;
		memset(&e, 0, sizeof(e));
		e.ind = h.ind;
		e.req = reqs;
		e.fmt = h.fmt;
		e.kind = 1;
		mdl_tex_sample(m, mp, c, mask, e.c);
		ex.push_back(e);
		if (e.ind)
			exi.push_back(e);
		reqs++;
	}
	void drive(const word& w)
	{
		auto* v = t.v;
		v->i_v = 1;
		v->i_hi = w.hi;
		v->i_slot = w.slot;
		v->i_map = w.map;
		v->i_fmt = w.fmt;
		v->i_tm = w.tm;
		v->i_ok = w.ok;
		v->i_lin = w.lin;
		v->i_k = w.k;
		v->i_f = w.f;
		v->i_last = w.last;
		v->i_ind = w.ind;
		for (u32 p = 0; p < TF_PIPES; p++)
		{
			const pxw& x = w.p[p];
			wset(v->i_pv, p, 1, x.v);
			wset(v->i_pi, p * 2, 2, x.pi);
			wset(v->i_fu, p * 6, 6, x.fu);
			wset(v->i_fv, p * 6, 6, x.fv);
			for (u32 j = 0; j < 4; j++)
			{
				u32 q = p * 4 + j;
				u64 g = w.hi ? x.t[j].g1 : x.t[j].g0;
				wset(v->i_g, q * 64, 64, fwd || w.tm ? g : rev8(g));
				wset(v->i_n, q * 6, 6, x.t[j].n);
			}
		}
	}
	//run until every word went in and every request came out
	void run()
	{
		u32 quiet = 0;
		while (!in.empty() || !ex.empty() || !exi.empty())
		{
			idle();
			auto* v = t.v;
			bool give = !in.empty() && !r.pct(a.stall);
			if (give)
				drive(in.front());
			v->o_rdy = !TF_FLG || !r.pct(a.stall);
			v->eval();
			bool took = give && v->i_rdy;
			bool got = v->o_v && v->o_rdy;
			if (got)
			{
				if (ex.empty())
				{
					if (fails++ < 10)
						printf("tex_filt: an output w/o a request\n");
				}
				else
				{
					expw e = ex.front();
					ex.pop_front();
					outs++;
					cov[e.kind][e.fmt]++;
					for (u32 i = 0; i < 16; i++)
						if (e.c[i >> 2][i & 3])
						{
							nz[e.kind][e.fmt]++;
							break;
						}
					bool bad = v->o_ind != e.ind;
					for (u32 i = 0; i < 4; i++)
						for (u32 c = 0; c < 4; c++)
							bad |= wget(v->o_d, i * 32 + c * 8, 8) != e.c[i][c];
					if (bad && fails++ < 10)
					{
						printf("tex_filt: request %u (%s , fmt %u) ind %u/%u :", e.req, e.kind ? "map" : "dec", e.fmt, (u32)v->o_ind, (u32)e.ind);
						for (u32 i = 0; i < 4; i++)
							printf(" %08x/%02x%02x%02x%02x", wget(v->o_d, i * 32, 32), e.c[i][3], e.c[i][2], e.c[i][1], e.c[i][0]);
						printf("\n");
					}
				}
			}
			itx_chk();
			t.tick();
			if (took)
			{
				in.pop_front();
				words++;
			}
			quiet = took || got || v->itx_v ? 0 : quiet + 1;
			if (quiet > 2000)
			{
				printf("tex_filt: stuck , %zu words in , %zu requests out left\n", in.size(), ex.size());
				fails++;
				in.clear();
				ex.clear();
				exi.clear();
				break;
			}
		}
		idle();
	}
	//itx : the indirect requests in order , 4 pixels of {a , b , g} , a high (the bytes ind_px reads , it[3] it[2] it[1])
	void itx_chk()
	{
		auto* v = t.v;
		if (!v->itx_v)
			return;
		if (exi.empty())
		{
			if (fails++ < 10)
				printf("tex_filt: itx w/o an indirect request\n");
			return;
		}
		expw e = exi.front();
		exi.pop_front();
		itxs++;
		bool bad = false;
		for (u32 i = 0; i < 4; i++)
			bad |= wget(v->itx_d, i * 24, 8) != e.c[i][1] || wget(v->itx_d, i * 24 + 8, 8) != e.c[i][2] || wget(v->itx_d, i * 24 + 16, 8) != e.c[i][3];
		if (bad && fails++ < 10)
		{
			printf("tex_filt: itx of request %u :", e.req);
			for (u32 i = 0; i < 4; i++)
				printf(" %06x/%02x%02x%02x", wget(v->itx_d, i * 24, 24), e.c[i][3], e.c[i][2], e.c[i][1]);
			printf("\n");
		}
	}
	//the end : every itx came , and nothing more comes out
	void drain()
	{
		for (u32 i = 0; i < 64; i++)
		{
			idle();
			t.v->eval();
			if ((t.v->o_v || t.v->itx_v) && fails++ < 10)
				printf("tex_filt: output after the last request (o_v %u , itx_v %u)\n", (u32)t.v->o_v, (u32)t.v->itx_v);
			t.tick();
		}
		if (!exi.empty() && fails++ < 10)
			printf("tex_filt: %zu itx words missing\n", exi.size());
	}
};

int main(int argc, char** argv)
{
	tb_args a;
	if (!tb_parse(&a, argc, argv))
		return 2;
	bench b(a);
	b.idle();
	b.tlut_set(true);
	for (u32 s = 0; s < 4; s++)
		b.state_set(s);
	u32 rounds = a.iters;
	for (u32 it = 0; it < rounds; it++)
	{
		if (b.r.pct(5))
			b.tlut_set(b.r.pct(20));
		u32 slot = b.r.u32n(4);
		if (b.r.pct(10))
			b.state_set(slot);
		b.fwd = b.r.pct(50);
		b.revs += !b.fwd;
		if (it & 1)
		{
			gx_snap st;
			mdl_map mp;
			u32 n = b.r.u32n(8);
			b.map_new(&st, n, &mp, slot);
			if (mp.fmt == 10)
				continue;
			for (u32 q = 0; q < 16; q++)
				b.req_map(&mp, slot, n);
		}
		else
			for (u32 q = 0; q < 16; q++)
				b.req_dec(slot);
		b.run();
	}
	if (a.verbose)
		for (u32 k = 0; k < 2; k++)
		{
			printf("%s requests by format (w/ a texel != 0) :", k ? "map" : "dec");
			for (u32 f = 0; f < 16; f++)
				if (b.cov[k][f])
					printf(" %u:%llu(%llu)", f, (unsigned long long)b.cov[k][f], (unsigned long long)b.nz[k][f]);
			printf("\n");
		}
	b.drain();
	printf("tex_filt: %u rounds w/ reversed ram groups , ", b.revs);
	printf("%llu mip requests , %llu bilinear ci words w/ two pixels\n", (unsigned long long)b.tri, (unsigned long long)b.two);
	printf("tex_filt: %u rounds , %u requests , %u words , %u out , %u itx , %llu clocks , seed %u , stall %u : %u failures\n", rounds, b.reqs,
	       b.words, b.outs, b.itxs, (unsigned long long)b.t.clk, a.seed, a.stall, b.fails);
	return b.fails != 0;
}
