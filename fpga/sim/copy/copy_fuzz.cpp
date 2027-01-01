//copy_fuzz : crl_copy (fpga/rtl/copy) in lockstep w/ the c model's copy unit (mdl_copy) , docs/fpga/RTL.md 6.11 / 7.
//a copy : the model's state goes into the dut (the efb tiles in ddr3 , the tile states in the bench's table , the
//ring over cr_* ; guest ram stays in sync) , then the 14 words on cy_* w/ random gaps , and both run :
//  ddr3       tb_ddr3 , random latency and waitrequest ; guest ram at GUEST_TOP (GUEST_FWD 1 up , 0 down w/ the bytes
//             of a line reversed) , the efb at EFB_BASE (colour , z + 0x200000)
//  tile state the cp's table (4.13) : reads TS_LAT 2 , writes , flushes (fl_*) after a random delay , applied to ddr3
//  wr_idle    the port's write queue : a taken write beat reaches ddr3 a random time later (in order ; a read taken
//             before that sees the old bytes : stricter than the port , RTL.md 4.10) , wr_idle once the queue is
//             empty (now and then a beat waits up to 2000 clocks , half the staging area's beats) ; cy_done w/ a write
//             in the queue or on the port is a failure
//  inv        tex_l1's port , random ready ; the invalidates compared w/ the model's (mdl_tc_drop) as a multiset
//then guest ram (every byte the model changed or the dut wrote) , every efb tile and tile state and the ring are
//compared . modes :
//  copy_fuzz [--iters n] [--seed s] [--stall p] [--fwd 0|1]   random copies (mdl_fz_copy) on random efb / pending
//                                                              states / ring / guest ram
//  copy_fuzz --directed [--fwd 0|1]                            the corner cases (dir_cases)
//  copy_fuzz --chain n [..]                                    either of them n copies at a time , the next copy's words
//                                                              on cy_* while one runs , compared after the last
//  copy_fuzz --reset p [..]                                    p % of the runs (a copy , a chain) are cut by a reset at
//                                                              a random clock first , then run whole
//  copy_fuzz --ram bytes [..]                                  a guest ram of that size (4 kb pages) , the random copies
//                                                              in it and around its end
//  copy_fuzz --lat a:b [..]                                    ddr3's latency (10:60)
//  copy_fuzz --gold file.ngv [--fwd 0|1]                       a golden vector's copies : the model runs the
//                                                              vector , before each COPY its state goes into the dut
//  copy_fuzz --rate [--stall p]                                full screen copies , clocks each (RTL.md 6.11's rates)
#include "tb.h"
#include "tb_ddr3.h"
#include "Vcrl_copy.h"
#include "mdl.h"
#include <algorithm>
#include <deque>
#include <tuple>
#include <vector>

void mdl_fz_copy(u32 seed, gx_snap* st);

static const u32 RAM_BYTES = 24u << 20;
static const u32 GUEST_TOP = 0x35800000u, EFB_BASE = 0x32C00000u;
static const u8 cy_regs[14] = { BP_COPY_SRC, BP_COPY_SIZE, BP_COPY_DST, BP_COPY_STRIDE, BP_COPY_YSCALE, BP_CLEAR_AR, BP_CLEAR_GB,
                                BP_CLEAR_Z, BP_COPY_FILTER0, BP_COPY_FILTER1, BP_PE_CTRL, BP_BLEND, BP_ZMODE, BP_COPY };

typedef std::tuple<u32, u32, u32> inv_t;
static std::vector<inv_t> m_inv;
static void hk_drop(mdl*, u32 kind, u32 lo, u32 hi)
{
	m_inv.push_back(inv_t(kind, lo, hi));
}
//the model calls these w/o a check when hooks are set (golden vectors run the whole model)
static void hk_tile(mdl*)
{
}
static void hk_isp_z(mdl*, u32, u32, u32, bool, bool)
{
}
static void hk_pe_px(mdl*, const mdl_state*, u32, u32, const u8*, u32, u32, bool)
{
}

struct bench
{
	tb<Vcrl_copy>* t;
	tb_ddr3* d;
	tb_rng r;
	mdl* m;
	bool fwd, verbose = false, trace = false;
	u32 stall, rb;//back pressure % , guest ram bytes
	u32 rst_pct = 0, cuts = 0;//runs cut by a reset first , % ; how many were
	mdl_tst ts[MDL_TILES];
	std::vector<u8> old;
	std::vector<u32> gw;//guest bytes the dut wrote (pa)
	std::vector<inv_t> d_inv;
	//the port's write queue : a beat , its clock in ddr3
	struct pw
	{
		u64 t, a;
		u32 wd[4];
		u16 be;
	};
	std::deque<pw> wq;
	void wq_run(u64 now)
	{
		while (!wq.empty() && wq.front().t <= now)
		{
			const pw& w = wq.front();
			for (u32 k = 0; k < 16; k++)
				if (w.be >> k & 1)
					d->wr(w.a + k, (const u8*)w.wd + k, 1);
			wq.pop_front();
		}
	}
	u64 clocks = 0, copies = 0, cyc_max = 0;
	u32 fails = 0, hangs = 0;

	bench(u64 seed, bool f, u32 s, u32 ram, u32 lmin = 10, u32 lmax = 60) : r(seed), fwd(f), stall(s), rb(ram)
	{
		tb_ddr3::cfg c;
		c.lat_min = lmin;
		c.lat_max = lmax;
		c.wait_pct = s / 3;
		c.seed = seed;
		d = new tb_ddr3(c);
		t = new tb<Vcrl_copy>([](Vcrl_copy* v) {
			v->cy_v = 0;
			v->cr_we = v->cr_re = 0;
			v->fl_rdy = 0;
			v->fl_done = 0;
			v->m_wait = 0;
			v->m_rv = 0;
			v->wr_idle = 1;
			v->inv_rdy = 0;
		});
		mdl_cfg mc;
		mdl_cfg_default(&mc);
		m = new mdl;
		mdl_init(m, &mc, rb);
		static mdl_hooks hk = {};
		hk.tc_drop = hk_drop;
		hk.tile_begin = hk.tile_end = hk_tile;
		hk.isp_z = hk_isp_z;
		hk.pe_px = hk_pe_px;
		m->hk = &hk;
		Vcrl_copy* v = t->v;
		v->efb_base = EFB_BASE;
		v->guest_top = GUEST_TOP;
		v->guest_size = rb;
		v->guest_fwd = fwd;
	}
	u64 phys(u32 pa) const
	{
		return fwd ? (u64)GUEST_TOP + pa : (u64)GUEST_TOP - 1 - pa;
	}
	//guest ram : the model's into ddr3
	void ram_load()
	{
		if (fwd)
			d->wr(GUEST_TOP, m->ram.data(), rb);
		else
		{
			std::vector<u8> rv(m->ram.rbegin(), m->ram.rend());
			d->wr(GUEST_TOP - rb, rv.data(), rb);
		}
	}
	void efb_load()
	{
		for (u32 k = 0; k < MDL_TILES; k++)
		{
			d->wr(EFB_BASE + k * 4096, m->sd_c[k], 4096);
			d->wr(EFB_BASE + 0x200000 + k * 4096, m->sd_z[k], 4096);
			ts[k] = m->ts[k];
		}
	}
	void ring_load()
	{
		Vcrl_copy* v = t->v;
		for (u32 i = 0; i < 512; i++)
		{
			v->cr_we = 1;
			v->cr_a = i;
			memcpy(&v->cr_wd, m->cring[i >> 8][(i >> 4) & 15][i & 15], 4);
			v->eval();
			t->tick();
		}
		v->cr_we = 0;
	}
	u32 ring_cmp()
	{
		Vcrl_copy* v = t->v;
		u32 n = 0;
		//cr_rd 2 clocks after cr_re : the word read in clock i is out after edge i + 1
		for (u32 i = 0; i < 512 + 1; i++)
		{
			v->cr_re = i < 512;
			v->cr_a = i & 511;
			v->eval();
			t->tick();
			if (i >= 1)
			{
				u32 j = i - 1, w;
				memcpy(&w, m->cring[j >> 8][(j >> 4) & 15][j & 15], 4);
				if (v->cr_rd != w && n++ < (verbose ? 64u : 4u))
					printf("copy_fuzz: ring word %u : %08x , model %08x\n", j, v->cr_rd, w);
			}
		}
		v->cr_re = 0;
		return n;
	}

	//the tile state bits of the port
	static void ts_pack(const mdl_tst& s, VlWide<3>& w)
	{
		u64 lo = (u64)s.cpend | (u64)s.zpend << 1 | (u64)(s.cmask & 0xFFFFFF) << 2 | (u64)(s.cval & 0xFFFFFF) << 26 | (u64)(s.zval & 0x3FFF) << 50;
		w[0] = (u32)lo;
		w[1] = (u32)(lo >> 32);
		w[2] = (s.zval & 0xFFFFFF) >> 14;
	}
	static void ts_unpack(const VlWide<3>& w, mdl_tst* s)
	{
		u64 lo = (u64)w[0] | (u64)w[1] << 32;
		s->cpend = lo & 1;
		s->zpend = lo >> 1 & 1;
		s->cmask = (u32)(lo >> 2) & 0xFFFFFF;
		s->cval = (u32)(lo >> 26) & 0xFFFFFF;
		s->zval = (u32)(lo >> 50) | (w[2] & 0x3FF) << 14;
	}
	void flush(u32 k)
	{
		mdl_tst* s = &ts[k];
		for (u32 i = 0; i < 1024; i++)
		{
			if (s->cpend)
			{
				u32 a = EFB_BASE + k * 4096 + i * 4;
				d->w32(a, (d->r32(a) & ~s->cmask) | (s->cval & s->cmask));
			}
			if (s->zpend)
				d->w32(EFB_BASE + 0x200000 + k * 4096 + i * 4, s->zval);
		}
		s->cpend = s->zpend = false;
	}

	void reset()
	{
		Vcrl_copy* v = t->v;
		v->cy_v = 0;
		v->m_rv = 0;
		v->fl_done = 0;
		v->rst = 1;
		for (u32 k = 0; k < 4; k++)
			t->tick();
		v->rst = 0;
	}

	//n copies back to back . false : a failure
	bool run(const gx_snap* st, const char* tag, u32 n = 1)
	{
		Vcrl_copy* v = t->v;
		efb_load();
		ring_load();
		old = m->ram;
		m_inv.clear();
		d_inv.clear();
		gw.clear();
		//the dut (the model after it : a cut run starts again from its state)
		u32 wi = 0, dn = 0;
		bool done = false;
		u32 tsq_t[3] = {}, tsq_v = 0;//the reads of the last clocks
		s32 fl_t = -1;
		u32 fl_wait = 0;
		bool fl_pulse = false;
		u32 idle_cnt = 0, idle_need = 0;
		u64 c0 = t->clk, c1 = c0, lim = 20000000ull, cut = ~0ull;
		//now and then in the setup , else anywhere in what the copies take on average (one that is done before : no reset)
		if (rst_pct && r.pct(rst_pct))
			cut = c0 + 1 + (r.pct(30) ? r.u32n(120) : r.u32n((u32)(copies ? clocks / copies : 20000) * n + 1));
		while (!done)
		{
			if (t->clk == cut)
			{
				//what was on the port is the terminator's (crl_de10_term) , not the dut's any more
				reset();
				d->q.clear();
				d->wb = false;
				wq.clear();
				for (u32 a : gw)
					d->wr(phys(a), &m->ram[a], 1);
				gw.clear();
				d_inv.clear();
				efb_load();
				ring_load();
				wi = dn = tsq_v = 0;
				fl_t = -1;
				fl_pulse = false;
				idle_cnt = idle_need = 0;
				c0 = c1 = t->clk;
				cuts++;
			}
			//inputs
			v->cy_v = wi < 14 * n && !r.pct(stall);
			v->cy_d = wi < 14 * n ? st[wi / 14].bp[cy_regs[wi % 14]] : 0;
			if (tsq_v >> 1 & 1)
				ts_pack(ts[tsq_t[1]], v->ts_rd);
			v->fl_rdy = fl_t < 0 && !r.pct(stall);
			v->fl_done = fl_pulse;
			v->inv_rdy = !r.pct(stall);
			wq_run(t->clk);
			v->wr_idle = wq.empty() && idle_cnt >= idle_need;
			tb_ddr3::out o;
			d->pre(&o);
			v->m_wait = o.wait;
			v->m_rv = o.rv;
			memcpy(&v->m_rd_d, o.rd, 16);
			v->eval();
			//outputs of the clock
			if (v->cy_v && v->cy_rdy)
				wi++;
			tsq_v = (tsq_v << 1) | v->ts_re;
			tsq_t[1] = tsq_t[0];
			tsq_t[0] = v->ts_t;
			if (v->ts_we)
				ts_unpack(v->ts_wd, &ts[v->ts_wt]);
			fl_pulse = false;
			if (v->fl_v && v->fl_rdy)
			{
				fl_t = v->fl_t;
				fl_wait = r.u32n(stall + 1);
			}
			else if (fl_t >= 0 && fl_wait-- == 0)
			{
				flush((u32)fl_t);
				fl_t = -1;
				fl_pulse = true;
			}
			if (v->inv_v && v->inv_rdy)
				d_inv.push_back(inv_t(v->inv_kind, v->inv_lo, v->inv_hi));
			tb_ddr3::in i;
			i.rd = v->m_rd;
			i.wr = v->m_wr;
			i.a = v->m_a >> 4;
			i.n = v->m_n;
			memcpy(i.wd, &v->m_wd, 16);
			i.be = v->m_be;
			if ((i.rd || i.wr) && (v->m_a & 15))
				d->err("an address not 16 aligned");
			if (i.wr && !o.wait)
			{
				u64 a = (u64)(d->wb ? d->wa + d->wi : i.a) << 4;
				//into the write queue , not ddr3 (the port's beat w/o its bytes)
				pw w;
				w.t = t->clk + 1 + r.u32n(8 + stall) + (r.pct(1) || (a >> 16 == (EFB_BASE + 0x380000) >> 16 && r.pct(50)) ? r.u32n(2000) : 0);
				if (!wq.empty() && wq.back().t > w.t)
					w.t = wq.back().t;
				w.a = a;
				memcpy(w.wd, i.wd, 16);
				w.be = i.be;
				wq.push_back(w);
				if (trace)
					printf("wr %08llx be %04x %08x %08x %08x %08x\n", (unsigned long long)a, i.be, i.wd[0], i.wd[1], i.wd[2], i.wd[3]);
				for (u32 k = 0; k < 16; k++)
				{
					if (!(i.be >> k & 1))
						continue;
					u64 b = a + k;
					if (fwd && b >= GUEST_TOP && b < (u64)GUEST_TOP + rb)
						gw.push_back((u32)(b - GUEST_TOP));
					else if (!fwd && b < GUEST_TOP && b >= (u64)GUEST_TOP - rb)
						gw.push_back((u32)(GUEST_TOP - 1 - b));
					else if (b < EFB_BASE || b >= (u64)EFB_BASE + 0x400000)
						d->err("a write outside guest ram and the efb");
				}
				i.be = 0;
				idle_cnt = 0;
				idle_need = r.u32n(stall / 2 + 1);
			}
			else
				idle_cnt++;
			if (v->cy_done)
			{
				done = ++dn == n;
				cyc_max = t->clk - c1 > cyc_max ? t->clk - c1 : cyc_max;
				c1 = t->clk;
				if (wi < 14 * dn || wi > 14 * dn + 1)
					d->err("cy_done and the words taken don't fit");
				if (!wq.empty() || v->m_wr)
					d->err("cy_done w/ a write not taken by the port");
			}
			d->post(i);
			t->tick();
			if (t->clk - c1 > lim)
			{
				const u32* bp = st[dn < n ? dn : 0].bp;
				printf("copy_fuzz: %s : no cy_done in %llu clocks : src %u,%u size %ux%u dst %08x stride %u ys %u copy %05x pe %u\n", tag,
				       (unsigned long long)lim, bp[BP_COPY_SRC] & 0x3FF, bp[BP_COPY_SRC] >> 10 & 0x3FF, (bp[BP_COPY_SIZE] & 0x3FF) + 1,
				       (bp[BP_COPY_SIZE] >> 10 & 0x3FF) + 1, bp[BP_COPY_DST] << 5, bp[BP_COPY_STRIDE] << 5, bp[BP_COPY_YSCALE], bp[BP_COPY],
				       bp[BP_PE_CTRL]);
				fails++;
				hangs++;
				//a reset for the next copy
				reset();
				*d = tb_ddr3(d->c);
				wq.clear();
				ram_load();
				return false;
			}
		}
		wq_run(~0ull);
		for (u32 k = 0; k < n; k++)
			mdl_copy(m, st + k);
		clocks += t->clk - c0;
		copies += n;
		return check(st + n - 1, tag);
	}

	bool check(const gx_snap* st, const char* tag)
	{
		u32 nr = 0, ne = 0, nt = 0, ni = 0;
		//guest ram : the model's changed bytes and the dut's written ones
		std::vector<u32> chk = gw;
		for (u32 a = 0; a < rb; a += 4096)
			if (memcmp(&old[a], &m->ram[a], 4096))
				for (u32 k = 0; k < 4096; k++)
					if (old[a + k] != m->ram[a + k])
						chk.push_back(a + k);
		std::sort(chk.begin(), chk.end());
		chk.erase(std::unique(chk.begin(), chk.end()), chk.end());
		for (u32 a : chk)
		{
			u8 b;
			d->rd(phys(a), &b, 1);
			if (b != m->ram[a])
			{
				if (nr++ < 4)
					printf("copy_fuzz: %s : ram %07x : %02x , model %02x (was %02x)\n", tag, a, b, m->ram[a], old[a]);
				d->wr(phys(a), &m->ram[a], 1);
			}
		}
		//the efb , the tile states
		for (u32 k = 0; k < MDL_TILES; k++)
		{
			for (u32 i = 0; i < 1024; i++)
			{
				u32 c = d->r32(EFB_BASE + k * 4096 + i * 4) & 0xFFFFFF, z = d->r32(EFB_BASE + 0x200000 + k * 4096 + i * 4) & 0xFFFFFF;
				if (c != m->sd_c[k][i] || z != m->sd_z[k][i])
				{
					if (ne++ < 4)
						printf("copy_fuzz: %s : efb tile %u px %u,%u : %06x %06x , model %06x %06x\n", tag, k, i & 31, i >> 5, c, z,
						       m->sd_c[k][i], m->sd_z[k][i]);
				}
			}
			const mdl_tst &a = ts[k], &b = m->ts[k];
			if (a.cpend != b.cpend || a.zpend != b.zpend || (a.cpend && (a.cmask != b.cmask || a.cval != b.cval)) || (a.zpend && a.zval != b.zval))
			{
				if (nt++ < 4)
					printf("copy_fuzz: %s : tile %u state %u %u %06x %06x %06x , model %u %u %06x %06x %06x\n", tag, k, a.cpend, a.zpend, a.cmask,
					       a.cval, a.zval, b.cpend, b.zpend, b.cmask, b.cval, b.zval);
			}
		}
		u32 ng = ring_cmp();
		std::vector<inv_t> x = m_inv, y = d_inv;
		std::sort(x.begin(), x.end());
		std::sort(y.begin(), y.end());
		if (x != y)
		{
			ni = 1;
			printf("copy_fuzz: %s : %zu invalidates , model %zu\n", tag, y.size(), x.size());
			for (u32 k = 0; k < x.size() && k < 4; k++)
				printf("  model %u %08x %08x\n", std::get<0>(x[k]), std::get<1>(x[k]), std::get<2>(x[k]));
			for (u32 k = 0; k < y.size() && k < 4; k++)
				printf("  dut   %u %08x %08x\n", std::get<0>(y[k]), std::get<1>(y[k]), std::get<2>(y[k]));
		}
		if (d->errs)
		{
			printf("copy_fuzz: %s : %llu port errors\n", tag, (unsigned long long)d->errs);
			d->errs = 0;
			ni++;
		}
		if (nr || ne || nt || ng || ni)
		{
			const u32* bp = st->bp;
			printf("copy_fuzz: %s : src %u,%u size %ux%u dst %08x stride %u ys %u copy %05x pe %u f %06x %05x : %u ram bytes , "
			       "%u efb pixels , %u tile states , %u ring words differ\n",
			       tag, bp[BP_COPY_SRC] & 0x3FF, bp[BP_COPY_SRC] >> 10 & 0x3FF, (bp[BP_COPY_SIZE] & 0x3FF) + 1, (bp[BP_COPY_SIZE] >> 10 & 0x3FF) + 1,
			       bp[BP_COPY_DST] << 5, bp[BP_COPY_STRIDE] << 5, bp[BP_COPY_YSCALE], bp[BP_COPY], bp[BP_PE_CTRL], bp[BP_COPY_FILTER0],
			       bp[BP_COPY_FILTER1], nr, ne, nt, ng);
			fails++;
			return false;
		}
		return true;
	}

	//random efb , pending states , ring
	void rnd_efb()
	{
		for (u32 k = 0; k < MDL_TILES; k++)
		{
			mdl_tst* s = &m->ts[k];
			memset(s, 0, sizeof(*s));
			for (u32 i = 0; i < 1024; i++)
			{
				m->sd_c[k][i] = (u32)r.next() & 0xFFFFFF;
				m->sd_z[k][i] = (u32)r.next() & 0xFFFFFF;
			}
			if (r.pct(25))
			{
				s->cpend = true;
				s->cmask = r.pct(50) ? 0xFFFFFF : (u32)r.next() & 0xFFFFFF;
				s->cval = (u32)r.next() & s->cmask;
			}
			if (r.pct(25))
			{
				s->zpend = true;
				s->zval = (u32)r.next() & 0xFFFFFF;
			}
		}
		for (u32 i = 0; i < sizeof(m->cring); i++)
			((u8*)m->cring)[i] = (u8)r.next();
	}
};

static void set(gx_snap* st, u32 x0, u32 y0, u32 w, u32 h, u32 dst, u32 stride, u32 copy, u32 pe = 0)
{
	memset(st, 0, sizeof(*st));
	st->bp[BP_COPY_SRC] = x0 | y0 << 10;
	st->bp[BP_COPY_SIZE] = (w - 1) | (h - 1) << 10;
	st->bp[BP_COPY_DST] = dst >> 5;
	st->bp[BP_COPY_STRIDE] = stride;
	st->bp[BP_COPY_YSCALE] = 256;
	st->bp[BP_COPY_FILTER0] = 21 << 12 | 22 << 18;
	st->bp[BP_COPY_FILTER1] = 21;
	st->bp[BP_PE_CTRL] = pe;
	st->bp[BP_COPY] = copy;
	st->bp[BP_CLEAR_AR] = 0x1234;
	st->bp[BP_CLEAR_GB] = 0x5678;
	st->bp[BP_CLEAR_Z] = 0xABCDEF;
	st->bp[BP_BLEND] = 0x18;
	st->bp[BP_ZMODE] = 0x17;
}

//the corner cases (RTL.md 6.11 tests)
static void dir_cases(std::vector<gx_snap>& v)
{
	gx_snap s;
	const u32 D = 0x100000, X = 0x4000;
	//xfb strides : S 0 , 1 , gw / 16 - 1 , normal ; w 40 (gw 48)
	for (u32 S : { 0u, 1u, 2u, 3u, 5u })
	{
		set(&s, 8, 8, 40, 20, D, S, X);
		v.push_back(s);
	}
	//odd x , odd heights w/ each clamp , filters
	for (u32 cl = 0; cl < 4; cl++)
		for (u32 x0 : { 3u, 4u, 17u })
			for (u32 h : { 1u, 2u, 15u, 17u, 33u })
			{
				set(&s, x0, 5 + cl, 21, h, D, 4, X | cl);
				s.bp[BP_COPY_FILTER0] = 0x123456 & 0xFFFFFF;
				s.bp[BP_COPY_FILTER1] = 0x2A5A5;
				v.push_back(s);
				set(&s, x0, 6 + cl, 20, h, D, 4, cl | 1 << 4);
				s.bp[BP_COPY_FILTER0] = 0x0C30C3;
				s.bp[BP_COPY_FILTER1] = 0x30C3;
				v.push_back(s);
			}
	//yscale
	for (u32 ys : { 1u, 255u, 256u, 257u, 511u })
	{
		set(&s, 0, 0, 16, 40, D, 2, X | 1 << 10);
		s.bp[BP_COPY_YSCALE] = ys;
		v.push_back(s);
	}
	//the line position past 18 bits : 1024 lines , s 256 (and 255) , field mode 2
	for (u32 ys : { 256u, 255u })
		for (u32 fm : { 0u, 2u })
		{
			set(&s, 0, 0, 16, 1024, D, 2, X | 1 << 10 | fm << 12);
			s.bp[BP_COPY_YSCALE] = ys;
			v.push_back(s);
		}
	//field modes 2 , 3 (and 1)
	for (u32 fm = 1; fm < 4; fm++)
	{
		set(&s, 0, 0, 32, 30, D, 4, X | fm << 12);
		v.push_back(s);
	}
	//end of ram : the last lines
	set(&s, 0, 0, 64, 30, RAM_BYTES - 32 * 10 * 4, 4, X);
	v.push_back(s);
	//end of ram w/ overlapping lines (S < gw / 16 , rule (a)) : line k + 1 not in ram , chunk (g , k) written
	for (u32 S : { 1u, 2u, 3u })
		for (u32 fm : { 0u, 2u })
		{
			set(&s, 0, 0, 64, 20, RAM_BYTES - 128 - 32 * S * 5, S, X | fm << 12);
			v.push_back(s);
		}
	//overlapping lines w/ field modes and y scales
	for (u32 S : { 1u, 2u, 3u })
		for (u32 fm : { 2u, 3u })
			for (u32 ys : { 200u, 256u, 300u })
			{
				set(&s, 4, 2, 60, 24, D, S, X | fm << 12 | 1 << 10);
				s.bp[BP_COPY_YSCALE] = ys;
				v.push_back(s);
			}
	set(&s, 0, 0, 64, 64, RAM_BYTES - 32 * 9, 1, 1 << 4);
	v.push_back(s);
	//every texture format , box filter , z sources , gamma , intensity
	for (u32 tf = 0; tf < 8; tf++)
		for (u32 bx = 0; bx < 2; bx++)
			for (u32 pe : { 0u, 1u, 2u, 3u })
			{
				set(&s, 2, 4, 37, 23, D, (bx ? 6u : 12u), tf << 4 | bx << 9 | (tf & 1) << 3 | (pe == 1 ? 1u << 7 : 0u), pe);
				v.push_back(s);
			}
	//box filter overlap : stride < a row's bytes (staging)
	for (u32 tf : { 0u, 3u, 6u })
	{
		set(&s, 0, 0, 64, 32, D, 1, tf << 4 | 1 << 9);
		v.push_back(s);
		set(&s, 0, 0, 100, 20, D, 0, tf << 4 | 1 << 9);
		v.push_back(s);
	}
	//clear shapes : odd / even h , odd y , cb , partial / whole tiles , z tests
	for (u32 zm : { 0x00u, 0x11u, 0x1Fu, 0x15u, 0x17u })
		for (u32 cb = 0; cb < 2; cb++)
			for (auto sh : { std::make_tuple(0u, 0u, 64u, 64u), std::make_tuple(3u, 1u, 40u, 33u), std::make_tuple(1u, 7u, 30u, 16u),
			                 std::make_tuple(0u, 9u, 64u, 12u), std::make_tuple(32u, 32u, 64u, 15u), std::make_tuple(600u, 500u, 40u, 28u) })
				for (u32 pe : { 0u, 1u, 2u, 3u })
				{
					set(&s, std::get<0>(sh), std::get<1>(sh), std::get<2>(sh), std::get<3>(sh), D, 8, X | 1 << 11 | cb << 1, pe);
					s.bp[BP_ZMODE] = zm;
					s.bp[BP_BLEND] = (pe * 8) & 0x18;
					v.push_back(s);
				}
	//every z function w/ update (at equality a test passed or not writes the same word) , and the clears whose
	//whole rows end on a tile's last row (yf == by1 : 31 , 63 , the bottom tiles' 527)
	for (u32 f = 0; f < 8; f++)
		for (auto sh : { std::make_tuple(0u, 0u, 64u, 64u), std::make_tuple(3u, 1u, 40u, 33u), std::make_tuple(0u, 1u, 64u, 63u),
		                 std::make_tuple(0u, 449u, 64u, 79u) })
			for (u32 pe : { 0u, 3u })
			{
				set(&s, std::get<0>(sh), std::get<1>(sh), std::get<2>(sh), std::get<3>(sh), D, 8, X | 1 << 11, pe);
				s.bp[BP_ZMODE] = 0x11 | f << 1;
				v.push_back(s);
			}
	for (u32 cb = 0; cb < 2; cb++)
		for (auto sh : { std::make_tuple(0u, 1u, 64u, 63u), std::make_tuple(0u, 3u, 64u, 61u), std::make_tuple(32u, 449u, 64u, 79u),
		                 std::make_tuple(0u, 451u, 96u, 77u), std::make_tuple(0u, 3u, 64u, 63u) })
			for (u32 zm : { 0x00u, 0x17u, 0x1Fu })
			{
				set(&s, std::get<0>(sh), std::get<1>(sh) + cb * 2, std::get<2>(sh), std::get<3>(sh), D, 8, X | 1 << 11 | cb << 1);
				s.bp[BP_ZMODE] = zm;
				v.push_back(s);
			}
	//clears of a few rows (2 rows from an odd y w/ the clamp : one above the rect) , and past the efb's last row
	for (u32 cb = 0; cb < 2; cb++)
		for (u32 y0 : { 1u, 6u, 31u, 511u, 525u, 527u })
			for (u32 h : { 1u, 2u, 3u, 16u, 17u, 18u })
			{
				set(&s, 5, y0, 38, h, D, 8, X | 1 << 11 | cb << 1);
				s.bp[BP_ZMODE] = 0x1F;
				v.push_back(s);
			}
	//the stale line (odd heights w/ a filter) on every block shape , 8 pair tiles (h 15 , 31 , 47) and less , narrow ones
	for (u32 tf : { 0u, 1u, 3u, 6u })
		for (u32 bx = 0; bx < 2; bx++)
			for (u32 cl : { 0u, 3u })
				for (auto sh : { std::make_tuple(1u, 3u), std::make_tuple(6u, 7u), std::make_tuple(9u, 15u), std::make_tuple(18u, 19u),
				                 std::make_tuple(37u, 31u), std::make_tuple(29u, 35u), std::make_tuple(22u, 47u) })
				{
					set(&s, 6, 3, std::get<0>(sh), std::get<1>(sh), D, 12, tf << 4 | bx << 9 | cl);
					s.bp[BP_COPY_FILTER0] = 0x0C30C3;
					s.bp[BP_COPY_FILTER1] = 0x30C3;
					v.push_back(s);
				}
	//xfb : odd widths and heights , strides around a line's bytes
	for (u32 w : { 1u, 15u, 17u, 47u })
		for (u32 h : { 1u, 3u, 18u, 31u })
			for (u32 S : { 0u, 1u, 3u, 7u })
			{
				set(&s, 7, 9, w, h, D, S, X | (w & 2) << 9);
				s.bp[BP_COPY_YSCALE] = 219;
				s.bp[BP_COPY_FILTER0] = 0x0C30C3;
				s.bp[BP_COPY_FILTER1] = 0x30C3;
				v.push_back(s);
			}
	//texture rows up to the end of ram , one block row to 64
	for (u32 tf : { 0u, 4u, 6u })
		for (u32 k : { 0u, 1u, 8u, 31u, 64u })
			for (u32 e : { 0u, 1u })
			{
				u32 rb = tf == 6 ? 8 * 64 : tf == 4 ? 8 * 32
				                                    : 4 * 32;
				set(&s, 0, 0, 32, 256, RAM_BYTES - rb - 64 * k + 32 * e, 2, tf << 4);
				v.push_back(s);
			}
}

//full screen copies for the rates : {name , copy registers}
static void rate_cases(std::vector<std::pair<const char*, gx_snap>>& v)
{
	gx_snap s;
	const u32 D = 0x100000, X = 0x4000;
	set(&s, 0, 0, 640, 448, D, 40, X);
	v.push_back({ "xfb 640x448", s });
	set(&s, 0, 0, 640, 448, D, 40, X | 1 << 7);
	v.push_back({ "xfb 640x448 gamma 1.7", s });
	set(&s, 0, 0, 640, 448, D, 40, X | 1 << 10);
	s.bp[BP_COPY_YSCALE] = 239;
	v.push_back({ "xfb 640x448 to 480 lines", s });
	set(&s, 0, 0, 640, 448, D, 160, 6 << 4);
	v.push_back({ "tex rgba8 640x448", s });
	set(&s, 0, 0, 640, 448, D, 80, 4 << 4);
	v.push_back({ "tex rgb565 640x448", s });
	set(&s, 0, 0, 640, 448, D, 20, 1 << 4 | 1 << 9);
	v.push_back({ "tex i8 640x448 box", s });
	set(&s, 0, 0, 640, 448, D, 40, X | 1 << 11);
	s.bp[BP_ZMODE] = 0x1F;
	v.push_back({ "xfb 640x448 + clear (z always)", s });
	set(&s, 0, 0, 640, 448, D, 40, X | 1 << 11);
	s.bp[BP_ZMODE] = 0x17;
	v.push_back({ "xfb 640x448 + clear (z test)", s });
}

//a golden vector : the model runs it (gx_model's loop) , each COPY goes through the dut too , w/ the model's state
static u32 gold_run(const char* path, const tb_args& a, u32 fwd)
{
	gold_file g;
	if (!gold_open(&g, path))
	{
		gold_open_err(&g, "copy_fuzz", path);
		return 1;
	}
	if (g.hdr[3] != MDL_EFB_W || g.hdr[4] != MDL_EFB_H || g.hdr[5] != MDL_TS || g.hdr[2] > RAM_BYTES || (g.hdr[2] & 31))
	{
		printf("copy_fuzz: %s : unexpected header\n", path);
		return 1;
	}
	bench b(a.seed, fwd != 0, a.stall, g.hdr[2]);
	static const u8 cr[14] = { BP_COPY_SRC, BP_COPY_SIZE, BP_COPY_DST, BP_COPY_STRIDE, BP_COPY_YSCALE, BP_CLEAR_AR, BP_CLEAR_GB,
	                           BP_CLEAR_Z, BP_COPY_FILTER0, BP_COPY_FILTER1, BP_PE_CTRL, BP_BLEND, BP_ZMODE, BP_COPY };
	gold_rec r;
	u32 n = 0;
	char tag[64];
	while (gold_next(&g, &r) && !b.m->err)
	{
		if (r.type == GV_INIT && r.n == GV_TILES * 2048 + MDL_TMEM / 4 + GV_RING_BYTES / 4)
			mdl_init_efb(b.m, r.w, gold_init_tmem(&r), gold_init_ring(&r));
		else if (r.type == GV_MEM && r.n >= 2 && mdl_ram_ok(b.m, r.w[0], r.w[1]) && r.n >= 2 + r.w[1] / 4)
			memcpy(&b.m->ram[r.w[0]], r.b + 8, r.w[1]);
		else if (r.type == GV_DDR && r.n >= 2 && r.n >= 2 + r.w[1] / 4)
			gold_ddr_write(&b.m->ddr, r.w[0], r.b + 8, r.w[1]);
		else if (r.type == GV_CMD)
		{
			gx_snap st;
			memset(&st, 0, sizeof(st));
			if (r.w[0] >> 24 == GV_OP_COPY && r.n == 15 && gold_bp(r.w + 1, cr, 14, &st))
			{
				//mdl_cmd's ZDEAD rule (the COPY doesn't go through mdl_cmd)
				if (b.m->zd_pend)
				{
					u32 pc = r.w[11] & 0xFFFFFF, zm = r.w[13] & 0xFFFFFF, cp = r.w[14] & 0xFFFFFF;
					b.m->zd_pend = false;
					if (!((cp >> 11 & 1) && (zm >> 4 & 1) && (pc & 7) != 3))
						mdl_error(b.m, 0x05, "ZDEAD set but the next command is not a matching COPY");
				}
				b.ram_load();
				snprintf(tag, sizeof(tag), "copy %u", n);
				b.run(&st, tag);
				n++;
			}
			else
				mdl_cmd(b.m, r.w, r.n, r.recs);
		}
	}
	gold_close(&g);
	if (b.m->err)
	{
		printf("copy_fuzz: %s : model error %s\n", path, b.m->errs);
		b.fails++;
	}
	b.d->stats("copy_fuzz");
	printf("copy_fuzz: %u copies (gold , GUEST_FWD %u) , %llu clocks (longest %llu) : %u failures\n", n, fwd, (unsigned long long)b.clocks,
	       (unsigned long long)b.cyc_max, b.fails);
	return b.fails;
}

int main(int argc, char** argv)
{
	setvbuf(stdout, 0, _IOLBF, 0);
	tb_args a;
	bool dir = false, rate = false;
	const char* gold = 0;
	u32 fwd = 1;
	bool pa = false;
	u32 from = 0, chain = 1, rst_pct = 0, ram = RAM_BYTES, lmin = 10, lmax = 60;
	//strip our args , then tb_parse
	std::vector<char*> av;
	for (int i = 0; i < argc; i++)
	{
		if (!strcmp(argv[i], "--directed"))
			dir = true;
		else if (!strcmp(argv[i], "--rate"))
			rate = true;
		else if (i + 1 < argc && !strcmp(argv[i], "--fwd"))
			fwd = (u32)strtoul(argv[++i], 0, 0);
		else if (i + 1 < argc && !strcmp(argv[i], "--from"))
			from = (u32)strtoul(argv[++i], 0, 0);
		else if (i + 1 < argc && !strcmp(argv[i], "--chain"))
			chain = std::max((u32)strtoul(argv[++i], 0, 0), 1u);
		else if (i + 1 < argc && !strcmp(argv[i], "--reset"))
			rst_pct = (u32)strtoul(argv[++i], 0, 0);
		else if (i + 1 < argc && !strcmp(argv[i], "--ram"))
			ram = (u32)strtoul(argv[++i], 0, 0);
		else if (i + 1 < argc && !strcmp(argv[i], "--lat") && sscanf(argv[i + 1], "%u:%u", &lmin, &lmax) == 2)
			i++;
		else if (i + 1 < argc && !strcmp(argv[i], "--gold"))
			gold = argv[++i];
		else if (argv[i][0] == '+' && strncmp(argv[i], "+verilator+", 11))
			pa = true;//a plusarg of the rtl (+trace)
		else
			av.push_back(argv[i]);
	}
	if (!tb_parse(&a, (int)av.size(), av.data()))
		return 1;
	//the rtl's plusargs (+trace) : the context always gets the args
	tb_argc = argc;
	tb_argv = argv;
	if (gold)
		return gold_run(gold, a, fwd) != 0;
	//the directed cases are for RAM_BYTES ; the compare goes by 4 kb
	if (!ram || ram > RAM_BYTES || (ram & 4095) || (dir && ram != RAM_BYTES))
	{
		printf("copy_fuzz: --ram %u : 4 kb pages , up to 24 mb , not w/ --directed\n", ram);
		return 1;
	}
	bench b(a.seed, fwd != 0, a.stall, ram, lmin, lmax);
	b.rst_pct = rst_pct;
	b.verbose = a.verbose;
	b.trace = pa;
	tb_rng r(a.seed * 77 + 1);
	for (u32 i = 0; i < ram; i++)
		b.m->ram[i] = (u8)r.next();
	b.ram_load();
	char tag[64];
	if (rate)
	{
		std::vector<std::pair<const char*, gx_snap>> rc;
		rate_cases(rc);
		for (auto& c : rc)
		{
			b.rnd_efb();
			u64 c0 = b.clocks;
			b.run(&c.second, c.first);
			const u32* bp = c.second.bp;
			u32 px = ((bp[BP_COPY_SIZE] & 0x3FF) + 1) * ((bp[BP_COPY_SIZE] >> 10 & 0x3FF) + 1);
			printf("copy_fuzz: %-36s %9llu clocks , %.2f a pixel , %.2f ms at 100 MHz\n", c.first, (unsigned long long)(b.clocks - c0),
			       (double)(b.clocks - c0) / px, (double)(b.clocks - c0) / 1e5);
		}
		printf("copy_fuzz: %zu copies (rate , GUEST_FWD %u) : %u failures\n", rc.size(), fwd, b.fails);
		return b.fails != 0;
	}
	std::vector<gx_snap> cs;
	if (dir)
		dir_cases(cs);
	u32 n = dir ? (u32)cs.size() : a.iters;
	std::vector<gx_snap> st;
	for (u32 it = from; it < n && b.hangs < 3; it += chain)
	{
		st.resize(std::min(chain, n - it));
		for (u32 k = 0; k < st.size(); k++)
			if (dir)
				st[k] = cs[it + k];
			else
			{
				mdl_fz_copy(a.seed * 100003u + it + k, &st[k]);
				if (ram != RAM_BYTES)
					st[k].bp[BP_COPY_DST] = (r.pct(40) ? ram - 32 * r.u32n(256) : r.u32n(ram)) >> 5;
			}
		if (it % 8 == 0 || dir || it == from)
			b.rnd_efb();
		snprintf(tag, sizeof(tag), "%s %u", dir ? "case" : "iter", it);
		b.run(st.data(), tag, (u32)st.size());
		if (a.verbose)
			printf("copy_fuzz: %s done , %llu clocks\n", tag, (unsigned long long)b.clocks);
	}
	b.d->stats("copy_fuzz");
	if (rst_pct)
		printf("copy_fuzz: %u runs cut by a reset\n", b.cuts);
	if (b.hangs)
		printf("copy_fuzz: %u copies hung\n", b.hangs);
	printf("copy_fuzz: %u copies (%s , GUEST_FWD %u) , %llu clocks (longest %llu) : %u failures\n", n, dir ? "directed" : "random", fwd,
	       (unsigned long long)b.clocks, (unsigned long long)b.cyc_max, b.fails);
	return b.fails != 0;
}
