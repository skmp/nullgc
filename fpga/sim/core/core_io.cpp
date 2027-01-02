//the verilated crl_core's io (core_io.h) : out of core_tb.cpp , the same clocks
#include "core_io.h"
#include <stdlib.h>
#include <atomic>
#include <mutex>
#include <thread>
#include <sys/mman.h>
#include "../win_sim.h"

Vcrl_core* core_v;
tb<Vcrl_core>* core_t;
tb_ddr3* core_d;
const char* core_who = "core_sim";
void (*core_step_hook)();

static bool rg_on, rg_wr_, rg_taken;
static u32 rg_a_, rg_wd_, rg_rd_;

void core_step()
{
	Vcrl_core* V = core_v;
	tb_ddr3::out o;
	core_d->pre(&o);
	V->av_wait = o.wait;
	V->av_rv = o.rv;
	for (u32 i = 0; i < 4; i++)
		V->av_rd_d[i] = o.rd[i];
	V->rg_rd = rg_on && !rg_taken && !rg_wr_;
	V->rg_wr = rg_on && !rg_taken && rg_wr_;
	V->rg_a = rg_a_;
	V->rg_wd = rg_wd_;
	V->eval();
	tb_ddr3::in in;
	in.rd = V->av_rd;
	in.wr = V->av_wr;
	in.a = V->av_a;
	in.n = V->av_n;
	for (u32 i = 0; i < 4; i++)
		in.wd[i] = V->av_wd[i];
	in.be = V->av_be;
	bool rg_t = (V->rg_rd || V->rg_wr) && !V->rg_wait;
	bool rg_v = V->rg_rdv;
	u32 rg_d = V->rg_rd_d;
	if (core_step_hook)
		core_step_hook();
	core_d->post(in);
	core_t->tick();
	if (rg_t)
	{
		rg_taken = true;
		if (rg_wr_)
			rg_on = false;
	}
	if (rg_v && rg_on && rg_taken && !rg_wr_)
	{
		rg_rd_ = rg_d;
		rg_on = false;
	}
}

static void hang(const char* what)
{
	printf("%s: clock %llu : %s : stopped\n", core_who, (unsigned long long)core_t->clk, what);
	exit(1);
}

u32 core_reg_rd(u32 a)
{
	rg_on = true;
	rg_wr_ = false;
	rg_taken = false;
	rg_a_ = a;
	u64 t0 = core_t->clk;
	while (rg_on)
	{
		core_step();
		if (core_t->clk - t0 > 200000)
			hang("a register read never answered");
	}
	return rg_rd_;
}

void core_reg_wr(u32 a, u32 v)
{
	rg_on = true;
	rg_wr_ = true;
	rg_taken = false;
	rg_a_ = a;
	rg_wd_ = v;
	u64 t0 = core_t->clk;
	while (rg_on)
	{
		core_step();
		if (core_t->clk - t0 > 200000)
			hang("a register write never taken");
	}
}

void core_clocks(u32 n)
{
	for (u32 i = 0; i < n; i++)
		core_step();
}

//the ARM's io (clipper_drv.h) : crl_core's register port (crl_board's registers , 0x100 up , are not here : writes
//dropped , reads 0) , the ddr3 model . one thread at a time ; its interrupt as a signal as mem_wc.ko makes it
struct sim_io : clipper_io
{
	std::recursive_mutex mx;
	std::atomic<u32> nw{ 0 };//threads that want in
	clipper_irq_sw iq;
	//a call in , its interrupts after it
	struct call
	{
		sim_io* s;
		call(sim_io* i) : s(i)
		{
			s->nw++;
			s->mx.lock();
			s->nw--;
		}
		~call()
		{
			s->iq.run(s);
			s->mx.unlock();
		}
	};
	void clocks(u32 n)
	{
		while (n--)
		{
			core_step();
			if (core_v->irq)
				iq.run(this);
		}
	}
	u32 irq_up() override
	{
		return core_v->irq ? 1u << CLIPPER_IRQ_GX : 0;
	}
	bool irq_on(u32 n, int sig, char* why, u32 nwhy) override
	{
		call c(this);
		if (n == CLIPPER_IRQ_GX && iq.on(n, sig))
			return true;
		snprintf(why, nwhy, "the core's sim has its own interrupt only");
		return false;
	}
	bool irq_on_mem(u32 n, u32* flag, u32 bits, u32* zero, char* why, u32 nwhy) override
	{
		call c(this);
		if (n == CLIPPER_IRQ_GX && iq.on_mem(n, flag, bits, zero))
			return true;
		snprintf(why, nwhy, "the core's sim has its own interrupt only");
		return false;
	}
	void irq_off(u32 n) override
	{
		call c(this);
		iq.off(n);
	}
	bool irq_arm(u32 n) override
	{
		call c(this);
		return iq.arm(n);
	}
	bool irq_stat(u32 n, mem_wc_irq_stat* s) override
	{
		call c(this);
		return iq.stat(n, s);
	}
	void irq_spin() override
	{
		//the others first : the lock isn't fair , a thread that only spins took it again before one that slept on it woke up
		while (nw)
			std::this_thread::yield();
		wait(64);
	}
	u32 rd(u32 r) override
	{
		call c(this);
		//NGC_SIM_VERSION : another one than the rtl's (tests : the first trial bitstreams take strips and say 2)
		static const char* const ver = getenv("NGC_SIM_VERSION");
		if (ver && r == CLIPPER_VERSION)
			return (u32)atoi(ver);
		return r < 0x100 ? core_reg_rd(r >> 2) : 0;
	}
	void wr(u32 r, u32 v) override
	{
		call c(this);
		if (r < 0x100)
			core_reg_wr(r >> 2, v);
	}
	void mwr(u32 pa, const void* s, u32 n) override
	{
		call c(this);
		core_d->wr(pa, s, n);
	}
	void mrd(u32 pa, void* d, u32 n) override
	{
		call c(this);
		core_d->rd(pa, d, n);
	}
	void wait(u32 n) override
	{
		call c(this);
		clocks(n);
	}
	u64 clk() override
	{
		call c(this);
		return core_t->clk;
	}
	bool irq_wait(u32 n) override
	{
		call c(this);
		for (u32 i = 0;; i++)
		{
			if (core_v->irq)
			{
				n_irq++;
				return true;
			}
			if (i >= n)
				return false;
			core_step();
		}
	}
	//nullGC's window mode as the board's , non coherent as it is : guest ram (lo) stays the cached view , the model's
	//ddr3 is a second buffer (the write combining view , what the core sees) ; only the maintenance moves bytes in
	//between , whole 32 byte lines (win_sim.h)
	u8* gram(u8* lo, u32 pa, u32 n, char* why, u32 nwhy) override
	{
		void* uc = mmap(0, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		if (uc == MAP_FAILED || (pa & 0xFFFF) || (n & 0xFFFF))
		{
			snprintf(why, nwhy, "the sim's window : mmap failed");
			return 0;
		}
		call c(this);
		memcpy(uc, lo, n);
		core_d->ext_set((u8*)uc, pa, n);
		win.set(lo, (u8*)uc, n);
		return (u8*)uc;
	}
	bool cm(const mem_wc_range* r, u32 n) override
	{
		call c(this);
		n_cm++;
		for (u32 i = 0; i < n; i++)
		{
			if (!win.cm(r[i]))
			{
				fprintf(stderr, "%s: cm : va %llx + %u outside guest ram\n", core_who, (unsigned long long)r[i].va, r[i].len);
				return false;
			}
		}
		return true;
	}
	u64 n_cm = 0;
};
static sim_io sio;

clipper_io* core_io()
{
	return &sio;
}

void core_init(int argc, char** argv, const tb_ddr3::cfg& dc)
{
	//the context takes the args (+verilator+... , and the units' $test$plusargs)
	tb_argc = argc;
	tb_argv = argv;
	core_d = new tb_ddr3(dc);
	core_t = new tb<Vcrl_core>([](Vcrl_core* v) {
		v->rg_rd = v->rg_wr = 0;
		v->av_wait = 1;
		v->av_rv = 0;
		v->vi_rd = 0;
		v->vi_a = 0;
		v->vi_n = 1;
	});
	core_v = core_t->v;
	//16 clocks of reset (the tb's 4 , then 12)
	core_v->rst = 1;
	for (u32 i = 0; i < 12; i++)
		core_t->tick();
	core_v->rst = 0;
	core_t->clk = 0;
}

void core_term()
{
	delete core_t;
	core_t = 0;
	core_v = 0;
}
