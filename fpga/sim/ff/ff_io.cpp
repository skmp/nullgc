//crl_ff's io and memory (ff_io.h)
#include "ff_io.h"
#include <sys/mman.h>

const char* ff_who = "ff_sim";
tb_ddr3* ff_d;
u64 ff_clk, ff_dclk;
ff_port_stats ff_p;
u32 ff_wlo = 0x34000000, ff_whi = 0x35800000;
static Vcrl_ff* V;
static VerilatedContext* ctx;
static ff_cfg C;
static bool in_rst;

//ps , each clock's next rising edge
static const u64 PC = 10000, PD = 11111, PH = 6734, PA = 40690;
static u64 tc, td, th, ta;

//the axi master : one access at a time
static struct
{
	bool on, we, a_ok, w_ok;
	u32 a, d;
} ax;

//---- the dsp's port , on the renderer's memory (ff_d's bytes and beat budget , half a beat for 64 bits)
struct dburst
{
	u32 a, n;
	u64 at, t0;
	std::vector<u64> d;
};
static std::deque<dburst> dq;
static u32 d_i;
static u32 w_a, w_l, h_n;//a write burst's next word , beats left ; the waiting command
static bool h_on, h_wr;
static u32 h_a;

static void d_err(const char* s)
{
	if (ff_d->errs++ < 20)
		fprintf(stderr, "%s: the dsp's port : %s (clock %llu)\n", ff_who, s, (unsigned long long)ff_dclk);
}

static void d_pre()
{
	bool rv = !dq.empty() && dq[0].at <= ff_dclk && ff_d->tok >= 0.5;
	V->p1_rv = rv;
	V->p1_q = rv ? dq[0].d[d_i] : 0xDEADDEADDEADDEADull;
	V->p1_wait = ff_d->rnd(100) < C.d_wait || dq.size() >= 8 || ff_d->tok < (rv ? 1.0 : 0.5);
}

static void d_post()
{
	if (V->p1_rv)
	{
		if (!d_i)
		{
			u64 l = ff_dclk - dq[0].t0;
			ff_p.lat += l;
			ff_p.max = l > ff_p.max ? l : ff_p.max;
		}
		ff_d->tok -= 0.5;
		ff_p.beats++;
		if (++d_i == dq[0].n)
			d_i = 0, dq.pop_front();
	}
	bool cmd = V->p1_rd || V->p1_wr;
	if (V->p1_rd && V->p1_wr)
		d_err("read and write at once");
	if (cmd && (!V->p1_n || V->p1_n > 128))
		d_err("burst count out of range");
	if (w_l && V->p1_rd)
		d_err("a read inside a write burst");
	if (h_on && !w_l && (!cmd || V->p1_wr != h_wr || V->p1_a != h_a || V->p1_n != h_n))
		d_err("a waiting command changed or dropped");
	h_on = cmd && V->p1_wait;
	h_wr = V->p1_wr, h_a = V->p1_a, h_n = V->p1_n;
	ff_p.wait += h_on;
	if (!cmd || V->p1_wait)
		return;
	if (V->p1_rd)
	{
		dburst b;
		b.a = V->p1_a << 3, b.n = V->p1_n, b.t0 = ff_dclk;
		b.at = ff_dclk + C.d_min + (C.d_max > C.d_min ? ff_d->rnd(C.d_max - C.d_min + 1) : 0);
		b.d.resize(b.n);
		ff_d->rd(b.a, b.d.data(), b.n * 8);
		dq.push_back(b);
		ff_p.reads++;
		return;
	}
	if (!w_l)
		w_a = V->p1_a << 3, w_l = V->p1_n;
	u64 d = V->p1_wd;
	for (u32 i = 0; i < 8; i++)
		if (V->p1_be >> i & 1)
		{
			u32 a = w_a + i;
			if ((a < ff_wlo || a >= ff_whi) && a - 0x33000000 >= 0x01000000)
			{
				ff_p.stray++;
				d_err("a write outside guest ram and aram");
			}
			u8 b = (u8)(d >> (i * 8));
			ff_d->wr(a, &b, 1);
		}
	w_a += 8, w_l--;
	ff_d->tok -= 0.5;
	ff_p.beats++;
}

//the earliest edge
void ff_step()
{
	u64 t = tc < td ? tc : td;
	if (C.video)
		t = t < th ? t : th, t = t < ta ? t : ta;
	bool c = tc == t, d = td == t, h = C.video && th == t, a = C.video && ta == t;
	if (c)
	{
		tb_ddr3::out o;
		ff_d->pre(&o);
		V->p0_wait = o.wait;
		V->p0_rv = o.rv;
		for (u32 i = 0; i < 4; i++)
			V->p0_q[i] = o.rd[i];
		V->awvalid = ax.on && ax.we && !ax.a_ok;
		V->wvalid = ax.on && ax.we && !ax.w_ok;
		V->arvalid = ax.on && !ax.we && !ax.a_ok;
		V->awaddr = V->araddr = ax.a;
		V->wdata = ax.d;
	}
	if (d)
		d_pre();
	V->clk = V->clk_dsp = V->clk_hdmi = V->clk_aud = 0;
	V->eval();
	bool done = false;
	u32 q = 0;
	if (c)
	{
		tb_ddr3::in i;
		i.rd = V->p0_rd, i.wr = V->p0_wr, i.a = V->p0_a, i.n = V->p0_n, i.be = V->p0_be;
		for (u32 k = 0; k < 4; k++)
			i.wd[k] = V->p0_wd[k];
		ff_d->post(i);
		if (!in_rst)
		{
			if (ax.we)
				ax.a_ok |= V->awvalid && V->awready, ax.w_ok |= V->wvalid && V->wready;
			else
				ax.a_ok |= V->arvalid && V->arready;
			done = V->bvalid || V->rvalid;
			q = V->rdata;
		}
	}
	if (d)
		d_post();
	V->clk = c, V->clk_dsp = d, V->clk_hdmi = h, V->clk_aud = a;
	V->eval();
	if (c)
	{
		tc += PC;
		ff_clk++;
		if (done)
			ax.on = false, ax.d = q;
	}
	if (d)
		td += PD, ff_dclk++;
	if (h)
		th += PH;
	if (a)
		ta += PA;
}

static u32 access(bool we, u32 a, u32 d)
{
	ax = { true, we, false, false, a, d };
	u64 t = ff_clk;
	while (ax.on)
	{
		ff_step();
		if (ff_clk - t > 400000)
		{
			printf("%s: a register %s of 0x%03X never answered\n", ff_who, we ? "write" : "read", a);
			fflush(stdout);
			_Exit(1);
		}
	}
	return ax.d;
}

void ff_reset(bool all, u32 n)
{
	in_rst = all;
	V->rst_core = 1;
	if (all)
		V->rst = V->rst_dsp = V->rst_hdmi = V->rst_aud = 1;
	for (u64 t = ff_clk + n; ff_clk < t;)
		ff_step();
	V->rst = V->rst_core = V->rst_dsp = V->rst_hdmi = V->rst_aud = 0;
	in_rst = false;
}

//the ARM's io . guest ram's window as core_io.cpp's : a second buffer (the ddr3's) that isn't coherent w/ the first
struct ffio : clipper_io
{
	u8 *g_lo = 0, *g_uc = 0, *ar = 0;
	u64 g_n = 0;
	u32 rd(u32 r) override
	{
		return access(false, r, 0);
	}
	void wr(u32 r, u32 v) override
	{
		access(true, r, v);
	}
	void mwr(u32 pa, const void* s, u32 n) override
	{
		ff_d->wr(pa, s, n);
	}
	void mrd(u32 pa, void* d, u32 n) override
	{
		ff_d->rd(pa, d, n);
	}
	//aram only
	void* map(u32 pa, u32 n) override
	{
		if (pa != 0x33000000 || n != 0x01000000)
			return 0;
		if (!ar)
		{
			ar = (u8*)malloc(n);
			memset(ar, 0xA5, n);
			ff_d->ext_set(ar, pa, n, 1);
		}
		return ar;
	}
	void wait(u32 n) override
	{
		for (u64 t = ff_clk + n; ff_clk < t;)
			ff_step();
	}
	u64 clk() override
	{
		return ff_clk;
	}
	u64 ns() override
	{
		return ff_clk * 10;
	}
	bool irq_wait(u32 n) override
	{
		for (u64 t = ff_clk + n; ff_clk <= t; ff_step())
			if (V->irq & 2)
			{
				n_irq++;
				return true;
			}
		return false;
	}
	u8* gram(u8* lo, u32 pa, u32 n, char* why, u32 nwhy) override
	{
		void* uc = mmap(0, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		if (uc == MAP_FAILED || (pa & 0xFFFF) || (n & 0xFFFF))
		{
			snprintf(why, nwhy, "the sim's window : mmap failed");
			return 0;
		}
		memcpy(uc, lo, n);
		ff_d->ext_set((u8*)uc, pa, n);
		g_lo = lo, g_uc = (u8*)uc, g_n = n;
		return g_uc;
	}
	bool cm(const mem_wc_range* r, u32 n) override
	{
		for (u32 i = 0; i < n; i++)
		{
			u64 a = (r[i].va & ~31ull) - (uintptr_t)g_lo, e = ((r[i].va + r[i].len + 31) & ~31ull) - (uintptr_t)g_lo;
			if (!g_lo || e > g_n || a >= e)
				return false;
			if (r[i].op == MEM_WC_INV)
				memcpy(g_lo + a, g_uc + a, e - a);
			else
				memcpy(g_uc + a, g_lo + a, e - a);
		}
		return true;
	}
};
static ffio fio;

clipper_io* ff_io()
{
	return &fio;
}

void ff_init(int argc, char** argv, const ff_cfg& c)
{
	C = c;
	ff_d = new tb_ddr3(c.ddr);
	ctx = new VerilatedContext;
	ctx->commandArgs(argc, argv);
	V = new Vcrl_ff(ctx);
	V->clk = V->clk_dsp = V->clk_hdmi = V->clk_aud = 0;
	V->p0_wait = V->p1_wait = 1;
	fio.board = true;
	//(every domain's : the audio clock's the slowest)
	V->rst = V->rst_core = V->rst_dsp = V->rst_hdmi = V->rst_aud = 1;
	V->eval();
	tb_ddr3* m = ff_d;
	ff_d = new tb_ddr3(c.ddr);
	bool vid = C.video;
	C.video = true;
	ff_reset(true, 60);
	C.video = vid;
	delete ff_d;
	ff_d = m;
	dq.clear();
	d_i = w_l = 0;
	h_on = false;
	ff_p = {};
	ff_clk = ff_dclk = 0;
}

void ff_term()
{
	V->final();
	delete V;
	delete ctx;
	V = 0;
}
