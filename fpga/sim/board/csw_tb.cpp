//csw_sim : crl_de10_csw (docs/fpga/BOARD.md 9.4) w/ a model of the clock control block it drives : two pll outputs
//(75 and 105 MHz , free running , random phases) into a clkselect (the selected input , a select change cuts or
//stretches a phase : not glitch free) then a clkena (its enable register loads ena on the mux output's falling edge ,
//the output is the mux and the register) , and a model of the f2sdram terminator's quiet bit (busy for a random number
//of core clocks after the reset comes , only counting while the gated clock runs) . the CLK register's select moves at
//random times , also mid switch . checked : the clkselect never moves while the gate is open ; every output pulse and
//gap is at least the faster clock's half period (no runt) ; the gate closes only w/ quiet seen for 2 50 MHz clocks and
//the reset asked ; the reset is asked before the gate closes and held for >= 8 clocks of the new clock after it opens ;
//busy while a switch runs ; after the last request the running clock is the one asked , the gate open , no reset , and
//the output's period the selected clock's
//CSW_HDMI : clk_hdmi's (a 2 bit select : 0 148.5 MHz , 1 and 3 27 , its bits sometimes a clock apart , crl_de10's u_vcsw and its waits ; the quiet bit is the ADV7513 powered down : up
//0.3 - 0.6 ms after the reset came , down after it went)
//  csw_sim [--iters n] [--seed s] [-v]
#include "Vcrl_de10_csw.h"
#include "tb.h"

int main(int argc, char** argv)
{
	tb_args a;
	a.iters = 300;
	if (!tb_parse(&a, argc, argv))
		return 2;
	tb_rng r(a.seed);
	VerilatedContext* ctx = new VerilatedContext;
	Vcrl_de10_csw* v = new Vcrl_de10_csw(ctx);
	u32 fails = 0, nsw = 0, nreq = 0;
	u64 t = 0;
	auto fail = [&](const char* m) {
		if (fails++ < 10)
			printf("csw_sim: %llu ps : %s\n", (unsigned long long)t, m);
	};
	//ps : half periods ; the next edge of each
#ifdef CSW_HDMI
	const u64 H50 = 10000, H[2] = { 3367, 18519 };
	const bool adv = true;
#else
	const u64 H50 = 10000, H[2] = { 6667, 4762 };
	const bool adv = false;
#endif
	const u64 HM = H[0] < H[1] ? H[0] : H[1];
	u64 adv_at = ~0ull;
	u64 n50 = 0, nc[2] = { 1000 + r.u32n((u32)H[0] - 1000), 1000 + r.u32n((u32)H[1] - 1000) };
	bool c50 = false, cc[2] = { false, false };
	bool m = false, en = true, o = false;//the mux , the enable register , the output
	u64 o_edge = 0;//the output's last edge
	u32 o_since_open = 0;//output rising edges since the gate opened
	bool gate_open_seen = true;
	//the terminator : busy core clocks left after the reset came
	bool q = !adv;
	u32 qleft = 0;
	bool rq_p = false;
	u64 q_at = 0;
	//the request
	u32 want = 0, want0 = 0;
	auto code = [](u32 m) { return m == 2 ? 3u : m; };
	u64 next_req = 200000;
	u32 reqs_left = a.iters;
	v->clk = 0;
	v->sel_a = 0;
	v->quiet_a = q;
	v->eval();
	u64 last_period = 0, prev_rise = 0;
	for (u64 step = 0;; step++)
	{
		//the earliest edge
		u64 te = n50;
		te = nc[0] < te ? nc[0] : te;
		te = nc[1] < te ? nc[1] : te;
		t = te;
		u32 sel = v->sel;
		bool ena = v->ena;
		bool e50 = n50 == t;
		if (nc[0] == t)
			cc[0] = !cc[0], nc[0] += H[0];
		if (nc[1] == t)
			cc[1] = !cc[1], nc[1] += H[1];
		if (e50)
		{
			c50 = !c50;
			n50 += H50;
			if (c50)
			{
				//inputs before the edge : the request , the quiet bit
				if (reqs_left && t >= next_req)
				{
					want0 = want;
					want = !adv ? want ^ 1 : (want + 1 + r.u32n(2)) % 3;
					reqs_left--;
					nreq++;
					next_req = t + (r.pct(30) ? r.u32n(400000) : 1000000 + r.u32n(3000000)) * (adv ? 400ull : 1);
				}
				//(3 for 2 ; a bit of it earlier than the other)
				v->sel_a = code(want0) ^ ((code(want0) ^ code(want)) & (r.pct(50) ? 1 : 2));
				want0 = want;
				v->quiet_a = q;
				v->clk = 1;
				v->eval();
				v->clk = 0;
				v->eval();
				//the dut's outputs moved
				if (v->sel != sel && en)
					fail("the clkselect moved w/ the gate open");
				if (v->sel != sel)
					nsw++;
				if (ena && !v->ena)
				{
					if (!q || t - q_at < 2 * 2 * H50)
						fail("the gate closed w/o the quiet bit seen");
					if (!v->rq)
						fail("the gate closed w/o the reset asked");
				}
				if (rq_p && !v->rq && o_since_open < 8)
					fail("the reset released < 8 clocks after the gate opened");
				if (!v->busy && (v->rq || !v->ena))
					fail("not busy mid switch");
			}
		}
		//the mux , the clkena's register on its falling edge , the output
		bool mn = cc[v->sel & 1];
		if (m && !mn)
		{
			bool was = en;
			en = v->ena;
			if (en && !was)
			{
				o_since_open = 0;
				gate_open_seen = true;
			}
		}
		m = mn;
		bool on = m && en;
		if (on != o)
		{
			//no runt : every phase of the output at least the faster clock's half period (a gap may be longer)
			if (t - o_edge + 1 < HM && o_edge)
				fail("a runt pulse on the output");
			if (on)
			{
				o_since_open++;
				if (prev_rise)
					last_period = t - prev_rise;
				prev_rise = t;
				//the terminator counts core clocks
				if (qleft && !--qleft)
				{
					q = true;
					q_at = t;
				}
			}
			o_edge = t;
			o = on;
		}
		//the reset came : the terminator busy for a while (counted on the gated clock)
		if (adv && v->rq && !rq_p)
			adv_at = t + 300000000 + r.u32n(300000000);
		else if (adv && !v->rq && rq_p)
			q = false;
		else if (adv && t >= adv_at)
		{
			q = true;
			q_at = t;
			adv_at = ~0ull;
		}
		if (!adv && v->rq && !rq_p)
		{
			q = false;
			qleft = 1 + r.u32n(r.pct(20) ? 400 : 20);
		}
		rq_p = v->rq;
		if (!reqs_left && t > next_req + 20000000 && (!adv || (!v->busy && t > next_req + 1000000000)))
			break;
		(void)gate_open_seen;
	}
	if (v->sel != code(want) || !v->ena || v->rq || v->busy)
		fail("the last request not settled");
	u64 ep = 2 * H[v->sel & 1];
	if (last_period + 2 < ep || last_period > ep + 2)
		fail("the output's period isn't the selected clock's");
	printf("csw_sim: %u requests , %u switches , final %u : %u failures\n", nreq, nsw, (u32)v->sel, fails);
	v->final();
	delete v;
	delete ctx;
	return fails != 0;
}
