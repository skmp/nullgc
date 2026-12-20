//crl_fog (docs/fpga/RTL.md 6.10) vs mdl_fog_factor : random fog states per slot (mdl_fz_fog : fuzz_fog's registers ,
//every 4th state w/ range fog , SCISSOR_OFS random) through the state port , shuffled , w/ words the unit ignores ;
//random quads : the tile over all 10 bits , qx , zf over 24 bits , at the reciprocal's 2048 steps (den = dm << k , dm
//every value in turn) , near b << bsh , den 0 , powers of 2 , near a cancel probe's z , half where the factor crosses a
//random value (bisected) . state edges : rstate . slots are reloaded between quads (RTL.md 4.2 : no
//quad of the slot in the unit or queued) . random gaps on the input and back pressure on the output . every out word :
//in_f against the model and every other field passed through . --rate : no stalls , a quad a clock
#include "tb.h"
#include "Vcrl_fog.h"
#include "mdl.h"
#include "mdl_fog.h"
#include "gc/gx/gx_regs.h"
#include <algorithm>
#include <deque>
#include <vector>

static tb_rng* g_r;
static u32 rn(u32 n)
{
	return g_r->u32n(n);
}
static u32 rnd()
{
	return (u32)g_r->next();
}

struct quad
{
	u32 prim, slot, qx, r, tile, mask, pez, eot, lp, c[4], z[3], zf, f;
};

struct slot
{
	gx_fog fog;
	s32 ofs;
	u32 zr;//a z of the state's : ze within a step of c (the cancel probe) , 0 : none
	bool tz;//the tiny ze probe : z or den a power of 2 half the time
};

//a random state : fuzz_fog's registers , every 4th w/ range fog , then edges fuzz_fog seldom makes together : a small
//exponent (e <= 0 , ortho's m 0) , a's mantissa 0 (m 2048) , b under 2^(24 - bsh) (den of any width , den 0 : e held
//at 255) , k entries 0 or powers of 2 , and an eighth a cancel probe (ortho , a = 2048 2^e : ze = z's top 12 bits ,
//c that or a step under it at a small exponent : the difference's exponent under 0 , 2047) , a seventh of the rest a
//tiny ze probe (below) ; half the others w/ c's
//exponent moved so that a random z of the state's is in the curve (most of fuzz_fog's states give 0 or 256 for any z)
static u32 g_nst;
static u32 rzf(const slot* s);
static void rstate(gx_snap* st, slot* s)
{
	mdl_fz_fog(rnd(), st);
	u32* bp = st->bp;
	if (g_nst++ % 4 == 0)
		bp[BP_FOG_RANGE] |= 0x400;
	bp[BP_SCISSOR_OFS] = rnd() & 0xFFFFF;
	if (!rn(8))
		bp[BP_FOG0] = (bp[BP_FOG0] & ~(0xFFu << 11)) | (1 + rn(24)) << 11;
	if (!rn(8))
		bp[BP_FOG0] &= ~0x7FFu;
	u32 sh = bp[BP_FOG0 + 2] & 31;
	if (!rn(4) && sh < 24)
		bp[BP_FOG0 + 1] &= (1u << (24 - sh)) - 1;
	if (!rn(8))
		for (u32 i = 0; i < 5; i++)
			bp[BP_FOG_RANGE_K + i] = (rn(3) ? 1u << rn(12) : 0) | (rn(3) ? 1u << rn(12) : 0) << 12;
	s->zr = 0;
	s->tz = false;
	if (!rn(8))
	{
		//ortho , a = 2048 2^ae : ze = (zm , ae + n - 25) ; c = zm - (0 .. 2) at that exponent , positive
		u32 z = 1 + (rnd() & ((1u << (1 + rn(24))) - 1)), n = 32 - (u32)__builtin_clz(z), zm = n > 12 ? z >> (n - 12) : z << (12 - n);
		u32 ae = 26 - n + rn(14), ce = ae + n - 25;
		bp[BP_FOG0] = (bp[BP_FOG0] & 0x80000) | ae << 11;
		bp[BP_FOG0 + 3] = (bp[BP_FOG0 + 3] & 0xE00000) | 1 << 20 | ce << 11 | ((zm - rn(3)) & 0x7FF);
		s->zr = z;
	}
	else if (!rn(7))
	{
		//a tiny ze (a = -m 2^ae , ae small : e <= 0 , m 2048 w/ a 0 mantissa and z or den a power of 2) against c negative at 114 - 127 :
		//the sticky of a ze that should be 0 shows in r
		bp[BP_FOG0] = 1 << 19 | (1 + rn(12)) << 11 | (rn(2) ? 0 : rnd() & 0x7FF);
		s->tz = true;
		bp[BP_FOG0 + 3] = (1 + rn(7)) << 21 | rn(2) << 20 | 1 << 19 | (114 + rn(14)) << 11 | (rnd() & 0x7FF);
		bp[BP_FOG_RANGE] = (bp[BP_FOG_RANGE] & ~0x400u) | rn(2) << 10;
		for (u32 i = 0; i < 5; i++)
			bp[BP_FOG_RANGE_K + i] = (rn(3) ? 1u << rn(9) : 0) | (rn(3) ? 1u << rn(9) : 0) << 12;
	}
	gx_fog_setup(&s->fog, st);
	s->ofs = (s32)(bp[BP_SCISSOR_OFS] & 0x3FF) * 2;
	if (!s->zr && rn(2) && s->fog.type)
	{
		u32 z = rzf(s), c = bp[BP_FOG0 + 3], e0 = rn(256);
		s32 x = (s32)rn(512) * 2;
		for (u32 k = 0; k < 256; k++)
		{
			gx_fog f;
			bp[BP_FOG0 + 3] = (c & ~(0xFFu << 11)) | ((e0 + k) & 255) << 11;
			gx_fog_setup(&f, st);
			u32 v = mdl_fog_factor(&f, x, s->ofs, z);
			if (v && v != 256)
			{
				s->fog = f;
				return;
			}
		}
		bp[BP_FOG0 + 3] = c;
	}
}

//the slot's words , shuffled , w/ words of other units (and the header beat's pad word) between
static void bp_words(const gx_snap* st, std::vector<u32>* w)
{
	w->clear();
	w->push_back((u32)BP_SCISSOR_OFS << 24 | st->bp[BP_SCISSOR_OFS]);
	for (u32 a = BP_FOG_RANGE; a <= BP_FOG0 + 3; a++)
		w->push_back(a << 24 | st->bp[a]);
	static const u8 other[] = { 0x40, 0x41, 0x43, 0x58, 0x5A, 0xE7, 0xF2, 0xF3, 0xF4, 0xF5, 0xFF };
	for (u32 i = rn(4); i; i--)
		w->push_back((u32)other[rn(sizeof(other))] << 24 | (rnd() & 0xFFFFFF));
	for (u32 i = (u32)w->size(); i > 1; i--)
		std::swap((*w)[i - 1], (*w)[rn(i)]);
}

//zf : 24 bits , the reciprocal's steps , near b << bsh , den 0 , powers of 2 , near the state's probe z
static u32 g_dm;
static u32 rzf(const slot* s)
{
	const gx_fog* f = &s->fog;
	if (s->zr && rn(2))
		return (s->zr + rn(5) - 2) & 0xFFFFFF;
	u32 k = s->tz && rn(2) ? 7 : rn(10);
	if (k < 3)
		return rnd() & 0xFFFFFF;
	if (k < 6 && f->bsh < 24)
	{
		//den = dm << (n - 12) (or >> (12 - n)) plus low bits : z >> bsh = b - den (when b - den fits)
		u32 dm = 2048 + (g_dm++ & 2047), n = 1 + rn(24);
		u32 den = n >= 12 ? dm << (n - 12) | (rnd() & ((1u << (n - 12)) - 1)) : dm >> (12 - n);
		u32 zs = (f->b - den) & 0xFFFFFF;
		return (zs << f->bsh | (rnd() & ((1u << f->bsh) - 1))) & 0xFFFFFF;
	}
	if (k < 7)
		return (rn(2) ? (f->b << (f->bsh & 15)) + rn(1 << rn(16)) : rn(4) * rn(1 << rn(24))) & 0xFFFFFF;
	if (k < 8)//den or z a power of 2
		return f->ortho || f->bsh > 23 ? 1u << rn(24) : ((f->b - (1u << rn(24))) << f->bsh | (rnd() & ((1u << f->bsh) - 1))) & 0xFFFFFF;
	//den 0
	return f->bsh > 23 ? (f->b ? rnd() : 0) & 0xFFFFFF : (f->b << f->bsh | (rnd() & ((1u << f->bsh) - 1))) & 0xFFFFFF;
}

//half the quads : a z where the factor crosses a random value between those of two zf (bisected) : the middle of the
//curve and its steps
static u32 rzf2(const slot* s, s32 x)
{
	const gx_fog* f = &s->fog;
	s32 ofs = s->ofs;
	u32 z0 = rzf(s);
	if (rn(2))
		return z0;
	u32 z1 = rzf(s), f0 = mdl_fog_factor(f, x, ofs, z0), f1 = mdl_fog_factor(f, x, ofs, z1);
	for (u32 k = 0; k < 8 && f1 == f0; k++)
		f1 = mdl_fog_factor(f, x, ofs, z1 = rzf(s));
	if (f1 == f0)
		return z0;
	if (f0 > f1)
	{
		std::swap(z0, z1);
		std::swap(f0, f1);
	}
	//f(z0) < t <= f(z1)
	u32 t = f0 + 1 + rn(f1 - f0);
	while (z0 + 1 != z1 && z1 + 1 != z0)
	{
		u32 m = z0 < z1 ? z0 + (z1 - z0) / 2 : z1 + (z0 - z1) / 2;
		if (mdl_fog_factor(f, x, ofs, m) < t)
			z0 = m;
		else
			z1 = m;
	}
	return rn(2) ? z0 : z1;
}

static void rest(Vcrl_fog* v)
{
	v->i_v = 0;
	v->bp_v = 0;
	v->in_rdy = 0;
}

static void drive(Vcrl_fog* v, const quad& e)
{
	v->i_prim = e.prim, v->i_slot = e.slot, v->i_qx = e.qx, v->i_r = e.r, v->i_tile = e.tile, v->i_mask = e.mask;
	v->i_pez = e.pez, v->i_eot = e.eot, v->i_lp = e.lp, v->i_zf = e.zf;
	for (u32 i = 0; i < 4; i++)
		v->i_c[i] = e.c[i];
	for (u32 i = 0; i < 3; i++)
		v->i_z[i] = e.z[i];
}

static bool same(Vcrl_fog* v, const quad& e)
{
	bool ok = v->in_prim == e.prim && v->in_slot == e.slot && v->in_qx == e.qx && v->in_r == e.r && v->in_m == e.mask && v->in_pez == e.pez && v->in_eot == e.eot && v->in_lp == e.lp && v->in_f == e.f;
	for (u32 i = 0; i < 4; i++)
		ok &= v->in_c[i] == e.c[i];
	for (u32 i = 0; i < 3; i++)
		ok &= v->in_z[i] == e.z[i];
	return ok;
}

//a quad a clock : n back to back quads , the output always ready
static int rate()
{
	tb<Vcrl_fog> t(rest);
	tb_rng r(1);
	g_r = &r;
	auto* v = t.v;
	gx_snap st;
	slot sl[4];
	std::vector<u32> bpw;
	for (u32 s = 0; s < 4; s++)
	{
		rstate(&st, &sl[s]);
		bp_words(&st, &bpw);
		for (u32 w : bpw)
		{
			v->bp_v = 1, v->bp_slot = s, v->bp_d = w;
			t.tick();
		}
	}
	v->bp_v = 0;
	t.tick();
	const u32 N = 4096;
	u32 in = 0, out = 0, fail = 0, first = 0;
	u64 c0 = t.clk;
	v->in_rdy = 1;
	while (out < N && t.clk < c0 + 4 * N)
	{
		quad e;
		memset(&e, 0, sizeof(e));
		e.slot = in & 3;
		e.zf = rnd() & 0xFFFFFF;
		v->i_v = in < N;
		drive(v, e);
		v->eval();
		if (v->i_v && !v->i_rdy)
			fail++;
		in += v->i_v && v->i_rdy;
		if (v->in_v)
		{
			if (!out)
				first = (u32)(t.clk - c0);
			out++;
		}
		t.tick();
	}
	u32 clk = (u32)(t.clk - c0);
	bool ok = out == N && fail == 0 && clk <= N + first + 1;
	printf("crl_fog: rate : %u quads in %u clocks (latency %u) , input not ready %u times : %u failures\n", out, clk, first, fail,
	       ok ? 0 : 1);
	return !ok;
}

int main(int argc, char** argv)
{
	for (int i = 1; i < argc; i++)
		if (!strcmp(argv[i], "--rate"))
			return rate();
	tb_args a;
	if (!tb_parse(&a, argc, argv))
		return 2;
	tb<Vcrl_fog> t(rest);
	tb_rng r(a.seed);
	g_r = &r;
	auto* v = t.v;
	gx_snap st;
	slot sl[4];
	u32 used[4] = {};
	bool ok[4] = {};
	std::deque<quad> qin, exp;
	std::vector<u32> bpw;
	u32 bpk = 0, bps = 0, fail = 0, got = 0, made = 0, reloads = 0;
	bool bpon = false, drain = false, qhold = false;
	u64 stalls = 0, cov[8] = {};
	for (u32 s = 0; s < 4; s++)
	{
		rstate(&st, &sl[s]);
		bp_words(&st, &bpw);
		for (u32 w : bpw)
		{
			v->bp_v = 1, v->bp_slot = s, v->bp_d = w;
			t.tick();
		}
		ok[s] = true;
	}
	v->bp_v = 0;
	u64 lim = (u64)a.iters * 20 + 10000;
	while (got < a.iters && t.clk < lim)
	{
		//a slot reload : no new quads for it , its words once its quads have left (w/ gaps) , quads again after
		if (!bpon && !drain && rn(24) == 0)
		{
			bps = rn(4);
			ok[bps] = false;
			drain = true;
		}
		if (drain && !used[bps])
		{
			drain = false;
			rstate(&st, &sl[bps]);
			bp_words(&st, &bpw);
			bpk = 0;
			bpon = true;
			reloads++;
		}
		v->bp_v = 0;
		if (bpon && !r.pct(a.stall))
		{
			v->bp_v = 1, v->bp_slot = bps, v->bp_d = bpw[bpk++];
			if (bpk == bpw.size())
				bpon = false;
		}
		else if (!bpon && !drain && !ok[bps])
			ok[bps] = true;
		while (qin.size() < 4 && made < a.iters)
		{
			u32 s = rn(4);
			for (u32 k = 0; k < 4 && !ok[s]; k++)
				s = (s + 1) & 3;
			if (!ok[s])
				break;
			quad e;
			e.prim = rn(64), e.slot = s, e.qx = rn(16), e.r = rn(16), e.tile = rn(1024), e.mask = rn(16);
			e.pez = rn(2), e.eot = rn(2), e.lp = rn(2);
			for (u32 i = 0; i < 4; i++)
				e.c[i] = rnd();
			for (u32 i = 0; i < 3; i++)
				e.z[i] = rnd();
			const gx_fog* f = &sl[s].fog;
			s32 x = (s32)((e.tile & 31) * 32 + e.qx * 2);
			e.zf = rzf2(&sl[s], x);
			e.f = mdl_fog_factor(f, x, sl[s].ofs, e.zf);
			cov[0] += f->range;
			cov[1] += f->ortho;
			cov[2] += f->type == 0;
			cov[3] += f->type >= 6;
			cov[4] += e.f == 0;
			cov[5] += e.f == 256;
			cov[6] += e.f != 0 && e.f != 256;
			cov[7] += !f->ortho && ((f->b - (e.zf >> f->bsh)) & 0xFFFFFF) == 0;
			used[s]++;
			qin.push_back(e);
			exp.push_back(e);
			made++;
		}
		if (!qhold && !qin.empty() && !r.pct(a.stall))
			qhold = true;
		v->i_v = qhold;
		if (qhold)
			drive(v, qin.front());
		v->in_rdy = !r.pct(a.stall);
		v->eval();
		bool tin = qhold && v->i_rdy, out = v->in_v && v->in_rdy;
		stalls += v->in_v && !v->in_rdy;
		if (out)
		{
			if (exp.empty())
			{
				if (fail++ < 10)
					printf("out word w/o a quad\n");
			}
			else
			{
				const quad& e = exp.front();
				if (!same(v, e) && fail++ < 10)
				{
					const gx_fog& f = sl[e.slot].fog;
					printf("quad %u slot %u : type %u ortho %u range %u a %u.%u.%03X c %u.%u.%03X b %06X bsh %u center %d ofs %d , x %u zf %06X : f %u exp %u\n",
					       got, e.slot, f.type, f.ortho, f.range, f.as, f.ae, f.am, f.cs, f.ce, f.cm, f.b, f.bsh, f.center, sl[e.slot].ofs,
					       (e.tile & 31) * 32 + e.qx * 2, e.zf, v->in_f, e.f);
					printf("  prim %u/%u slot %u/%u qx %u/%u r %u/%u m %X/%X pez %u/%u eot %u/%u lp %u/%u c0 %08X/%08X z0 %08X/%08X\n", v->in_prim,
					       e.prim, v->in_slot, e.slot, v->in_qx, e.qx, v->in_r, e.r, v->in_m, e.mask, v->in_pez, e.pez, v->in_eot, e.eot,
					       v->in_lp, e.lp, v->in_c[0], e.c[0], v->in_z[0], e.z[0]);
				}
				used[e.slot]--;
				exp.pop_front();
			}
			got++;
		}
		t.tick();
		if (tin)
		{
			qin.pop_front();
			qhold = false;
		}
	}
	if (got < a.iters)
	{
		printf("timeout : %u of %u out\n", got, a.iters);
		fail++;
	}
	for (u32 i = 0; i < 64; i++)
		t.tick();
	if (!v->idle || v->in_v)
	{
		printf("not idle after the last quad\n");
		fail++;
	}
	if (a.verbose)
		printf("cover : range %llu , ortho %llu , type 0 %llu , backexp %llu , f 0 %llu , f 256 %llu , f other %llu , den 0 %llu\n",
		       (unsigned long long)cov[0], (unsigned long long)cov[1], (unsigned long long)cov[2], (unsigned long long)cov[3],
		       (unsigned long long)cov[4], (unsigned long long)cov[5], (unsigned long long)cov[6], (unsigned long long)cov[7]);
	printf("crl_fog: %u quads , %u reloads , %llu clocks , %llu out stalls : %u failures\n", got, reloads, (unsigned long long)t.clk,
	       (unsigned long long)stalls, fail);
	return fail != 0;
}
