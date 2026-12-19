//tsp_att_dl_tb : the divide lane (crl_tsp_att_dl) alone vs mdl_rcp21 + mul_sr + the shift + gx_tc_wrap (mdl_att_quad's
//divide) and gx_tc_aff , a pixel a clock :
//  every 21-bit |q| of both signs (the table , the newton step : all of mdl_rcp21's inputs) , then random q of any
//  length , s and t of any width (slivers' 46 bits , the 27-bit edges of mul_sr's split) , every tk ; TCA (tk 8 up ,
//  setup.h K') and TC0 pixels mixed in
//  tsp_att_dl_tb [--iters n] [--seed s] : n pixels after the 2^22 exhaustive ones
#include "tb.h"
#include "Vcrl_tsp_att_dl.h"
#include "mdl.h"
#include <deque>

static s64 sxw(u64 v, u32 w)
{
	return (s64)(v << (64 - w)) >> (64 - w);
}
static bool fits(s64 v, u32 w)
{
	return sxw((u64)v, w) == v;
}
//mdl_pl.cpp's mul_sr : (s r) >> 19 , a sliver's s in two passes
static s64 mul_sr(s64 s, u32 r)
{
	if (fits(s, 27))
		return s * (s64)r >> 19;
	return (s64)((u64)((s >> 26) * (s64)r) << 7) + ((s & 0x3FFFFFF) * (s64)r >> 19);
}

struct px
{
	s32 s, t;
	u64 n;
};

int main(int argc, char** argv)
{
	tb_args A;
	A.iters = 4000000;
	if (!tb_parse(&A, argc, argv))
		return 2;
	Verilated::commandArgs(argc, argv);
	tb<Vcrl_tsp_att_dl>* T = new tb<Vcrl_tsp_att_dl>;
	tb_rng R(A.seed);
	auto* v = T->v;
	std::deque<px> xq;
	u64 n = (1ull << 22) + A.iters, fails = 0, outs = 0, wide = 0, aff = 0;
	for (u64 it = 0; it < n + 20; it++)
	{
		bool in = it < n;
		v->i_v = in;
		if (in)
		{
			//q : the plane value >> 14 , 46 bits signed
			s64 q = it < (1ull << 22) ? (s64)(it >> 1) : sxw(R.next() >> R.u32n(64), 46);
			if (it & 1)
				q = ~q;
			q = sxw((u64)q, 46);
			s64 s[2];
			u32 tk[2];
			for (u32 j = 0; j < 2; j++)
			{
				u32 w = R.u32n(4) ? 27 : 2 + R.u32n(45);
				s[j] = sxw(R.next(), w);
				if (R.u32n(16) == 0)
					s[j] = R.u32n(2) ? (1ll << 45) - 1 : -(1ll << 45);
				if (R.u32n(16) == 0)
					s[j] = R.u32n(2) ? (1 << 26) - 1 : -(1 << 26);
				tk[j] = R.u32n(16);
			}
			u32 mode = it < (1ull << 22) || R.u32n(8) ? 0 : 1 + R.u32n(2);
			px e;
			s32 o[2] = { 0, 0 };
			u64 a = (u64)(q < 0 ? ~q : q);
			a = a ? a : 1;
			u32 eb = 64 - (u32)__builtin_clzll(a), r = mdl_rcp21((u32)(a << (64 - eb) >> 43));
			for (u32 j = 0; j < 2 && mode != 2; j++)
				if (mode == 1)
					o[j] = gx_tc_aff((s64)((u64)s[j] << 14), tk[j] |= 8);
				else
				{
					s64 x = mul_sr(s[j], r);
					x = q < 0 ? ~x : x;
					s32 sh = (s32)(tk[j] + eb) - 30;
					o[j] = gx_tc_wrap(sh >= 0 ? (u64)(x >> sh) : (u64)x << -sh);
				}
			wide += mode == 0 && (!fits(s[0], 27) || !fits(s[1], 27));
			aff += mode == 1;
			e.s = o[0];
			e.t = o[1];
			e.n = it;
			xq.push_back(e);
			v->i_mode = mode;
			v->i_neg = mode == 0 && q < 0;
			v->i_n = (u64)(q < 0 ? ~q : q) & ((1ull << 45) - 1);
			v->i_s = (u64)s[0] & ((1ull << 46) - 1);
			v->i_t = (u64)s[1] & ((1ull << 46) - 1);
			v->i_tks = tk[0];
			v->i_tkt = tk[1];
			v->i_k = (u32)it & 3;
		}
		v->eval();
		if (v->o_v)
		{
			outs++;
			if (xq.empty())
			{
				if (fails++ < 10)
					printf("tsp_att_dl_tb: a pixel out w/o one in\n");
			}
			else
			{
				px e = xq.front();
				xq.pop_front();
				s32 gs = (s32)(v->o_s << 7) >> 7, gt = (s32)(v->o_t << 7) >> 7;
				if (gs != e.s || gt != e.t || v->o_k != (e.n & 3))
					if (fails++ < 10)
						printf("tsp_att_dl_tb: pixel %llu : %08X %08X k %u , model %08X %08X\n", (unsigned long long)e.n, (u32)gs, (u32)gt, v->o_k,
						       (u32)e.s, (u32)e.t);
			}
		}
		T->tick();
	}
	printf("tsp_att_dl_tb: seed %u : %llu pixels (%llu w/ a 46-bit s or t , %llu TCA) , %llu out : %llu failures\n", A.seed,
	       (unsigned long long)n, (unsigned long long)wide, (unsigned long long)aff, (unsigned long long)outs,
	       (unsigned long long)(fails + xq.size()));
	return fails || !xq.empty() ? 1 : 0;
}
