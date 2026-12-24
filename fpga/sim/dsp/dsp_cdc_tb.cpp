//crl_dsp_top : the cpu side behind its clock crossing , two clocks w/ nothing to do w/ each other (random periods , every
//edge off by up to a tenth) , our own program in the rom : mails , registers , the rom load , aram written behind the
//cache's back , the levels and the counters (docs/fpga/DSP.md 6 , 9)
#include "tb.h"
#include "Vcrl_dsp_top.h"
#include "Vcrl_dsp_top___024root.h"
#include "gc/dsp/dsp_isa.h"
#include <deque>
#include <vector>

//mail : command , value . 1 dram / coefs at the value , 2 aram at value * 2 , as it is , 3 an interrupt , 4 busy for value times 2 clocks (no
//mail polled) . answers w/ 0x8001 , what it read
static const char* const prog =
".org 0x8000\n\tset16\n\tlri $cr, #0xFF\n"
"l:\tclr $ac0\n\tlr $ac0.m, @0xFFFE\n\tandcf $ac0.m, #0x8000\n\tjlnz l\n\tlr $ax0.l, @0xFFFF\n\tlri $ac0.l, #0\n\tandi $ac0.m, #0x7FFF\n"
"\tcmpi $ac0, #2\n\tjl mem\n\tjz ar\n\tcmpi $ac0, #3\n\tjz in\n"
"\tbloop $ax0.l, w\n\tnop\nw:\tnop\n\tjmp o\nin:\tsi @0xFFFB, #1\n\tjmp l\n"
"mem:\tmrr $ar0, $ax0.l\n\tnop\n\tlrr $ac1.m, @$ar0\n\tjmp o\n"
"ar:\tsi @0xFFD1, #0x0A\n\tsi @0xFFD4, #0\n\tsi @0xFFD5, #0\n\tlri $ac1.m, #0xFFFF\n\tsr @0xFFD6, $ac1.m\n\tsr @0xFFD7, $ac1.m\n"
"\tsi @0xFFD8, #0\n\tsr @0xFFD9, $ax0.l\n\tlr $ac1.m, @0xFFD3\n"
"o:\tlr $ac0.m, @0xFFFC\n\tandf $ac0.m, #0x8000\n\tjlnz o\n\tsi @0xFFFC, #0x8001\n\tsr @0xFFFD, $ac1.m\n\tjmp l\n";

struct bench
{
	VerilatedContext ctx;
	Vcrl_dsp_top* v;
	tb_rng r;
	double th = 0, tc = 0, ph, pc, t = 0;
	u32 fails = 0;
	std::vector<u8> aram = std::vector<u8>(1u << 24);
	struct rd
	{
		u32 a, n;
		u64 at;
	};
	std::deque<rd> q;
	u64 clk = 0, hclk = 0;
	//the counters as the port says : 0-3 , 8 , the bins ; a read's first beat is out
	u64 c[32] = {};
	bool mid = false;
	std::deque<u64> rt;
	explicit bench(u32 seed) : r(seed)
	{
		if (tb_argc)
			ctx.commandArgs(tb_argc, tb_argv);
		v = new Vcrl_dsp_top(&ctx);
		v->h_clk = v->clk = 0;
		v->h_rst = v->rst = 1;
		v->h_v = 0;
		v->mem_wait = 1;
		v->mem_rv = 0;
		v->eval();//(wires of registers w/ random contents settle)
		ph = 4 + r.u32n(160) / 10.0;
		pc = 4 + r.u32n(160) / 10.0;
	}
	~bench()
	{
		v->final();
		delete v;
	}
	void fail(const char* w, u32 a, u32 b)
	{
		if (fails++ < 10)
			printf("cdc : %s : %X , not %X (clocks %.1f %.1f)\n", w, b, a, ph, pc);
	}
	double edge(double p)
	{
		return p * (0.45 + r.u32n(100) / 1000.0);
	}
	//till the cpu side's next clock is over
	void h_tick()
	{
		for (;;)
		{
			bool h = th <= tc;
			t = h ? th : tc;
			if (h)
			{
				v->h_clk = !v->h_clk;
				th += edge(ph);
				//ram addresses and data on the dsp's side : nothing there moves w/ this clock
				const u32 a0 = v->rootp->crl_dsp_top__DOT__a, d0 = v->rootp->crl_dsp_top__DOT__d;
				v->eval();
				if (v->rootp->crl_dsp_top__DOT__a != a0 || v->rootp->crl_dsp_top__DOT__d != d0)
					fail("a request on the dsp's side moves w/ the cpu side's clock", d0, v->rootp->crl_dsp_top__DOT__d);
				hclk += v->h_clk;
				if (!v->h_clk)
					return;
				continue;
			}
			tc += edge(pc);
			if (v->clk)
			{
				v->clk = 0;
				v->mem_wait = r.pct(30);
				v->mem_rv = !q.empty() && q[0].at < clk && !r.pct(30);
				if (v->mem_rv)
					v->mem_q = *(u64*)&aram[q[0].a];
				v->eval();
				continue;
			}
			//the port , as it is right before the edge
			c[2] += (v->mem_rd || v->mem_wr) && v->mem_wait && !v->rst;
			c[3] += v->mem_wr && !v->mem_wait && !v->rst;
			c[3] += v->mem_rv;
			if (v->mem_rv && !mid)
			{
				u64 l = clk - rt[0];
				rt.pop_front();
				c[0]++, c[1] += l, c[16 + (l >> 4 < 15 ? l >> 4 : 15)]++;
				c[8] = l > c[8] ? l : c[8];
			}
			if (v->mem_rv)
				mid = q[0].n > 1;
			if (v->mem_rv)
			{
				q[0].a += 8;
				if (!--q[0].n)
					q.pop_front();
			}
			if (v->mem_rd && !v->mem_wait && !v->rst)
			{
				u32 a = (u32)v->mem_a << 3;
				if (a - 0x33000000 >= aram.size())
					fail("a read of", 0x33000000, a);
				else
					q.push_back({ a - 0x33000000, v->mem_n, clk + 10 + r.u32n(r.pct(5) ? 400 : 30) }), rt.push_back(clk);
			}
			v->clk = 1;
			v->eval();
			clk++;
		}
	}
	u32 req(bool we, u32 a, u32 d)
	{
		for (u32 i = r.u32n(4); i--;)
			h_tick();
		v->h_v = 1, v->h_we = we, v->h_a = a, v->h_d = d;
		v->eval();
		u32 n = 0;
		do
			h_tick();
		while (!v->h_ack && ++n < 100000);
		u32 q0 = v->h_q;
		v->h_v = 0;
		v->h_a = r.u32n(16), v->h_d = (u32)r.next(), v->h_we = r.u32n(2);
		v->eval();
		if (n >= 100000)
			fail("no answer", 1, 0);
		return q0;
	}
	void mail(u32 m)
	{
		for (u32 i = 0; req(false, 0, 0) & 0x8000; i++)
			if (i > 1000)
				return fail("the mail stays", 0, 1);
		req(true, 0, m >> 16);
		req(true, 1, m & 0xFFFF);
	}
	u16 ask(u32 cmd, u32 a)
	{
		mail(cmd << 16 | a);
		u32 h = 0;
		for (u32 i = 0; !((h = req(false, 2, 0)) & 0x8000); i++)
			if (i > 20000)
			{
				fail("no mail", 1, 0);
				return 0;
			}
		if (h != 0x8001)
			fail("mail , high", 0x8001, h);
		u32 p = req(false, 11, 0);
		if (!(v->h_st & 2))
			fail("the mail's level , not taken yet", 1, 0);
		u16 l = (u16)req(false, 3, 0);
		if (p != l)
			fail("the mail peeked", l, p);
		if (v->h_st & 2)
			fail("the mail's level , taken", 0, 1);
		return l;
	}
	u32 cnt(u32 i)
	{
		return req(false, 7, i);
	}
	//the reads on their way are over (410 clocks at most , of the dsp's)
	void still()
	{
		for (u64 e = clk + 700; clk < e;)
			h_tick();
	}
	//halted , nothing on its way : all of them against the port's , then back to 0
	void counters()
	{
		req(true, 5, 0x0904);
		still();
		if ((v->h_st & 0xF4) != 0x44)
			fail("the levels , halted", 0x44, v->h_st);
		static const u8 ix[] = { 0, 1, 2, 3, 8, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31 };
		for (u32 i : ix)
		{
			char s[24];
			snprintf(s, sizeof(s), "counter %u", i);
			u32 g = cnt(i);
			if (g != c[i])
				fail(s, (u32)c[i], g);
		}
		if (cnt(4) > cnt(5) || !cnt(5) || cnt(5) > clk)
			fail("busy and running", cnt(5), cnt(4));
		//a stretch of our own length past a deadline
		u32 dl = r.u32n(3), n = 600 + r.u32n(3000);
		clear();
		req(true, 6, dl);
		req(true, 5, 0x0900);
		ask(4, n);
		req(true, 5, 0x0904);
		still();
		u32 m = cnt(9), l = cnt(6);
		if (m < n * 2 || m > n * 2 + 300)
			fail("the longest stretch", n * 2, m);
		//(a deadline of 0 : the short stretch till the first poll is past it too , each one's first clock isn't)
		u32 k = cnt(7), x = dl ? m - dl * 1024 : cnt(4) - k;
		if (dl && m <= dl * 1024)
			x = 0;
		if ((dl && k != (x != 0)) || (!dl && !k) || (l > x ? l - x : x - l) > 1)
			fail("past the deadline", x, l);
		if (cnt(5) < cnt(4) || cnt(4) < m)
			fail("busy , running", m, cnt(4));
		clear();
		req(true, 5, 0x0900);
	}
	void clear()
	{
		req(true, 7, (u32)r.next());
		for (u32 i = 0; i < 200; i++)
			h_tick();
		for (u32 i = 0; i < 32; i++)
		{
			c[i] = 0;
			if (cnt(i))
				fail("a counter , cleared", 0, i);
		}
	}
	u16 at(u32 w)
	{
		return (u16)(aram[w * 2] << 8 | aram[w * 2 + 1]);
	}
};

int main(int argc, char** argv)
{
	u32 seed = 1, iters = 20, fails = 0;
	u64 n = 0;
	for (int i = 1; i < argc; i++)
	{
		if (!strcmp(argv[i], "--seed") && i + 1 < argc)
			seed = (u32)atoi(argv[++i]);
		else if (!strcmp(argv[i], "--iters") && i + 1 < argc)
			iters = (u32)atoi(argv[++i]);
	}
	tb_argc = argc, tb_argv = argv;
	std::vector<u16> p(0x10000);
	char err[256] = "";
	s32 w = dsp_asm(prog, p.data(), 0x10000, err, sizeof(err));
	if (w < 0)
	{
		printf("cdc : %s\n", err);
		return 1;
	}
	w -= 0x8000;
	for (u32 k = 0; k < iters && !fails; k++)
	{
		bench b(seed * 1000 + k);
		tb_rng& r = b.r;
		u16 cf[0x800];
		for (u8& x : b.aram)
			x = (u8)r.next();
		for (u32 i = 0; i < 40; i++)
			b.h_tick();
		b.v->h_rst = b.v->rst = 0;
		for (u32 i = 0; i < 0x1000; i++)
			if (i < (u32)w || r.pct(5))
				b.req(true, 8, i << 16 | (i < (u32)w ? p[0x8000 + i] : (u16)r.next()));
		for (u32 i = 0; i < 0x800; i++)
			b.req(true, 8, 1u << 28 | i << 16 | (cf[i] = (u16)r.next()));
		b.req(true, 5, 0x0900);
		if (r.pct(50))
			b.counters();
		for (u32 i = 0; i < 400 && !b.fails; i++, n++)
		{
			u32 a = r.u32n(0x800), q;
			switch (r.u32n(4))
			{
			case 0:
			case 1:
				q = b.ask(1, 0x1000 + a);
				if (q != cf[a])
					b.fail("a coefficient", cf[a], q);
				break;
			case 2:
				//read , written , out of the cache , read
				a = r.u32n(4096);
				q = b.ask(2, a);
				if (q != b.at(a))
					b.fail("aram", b.at(a), q);
				b.aram[a * 2] = (u8)r.next(), b.aram[a * 2 + 1] = (u8)r.next();
				b.req(true, 9, r.pct(20) ? 0 : (1 + r.u32n(3)) << 24 | a >> 5);
				q = b.ask(2, a);
				if (q != b.at(a))
					b.fail("aram , written", b.at(a), q);
				break;
			default:
				if (b.v->h_irq)
					b.fail("the interrupt line", 0, 1);
				b.mail(3 << 16);
				for (q = 0; !b.v->h_irq && q < 100000; q++)
					b.h_tick();
				if (!b.v->h_irq || !(b.req(false, 5, 0) & 0x80))
					b.fail("the interrupt", b.v->h_irq, b.req(false, 5, 0));
				b.req(true, 5, 0x0980);
				for (q = 0; q < 6; q++)
					b.h_tick();
				if (b.v->h_irq)
					b.fail("the interrupt , taken back", 0, 1);
			}
		}
		if (!b.fails)
			b.counters();
		fails += b.fails;
	}
	printf("dsp-cdc: %llu requests answered in %u pairs of clocks : %u failures\n", (unsigned long long)n, iters, fails);
	return fails != 0;
}
