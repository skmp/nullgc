//tb_ddr3 (fpga/sim/tb_ddr3.h) on its own : a c master w/ random read and write bursts (avalon rules : a burst's
//address held , reads w/o back pressure) against a shadow memory ; every read beat must be the shadow's bytes as
//they were when the read was taken , beats in order , and the port's rules unbroken
#include "tb_ddr3.h"
#include <map>

//xorshift64* (as tb.h's , which needs verilator)
struct rng
{
	u64 s;
	explicit rng(u64 seed) : s(seed * 0x9E3779B97F4A7C15ull + 1)
	{
	}
	u64 next()
	{
		s ^= s >> 12;
		s ^= s << 25;
		s ^= s >> 27;
		return s * 0x2545F4914F6CDD1Dull;
	}
	u32 u32n(u32 n)
	{
		return (u32)((next() >> 32) % n);
	}
	bool pct(u32 p)
	{
		return u32n(100) < p;
	}
};

int main(int argc, char** argv)
{
	struct
	{
		u32 iters = 20000, seed = 1, stall = 25;
		bool verbose = false;
	} a;
	for (int k = 1; k < argc; k++)
	{
		if (!strcmp(argv[k], "-v"))
			a.verbose = true;
		else if (k + 1 < argc && !strcmp(argv[k], "--iters"))
			a.iters = (u32)strtoul(argv[++k], 0, 0);
		else if (k + 1 < argc && !strcmp(argv[k], "--seed"))
			a.seed = (u32)strtoul(argv[++k], 0, 0);
		else if (k + 1 < argc && !strcmp(argv[k], "--stall"))
			a.stall = (u32)strtoul(argv[++k], 0, 0);
		else
		{
			fprintf(stderr, "usage: %s [--iters n] [--seed s] [--stall pct] [-v]\n", argv[0]);
			return 1;
		}
	}
	tb_ddr3::cfg c;
	c.lat_min = 20;
	c.lat_max = 200;
	c.wait_pct = a.stall;
	c.bw = 0.75;
	c.seed = a.seed;
	tb_ddr3 d(c);
	rng r(a.seed);
	std::map<u64, u8> sh;//the shadow : bytes written
	std::deque<std::vector<u8>> exp;//the beats owed , in order
	u32 fails = 0, nb = 0;
	//the master : a burst being issued
	tb_ddr3::in i;
	memset(&i, 0, sizeof(i));
	u32 left = 0;
	bool fresh = true;
	for (u64 clk = 0; nb < a.iters || !exp.empty() || left; clk++)
	{
		tb_ddr3::out o;
		d.pre(&o);
		if (o.rv)
		{
			if (exp.empty() || memcmp(exp.front().data(), o.rd, 16))
			{
				if (fails++ < 10)
					printf("ddr3_tb: clock %llu : a read beat differs\n", (unsigned long long)clk);
			}
			if (!exp.empty())
				exp.pop_front();
		}
		if (!left && nb < a.iters && r.pct(70))
		{
			bool w = r.pct(50);
			u32 n = 1 + r.u32n(32);
			u32 wa = 0x3000000 + r.u32n(512) * 16;//a 128 kb window : reads hit earlier writes
			if ((wa & 0xFF) + n > 0x100)
				n = 0x100 - (wa & 0xFF);
			i.rd = !w;
			i.wr = w;
			i.a = wa;
			i.n = n;
			left = n;
			nb++;
		}
		//a write beat's data is held while it waits
		if (i.wr && fresh)
		{
			for (u32 k = 0; k < 4; k++)
				i.wd[k] = (u32)r.next();
			i.be = (u16)r.next();
		}
		fresh = false;
		d.post(i);
		if ((i.rd || i.wr) && !o.wait)
		{
			if (i.rd)
			{
				for (u32 b = 0; b < i.n; b++)
				{
					std::vector<u8> v(16);
					for (u32 k = 0; k < 16; k++)
					{
						auto it = sh.find(((u64)(i.a + b) << 4) + k);
						v[k] = it == sh.end() ? 0xA5 : it->second;
					}
					exp.push_back(v);
				}
				left = 0;
				i.rd = false;
			}
			else
			{
				u64 ba = (u64)(i.a + i.n - left) << 4;
				for (u32 k = 0; k < 16; k++)
					if (i.be >> k & 1)
						sh[ba + k] = (u8)(i.wd[k / 4] >> (k % 4 * 8));
				if (!--left)
					i.wr = false;
				fresh = true;
			}
		}
		if (clk > 100000000ull)
			break;
	}
	fails += (u32)d.errs + (u32)exp.size();
	if (a.verbose)
		d.stats("ddr3_tb");
	printf("ddr3_tb: %u bursts , %llu clocks : %u failures\n", nb, (unsigned long long)d.now, fails);
	return fails ? 1 : 0;
}
