//crl_tev (docs/fpga/RTL.md 6.7) vs mdl_tev_shade : random tev states (every register , 1-16 stages , 0-4 indirect
//stages , konst , swaps , bump , z texture , alpha tests that kill) through the state port , random quads . the
//sampler makes texels from the coordinates (as mdl_fuzz's tev rounds) and records them in call order : the dut gets
//those words on its texel port w/ random gaps , against its credits . slots are reloaded while quads of the others
//run . random back pressure on the output . every out word : mask (m & the model's) , colours (the model's , w/ a
//sample) , z , the fog's z , the credits (a word a pulse , never more than the FIFO) . half the states and quads and
//most texels take edge values (0 1 127 128 254 255 , the 11 bit ends ; g b from 3) , a third of the shaped stages
//compare (4 widths evenly) , a quarter of the states are one compare : equal components , which the 16 / 24 bit
//compares' cascade needs . --rate : the issue rate , no stalls ,
//back to back quads of 1-16 stages (flat , textured) vs LANES (a quad of n stages every n clocks , 2n w/ LANES 2)
#include "tb.h"
#include "Vcrl_tev.h"
#include "mdl.h"
#include "gc/gx/gx_regs.h"
#include "gc/gx/setup/fog.h"
#include <array>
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
//edge values : the 8 bit ends and middles , the 11 bit signed ends
static const u32 g_ev[] = { 0, 1, 127, 128, 254, 255, 0x3FF, 0x400, 0x7FF };
static u32 ev8()
{
	return g_ev[rn(6)];
}
static u32 ev11()
{
	return g_ev[rn(9)];
}
//g and b from 3 values : the 24 bit compare needs b and g equal and r not (its cascade)
static u32 ev8c(u32 c)
{
	return c == 1 || c == 2 ? g_ev[rn(3) * 2 + 1] : ev8();
}

//the sampler : texels from the coordinates , recorded
static std::vector<std::array<u32, 4>> g_rec;
static void smp(mdl*, u32 map, const s32 st[4][2], u32 mask, u8 out[4][4])
{
	u32 q = 0;
	for (u32 p = 0; p < 4; p++)
		q = q * 33 + (u32)st[p][0] * 5 + (u32)st[p][1];
	for (u32 p = 0; p < 4; p++)
	{
		if (!(mask >> p & 1))
			continue;
		u32 h = ((u32)st[p][0] * 0x9E3779B1 ^ (u32)st[p][1] * 0x85EBCA77 ^ map << 28 ^ q) * 0xC2B2AE3D;
		h ^= h >> 15;
		for (u32 c = 0; c < 4; c++)
			out[p][c] = (h >> 30) == 3 ? (u8)(h >> c & 1 ? 255 : 0) : (h >> 29 & 3) >= 1 ? (u8)ev8c(c)
			                                                                             : (u8)(h >> (c * 7));
	}
	std::array<u32, 4> w;
	for (u32 p = 0; p < 4; p++)
		w[p] = (u32)out[p][0] | (u32)out[p][1] << 8 | (u32)out[p][2] << 16 | (u32)out[p][3] << 24;
	g_rec.push_back(w);
}

//a random state (mdl_fuzz's tev rounds , plus the alpha test and z texture)
static void rstate(gx_snap* st)
{
	memset(st, 0, sizeof(*st));
	for (u32 i = 0; i < 256; i++)
		st->bp[i] = (rnd() ^ rnd() << 12) & 0xFFFFFF;
	st->bp[BP_GENMODE] = rn(rn(2) ? 4 : 16) << 10 | rn(6) << 16;
	for (u32 i = 0; i < 16; i++)
		if (rn(2))
			st->bp[BP_IND_CMD + i] &= rn(2) ? 0 : 0x1FF;
	bool probe = !rn(4), edge = probe || rn(2);
	for (u32 i = 0; i < 16; i++)
		st->tevreg[i >> 3][i & 7] = !edge ? (rnd() ^ rnd() << 12) & 0x7FFFFF : i & 1 ? ev8c(1) | ev8c(2) << 12
		                                                                             : ev11() | ev11() << 12;
	//stages that keep their inputs (random ones saturate to constants) : operands from the texel , the rasterized
	//colour and the registers , bias and scale mostly 0 , the compare sometimes (its 4 widths evenly)
	if (rn(4))
		for (u32 i = 0; i < 16; i++)
		{
			if (!rn(4))
				continue;
			static const u8 ca[] = { 8, 9, 10, 11, 0, 1, 2, 3, 4, 5, 6, 7, 14, 12, 13, 15 };
			static const u8 aa[] = { 4, 5, 0, 1, 2, 3, 6, 7 };
			u32 op = (rn(3) ? 0 : rn(3)) | rn(2) << 2 | rn(2) << 3 | (rn(3) ? 0 : rn(4)) << 4 | rn(4) << 6;
			if (!rn(3))
				op = (op & ~0x33u) | 3 | rn(4) << 4;
			u32 cc = (u32)ca[rn(rn(2) ? 4 : 16)] << 12 | (u32)ca[rn(rn(2) ? 4 : 16)] << 8 | (u32)ca[rn(rn(2) ? 6 : 16)] << 4 | (u32)ca[rn(16)] | op << 16;
			op = (rn(3) ? 0 : rn(3)) | rn(2) << 2 | rn(2) << 3 | (rn(3) ? 0 : rn(4)) << 4 | rn(4) << 6;
			if (!rn(3))
				op = (op & ~0x33u) | 3 | rn(4) << 4;
			u32 ac = (u32)aa[rn(rn(2) ? 2 : 8)] << 13 | (u32)aa[rn(rn(2) ? 2 : 8)] << 10 | (u32)aa[rn(8)] << 7 | (u32)aa[rn(8)] << 4 | rn(16) | op << 16;
			st->bp[BP_TEV_COLOR + i * 2] = cc;
			st->bp[BP_TEV_ALPHA + i * 2] = ac;
			//a texture , channel 0 1 or the bump
			u32& o = st->bp[BP_TEV_ORDER + i / 2];
			u32 sh = (i & 1) * 12, ch = rn(4) ? rn(2) : 5 + rn(3);
			o = (o & ~(0x3C0u << sh)) | ((rn(4) != 0) << 6 | ch << 7) << sh;
		}
	//the alpha test : often one that passes everything
	static const u8 refs[] = { 0, 255, 128, 1, 254 };
	if (rn(2))
		st->bp[BP_ALPHA_TEST] = (st->bp[BP_ALPHA_TEST] & 0x3FFFFF) | 7 << 16 | 7 << 19 | rn(2) << 22;
	else if (rn(2))
		st->bp[BP_ALPHA_TEST] = (st->bp[BP_ALPHA_TEST] & 0xFF0000) | refs[rn(5)] | (u32)refs[rn(5)] << 8;
	//z texture : off half the time
	if (rn(2))
		st->bp[BP_ZTEX1] &= ~0xCu;
	//a quarter : a compare probe , one stage d + (a cmp b ? c : 0) w/ a from the texel or the rasterized colour , b from
	//c0 or c1 (edge values) , c one , d zero , identity swaps , no indirect , the alpha test passes : the compare's
	//every width (16 and 24 bits half the time) and its cascade straight to the out word
	if (probe)
	{
		static const u8 ab[] = { 8, 10, 2, 4 };
		u32 w = rn(2) ? rn(4) : 1 + rn(2);
		st->bp[BP_GENMODE] = 0;
		st->bp[BP_IND_CMD] = 0;
		st->bp[BP_TEV_ORDER] = 1 << 6;
		st->bp[BP_TEV_COLOR] = (3u | rn(2) << 2 | 1 << 3 | w << 4) << 16 | (u32)ab[rn(2)] << 12 | (u32)ab[2 + rn(2)] << 8 | 12 << 4 | 15;
		st->bp[BP_TEV_ALPHA] = (3u | rn(2) << 2 | 1 << 3 | rn(4) << 4) << 16 | (4u + rn(2)) << 13 | (4u + rn(2)) << 10 | 6 << 7 | 7 << 4;
		st->bp[BP_TEV_KSEL] = (st->bp[BP_TEV_KSEL] & ~0xFu) | 1 << 2;
		st->bp[BP_TEV_KSEL + 1] = (st->bp[BP_TEV_KSEL + 1] & ~0xFu) | 2 | 3 << 2;
		st->bp[BP_ALPHA_TEST] = 7 << 16 | 7 << 19;
	}
}

//the state port's words of a slot : TEVC and TEVK (COMMANDS.md 5.5) , shuffled
static void bp_words(const gx_snap* st, std::vector<u32>* w)
{
	w->clear();
	static const u8 one[] = { BP_GENMODE, BP_IND_SCALE0, BP_IND_SCALE0 + 1, BP_IND_REF, BP_ALPHA_TEST, BP_ZTEX0, BP_ZTEX1 };
	for (u8 a : one)
		w->push_back((u32)a << 24 | st->bp[a]);
	for (u32 i = 0; i < 9; i++)
		w->push_back((u32)(BP_IND_MTX + i) << 24 | st->bp[BP_IND_MTX + i]);
	for (u32 i = 0; i < 16; i++)
		w->push_back((u32)(BP_IND_CMD + i) << 24 | st->bp[BP_IND_CMD + i]);
	for (u32 i = 0; i < 8; i++)
	{
		w->push_back((u32)(BP_TEV_ORDER + i) << 24 | st->bp[BP_TEV_ORDER + i]);
		w->push_back((u32)(BP_TEV_KSEL + i) << 24 | st->bp[BP_TEV_KSEL + i]);
		w->push_back((u32)(BP_TEV_REG_LO + i) << 24 | (st->tevreg[0][i] & 0x7FFFFF));
		w->push_back((u32)(BP_TEV_REG_LO + i) << 24 | (st->tevreg[1][i] & 0x7FFFFF) | 1u << 23);
	}
	for (u32 i = 0; i < 32; i++)
		w->push_back((u32)(BP_TEV_COLOR + i) << 24 | st->bp[BP_TEV_COLOR + i]);
	for (size_t i = w->size(); i > 1; i--)
		std::swap((*w)[i - 1], (*w)[rn((u32)i)]);
}

struct quad
{
	u32 prim, slot, qx, r, tile, m, fm, sm, pez, eot, lp;
	gx_quad q;
	//expected
	u32 mask, z[4], zf;
	u8 c[4][4];
	bool cmp_c;
	u32 ntx;
};

template<size_t N>
static void wset(VlWide<N>& w, u32 bit, u32 n, u32 v)
{
	for (u32 i = 0; i < n; i++, bit++)
	{
		u32 b = v >> i & 1;
		w[bit >> 5] = (w[bit >> 5] & ~(1u << (bit & 31))) | b << (bit & 31);
	}
}
template<size_t N>
static u32 wget(const VlWide<N>& w, u32 bit, u32 n)
{
	u32 v = 0;
	for (u32 i = 0; i < n; i++, bit++)
		v |= (w[bit >> 5] >> (bit & 31) & 1) << i;
	return v;
}

//--rate : back to back quads of slot 0 (n stages , all flat or all textured) , no stalls , texels as the credits allow ;
//the clocks between out words 15 and k - 1 of k quads (the steady state , the out words come in bursts of the 4 contexts) vs lanes' issue rate (h n , h = 4 / lanes) . textured
//quads of many stages are bound by the texel FIFO (its words are held from the quad's admission to its retire) : printed
//, not checked
//the inputs at rest through the reset (a random initial state , tev_xr)
static void rest(Vcrl_tev* v)
{
	v->bp_v = 0;
	v->q_v = 0;
	v->tx_v = 0;
	v->o_rdy = 0;
}

static int rate(u32 lanes)
{
	tb<Vcrl_tev> t(rest);
	tb_rng r(1);
	g_r = &r;
	auto* v = t.v;
	const u32 TD = 32, K = 64, H = 4 / lanes;
	u32 fail = 0;
	static const u8 ns[] = { 1, 2, 3, 4, 8, 16 };
	for (u32 tx = 0; tx < 2; tx++)
		for (u8 n : ns)
		{
			gx_snap st;
			rstate(&st);
			st.bp[BP_GENMODE] = (u32)(n - 1) << 10;
			for (u32 i = 0; i < 16; i++)
				st.bp[BP_IND_CMD + i] = 0;
			for (u32 i = 0; i < 8; i++)
				st.bp[BP_TEV_ORDER + i] = tx ? 1u << 6 | 1u << 18 : 0;
			st.bp[BP_ALPHA_TEST] = 7 << 16 | 7 << 19;
			st.bp[BP_ZTEX1] = 0;
			std::vector<u32> w;
			bp_words(&st, &w);
			for (u32 x : w)
			{
				v->bp_v = 1, v->bp_slot = 0, v->bp_d = x;
				t.tick();
			}
			v->bp_v = 0;
			for (u32 i = 0; i < 4; i++)
				t.tick();
			u32 sent = 0, got = 0, credit = TD, txw = tx ? K * n : 0;
			u64 t0 = 0, t1 = 0, lim = t.clk + (u64)K * 64 * 4 + 1000;
			v->o_rdy = 1;
			v->q_slot = 0, v->q_m = 15, v->q_fm = 15, v->q_sm = 15;
			for (u32 i = 0; i < 4; i++)
				v->tx_d[i] = 0;
			while (got < K && t.clk < lim)
			{
				v->q_v = sent < K;
				v->tx_v = txw && credit;
				v->eval();
				bool qi = v->q_v && v->q_rdy, ti = v->tx_v && v->tx_rdy;
				if (v->o_v)
				{
					if (got == 15)
						t0 = t.clk;
					t1 = t.clk;
					got++;
				}
				u32 cr = v->tx_cr;
				t.tick();
				credit += cr;
				sent += qi;
				if (ti)
					txw--, credit--;
			}
			double cpq = got == K ? (double)(t1 - t0) / (K - 16) : 0;
			bool bad = got < K || (!tx && cpq != (double)(H * n));
			fail += bad;
			printf("rate lanes %u %s n %2u : %.2f clocks a quad (%u)%s\n", lanes, tx ? "textured" : "flat    ", n, cpq, H * n,
			       bad ? " FAIL" : "");
			for (u32 i = 0; i < 64; i++)
				t.tick();
		}
	printf("crl_tev: rate : %u failures\n", fail);
	return fail != 0;
}

int main(int argc, char** argv)
{
	for (int i = 1; i + 1 < argc; i++)
		if (!strcmp(argv[i], "--rate"))
			return rate((u32)strtoul(argv[i + 1], 0, 0));
	tb_args a;
	if (!tb_parse(&a, argc, argv))
		return 2;
	tb<Vcrl_tev> t(rest);
	tb_rng r(a.seed);
	g_r = &r;
	auto* v = t.v;
	const u32 TD = 32;
	gx_snap st[4];
	mdl_tev mt[4];
	u32 used[4] = {}, zt[4];
	bool ok[4] = {};
	std::deque<quad> qin, exp;
	std::deque<std::array<u32, 4>> txq;
	std::vector<u32> bpw;
	u32 bpk = 0, bps = 0, bpwait = 0;
	bool bpon = false, drain = false;
	u32 credit = TD, fail = 0, got = 0, made = 0, crsum = 0, txsent = 0;
	u64 stalls[2] = {}, cov[5] = {};
	//every slot loaded first
	for (u32 s = 0; s < 4; s++)
	{
		rstate(&st[s]);
		mdl_tev_setup(&mt[s], &st[s]);
		zt[s] = mt[s].zop != 0;
		bp_words(&st[s], &bpw);
		for (u32 w : bpw)
		{
			v->bp_v = 1;
			v->bp_slot = s;
			v->bp_d = w;
			t.tick();
		}
		v->bp_v = 0;
		ok[s] = true;
	}
	for (u32 i = 0; i < 4; i++)
		t.tick();
	bool qhold = false, thold = false;
	u64 lim = (u64)a.iters * 200 + 10000;
	while (got < a.iters && t.clk < lim)
	{
		//a slot reload : no new quads for it , then its words one a clock w/ gaps once its quads have left
		if (!bpon && !bpwait && !drain && rn(40) == 0)
		{
			bps = rn(4);
			ok[bps] = false;
			drain = true;
		}
		if (drain && !used[bps])
		{
			drain = false;
			rstate(&st[bps]);
			mdl_tev_setup(&mt[bps], &st[bps]);
			zt[bps] = mt[bps].zop != 0;
			bp_words(&st[bps], &bpw);
			bpk = 0;
			bpon = true;
		}
		v->bp_v = 0;
		if (bpon && !r.pct(a.stall))
		{
			v->bp_v = 1;
			v->bp_slot = bps;
			v->bp_d = bpw[bpk++];
			if (bpk == bpw.size())
			{
				bpon = false;
				bpwait = 3;
			}
		}
		else if (bpwait && !--bpwait)
			ok[bps] = true;
		//new quads : a random usable slot , the model run now (its texels recorded)
		while (qin.size() < 4 && made < a.iters)
		{
			u32 s = rn(4);
			if (!ok[s])
				s = (s + 1) & 3;
			if (!ok[s])
				break;
			quad e;
			memset(&e, 0, sizeof(e));
			e.prim = rn(64), e.slot = s, e.qx = rn(16), e.r = rn(16), e.tile = rn(1024);
			e.pez = rn(2), e.eot = rn(2), e.lp = rn(2);
			e.m = rn(8) ? 1 + rn(15) : 0;
			e.fm = e.m | rn(16);
			e.sm = rn(4) ? e.m : rn(3) ? e.fm
			                           : rn(16);
			gx_quad& q = e.q;
			q.mask = e.sm;
			for (u32 i = 0; i < 6; i++)
				q.zf[i] = rnd() & 0xFFFFFF;
			u32 sh = rn(20);
			bool edge = rn(2);
			for (u32 p = 0; p < 4; p++)
			{
				q.z[p] = rnd() & 0xFFFFFF;
				for (u32 i = 0; i < 8; i++)
				{
					q.clr[i >> 2][p][i & 3] = (s32)(edge ? ev8c(i & 3) : rn(4) ? rn(256)
					                                                           : rn(2) * 255);
					q.tc[i][p][0] = cuts((s32)(rnd() ^ rnd() << 16), 25) >> sh;
					q.tc[i][p][1] = cuts((s32)(rnd() ^ rnd() << 16), 25) >> sh;
				}
			}
			gx_quad_out o;
			memset(&o, 0, sizeof(o));
			g_rec.clear();
			mdl_tev_shade(&mt[s], 0, smp, &q, &o);
			e.mask = e.m & o.mask;
			memcpy(e.z, o.z, sizeof(e.z));
			memcpy(e.c, o.c, sizeof(e.c));
			e.cmp_c = e.sm != 0;
			e.zf = zt[s] ? o.zf : gx_fog_z(q.zf, e.fm);
			e.ntx = (u32)g_rec.size();
			for (auto& w : g_rec)
				txq.push_back(w);
			used[s]++;
			qin.push_back(e);
			exp.push_back(e);
			made++;
		}
		//the quad port
		if (!qhold && !qin.empty() && !r.pct(a.stall))
			qhold = true;
		v->q_v = qhold;
		if (qhold)
		{
			const quad& e = qin.front();
			v->q_prim = e.prim, v->q_slot = e.slot, v->q_qx = e.qx, v->q_r = e.r, v->q_tile = e.tile;
			v->q_m = e.m, v->q_fm = e.fm, v->q_sm = e.sm, v->q_pez = e.pez, v->q_eot = e.eot, v->q_lp = e.lp;
			for (u32 p = 0; p < 4; p++)
			{
				wset(v->q_z, p * 24, 24, e.q.z[p]);
				for (u32 c = 0; c < 8; c++)
					wset(v->q_clr, (c >> 2) * 128 + p * 32 + (c & 3) * 8, 8, (u32)e.q.clr[c >> 2][p][c & 3]);
			}
			for (u32 i = 0; i < 6; i++)
				wset(v->q_zf, i * 24, 24, e.q.zf[i]);
		}
		//the texel port : a word only w/ a credit (tex_addr's rule)
		if (!thold && !txq.empty() && credit && !r.pct(a.stall))
			thold = true;
		v->tx_v = thold;
		if (thold)
			for (u32 i = 0; i < 4; i++)
				v->tx_d[i] = txq.front()[i];
		v->o_rdy = !r.pct(a.stall);
		v->eval();
		bool qin_t = qhold && v->q_rdy, tin = thold && v->tx_rdy, out = v->o_v && v->o_rdy;
		if (thold && !v->tx_rdy)
		{
			if (fail++ < 10)
				printf("texel port not ready w/ a credit\n");
		}
		stalls[0] += v->o_v && !v->o_rdy;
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
				bool bad = v->o_prim != e.prim || v->o_slot != e.slot || v->o_qx != e.qx || v->o_r != e.r || v->o_tile != e.tile || v->o_pez != e.pez || v->o_eot != e.eot || v->o_lp != e.lp || v->o_mask != e.mask || v->o_zf != e.zf;
				for (u32 p = 0; p < 4; p++)
				{
					bad |= wget(v->o_z, p * 24, 24) != e.z[p];
					if (e.cmp_c)
						for (u32 c = 0; c < 4; c++)
							bad |= wget(v->o_c, p * 32 + c * 8, 8) != e.c[p][c];
				}
				if (bad && fail++ < 10)
				{
					const mdl_tev& m = mt[e.slot];
					printf("quad %u slot %u : stages %u ind %u zop %u at %06X m %X sm %X fm %X\n", got, e.slot, m.n, m.nind, m.zop,
					       m.at, e.m, e.sm, e.fm);
					printf("  mask %X exp %X , zf %06X exp %06X\n", v->o_mask, e.mask, v->o_zf, e.zf);
					for (u32 p = 0; p < 4; p++)
						printf("  px %u : c %08X exp %02X%02X%02X%02X , z %06X exp %06X\n", p, wget(v->o_c, p * 32, 32), e.c[p][3],
						       e.c[p][2], e.c[p][1], e.c[p][0], wget(v->o_z, p * 24, 24), e.z[p]);
				}
				if (a.verbose && got < 20)
					printf("q %u slot %u n %u ntx %u sm %X : c0 %08X exp %02X%02X%02X%02X mask %X/%X\n", got, e.slot, mt[e.slot].n, e.ntx, e.sm,
					       wget(v->o_c, 0, 32), e.c[0][3], e.c[0][2], e.c[0][1], e.c[0][0], v->o_mask, e.mask);
				{
					const mdl_tev& m = mt[e.slot];
					cov[0] += m.zop == 1 && e.sm;
					cov[1] += m.zop == 2 && e.sm;
					for (u32 p = 0; p < 4; p++)
						cov[2] += e.cmp_c && (e.c[p][3] == (m.at & 255) || e.c[p][3] == (m.at >> 8 & 255));
					cov[3] += e.mask != (e.m & e.sm);
					cov[4] += m.nind != 0;
				}
				used[e.slot]--;
				exp.pop_front();
			}
			got++;
		}
		//a word a credit pulse (tex_addr counts pulses , RTL.md 4.7)
		u32 cr = v->tx_cr;
		t.tick();
		credit += cr;
		crsum += cr;
		if (credit > TD && fail++ < 10)
			printf("credits %u , more than the FIFO\n", credit);
		if (qin_t)
		{
			qin.pop_front();
			qhold = false;
		}
		if (tin)
		{
			txq.pop_front();
			thold = false;
			credit--;
			txsent++;
		}
	}
	if (got < a.iters)
	{
		printf("timeout : %u of %u out , %zu texels waiting , %u credits\n", got, a.iters, txq.size(), credit);
		fail++;
	}
	//every word given back
	for (u32 i = 0; i < 2 * TD; i++)
	{
		u32 cr = v->tx_cr;
		t.tick();
		crsum += cr;
	}
	if (crsum != txsent)
	{
		printf("credits back %u , texels %u\n", crsum, txsent);
		fail++;
	}
	if (a.verbose)
		printf("cover : z add %llu , z replace %llu , alpha == ref %llu , alpha kills %llu , indirect %llu\n",
		       (unsigned long long)cov[0], (unsigned long long)cov[1], (unsigned long long)cov[2], (unsigned long long)cov[3],
		       (unsigned long long)cov[4]);
	printf("crl_tev: %u quads , %u texels , %llu clocks , %llu out stalls : %u failures\n", got, txsent,
	       (unsigned long long)t.clk, (unsigned long long)stalls[0], fail);
	return fail != 0;
}
