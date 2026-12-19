//crl_skid : random words in w/ random gaps , random back pressure out ; every word comes out once , in order
#include "tb.h"
#include "Vcrl_skid.h"
#include <deque>

int main(int argc, char** argv)
{
	tb_args a;
	if (!tb_parse(&a, argc, argv))
		return 2;
	tb<Vcrl_skid> t;
	tb_rng r(a.seed);
	std::deque<u32> exp;
	u32 fail = 0, sent = 0, got = 0;
	u32 next = (u32)r.next() & 0xFFFFFF;
	bool hold = false;
	while (got < a.iters && t.clk < (u64)a.iters * 20)
	{
		//a word offered stays until taken (the stream rule)
		if (!hold && sent < a.iters && !r.pct(a.stall))
			hold = true;
		t.v->i_v = hold;
		t.v->i_d = next;
		t.v->o_rdy = !r.pct(a.stall);
		t.v->eval();
		bool in = hold && t.v->i_rdy, out = t.v->o_v && t.v->o_rdy;
		u32 od = t.v->o_d;
		t.tick();
		if (in)
		{
			exp.push_back(next);
			next = (u32)r.next() & 0xFFFFFF;
			hold = false;
			sent++;
		}
		if (out)
		{
			if (exp.empty() || exp.front() != od)
			{
				if (fail++ < 10)
					printf("word %u : %06x , expected %06x\n", got, od, exp.empty() ? 0 : exp.front());
			}
			if (!exp.empty())
				exp.pop_front();
			got++;
		}
	}
	if (got < a.iters)
		fail++;
	printf("common_skid: %u words , %llu clocks : %u failures\n", got, (unsigned long long)t.clk, fail);
	return fail != 0;
}
