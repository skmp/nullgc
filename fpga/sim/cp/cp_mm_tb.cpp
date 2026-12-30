//crl_cp_mm alone (docs/fpga/RTL.md 6.12) : random read bursts of 6 clients (1 - 63 beats , over 4 kb edges , a request may go
//away before its turn) , write bursts (1 - 32 beats , gaps between beats) over the same bytes , hold (no client asks in it , its
//go is low ; a write may wait) , on tb_ddr3 w/ random
//waitrequest . the requests reach the port in the order they are taken : a read's beats are the bytes as they were when it was
//taken , w/ its client's number . the port's rules are tb_ddr3's , idle is checked against what is on its way
//  cp_mm [--iters requests] [--seed s] [--stall p] : p both the clients' gaps and the waitrequest %
#include "tb.h"
#include "tb_ddr3.h"
#include "Vcrl_cp_mm.h"

#define NR 6
#define WIN 0x4000u//bytes : 4 pages , so the reads see the writes

struct beat
{
	u32 c, d[4];
};

int main(int argc, char** argv)
{
	tb_args a;
	if (!tb_parse(&a, argc, argv))
		return 2;
	tb<Vcrl_cp_mm> t([](Vcrl_cp_mm* v) {
		v->hold = 0;
		v->rq_v = 0;
		v->wq_v = 0;
		v->m_wait = 1;
		v->m_rv = 0;
	});
	Vcrl_cp_mm* v = t.v;
	tb_rng r(a.seed);
	tb_ddr3::cfg k;
	k.lat_min = 5 + r.u32n(20);
	k.lat_max = k.lat_min + r.u32n(150);
	k.wait_pct = a.stall;
	k.bw = r.pct(50) ? 1.0 : 0.6;
	k.seed = a.seed;
	tb_ddr3 d(k);
	std::vector<u8> mem(WIN + 0x1000);
	for (u32 i = 0; i < mem.size(); i++)
		mem[i] = (u8)r.next();
	d.wr(0x30000000, mem.data(), (u32)mem.size());
	std::deque<beat> exp;
	u32 fail = 0, taken = 0, wrs = 0, beats = 0, held = 0, w_left = 0, w_n = 0, w_a = 0, still = 0, idles = 0;
	bool wv = false;
	u32 ra[NR] = {}, rn[NR] = {}, rv = 0, wd[4] = {}, wbe = 0;
	while ((taken < a.iters || !exp.empty() || w_left || still < 100) && t.clk < (u64)a.iters * 4000 + 10000 && fail < 10)
	{
		bool more = taken < a.iters;
		for (u32 c = 0; c < NR; c++)
			if (!(rv >> c & 1) && more && !r.pct(50 + a.stall / 2))
			{
				rv |= 1u << c;
				rn[c] = r.pct(60) ? 1 + r.u32n(5) : 1 + r.u32n(63);
				ra[c] = r.u32n(WIN / 16) * 16;
			}
			else if (r.pct(1))//(go fell)
				rv &= ~(1u << c);
		if (!wv && !w_left && more && r.pct(6))
		{
			w_n = w_left = r.pct(40) ? 1 : 1 + r.u32n(32);
			w_a = r.u32n(4) * 0x1000 + r.u32n(257 - w_n) * 16;
		}
		if (!wv && w_left && !r.pct(a.stall))
		{
			wv = true;
			wbe = r.pct(60) ? 0xFFFF : (u32)r.next() & 0xFFFF;
			for (u32 i = 0; i < 4; i++)
				wd[i] = (u32)(r.next() >> 16);
		}
		if (held)
			held--;
		else if (r.pct(1) && more)
			held = 1 + r.u32n(60);
		tb_ddr3::out o;
		d.pre(&o);
		v->hold = held != 0;
		v->rq_v = (u8)(held ? 0 : rv);
		//(a client w/o a request , a writer w/o a beat : anything)
		VlWide<6> aw = {};
		u64 nw = 0;
		for (u32 c = 0; c < NR; c++)
		{
			u64 x = rv >> c & 1 ? ra[c] : (r.next() & 0xFFFFFF0);
			for (u32 b = 0; b < 28; b++)
				aw[(28 * c + b) / 32] |= (u32)(x >> b & 1) << ((28 * c + b) & 31);
			nw |= (u64)(rv >> c & 1 ? rn[c] : r.u32n(64)) << (6 * c);
		}
		for (u32 i = 0; i < 6; i++)
			v->rq_a[i] = aw[i];
		v->rq_n = nw;
		v->wq_v = wv;
		v->wq_a = wv ? w_a : (u32)r.next() & 0xFFFFFF0;
		v->wq_n = wv ? w_n : r.u32n(33);
		v->wq_be = wv ? wbe : (u16)r.next();
		for (u32 i = 0; i < 4; i++)
		{
			v->wq_d[i] = wv ? wd[i] : (u32)r.next();
			v->m_rd_d[i] = o.rd[i];
		}
		v->m_wait = o.wait;
		v->m_rv = o.rv;
		v->eval();
		if (v->rv_v)
		{
			beats++;
			if (exp.empty() || exp.front().c != v->rv_c || memcmp(exp.front().d, &v->rv_d[0], 16))
			{
				printf("clock %llu : client %u's beat %08x , expected client %d's %08x\n", (unsigned long long)t.clk, v->rv_c,
				       v->rv_d[0], exp.empty() ? -1 : (int)exp.front().c, exp.empty() ? 0 : exp.front().d[0]);
				fail++;
			}
			if (!exp.empty())
				exp.pop_front();
		}
		if (v->idle)
		{
			idles++;
			if (!exp.empty() || (w_left && w_left != w_n) || v->m_rd || v->m_wr)
			{
				printf("clock %llu : idle w/ something on its way\n", (unsigned long long)t.clk);
				fail++;
			}
		}
		u32 tk = v->rq_rdy & v->rq_v;
		if ((tk & (tk - 1)) || (tk && v->wq_rdy) || (held && v->wq_rdy && w_left == w_n))
		{
			printf("clock %llu : taken %02x , write %u , hold %u\n", (unsigned long long)t.clk, tk, v->wq_rdy, held);
			fail++;
		}
		if (v->wq_rdy && !wv)
		{
			printf("clock %llu : a write taken that isn't there\n", (unsigned long long)t.clk);
			fail++;
		}
		for (u32 c = 0; c < NR; c++)
			if (tk >> c & 1)
			{
				for (u32 i = 0; i < rn[c]; i++)
				{
					beat b;
					b.c = c;
					memcpy(b.d, &mem[ra[c] + 16 * i], 16);
					exp.push_back(b);
				}
				rv &= ~(1u << c);
				taken++;
			}
		if (wv && v->wq_rdy)
		{
			for (u32 i = 0; i < 16; i++)
				if (wbe >> i & 1)
					mem[w_a + 16 * (w_n - w_left) + i] = ((u8*)wd)[i];
			w_left--;
			wrs++;
			wv = false;
		}
		still = !more && exp.empty() && !w_left && !rv ? still + 1 : 0;
		if (!more)
			rv = 0;
		tb_ddr3::in p;
		p.rd = v->m_rd;
		p.wr = v->m_wr;
		p.a = v->m_a >> 4;
		p.n = v->m_n;
		p.be = v->m_be;
		memcpy(p.wd, &v->m_wd[0], 16);
		d.post(p);
		t.tick();
	}
	std::vector<u8> m2(mem.size());
	d.rd(0x30000000, m2.data(), (u32)m2.size());
	if (m2 != mem)
	{
		printf("the memory differs\n");
		fail++;
	}
	if (taken < a.iters || !exp.empty() || w_left || !v->idle)
	{
		printf("stuck : %u taken , %u beats to come , %u to write , idle %u\n", taken, (u32)exp.size(), w_left, v->idle);
		fail++;
	}
	fail += (u32)d.errs;
	printf("cp_mm: %u requests , %u beats , %u write beats , idle %u of %llu clocks : %u failures\n", taken, beats, wrs, idles,
	       (unsigned long long)t.clk, fail);
	return fail != 0;
}
