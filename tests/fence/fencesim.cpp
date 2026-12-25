//nullGC_fencesim : nullGC (src/nullGC.cpp) whose clipper backend is the sw renderer behind a queue of fences : an 'fpga' on a
//thread of its own retires them NGC_FENCE_US after the one before (a fence w/ drawing in front of it , 2 us else) , w/
//the interrupt as a signal (clipper_irq_sw) . the cpu's side of --fpga-irq async (gx_fifo.cpp , fpga_irq.cpp) at the sw
//renderer's speed : whole games run . the pictures are drawn when they're sent , only their completion comes late
#include "field_crc.h"
#include "gc/gc_config.h"
#include "gc/gx/gx_regs.h"
#include "gc/host/fpga_irq.h"
#include "platform/plat.h"
#include "../../fpga/clipper-dumpload/clipper_drv.h"
#include <deque>
#include <mutex>

struct fs_io : clipper_io
{
	struct ent
	{
		u32 v;
		bool irq;
		u64 us;
	};
	std::recursive_mutex mx;
	clipper_irq_sw iq;
	std::deque<ent> q;
	std::atomic<u32> done{ 0 };
	u32 ist = 0;
	u32 rd(u32 r) override
	{
		if (r == CLIPPER_FENCE_DONE)
			return done;
		std::lock_guard<std::recursive_mutex> g(mx);
		return r == CLIPPER_IRQ_STATUS ? ist : 0;
	}
	void wr(u32 r, u32 v) override
	{
		std::lock_guard<std::recursive_mutex> g(mx);
		if (r == CLIPPER_IRQ_STATUS)
			ist &= ~v;
	}
	u32 irq_up() override
	{
		return ist ? 1u << CLIPPER_IRQ_GX : 0;
	}
	void mwr(u32, const void*, u32) override
	{
	}
	void mrd(u32, void*, u32) override
	{
	}
	void wait(u32) override
	{
	}
	u64 clk() override
	{
		return clipper_ns() / 10;
	}
	bool irq_wait(u32) override
	{
		return false;
	}
	bool irq_on(u32 n, int sig, char* why, u32 nwhy) override
	{
		std::lock_guard<std::recursive_mutex> g(mx);
		if (getenv("NGC_FENCE_NOIRQ"))
		{
			snprintf(why, nwhy, "NGC_FENCE_NOIRQ");
			return false;
		}
		return iq.on(n, sig);
	}
	void irq_off(u32 n) override
	{
		std::lock_guard<std::recursive_mutex> g(mx);
		iq.off(n);
	}
	bool irq_arm(u32 n) override
	{
		std::lock_guard<std::recursive_mutex> g(mx);
		return iq.arm(n);
	}
	bool irq_stat(u32 n, mem_wc_irq_stat* s) override
	{
		std::lock_guard<std::recursive_mutex> g(mx);
		return iq.stat(n, s);
	}
};

static fs_io io;
static plat_thread* thr;
static std::atomic<bool> quit;
static u32 us_draw = 2000, last;
static bool drew, last_irq, unfenced;

static u32 fpga(void*)
{
	while (!quit)
	{
		fs_io::ent e;
		{
			std::lock_guard<std::recursive_mutex> g(io.mx);
			if (io.q.empty())
				e.v = 0;
			else
				e = io.q.front();
		}
		if (!e.v)
		{
			plat_sleep_us(20);
			continue;
		}
		plat_sleep_us((u32)e.us);
		std::lock_guard<std::recursive_mutex> g(io.mx);
		io.q.pop_front();
		io.done = e.v;
		if (e.irq)
			io.ist |= 1;
		io.iq.run(&io);
	}
	return 0;
}

static bool fs_init()
{
	if (!gx_be_sw.init())
		return false;
	if (const char* s = getenv("NGC_FENCE_US"))
		us_draw = (u32)atoi(s);
	quit = false;
	thr = plat_thread_create(fpga, 0);
	if (gc_cfg.fpga_irq)
		fpga_irq_open(FPGA_IRQ_GX, &io);
	return thr != 0;
}

static void fs_term()
{
	fpga_irq_close(FPGA_IRQ_GX);
	quit = true;
	plat_thread_join(thr);
	gx_be_sw.term();
}

static void fs_draw(const gx_snap* st, const gx_tri* t, u32 n)
{
	gx_be_sw.draw(st, t, n);
	drew = unfenced = true;
}

static void fs_op(const gx_snap* st, u32 reg)
{
	gx_be_sw.op(st, reg);
	drew |= reg == BP_COPY;
	unfenced = true;
}

static u32 put(bool irq)
{
	std::lock_guard<std::recursive_mutex> g(io.mx);
	io.q.push_back({ ++last, irq, drew ? us_draw : 2 });
	drew = unfenced = false;
	last_irq = irq;
	return last;
}

static u32 fs_fence(bool irq)
{
	gx_be_sw.sync();
	return unfenced || (irq && !last_irq) ? put(irq) : last;
}

static bool fs_rest(u32* v)
{
	if (!unfenced && last_irq)
		return false;
	gx_be_sw.sync();
	*v = put(true);
	return true;
}

static u32 fs_done()
{
	return io.done;
}

static void fs_wait(u32 v)
{
	while ((s32)(io.done - v) < 0)
		plat_sleep_us(20);
}

static void fs_sync()
{
	gx_be_sw.sync();
	fs_wait(put(false));
}

static void fs_watch()
{
}

static u32 fs_peek(u32 x, u32 y, bool z)
{
	fs_wait(last);
	return gx_be_sw.peek(x, y, z);
}

static struct fs_reg
{
	fs_reg()
	{
		gx_backend b = gx_be_sw;
		b.name = "fencesim";
		b.init = fs_init;
		b.term = fs_term;
		b.draw = fs_draw;
		b.op = fs_op;
		b.sync = fs_sync;
		b.peek = fs_peek;
		b.fence = fs_fence;
		b.fence_rest = fs_rest;
		b.fence_done = fs_done;
		b.fence_wait = fs_wait;
		b.fence_watch = fs_watch;
		gx_be_clipper = b;
		field_crc_on();
	}
} reg;
