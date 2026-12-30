//pe_fuzz : crl_pe4 (fpga/rtl/pe/crl_pe4.sv) in lockstep w/ the c model's pe (mdl_pe_px , the late z of mdl_tsp_span)
//on random quads , docs/fpga/RTL.md 6.8 / 7.2 . every port moves at once , w/ random gaps :
//  the input   quads of 4 random state slots (mdl_pe_setup of random pe groups , rewritten while quads run) , random
//              masks , pez w/ lp (the prim's last quad) , fog factors 0 .. 256 , colours , z (small ranges : equal
//              compares) ; half of them on a few quad positions (back to back on one pixel : the hazard wait) ; an
//              eot ends the tile . quads are issued (isp_hsr's order) into a fifo of random depth (tsp_att , the
//              tev's quad fifo) whose head is the dut's input
//  the z port  random reads (compared) and masked writes of the render buffer under the late-z drain (no PEZ prim
//              open , every one issued retired : pez_rn) , half of them on the hot blocks , and of the other buffer
//              once it is loaded (isp_hsr a tile ahead)
//  the other   the last tile stored (tb reads , compared w/ the model , and its dirty bits) , then BEGIN w/ random
//  buffer      plane clears and tb writes of random words for the planes not cleared
//then SWAP , and the next tile . a round is a tile ; the model applies a quad when it is issued , after the z port op
//of that clock : a z port op that went ahead of an issued PEZ prim's z (a short drain) differs
#include "tb.h"
#include "Vcrl_pe4.h"
#include "mdl.h"
#include <deque>
#include <vector>

template<class W>
static void wset(W& w, u32 lo, u32 n, u32 v)
{
	for (u32 i = 0; i < n; i++)
	{
		u32 b = lo + i;
		if (v >> i & 1)
			w[b >> 5] |= 1u << (b & 31);
		else
			w[b >> 5] &= ~(1u << (b & 31));
	}
}
template<class W>
static u32 wget(const W& w, u32 lo, u32 n)
{
	u32 r = 0;
	for (u32 i = 0; i < n; i++)
	{
		u32 b = lo + i;
		r |= (w[b >> 5] >> (b & 31) & 1) << i;
	}
	return r;
}

static const u8 pe_regs[5] = { BP_ZMODE, BP_BLEND, BP_CONST_ALPHA, BP_PE_CTRL, BP_FOG_COLOR };

struct pe_slot
{
	gx_snap sn;
	mdl_state s;
	u32 w[6];//the words the dut gets : the 5 pe registers , WMASK
	u32 n;//words left to write , 0 : in use
};

//a random pe state (sim_fuzz.cpp's)
static void rnd_state(tb_rng& r, pe_slot* t)
{
	gx_snap* sn = &t->sn;
	memset(sn, 0, sizeof(*sn));
	u32 a = (u32)r.next();
	sn->bp[BP_PE_CTRL] = (a & 3) == 3 ? r.next() & 0xFFFFFF : a >> 2 & 3 ? (a >> 4) % 3
	                                                                     : r.next() & 7;
	sn->bp[BP_ZMODE] = r.next() & 0x1F;
	sn->bp[BP_BLEND] = r.next() & 0xFFFF;
	sn->bp[BP_CONST_ALPHA] = r.next() & 0x1FF;
	sn->bp[BP_FOG_COLOR] = r.next() & 0xFFFFFF;
	memset(&t->s, 0, sizeof(t->s));
	mdl_pe_setup(&t->s, sn);
	u32 w = r.u32n(4);
	t->s.wmask = w == 0 ? (r.pct(30) ? 0 : r.next() & 0xFFFFFF) : gv_wmask(sn->bp[BP_PE_CTRL], sn->bp[BP_BLEND] | (w == 1 ? 0x18 : 0));
	for (u32 i = 0; i < 5; i++)
		t->w[i] = (u32)pe_regs[i] << 24 | sn->bp[pe_regs[i]];
	t->w[5] = t->s.wmask;
	t->n = 6;
}

struct pe_quad
{
	u32 slot, qx, r, m, f, c[4], z[4];
	bool pez, lp, eot;
};

int main(int argc, char** argv)
{
	tb_args a;
	if (!tb_parse(&a, argc, argv))
		return 2;
	//the inputs at rest through the reset (a random initial state , pe_fuzz_xr)
	tb<Vcrl_pe4> t([](Vcrl_pe4* v) {
		v->in_v = 0;
		v->bp_v = 0;
		v->tc_v = 0;
		v->zr_re = 0;
		v->zw_m = 0;
		v->tb_re = 0;
		v->tb_we = 0;
	});
	Vcrl_pe4* v = t.v;
	tb_rng r(a.seed);
	mdl* m = new mdl();
	pe_slot sl[4];
	u32 fail = 0, nzr = 0, sused[4] = {}, iss = 0;
	u64 nq = 0, waits = 0, nz = 0;
	bool open = false;//a PEZ prim issued w/o its lp quad yet
	//the model : late z on the mask , then the pixels in order
	auto apply = [&](const mdl_state* s, const pe_quad* q) {
		u32 pm = q->m;
		if (q->pez)
		{
			u32 zm = 0;
			for (u32 i = 0; i < 4; i++)
			{
				if (!(pm >> i & 1))
					continue;
				u32 k = (q->r * 2 + (i >> 1)) * 32 + q->qx * 2 + (i & 1);
				u32 zz = s->z16 ? q->z[i] & 0xFFFF00 : q->z[i];
				if (!mdl_ztest(s->zfunc, zz, m->tb_z[k]))
					continue;
				if (s->zupd)
				{
					m->tb_z[k] = zz;
					m->tb_zw = true;
				}
				zm |= 1u << i;
			}
			pm = zm;
		}
		for (u32 i = 0; i < 4; i++)
			if (pm >> i & 1)
			{
				u8 col[4];
				memcpy(col, &q->c[i], 4);
				mdl_pe_px(m, s, q->qx * 2 + (i & 1), q->r * 2 + (i >> 1), col, q->f);
			}
	};
	//the model's other tile (m->tb_c / tb_z : the render tile)
	static u32 oc[1024], oz[1024];
	bool ocw = false, ozw = false, ovalid = false;
	auto bad = [&](const char* what, u32 rd, u32 k, u32 got, u32 exp) {
		if (fail++ < 10 || a.verbose)
			printf("pe_fuzz: round %u : %s %u : %06x , model %06x\n", rd, what, k, got, exp);
	};
	//every slot written before the first quad
	for (u32 i = 0; i < 4; i++)
	{
		rnd_state(r, &sl[i]);
		for (u32 j = 0; j < 6; j++)
		{
			v->bp_v = 1;
			v->bp_h = j == 5;
			v->bp_slot = i;
			v->bp_d = sl[i].w[j];
			v->st_wmask = sl[i].w[j];
			t.tick();
		}
		sl[i].n = 0;
	}
	v->bp_v = 0;
	memset(m->tb_c, 0, sizeof(m->tb_c));
	memset(m->tb_z, 0, sizeof(m->tb_z));
	for (u32 rd = 0; rd <= a.iters; rd++)
	{
		bool last = rd == a.iters;
		//this tile's quads (none in the last round : it only stores)
		std::vector<pe_quad> qs;
		u32 nqs = last || rd == 0 ? 0 : 16 + r.u32n(rd & 1 ? 600 : 64);
		u32 zmax = r.pct(50) ? 0xFFFFFF : 0x3F;
		u32 hot[4];
		for (u32 i = 0; i < 4; i++)
			hot[i] = r.u32n(256);
		for (u32 i = 0; i < nqs; i++)
		{
			pe_quad q;
			u32 p = r.pct(50) ? hot[r.u32n(r.pct(50) ? 1 : 4)] : r.u32n(256);
			q.qx = p & 15;
			q.r = p >> 4;
			q.m = r.pct(5) ? 0 : 1 + r.u32n(15);
			if (r.pct(40))
				q.m = 15;
			u32 fk = r.u32n(4);
			q.f = fk == 0 ? 0 : fk == 1 ? 256
			                            : r.u32n(257);
			for (u32 j = 0; j < 4; j++)
			{
				q.c[j] = (u32)r.next();
				q.z[j] = (u32)r.next() & zmax;
			}
			q.pez = r.pct(50);
			q.lp = q.pez && r.pct(40);
			q.eot = false;
			q.slot = 0;
			qs.push_back(q);
		}
		//the tile's last PEZ quad closes its prim
		for (size_t i = qs.size(); i--;)
			if (qs[i].pez)
			{
				qs[i].lp = true;
				break;
			}
		if (rd)
		{
			//the eot (after reset the render buffer is free : no eot before the first SWAP)
			pe_quad e = {};
			if (!qs.empty() && r.pct(50))
				qs.back().eot = true;
			else
			{
				e.eot = true;
				qs.push_back(e);
			}
		}
		//the other buffer's work : store (512 reads) , BEGIN , load , z port ops on it ; then SWAP
		enum
		{
			O_STORE,
			O_BEGIN,
			O_LOAD,
			O_ZOTH,
			O_DONE
		};
		u32 ph = O_STORE, oa = 0, ozn = r.u32n(8);
		bool cc = r.pct(30), cz = r.pct(30);
		u32 cv = (u32)r.next() & 0xFFFFFF, zv = (u32)r.next() & zmax;
		u32 st_c = v->tb_cw, st_z = v->tb_zw;
		u32 rq = ~0u;//the tb read issued in the last clock
		u32 zexp[8] = {};//the z port read's words
		//the fifo of issued quads (index , slot) , its depth this tile ; quads taken
		std::deque<std::pair<u32, u32>> fq;
		u32 fdep = 1 + r.u32n(r.pct(50) ? 4 : 64);
		size_t qi = 0, qn = 0;
		bool hold = false;
		//the eot quad kept back till the pe is empty and the rest is done : the SWAP comes the clock after its take
		bool late = r.pct(25);
		u64 c0 = t.clk;
		while (true)
		{
			//the stream : offer the fifo's head
			bool wait = late && !fq.empty() && fq.front().first + 1 == qs.size() && (!v->idle || ph != O_DONE);
			if (!hold && !fq.empty() && !wait && !r.pct(a.stall))
				hold = true;
			const pe_quad* q = hold ? &qs[fq.front().first] : 0;
			v->in_v = hold;
			if (q)
			{
				v->in_slot = fq.front().second;
				v->in_qx = q->qx;
				v->in_r = q->r;
				v->in_m = q->m;
				for (u32 j = 0; j < 4; j++)
				{
					wset(v->in_c, 32 * j, 32, q->c[j]);
					wset(v->in_z, 24 * j, 24, q->z[j]);
				}
				v->in_f = q->f;
				v->in_pez = q->pez;
				v->in_lp = q->lp;
				v->in_eot = q->eot;
			}
			//a state slot rewrite , a word a clock
			v->bp_v = 0;
			for (u32 s = 0; s < 4; s++)
				if (sl[s].n)
				{
					u32 j = 6 - sl[s].n;
					v->bp_v = 1;
					v->bp_h = j == 5;
					v->bp_slot = s;
					v->bp_d = sl[s].w[j];
					v->st_wmask = sl[s].w[j];
					sl[s].n--;
					break;
				}
			if (!v->bp_v && r.pct(2))
			{
				u32 s = r.u32n(4);
				if (!sused[s])
					rnd_state(r, &sl[s]);
			}
			//the other buffer
			v->tb_re = 0;
			v->tb_we = 0;
			v->tc_v = 0;
			bool go = !r.pct(a.stall);
			if (ph == O_STORE)
			{
				if (!ovalid)
					ph = O_BEGIN;
				else if (go && oa < 512)
				{
					v->tb_re = 1;
					v->tb_z = oa >> 8;
					v->tb_a = oa & 255;
				}
			}
			if (ph == O_BEGIN && go)
			{
				v->tc_v = 1;
				v->tc_swap = 0;
				v->tc_cc = cc;
				v->tc_zc = cz;
				v->tc_cv = cv;
				v->tc_zv = zv;
			}
			if (ph == O_LOAD && go && !v->busy)
			{
				v->tb_we = 1;
				v->tb_z = oa >> 8;
				v->tb_a = oa & 255;
				for (u32 j = 0; j < 4; j++)
				{
					u32 w = (u32)r.next() & (v->tb_z ? zmax : 0xFFFFFF);
					wset(v->tb_wd, 32 * j, 32, w | (r.next() & 0xFF000000));
				}
			}
			//the z port : one op a clock , the render buffer under the late-z drain , the other once loaded
			v->zr_re = 0;
			v->zw_m = 0;
			u32 zop = 0;
			bool drained = !open && (u32)v->pez_rn == (iss & 1023);
			if (r.pct(drained ? 30 : 10))
			{
				if (ph == O_ZOTH && ozn && !v->busy)
					zop = 2;
				else if (rd && drained && r.pct(50))
					zop = 1;
			}
			if (zop)
			{
				v->zb = zop == 1 ? v->rb : !v->rb;
				u32 hp = hot[r.u32n(4)], za = zop == 1 && r.pct(50) ? (hp >> 4) * 8 + (hp & 15) / 2 : r.u32n(128);
				u32* zt = zop == 1 ? m->tb_z : oz;
				if (r.pct(50))
				{
					v->zr_re = 1;
					v->zr_a = za;
					for (u32 k = 0; k < 8; k++)
						zexp[k] = zt[((za >> 3) * 2 + (k >> 2)) * 32 + (za & 7) * 4 + (k & 3)];
				}
				else
				{
					u32 zm = (u32)r.next() & 255;
					v->zw_m = zm;
					v->zw_a = za;
					for (u32 k = 0; k < 8; k++)
					{
						u32 w = (u32)r.next() & zmax;
						wset(v->zw_d, 24 * k, 24, w);
						if (zm >> k & 1)
							zt[((za >> 3) * 2 + (k >> 2)) * 32 + (za & 7) * 4 + (k & 3)] = w;
					}
					if (zm)
					{
						if (zop == 1)
							m->tb_zw = true;
						else
							ozw = true;
					}
				}
				if (zop == 2)
					ozn--;
				nz++;
			}
			//issue : the model applies the quad (its slot not being rewritten) after the z port op
			if (qi < qs.size() && fq.size() < fdep && !r.pct(a.stall))
			{
				u32 s = r.u32n(4);
				if (!sl[s].n)
				{
					const pe_quad* iq = &qs[qi];
					apply(&sl[s].s, iq);
					if (iq->pez)
					{
						open = !iq->lp;
						iss += iq->lp;
					}
					fq.push_back({ (u32)qi, s });
					sused[s]++;
					qi++;
				}
			}
			//the swap , when all is done
			bool sw = ph == O_DONE && qn == qs.size() && !hold;
			if (sw)
			{
				v->tc_v = 1;
				v->tc_swap = 1;
			}
			v->eval();
			bool take = hold && v->in_rdy, tc_go = v->tc_v && v->tc_rdy;
			if (hold && !v->in_rdy)
				waits++;
			u32 zrq = v->zr_re ? zop : 0;
			t.tick();
			//results of the clock : the z port read (ZR_LAT 1)
			if (zrq)
				for (u32 k = 0; k < 8; k++)
				{
					u32 g = wget(v->zr_d, 24 * k, 24);
					if (g != zexp[k] && nzr++ < 1000)
						bad(zrq == 1 ? "z port read , render" : "z port read , other", rd, k, g, zexp[k]);
				}
			//tb_rd : the read of the last clock (TB_LAT 2 : the bank , then the register)
			if (rq != ~0u)
			{
				u32 b = rq;
				for (u32 j = 0; j < 4; j++)
				{
					u32 g = wget(v->tb_rd, 32 * j, 32), k = (b & 255) * 4 + j, e = b >> 8 ? oz[k] : oc[k];
					if (g != e)
						bad(b >> 8 ? "store z" : "store colour", rd, k, g, e);
				}
			}
			rq = v->tb_re ? (u32)v->tb_z << 8 | v->tb_a : ~0u;
			if (v->tb_re)
			{
				oa++;
				if (oa == 512)
				{
					if ((st_c != 0) != ocw || (st_z != 0) != ozw)
						bad("dirty bits (c << 1 | z)", rd, 0, st_c << 1 | st_z, (u32)ocw << 1 | ozw);
					ph = O_BEGIN;
				}
			}
			if (ph == O_BEGIN && tc_go)
			{
				ocw = ozw = false;
				for (u32 k = 0; k < 1024; k++)
				{
					if (cc)
						oc[k] = cv;
					if (cz)
						oz[k] = zv;
				}
				oa = cc ? (cz ? 512 : 256) : 0;
				ph = oa == 512 ? O_ZOTH : O_LOAD;
			}
			else if (ph == O_LOAD && v->tb_we)
			{
				for (u32 j = 0; j < 4; j++)
				{
					u32 w = wget(v->tb_wd, 32 * j, 24);
					(v->tb_z ? oz : oc)[(oa & 255) * 4 + j] = w;
				}
				oa++;
				if (oa == 256 && cz)
					oa = 512;
				if (oa == 512)
					ph = O_ZOTH;
			}
			if (ph == O_ZOTH && !ozn)
				ph = O_DONE;
			if (take)
			{
				sused[fq.front().second]--;
				fq.pop_front();
				hold = false;
				qn++;
				nq++;
			}
			if (sw && tc_go)
				break;
			if (t.clk - c0 > 200000)
			{
				bad("stuck , phase", rd, ph, (u32)qn, (u32)qs.size());
				break;
			}
		}
		v->tc_v = 0;
		v->in_v = 0;
		v->eval();
		//the model's swap
		for (u32 k = 0; k < 1024; k++)
		{
			std::swap(oc[k], m->tb_c[k]);
			std::swap(oz[k], m->tb_z[k]);
		}
		std::swap(ocw, m->tb_cw);
		std::swap(ozw, m->tb_zw);
		ovalid = rd >= 1;
		if (fail > 50)
			break;
	}
	printf("pe_fuzz: %u rounds , %llu quads , %llu z port ops , %llu clocks , %llu clocks a quad waited : %u failures\n", a.iters,
	       (unsigned long long)nq, (unsigned long long)nz, (unsigned long long)t.clk, (unsigned long long)waits, fail);
	delete m;
	return fail != 0;
}
