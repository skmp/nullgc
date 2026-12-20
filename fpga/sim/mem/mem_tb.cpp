//mem [--iters n] [--seed s] [--stall p] [-v] : crl_mem (fpga/rtl/mem , docs/fpga/RTL.md 6.13) , the arbiter and the
//tile engine , against tb_ddr3 (fpga/sim/tb_ddr3.h) . four c masters on their own windows : the vi (80-beat lines as
//bursts of 3 or more , read only) , tex_l1-like 2-beat reads , cp-like mixed reads and writes (1-32 beats , random
//byte enables , gaps inside write bursts) , copy-like 2-beat writes and reads ; cp and copy also share a window ,
//handed over only at wr_idle . the tile engine runs random LOAD / STORE / FLUSH ops (random tiles , the bottom row
//tiles 320-339 often , random pending states and dirty bits) against a c model of the pe's other buffer (TB_LAT 2) .
//checked : every read beat against the bytes the master was owed when mem took the read (an expected image ,
//written as mem takes each write beat) , wr_idle (every beat mem took is on the port , no write burst open) , every
//tb write against the merge of the ddr3 word , the tile in ddr3 after every STORE / FLUSH (and its invalid rows
//untouched) , te_sc / te_sz , te_tbf / te_done order , the port's rules (tb_ddr3's errs) , and at the end ddr3 =
//the expected image byte for byte . --stall p : the ddr3's waitrequest % (latency 20-200 , bw 0.5-1 , from --seed)
//mem --rate : no wait states , every master busy (the vi a line every 1000 clocks or so) : port beats a clock
//(>= 0.95) , the vi's longest wait and the clocks of it the grant was another master's (bound 48)
//every mode : no master's request waits over SB clocks (a starved master fails , and so does one still asking at
//the end) , idle only w/ nothing owed to masters 1-4 , no write beat held and no op , idle at the end , beat = the
//clocks a beat moved . but --rate : the gate (the cp's SOFT_RESET) now and then , as the cp : no new cp request or
//tile engine op under it , and it ends 200-2200 clocks on at idle : tex_l1 and the copy take no new burst under it (a
//write burst they are inside goes on , else idle never comes : starved)
//--deep : latency 150-200 , every master asking every clock (the route fifo full most of the time)
//--stray : the bench writes a word of the ddr3 (not the expected image) in the tile of a new op now and then : must
//fail (the tile is checked against the expected image as the op starts)
#include "Vcrl_mem.h"
#include "tb.h"
#include "tb_ddr3.h"
#include <deque>
#include <vector>

#define NM 5
#define EFB 0x32C00000u
#define WVI 0x31000000u
#define WTX 0x31100000u
#define WCP 0x31200000u
#define WCY 0x31300000u
#define WSH 0x31400000u
#define WSZ 0x10000u
#define SSZ 0x4000u
#define SB 20000

typedef Vcrl_mem V;

static u32 fails;
#define FAIL(...)                                                                                                     \
	do                                                                                                                \
	{                                                                                                                 \
		if (fails++ < 20)                                                                                             \
			printf(__VA_ARGS__);                                                                                      \
	} while (0)

static INLINE u32 mrg(u32 d, u32 m, u32 v)
{
	return ((d & ~m) | (v & m)) & 0xFFFFFF;
}

//a c master : one burst at a time on the port (Avalon : a command held until taken , a write burst's beats in order
//w/ gaps) , any number of reads in flight , their beats owed in order
struct cmaster
{
	int id;
	bool rd = false, wr = false;
	u32 a = 0, n = 0, wi = 0;
	u32 wd[32][4];
	u16 be[32];
	bool gap = false;
	std::deque<std::vector<u8>> owe;//beats owed , in order
	u64 reads = 0, writes = 0, beats = 0;
	u32 wait = 0, wmax = 0, awmax = 0, aw = 0;//clocks a request waited (vi : and lost to another master)
	bool busy() const
	{
		return rd || wr;
	}
};

struct mem_tb
{
	tb_args a;
	bool rate, deep, stray;
	bool busy_all;//every master asking every clock (rate , deep)
	tb<V>* t;
	V* v;
	tb_ddr3* d;
	tb_ddr3* x;//the expected image (its pages only)
	tb_rng r;
	cmaster m[NM];
	//the shared window's owner (3 or 4) and a handover asked
	int sho = 3;
	bool shrel = false;
	u64 sh_n = 0;
	//beats mem took from the c masters , beats of theirs on the port
	u64 c_acc = 0, c_port = 0;
	//the pe's other buffer
	u32 tbm[2][1024];
	bool cw = false, zw = false;
	struct tbr
	{
		bool v, z;
		u32 a;
	} tp[3];
	//the tile engine op
	struct teop
	{
		bool v = false, run = false, tbf = false;
		u32 op, t;
		bool c, z;
		u32 cm, cv, zv;
		bool dc, dz;
		u32 pre[2][1024], snap[2][1024];
		u8 wrn[2][256];
	} op;
	u32 ops = 0, opn[3] = { 0, 0, 0 }, bot = 0;
	u64 idle[4] = { 0, 0, 0, 0 };//clocks w/o a beat : the stage empty , a read held , a read taken , a write held
	bool stop = false;
	bool gating = false;//the gate (no new cp request , no new op)

	mem_tb(const tb_args& aa, bool rt, bool dp, bool sy) : a(aa), rate(rt), deep(dp), stray(sy), r(aa.seed * 7 + 3)
	{
		busy_all = rate || deep;
		t = new tb<V>([](V* v) {
			v->m_rd = 0;
			v->m_wr = 0;
			v->te_v = 0;
			v->gate = 0;
			v->av_wait = 1;
			v->av_rv = 0;
		});
		v = t->v;
		tb_ddr3::cfg c;
		if (rate)
		{
			c.lat_min = c.lat_max = 40;
			c.wait_pct = 0;
			c.bw = 1;
			c.max_rd = 32;
		}
		else if (deep)
		{
			c.lat_min = 150;
			c.lat_max = 200;
			c.wait_pct = 0;
			c.bw = 1;
			c.max_rd = 32;
		}
		else
		{
			c.lat_min = 20 + r.u32n(60);
			c.lat_max = c.lat_min + r.u32n(200 - c.lat_min);
			c.wait_pct = a.stall > 50 ? 50 : a.stall;
			c.bw = 0.5 + r.u32n(6) * 0.1;
			c.max_rd = r.pct(50) ? 16 : 32;
		}
		c.seed = a.seed;
		d = new tb_ddr3(c);
		x = new tb_ddr3(c);
		if (a.verbose)
			printf("mem: ddr3 latency %u-%u , wait %u %% , bw %.1f , %u reads in flight\n", c.lat_min, c.lat_max,
			       c.wait_pct, c.bw, c.max_rd);
		for (int i = 0; i < NM; i++)
			m[i].id = i;
		//the windows and the efb , random bytes
		fill(WVI, WSZ);
		fill(WTX, WSZ);
		fill(WCP, WSZ);
		fill(WCY, WSZ);
		fill(WSH, SSZ);
		fill(EFB, 340 * 4096);
		fill(EFB + 0x200000, 340 * 4096);
		for (u32 z = 0; z < 2; z++)
			for (u32 i = 0; i < 1024; i++)
				tbm[z][i] = (u32)r.next() & 0xFFFFFF;
		memset(tp, 0, sizeof(tp));
		v->efb_base = EFB;
	}
	~mem_tb()
	{
		delete t;
		delete d;
		delete x;
	}
	void fill(u32 b, u32 n)
	{
		std::vector<u8> s(n);
		for (u32 i = 0; i < n; i++)
			s[i] = (u8)r.next();
		d->wr(b, s.data(), n);
		x->wr(b, s.data(), n);
	}

	//a burst in a window : n 1 .. 32 beats , not across 4 kb
	void pick(cmaster& c, u32 w, u32 sz, u32 n)
	{
		c.a = w + r.u32n(sz / 16) * 16;
		u32 room = 256 - ((c.a >> 4) & 0xFF);
		c.n = n < room ? n : room;
	}
	void wburst(cmaster& c)
	{
		c.wr = true;
		c.rd = false;
		c.wi = 0;
		for (u32 b = 0; b < c.n; b++)
		{
			for (u32 k = 0; k < 4; k++)
				c.wd[b][k] = (u32)r.next();
			u32 e = r.u32n(4);
			c.be[b] = e == 0 ? 0xFFFF : e == 1 ? 0
			                                   : (u16)r.next();
		}
	}
	//the next request of each c master (busy ones keep theirs)
	void plan(u64 clk)
	{
		//vi : a line of 80 beats every so often , as bursts of 32 , 32 , 16 (shorter at a 4 kb edge , never under 3)
		cmaster& vi = m[0];
		static u32 vleft = 0, va = 0;
		if (!vi.busy() && !stop)
		{
			if (!vleft && r.u32n(rate ? 1000 : deep ? 30
			                                        : 300) == 0)
			{
				va = WVI + r.u32n(WSZ / 16 - 80) * 16;
				vleft = 80;
			}
			if (vleft)
			{
				u32 room = 256 - ((va >> 4) & 0xFF), n = vleft < 32 ? vleft : 32;
				if (n > room)
					n = room;
				if (room < 3)//never under 3 : the line starts past the edge
				{
					va += room * 16;
					vleft -= room;
					n = 0;
				}
				if (n)
				{
					vi.rd = true;
					vi.a = va;
					vi.n = n;
					va += n * 16;
					vleft -= n;
				}
			}
		}
		//tex_l1 : 2-beat reads , 32-byte aligned
		cmaster& tx = m[2];
		if (!tx.busy() && !stop && (busy_all || r.pct(30)))
		{
			tx.rd = true;
			tx.a = WTX + r.u32n(WSZ / 32) * 32;
			tx.n = 2;
		}
		//cp : 1-32 beat reads and writes ; copy : 2-beat writes and reads (32 bytes) ; both on the shared window
		//while they own it
		for (int i = 3; i <= 4; i++)
		{
			cmaster& c = m[i];
			if (c.busy() || stop || (i == 3 && gating) || !(busy_all || r.pct(i == 3 ? 20 : 25)))
				continue;
			bool sh = sho == i && !shrel && r.pct(30);
			u32 w = sh ? WSH : i == 3 ? WCP
			                          : WCY,
			    sz = sh ? SSZ : WSZ;
			if (i == 3)
				pick(c, w, sz, r.pct(30) ? 1 + r.u32n(4) : 1 + r.u32n(32));
			else
			{
				c.a = w + r.u32n(sz / 32) * 32;
				c.n = 2;
			}
			if (r.pct(50))
				wburst(c);
			else
				c.rd = true;
		}
		//the shared window changes hands at wr_idle , every 3000 clocks or so
		if (!shrel && r.u32n(3000) == 0)
			shrel = true;
		(void)clk;
	}

	void drive()
	{
		u8 rd = 0, wr = 0;
		u64 nn = 0;
		for (int i = 0; i < NM; i++)
		{
			cmaster& c = m[i];
			bool g = c.wr && c.wi && !rate && r.pct(15);//a gap inside a write burst
			c.gap = g;
			rd |= (u8)(c.rd << i);
			wr |= (u8)((c.wr && !g) << i);
			v->m_a[i] = c.a;
			nn |= (u64)c.n << (8 * i);
			u32 b = c.wr ? c.wi : 0;
			for (u32 k = 0; k < 4; k++)
				v->m_wd[4 * i + k] = c.wr ? c.wd[b][k] : (u32)r.next();
			u32 be = c.wr ? c.be[b] : 0;
			u32 w = 16 * i;
			v->m_be[w / 32] = (v->m_be[w / 32] & ~(0xFFFFu << (w % 32))) | be << (w % 32);
		}
		//master 1 is the tile engine : random junk on its unused inputs
		v->m_rd = rd | (u8)(r.u32n(2) << 1);
		v->m_wr = wr;
		v->m_n = nn;
	}

	//the master's accepted request this clock
	void took(cmaster& c)
	{
		if (c.rd)
		{
			for (u32 b = 0; b < c.n; b++)
			{
				std::vector<u8> e(16);
				x->rd((u64)c.a + b * 16, e.data(), 16);
				c.owe.push_back(e);
			}
			c.rd = false;
			c.reads++;
		}
		else
		{
			u8 s[16];
			memcpy(s, c.wd[c.wi], 16);
			for (u32 k = 0; k < 16; k++)
				if (c.be[c.wi] >> k & 1)
					x->wr((u64)c.a + c.wi * 16 + k, &s[k], 1);
			c_acc++;
			if (++c.wi == c.n)
			{
				c.wr = false;
				c.writes++;
			}
		}
	}

	//the tile engine's ops (the cp's role) and the pe's other buffer (TB_LAT 2)
	u32 efb(u32 z, u32 t, u32 i)
	{
		return EFB + z * 0x200000 + t * 4096 + i * 4;
	}
	u32 rows(u32 t)
	{
		return t >= 320 ? 16 : 32;
	}
	void te_new()
	{
		teop& o = op;
		o.v = true;
		o.run = false;
		o.tbf = false;
		o.op = r.u32n(3);
		o.t = r.pct(35) ? 320 + r.u32n(20) : r.u32n(340);
		o.c = r.pct(80);
		o.z = r.pct(70);
		u32 k = r.u32n(4);
		o.cm = k == 0 ? 0 : k == 1 ? 0xFFFFFF
		                           : (u32)r.next() & 0xFFFFFF;
		o.cv = (u32)r.next() & 0xFFFFFF;
		o.zv = (u32)r.next() & 0xFFFFFF;
		if (o.op == 1)
		{
			//what the pe rendered : new words , random dirty bits
			for (u32 z = 0; z < 2; z++)
				for (u32 i = 0; i < 1024; i++)
					if (r.pct(60))
						tbm[z][i] = (u32)r.next() & 0xFFFFFF;
		}
		cw = r.pct(60);
		zw = r.pct(60);
		//a stray write of the ddr3 the tile engine did not make
		if (stray && r.pct(5))
		{
			u32 ad = efb(r.u32n(2), o.t, r.u32n(1024));
			d->w32(ad, d->r32(ad) ^ 0x10000);
		}
	}
	void te_drive()
	{
		v->te_v = op.v;
		v->te_op = op.op;
		v->te_t = op.t;
		v->te_c = op.c;
		v->te_z = op.z;
		v->te_cm = op.cm;
		v->te_cv = op.cv;
		v->te_zv = op.zv;
		v->tb_cw = cw;
		v->tb_zw = zw;
		//tb_rd : the read of 2 clocks ago , junk in the top bytes (the store writes them 0)
		for (u32 j = 0; j < 4; j++)
			v->tb_rd[j] = tp[1].v ? tbm[tp[1].z][tp[1].a * 4 + j] | (u32)r.next() << 24 : (u32)r.next();
	}
	void te_accept()
	{
		teop& o = op;
		o.v = false;
		o.run = true;
		o.dc = cw;
		o.dz = zw;
		memcpy(o.snap, tbm, sizeof(tbm));
		for (u32 z = 0; z < 2; z++)
			for (u32 i = 0; i < 1024; i++)
				o.pre[z][i] = d->r32(efb(z, o.t, i));
		memset(o.wrn, 0, sizeof(o.wrn));
		//the tile in ddr3 is the expected one (a stray write into it before would hide in pre)
		u32 bad = 0;
		for (u32 z = 0; z < 2; z++)
			for (u32 i = 0; i < 1024; i++)
				if (o.pre[z][i] != x->r32(efb(z, o.t, i)) && bad++ < 4)
					FAIL("mem: op %u tile %u plane %u word %u at the op's start : ddr3 %08x , expected %08x\n", ops, o.t, z,
					     i, o.pre[z][i], x->r32(efb(z, o.t, i)));
		opn[o.op]++;
		bot += o.t >= 320;
	}
	//after the edge : the tb port this clock
	void te_tb(bool re, bool we, bool z, u32 ta, const u32* wd)
	{
		teop& o = op;
		tp[1] = tp[0];
		tp[0].v = re;
		tp[0].z = z;
		tp[0].a = ta;
		if (re && we)
			FAIL("mem: clock %llu : tb read and write in one clock\n", (unsigned long long)t->clk);
		if ((re || we) && (!o.run || o.tbf))
			FAIL("mem: clock %llu : tb used outside an op (tbf %d)\n", (unsigned long long)t->clk, o.tbf);
		if (re && (o.op != 1 || !(z ? o.z && o.dz : o.c && o.dc) || ta >= rows(o.t) * 8))
			FAIL("mem: clock %llu : tb read of op %u plane %d beat %u\n", (unsigned long long)t->clk, o.op, z, ta);
		if (we)
		{
			if (o.op != 0 || !(z ? o.z : o.c) || ta >= rows(o.t) * 8)
			{
				FAIL("mem: clock %llu : tb write of op %u plane %d beat %u (tile %u)\n", (unsigned long long)t->clk,
				     o.op, z, ta, o.t);
				return;
			}
			o.wrn[z][ta]++;
			for (u32 j = 0; j < 4; j++)
			{
				u32 i = ta * 4 + j, dd = o.pre[z][i], e = z ? dd & 0xFFFFFF : mrg(dd, o.cm, o.cv);
				if (wd[j] != e)
					FAIL("mem: op %u tile %u plane %d word %u : tb %08x , expected %08x (ddr3 %08x , cm %06x cv %06x)\n",
					     ops, o.t, z, i, wd[j], e, dd, o.cm, o.cv);
				tbm[z][i] = wd[j] & 0xFFFFFF;
			}
		}
	}
	void te_fin(bool sc, bool sz)
	{
		teop& o = op;
		u32 nr = rows(o.t) * 32;
		bool wc = false, wz = false;
		if (o.op == 0)
		{
			for (u32 z = 0; z < 2; z++)
				for (u32 b = 0; b < rows(o.t) * 8; b++)
					if (o.wrn[z][b] != ((z ? o.z : o.c) ? 1 : 0))
						FAIL("mem: op %u LOAD tile %u plane %u beat %u written %u times\n", ops, o.t, z, b, o.wrn[z][b]);
		}
		else
		{
			wc = o.c && (o.op == 2 || o.dc);
			wz = o.z && (o.op == 2 || o.dz);
		}
		if (sc != (o.op == 1 && wc) || sz != (o.op == 1 && wz))
			FAIL("mem: op %u (%u) tile %u : te_sc %d te_sz %d , expected %d %d\n", ops, o.op, o.t, sc, sz, o.op == 1 && wc,
			     o.op == 1 && wz);
		//the tile now , and the expected image
		u32 bad = 0;
		for (u32 z = 0; z < 2; z++)
			for (u32 i = 0; i < 1024; i++)
			{
				u32 e = o.pre[z][i];
				if (i < nr && (z ? wz : wc))
				{
					if (o.op == 1)
						e = o.snap[z][i];
					else
						e = z ? o.zv : mrg(e, o.cm, o.cv);
				}
				x->w32(efb(z, o.t, i), e);
				u32 g = d->r32(efb(z, o.t, i));
				if (g != e && bad++ < 4)
					FAIL("mem: op %u (%u) tile %u plane %u word %u (row %u) : ddr3 %08x , expected %08x\n", ops, o.op,
					     o.t, z, i, i / 32, g, e);
			}
		o.run = false;
		ops++;
	}

	int run()
	{
		u64 lim = rate ? 200000 : (u64)a.iters * 6000 + 200000;
		u64 rb0 = 0, rw0 = 0;
		u32 idle_w = 0;
		u32 opwait = 0;
		u64 beats = 0, bclk = 0;//beat , clocks the port moved a beat (PERF 31)
		u32 gate_n = 0, gates = 0;//the gate's clocks left , gates
		bool starved[NM] = {};
		for (u64 clk = 0; clk < lim; clk++)
		{
			if (!stop && (rate ? clk >= 150000 : ops >= a.iters))
				stop = true;
			if (rate && clk == 20000)
			{
				rb0 = d->rd_beats;
				rw0 = d->wr_beats;
			}
			tb_ddr3::out o;
			d->pre(&o);
			v->av_wait = o.wait;
			v->av_rv = o.rv;
			for (u32 k = 0; k < 4; k++)
				v->av_rd_d[k] = o.rd[k];
			plan(clk);
			drive();
			//a new op once the last one is done and the engine is free
			if (!op.v && !op.run && !stop && !gating && (busy_all || opwait++ > r.u32n(200)))
			{
				te_new();
				opwait = 0;
			}
			if (op.run && !op.tbf && op.op == 1 && r.pct(50))
			{
				cw = r.pct(50);//the dirty bits are the op's start's : later ones mean nothing
				zw = r.pct(50);
			}
			te_drive();
			if (gate_n > 1)
				gate_n--;
			else if (gate_n == 1 && v->idle)
				gate_n = 0;
			else if (!gate_n && !rate && !stop && !op.v && r.u32n(4000) == 0)
			{
				gate_n = 200 + r.u32n(2000);
				gates++;
			}
			gating = gate_n != 0;
			v->gate = gating;
			v->eval();

			//read beats to the masters (registered : this clock's)
			u8 rv = v->m_rv;
			for (int i = 0; i < NM; i++)
				if (i != 1 && (rv >> i & 1))
				{
					cmaster& c = m[i];
					c.beats++;
					if (c.owe.empty())
						FAIL("mem: clock %llu : master %d got a beat it is not owed\n", (unsigned long long)clk, i);
					else
					{
						if (memcmp(c.owe.front().data(), &v->m_rd_d[0], 16))
							FAIL("mem: clock %llu : master %d beat differs (%08x , expected %08x)\n",
							     (unsigned long long)clk, i, v->m_rd_d[0], *(u32*)c.owe.front().data());
						c.owe.pop_front();
					}
				}
			//idle : nothing owed to masters 1-4 (the vi's reads run on) , no write beat held , no op
			if (v->idle)
			{
				bool ow = false;
				for (int i = 1; i < NM; i++)
					ow |= !m[i].owe.empty();
				if (ow || op.run || c_acc != c_port || !v->wr_idle)
					FAIL("mem: clock %llu : idle w/ beats owed %d , op %d , %llu beats taken , %llu on the port\n",
					     (unsigned long long)clk, ow, op.run, (unsigned long long)c_acc, (unsigned long long)c_port);
			}
			//wr_idle : every beat mem took is on the port , and no c master is inside a write burst
			if (v->wr_idle)
			{
				idle_w++;
				if (c_acc != c_port)
					FAIL("mem: clock %llu : wr_idle w/ %llu beats taken , %llu on the port\n", (unsigned long long)clk,
					     (unsigned long long)c_acc, (unsigned long long)c_port);
				for (int i = 3; i <= 4; i++)
					if (m[i].wr && m[i].wi)
						FAIL("mem: clock %llu : wr_idle inside master %d's write burst\n", (unsigned long long)clk, i);
			}
			//the shared window's handover : the owner has nothing in flight on it and every write of it is on the port
			if (shrel && !m[sho].busy() && v->wr_idle)
			{
				sho = 7 - sho;
				shrel = false;
				sh_n++;
			}
			//the masters' accepts
			u8 mw = v->m_wait;
			for (int i = 0; i < NM; i++)
			{
				if (i == 1)
					continue;
				cmaster& c = m[i];
				bool req = c.rd || (c.wr && !c.gap);
				if (req && !(mw >> i & 1))
				{
					if (gate_n && (i == 2 || i == 4) && !(c.wr && c.wi))
						FAIL("mem: clock %llu : master %d took a new burst under the gate\n", (unsigned long long)clk, i);
					c.wait = c.aw = 0;
					took(c);
				}
				else if (req)
				{
					if (++c.wait > c.wmax)
						c.wmax = c.wait;
					if (c.wait > SB && !starved[i])
					{
						starved[i] = true;
						FAIL("mem: clock %llu : master %d waited %u clocks (starved)\n", (unsigned long long)clk, i, SB);
					}
					//vi lost to another master : the stage is free and granted to someone else this clock
					if (i == 0 && (!o.wait || !(v->av_rd || v->av_wr)) && (mw & 0x1E) != 0x1E && ++c.aw > c.awmax)
						c.awmax = c.aw;
				}
			}
			//the tile engine
			bool acc = v->te_v && v->te_rdy;
			if (v->te_rdy && op.run)
				FAIL("mem: clock %llu : te_rdy while an op runs\n", (unsigned long long)clk);
			u32 twd[4];
			for (u32 j = 0; j < 4; j++)
				twd[j] = v->tb_wd[j];
			bool re = v->tb_re, we = v->tb_we, tz = v->tb_z, tbf = v->te_tbf, dn = v->te_done, sc = v->te_sc,
			     sz = v->te_sz;
			u32 ta = v->tb_a;
			//the port
			tb_ddr3::in pi;
			pi.rd = v->av_rd;
			pi.wr = v->av_wr;
			pi.a = v->av_a;
			pi.n = v->av_n;
			for (u32 k = 0; k < 4; k++)
				pi.wd[k] = v->av_wd[k];
			pi.be = v->av_be;
			if (clk >= 20000 && clk < 150000 && !o.rv && !(pi.wr && !o.wait))
				idle[!pi.rd && !pi.wr ? 0 : pi.rd ? (o.wait ? 1 : 2)
				                                  : 3]++;
			if (pi.wr && !o.wait && ((u64)pi.a << 4 < EFB || (u64)pi.a << 4 >= EFB + 0x400000))
				c_port++;
			bclk += o.rv || (pi.wr && !o.wait);
			d->post(pi);
			t->tick();
			beats += v->beat;

			te_tb(re, we, tz, ta, twd);
			if (acc)
				te_accept();
			if (tbf)
			{
				if (!op.run || op.tbf)
					FAIL("mem: clock %llu : te_tbf w/o an op\n", (unsigned long long)clk);
				op.tbf = true;
				if (op.op == 1)//the pe's BEGIN may now fill the buffer
					for (u32 z = 0; z < 2; z++)
						for (u32 i = 0; i < 1024; i++)
							tbm[z][i] = (u32)r.next() & 0xFFFFFF;
			}
			if (dn)
			{
				if (!op.run || !op.tbf)
					FAIL("mem: clock %llu : te_done w/o an op or before te_tbf\n", (unsigned long long)clk);
				else
					te_fin(sc, sz);
			}
			if (stop && !op.v && !op.run && d->idle() && !m[0].busy() && !m[2].busy() && !m[3].busy() && !m[4].busy() && m[0].owe.empty() && m[2].owe.empty() && m[3].owe.empty() && m[4].owe.empty() && v->wr_idle)
				break;
		}
		bool done = !op.v && !op.run && d->idle() && v->idle;
		for (int i = 0; i < NM; i++)
			if (!m[i].owe.empty() || m[i].busy())
				done = false;
		if (!done)
			FAIL("mem: not drained (op %d %d , ddr3 idle %d , idle %d , masters asking %d%d%d%d)\n", op.v, op.run,
			     d->idle(), v->idle, m[0].busy(), m[2].busy(), m[3].busy(), m[4].busy());
		if (beats != bclk)
			FAIL("mem: beat %llu , clocks the port moved a beat %llu\n", (unsigned long long)beats, (unsigned long long)bclk);
		//every master was served
		for (int i = 0; i < NM; i++)
			if (i != 1 && !m[i].reads && !m[i].writes)
				FAIL("mem: master %d never served\n", i);
		//ddr3 = the expected image , every page
		u32 bad = 0;
		for (auto& p : d->pg)
		{
			const std::vector<u8>& g = p.second;
			for (u32 i = 0; i < 65536; i += 4)
			{
				u64 ad = (p.first << 16) + i;
				u32 e = x->r32(ad), gg;
				memcpy(&gg, &g[i], 4);
				if (e != gg && bad++ < 5)
					FAIL("mem: ddr3 %09llx : %08x , expected %08x\n", (unsigned long long)ad, gg, e);
			}
		}
		fails += (u32)d->errs;
		if (a.verbose)
		{
			d->stats("mem");
			for (int i = 0; i < NM; i++)
				if (i != 1)
					printf("mem: master %d : %llu reads , %llu writes , %llu beats , longest wait %u\n", i,
					       (unsigned long long)m[i].reads, (unsigned long long)m[i].writes, (unsigned long long)m[i].beats,
					       m[i].wmax);
		}
		if (rate)
		{
			u64 n = 130000;
			if (a.verbose)
				printf("mem rate: clocks w/o a beat : %llu the stage empty , %llu a read held , %llu a read taken , %llu a "
				       "write held\n",
				       (unsigned long long)idle[0], (unsigned long long)idle[1], (unsigned long long)idle[2],
				       (unsigned long long)idle[3]);
			double bpc = (double)(d->rd_beats - rb0 + d->wr_beats - rw0) / n;
			bool ok = bpc >= 0.95 && m[0].awmax <= 48;
			if (!ok)
				fails++;
			printf("mem rate: %.3f beats a clock (%llu read , %llu written in %llu clocks) , vi : longest wait %u clocks "
			       ", %u lost to other masters (bound 48) , %u ops : %u failures\n",
			       bpc, (unsigned long long)(d->rd_beats - rb0), (unsigned long long)(d->wr_beats - rw0),
			       (unsigned long long)n, m[0].wmax, m[0].awmax, ops, fails);
		}
		else
			printf("mem: %u ops (%u load , %u store , %u flush , %u bottom) , %llu shared handovers , %llu clocks , "
			       "%llu port beats , vi longest wait %u (%u lost) , %u gates : %u failures\n",
			       ops, opn[0], opn[1], opn[2], bot, (unsigned long long)sh_n, (unsigned long long)t->clk,
			       (unsigned long long)(d->rd_beats + d->wr_beats), m[0].wmax, m[0].awmax, gates, fails);
		(void)idle_w;
		return fails ? 1 : 0;
	}
};

int main(int argc, char** argv)
{
	bool rate = false, deep = false, stray = false;
	std::vector<char*> av;
	for (int i = 0; i < argc; i++)
		if (!strcmp(argv[i], "--rate"))
			rate = true;
		else if (!strcmp(argv[i], "--deep"))
			deep = true;
		else if (!strcmp(argv[i], "--stray"))
			stray = true;
		else
			av.push_back(argv[i]);
	tb_args a;
	if (!tb_parse(&a, (int)av.size(), av.data()))
		return 2;
	mem_tb b(a, rate, deep, stray);
	return b.run();
}
