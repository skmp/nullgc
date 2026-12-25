#pragma once
#include "types.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <deque>
#include <unordered_map>
#include <vector>

//the hps ddr3 behind the f2sdram 128-bit avalon port , for the benches (docs/fpga/RTL.md 4.11 , 6.13) : a sparse
//memory , read bursts in order w/ a random latency each , random waitrequest , a beat budget a clock (bw) and
//the port's rules checked . a clock of the bench :
//  d.pre(&o)    this clock's outputs : wait , the read beat (rv , rd) ; set them on the dut , eval
//  d.post(i)    the dut's outputs of this clock (rd , wr , a , n , wd , be) : what the edge takes ; then the edge
//reads see memory as it was when the read was taken (a read taken after a write to the same bytes sees it , the
//port keeps one master's order , RTL.md 4.10) . a is the 16-byte word address (phys >> 4)
struct tb_ddr3
{
	struct cfg
	{
		u32 lat_min = 40, lat_max = 80;//clocks from a read taken to its first beat
		u32 wait_pct = 0;//waitrequest high this % of the clocks
		double bw = 1.0;//beats a clock (reads and writes together) , 1 the port's peak
		u32 max_rd = 16;//read bursts in flight (waitrequest beyond)
		u32 max_n = 32;//beats a burst
		u64 seed = 1;
	};
	struct in
	{
		bool rd, wr;
		u32 a, n;
		u32 wd[4];
		u16 be;
	};
	struct out
	{
		bool wait, rv;
		u32 rd[4];
	};
	struct burst
	{
		u64 t;//its first beat's clock
		u32 n, i;
		std::vector<u32> d;
	};

	cfg c;
	u64 now = 0, rs;
	double tok = 1;
	std::unordered_map<u64, std::vector<u8>> pg;//64 kb pages
	//ranges held outside (nullGC_clipsim's window mode : guest ram's bytes ; fpga/sim/ff : aram's too , ext_set) , 64 kb pages
	u8* ext[2] = {};
	u64 ext_lo[2] = {}, ext_n[2] = {};
	std::deque<burst> q;
	u64 last_t = 0;
	//the write burst being taken
	bool wb = false;
	u32 wa = 0, wn = 0, wi = 0;
	//this clock's outputs
	bool o_wait = false, o_rv = false;
	//stats
	u64 rd_beats = 0, wr_beats = 0, busy = 0, poison = 0, errs = 0;
	u32 wait_run = 0, wait_max = 0;

	explicit tb_ddr3(const cfg& k) : c(k), rs(k.seed * 0x9E3779B97F4A7C15ull + 1)
	{
	}
	u32 rnd(u32 n)
	{
		rs ^= rs >> 12;
		rs ^= rs << 25;
		rs ^= rs >> 27;
		return (u32)(((rs * 0x2545F4914F6CDD1Dull) >> 32) % n);
	}
	void err(const char* what)
	{
		if (errs++ < 20)
			fprintf(stderr, "tb_ddr3: clock %llu : %s\n", (unsigned long long)now, what);
	}

	void ext_set(u8* p, u64 lo, u64 n, u32 i = 0)
	{
		ext[i] = p;
		ext_lo[i] = lo;
		ext_n[i] = n;
	}
	//bytes , for the bench . unwritten bytes read 0xA5 (counted in poison by the port)
	u8* page(u64 a, bool mk)
	{
		for (u32 i = 0; i < 2; i++)
			if (ext[i] && a - ext_lo[i] < ext_n[i])
				return ext[i] + ((a & ~0xFFFFull) - ext_lo[i]);
		auto it = pg.find(a >> 16);
		if (it != pg.end())
			return it->second.data();
		if (!mk)
			return 0;
		std::vector<u8>& p = pg[a >> 16];
		p.assign(65536, 0xA5);
		return p.data();
	}
	void wr(u64 a, const void* s, u32 n)
	{
		const u8* b = (const u8*)s;
		for (u32 i = 0; i < n; i++)
			page(a + i, true)[(a + i) & 0xFFFF] = b[i];
	}
	void rd(u64 a, void* d, u32 n)
	{
		u8* b = (u8*)d;
		for (u32 i = 0; i < n; i++)
		{
			u8* p = page(a + i, false);
			b[i] = p ? p[(a + i) & 0xFFFF] : 0xA5;
		}
	}
	u32 r32(u64 a)
	{
		u32 v;
		rd(a, &v, 4);
		return v;
	}
	void w32(u64 a, u32 v)
	{
		wr(a, &v, 4);
	}

	void pre(out* o)
	{
		tok += c.bw;
		if (tok > 2)
			tok = 2;
		o_wait = (c.wait_pct && rnd(100) < c.wait_pct) || tok < 1 || q.size() >= c.max_rd;
		o_rv = !q.empty() && q.front().t <= now && tok >= 1;
		//a write beat and a read beat in one clock take 2 tokens : a read beat first
		if (o_rv && tok < 2)
			o_wait = true;
		o->wait = o_wait;
		o->rv = o_rv;
		if (o_rv)
			memcpy(o->rd, &q.front().d[q.front().i * 4], 16);
		else
			memset(o->rd, 0, 16);
	}

	void post(const in& i)
	{
		bool moved = false;
		if (o_rv)
		{
			burst& b = q.front();
			if (++b.i == b.n)
				q.pop_front();
			tok -= 1;
			rd_beats++;
			moved = true;
		}
		bool req = i.rd || i.wr;
		if (wb && i.rd)
			err("a read inside a write burst");
		if (req && (i.n < 1 || i.n > c.max_n))
			err("burst count out of range");
		if (req && ((i.a & 0xFF) + i.n > 0x100))
			err("a burst crosses 4 kb");
		if (wb && i.wr && (i.a != wa || i.n != wn))
			err("a write burst's address or count changed");
		if (req && o_wait)
			wait_run++;
		else
		{
			if (wait_run > wait_max)
				wait_max = wait_run;
			wait_run = 0;
		}
		if (req && !o_wait)
		{
			if (i.rd)
			{
				burst b;
				u64 l = c.lat_min + (c.lat_max > c.lat_min ? rnd(c.lat_max - c.lat_min + 1) : 0);
				b.t = now + l > last_t ? now + l : last_t;
				last_t = b.t + i.n;
				b.n = i.n;
				b.i = 0;
				b.d.resize(i.n * 4);
				for (u32 k = 0; k < i.n; k++)
				{
					u64 a = (u64)(i.a + k) << 4;
					if (!page(a, false))
						poison++;
					rd(a, &b.d[k * 4], 16);
				}
				q.push_back(b);
			}
			else
			{
				if (!wb)
				{
					wb = true;
					wa = i.a;
					wn = i.n;
					wi = 0;
				}
				u64 a = (u64)(wa + wi) << 4;
				const u8* s = (const u8*)i.wd;
				for (u32 k = 0; k < 16; k++)
					if (i.be >> k & 1)
						page(a + k, true)[(a + k) & 0xFFFF] = s[k];
				if (++wi == wn)
					wb = false;
				tok -= 1;
				wr_beats++;
				moved = true;
			}
		}
		busy += moved;
		now++;
	}
	bool idle() const
	{
		return q.empty() && !wb;
	}
	void stats(const char* who) const
	{
		printf("%s: ddr3 : %llu beats read , %llu written , %llu busy clocks of %llu , longest wait %u , %llu poison "
		       "beats , %llu errors\n",
		       who, (unsigned long long)rd_beats, (unsigned long long)wr_beats, (unsigned long long)busy,
		       (unsigned long long)now, wait_max, (unsigned long long)poison, (unsigned long long)errs);
	}
};
