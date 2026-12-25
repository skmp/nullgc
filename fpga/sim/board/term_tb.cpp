//term_sim : crl_de10_term (docs/fpga/BOARD.md 9) between a random avalon master that resets at random points (as
//crl_core does : its commands dropped mid wait , mid burst) and a model of the f2sdram port that checks the port's
//protocol : a waiting command held as it is till taken , a write burst's beats all sent before the next command ,
//beats sent while the terminator owns the port w/ no byte enabled , every write w/ bytes enabled the master's data .
//the master sees no read beat it did not ask for since its last reset , its beats in order ; the port drains
//  term_sim [--iters n] [--seed s] [--stall p] [-v]
#include "Vcrl_de10_term.h"
#include "tb.h"
#include <deque>

//TERM_64 : the dsp's port (AW 29 , DW 64) , a word is a u64 , not an array
#ifdef TERM_64
#define TW 2
#define TBE 0xFF
#define WD(x, i) (((u32*)&(x))[i])
#else
#define TW 4
#define TBE 0xFFFF
#define WD(x, i) ((x)[i])
#endif

typedef Vcrl_de10_term V;

static u32 tag(u32 a, u32 i)
{
	return (a & 0xFFFFFF) << 8 | i;
}
static u32 wdat(u32 a, u32 i, u32 w)
{
	return (a * 0x9E3779B1u) ^ (i * 0x85EBCA77u) ^ (w * 0xC2B2AE3Du);
}

int main(int argc, char** argv)
{
	tb_args a;
	a.iters = 200000;
	if (!tb_parse(&a, argc, argv))
		return 2;
	tb_rng r(a.seed);
	tb<V> t;
	V* v = t.v;
	u32 fails = 0, rsts = 0, rd_cmds = 0, wr_bursts = 0, beats_back = 0, drained_w = 0;
	auto fail = [&](const char* m) {
		if (fails++ < 10)
			printf("term_sim: clock %llu : %s\n", (unsigned long long)t.clk, m);
	};
	//master
	int mst = 0;//0 idle , 1 read waiting , 2 write burst
	u32 ma = 0, mn = 0, mk = 0;
	u16 mbe = 0;
	std::deque<u32> exp;
	//port
	bool pw = false;//last clock a command waited
	u32 pa = 0, pn = 0, prd = 0, pwr = 0;
	u32 bl = 0, ba = 0, bk = 0;//write burst beats left , its address , beat
	struct rb
	{
		u32 tag;
		u64 at;
	};
	std::deque<rb> rq;
	u32 rst_left = 0;
	bool quiet = false;
	u64 end = a.iters;
	for (u64 c = 0;; c++)
	{
		if (c == end)
			quiet = true;//no more resets or commands : the drain
		if (quiet && c > end + 4000)
			break;
		if (!quiet && !rst_left && r.pct(1) && r.pct(20))
		{
			rst_left = 1 + r.u32n(r.pct(50) ? 3 : 40);
			rsts++;
		}
		bool rst = rst_left != 0;
		if (rst_left)
			rst_left--;
		//the master's outputs (a reset master drives nothing)
		v->rst = rst;
		v->s_rd = v->s_wr = 0;
		v->s_be = 0;
		if (rst)
		{
			mst = 0;
			exp.clear();
		}
		else
		{
			if (mst == 0 && !quiet && r.pct(30))
			{
				ma = r.u32n(1 << 20) * 4;
				mn = 1 + r.u32n(r.pct(50) ? 4 : 32);
				mk = 0;
				mbe = (u16)(1 + r.u32n(TBE));
				mst = r.pct(50) ? 1 : 2;
			}
			v->s_a = ma;
			v->s_n = mn;
			if (mst == 1)
				v->s_rd = 1;
			if (mst == 2 && (mk == 0 || !r.pct(a.stall)))
			{
				v->s_wr = 1;
				v->s_be = mbe;
				for (int w = 0; w < TW; w++)
					WD(v->s_wd, w) = wdat(ma, mk, w);
			}
		}
		//the port's inputs
		v->m_wait = r.pct(a.stall);
		v->m_rv = 0;
		if (!rq.empty() && rq.front().at <= c && !r.pct(a.stall))
		{
			v->m_rv = 1;
			for (int w = 0; w < TW; w++)
				WD(v->m_rd_d, w) = w ? 0 : rq.front().tag;
			rq.pop_front();
		}
		v->eval();
		//the port's side
		bool cmd = v->m_rd || v->m_wr;
		if (v->m_rd && v->m_wr)
			fail("read and write at once");
		if (pw && bl == 0 && (!cmd || v->m_rd != prd || v->m_wr != pwr || v->m_a != pa || v->m_n != pn))
			fail("a waiting command changed or dropped");
		if (bl && v->m_rd)
			fail("a read inside a write burst");
		if (v->m_wr && v->m_be)
		{
			u32 a0 = bl ? ba : v->m_a, k = bl ? bk : 0;
			for (int w = 0; w < TW; w++)
				if (WD(v->m_wd, w) != wdat(a0, k, w))
					fail("write data");
		}
		if (v->m_wr && v->m_be == 0 && !v->m_wait)
			drained_w++;
		pw = cmd && v->m_wait && !(bl && v->m_wr);
		pa = v->m_a;
		pn = v->m_n;
		prd = v->m_rd;
		pwr = v->m_wr;
		if (cmd && !v->m_wait)
		{
			if (v->m_rd)
			{
				u64 at = c + 4 + r.u32n(40);
				for (u32 i = 0; i < v->m_n; i++)
					rq.push_back({ tag(v->m_a, i), at });
			}
			else if (bl)
			{
				bl--;
				bk++;
			}
			else
			{
				ba = v->m_a;
				bk = 1;
				bl = v->m_n - 1;
			}
			if (v->m_n == 0)
				fail("burst count 0");
		}
		//the master's side
		if (v->s_rv)
		{
			beats_back++;
			if (exp.empty())
				fail("a read beat the master did not ask for");
			else
			{
				if (WD(v->s_rd_d, 0) != exp.front())
					fail("read beat out of order");
				exp.pop_front();
			}
		}
		if (!rst && !v->s_wait)
		{
			if (mst == 1)
			{
				for (u32 i = 0; i < mn; i++)
					exp.push_back(tag(ma, i));
				rd_cmds++;
				mst = 0;
			}
			else if (mst == 2 && v->s_wr)
			{
				if (++mk == mn)
				{
					wr_bursts++;
					mst = 0;
				}
			}
		}
		t.tick();
	}
	//(the port ready : its random wait goes through)
	v->m_wait = 0;
	v->eval();
	if (v->s_wait)
		fail("still waiting after the drain");
	if (!exp.empty())
		fail("read beats the master asked for never came");
	if (!rq.empty() || bl)
		fail("the port not idle");
	printf("term_sim: %u resets , %u reads , %u write bursts , %u beats back , %u beats w/o bytes : %u failures\n",
	       rsts, rd_cmds, wr_bursts, beats_back, drained_w, fails);
	return fails != 0;
}
