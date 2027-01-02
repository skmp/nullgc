//the fpga's interrupts as signals and as flags w/o one (gc/host/fpga_irq.h) on a fake core whose lines are levels as the rtl's : the module's part
//is clipper_irq_sw's (clipper_drv.h , mem_wc.c's order) , the signals are real ones , the flags are another thread's stores
#include "unit.h"
#include "gx_util.h"
#ifdef __linux__
#include "gc/gc_config.h"
#include "gc/host/fpga_irq.h"
#include "platform/plat.h"
#include "../fpga/clipper-dumpload/clipper_drv.h"
#include <mutex>
#include <signal.h>
#include <stdio.h>
#include <sys/syscall.h>
#include <unistd.h>

static int fails;
static bool flags;//the io has irq_on_mem
#define CHECK GXT_CHECK

struct fi_io : clipper_io
{
	std::recursive_mutex mx;
	clipper_irq_sw iq;
	u32 ist = 0, fence = 0, dint = 0, mail = 0;
	u32 at_ack = 0, after_ack = 0;//fences that retire in the ack's clock (the clear wins , as crl_cp_reg) / the one after
	u32 after_rd = 0;//one right after FENCE_DONE was read
	bool stuck = false, ghost = false;//the ack does nothing / the line up w/o a cause
	u32 nspin = 0, early = 0;//early : a flag up before its ack
	u32 done()
	{
		std::lock_guard<std::recursive_mutex> g(mx);
		return fence;
	}
	u32 irq_up() override
	{
		return (ist || ghost ? 1u << CLIPPER_IRQ_GX : 0) | (dint ? 1u << CLIPPER_IRQ_DSP : 0);
	}
	//(under the lock)
	void retire(u32 n)
	{
		while (n--)
		{
			fence++;
			ist |= 1;
		}
	}
	void fpga(u32 gx, u32 dsp)
	{
		std::lock_guard<std::recursive_mutex> g(mx);
		retire(gx);
		if (dsp)
		{
			mail += dsp;
			dint = 1;
		}
		iq.run(this);
	}
	u32 rd(u32 r) override
	{
		std::lock_guard<std::recursive_mutex> g(mx);
		if (r == CLIPPER_FENCE_DONE)
		{
			u32 v = fence;
			if (after_rd)
			{
				after_rd = 0;
				fpga(1, 0);
			}
			return v;
		}
		return r == CLIPPER_IRQ_STATUS ? ist : r == CLIPPER_DSP_STAT    ? dint * CLIPPER_DS_INT
		                                       : r == CLIPPER_DSP_PEEKL ? mail
		                                                                : 0;
	}
	void wr(u32 r, u32 v) override
	{
		std::lock_guard<std::recursive_mutex> g(mx);
		if (r == CLIPPER_IRQ_STATUS && !stuck)
		{
			early += fpga_irq_pending(FPGA_IRQ_GX);
			retire(at_ack);
			ist &= ~v;
			retire(after_ack);
			at_ack = after_ack = 0;
		}
		if (r == CLIPPER_DSP_DMBL)
			dint = 0;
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
		return 0;
	}
	bool irq_wait(u32) override
	{
		return false;
	}
	bool irq_on(u32 n, int sig, char*, u32) override
	{
		std::lock_guard<std::recursive_mutex> g(mx);
		bool ok = iq.on(n, sig);
		iq.run(this);
		return ok;
	}
	bool irq_on_mem(u32 n, u32* f, u32 b, u32* z, char* why, u32 nwhy) override
	{
		std::lock_guard<std::recursive_mutex> g(mx);
		if (!flags)
			return clipper_io::irq_on_mem(n, f, b, z, why, nwhy);
		bool ok = iq.on_mem(n, f, b, z);
		iq.run(this);
		return ok;
	}
	void irq_off(u32 n) override
	{
		std::lock_guard<std::recursive_mutex> g(mx);
		iq.off(n);
	}
	bool irq_arm(u32 n) override
	{
		std::lock_guard<std::recursive_mutex> g(mx);
		bool ok = iq.arm(n);
		iq.run(this);
		return ok;
	}
	bool irq_stat(u32 n, mem_wc_irq_stat* s) override
	{
		std::lock_guard<std::recursive_mutex> g(mx);
		return iq.stat(n, s);
	}
	void irq_spin() override
	{
		nspin++;
	}
};

static bool blocked(int sig)
{
	sigset_t s;
	pthread_sigmask(SIG_BLOCK, 0, &s);
	return sigismember(&s, sig) == 1;
}

static bool is_dfl(int sig)
{
	struct sigaction a;
	sigaction(sig, 0, &a);
	return a.sa_handler == SIG_DFL;
}

//---- one thread : a flag a line , what the fpga did before is there , the ack's races
static void t_order()
{
	fi_io io;
	fpga_irq_stat st;
	CHECK(fpga_irq_open(FPGA_IRQ_GX, &io) && fpga_irq_open(FPGA_IRQ_DSP, &io));
	CHECK(!fpga_irq_take(FPGA_IRQ_GX) && !fpga_irq_take(FPGA_IRQ_DSP) && !fpga_irq_wait(3, 100000) && io.nspin);
	io.fpga(1, 0);
	CHECK(fpga_irq_pending(FPGA_IRQ_GX) && !fpga_irq_pending(FPGA_IRQ_DSP) && !io.ist);
	CHECK(!fpga_irq_wait(1u << FPGA_IRQ_DSP, 1000) && fpga_irq_wait(1u << FPGA_IRQ_GX, 0));
	CHECK(fpga_irq_take(FPGA_IRQ_GX) && !fpga_irq_take(FPGA_IRQ_GX) && io.rd(CLIPPER_FENCE_DONE) == 1);
	//both at once , both seen
	io.fpga(1, 1);
	CHECK(fpga_irq_flags == 3 && fpga_irq_take(FPGA_IRQ_DSP) && fpga_irq_take(FPGA_IRQ_GX) && !io.dint);
	//a fence in the ack's clock : cleared w/ the first , its signal comes after both
	io.at_ack = 1;
	io.fpga(1, 0);
	fpga_irq_get(FPGA_IRQ_GX, &st);
	CHECK(st.n == 3 && fpga_irq_take(FPGA_IRQ_GX) && io.rd(CLIPPER_FENCE_DONE) == 4 && !io.ist);
	//right after it : one more
	io.after_ack = 1;
	io.fpga(1, 0);
	fpga_irq_get(FPGA_IRQ_GX, &st);
	CHECK(st.n == 5 && fpga_irq_take(FPGA_IRQ_GX) && io.rd(CLIPPER_FENCE_DONE) == 6 && !io.ist);
	//after the take and the read : not in what was read , so the flag is up again
	io.fpga(1, 0);
	io.after_rd = 1;
	CHECK(fpga_irq_take(FPGA_IRQ_GX) && io.rd(CLIPPER_FENCE_DONE) == 7 && fpga_irq_take(FPGA_IRQ_GX) && io.rd(CLIPPER_FENCE_DONE) == 8);
	//(after_ack's second came w/ the flag up)
	CHECK(io.early == 1);
	fpga_irq_raise(FPGA_IRQ_GX);
	CHECK(fpga_irq_take(FPGA_IRQ_GX));
	fpga_irq_close(FPGA_IRQ_GX);
	fpga_irq_close(FPGA_IRQ_DSP);
}

//---- a level that doesn't go down , a line for nothing : masked , not a storm ; unmasked by a wait that ends w/o one
static void t_storm()
{
	fi_io io;
	mem_wc_irq_stat s;
	CHECK(fpga_irq_open(FPGA_IRQ_GX, &io));
	io.stuck = true;
	for (u32 i = 0; i < MEM_WC_IRQ_RUN; i++)
		io.fpga(1, 0);
	CHECK(io.irq_stat(FPGA_IRQ_GX, &s) && !s.armed && s.n_mask == 1 && s.n_irq == MEM_WC_IRQ_RUN);
	CHECK(fpga_irq_take(FPGA_IRQ_GX));
	io.stuck = false;
	CHECK(fpga_irq_wait(1, 1000) && fpga_irq_take(FPGA_IRQ_GX) && !io.ist);
	io.ghost = true;
	for (u32 i = 0; i < MEM_WC_IRQ_RUN; i++)
		io.fpga(0, 0);
	io.ghost = false;
	CHECK(io.irq_stat(FPGA_IRQ_GX, &s) && !s.armed && s.n_none == MEM_WC_IRQ_RUN && !fpga_irq_pending(FPGA_IRQ_GX));
	fpga_irq_close(FPGA_IRQ_GX);
}

//---- another thread is the fpga : the last fence is always seen by who only looks after a flag
struct prod
{
	fi_io* io;
	u32 n;
	std::atomic<u32> seen;//the last fence it saw
};

static u32 t_fpga(void* p)
{
	prod* w = (prod*)p;
	u32 r = 12345;
	for (u32 i = 1; i <= w->n; i++)
	{
		r = r * 1103515245 + 12345;
		{
			std::lock_guard<std::recursive_mutex> g(w->io->mx);
			w->io->after_ack = (r >> 16 & 7) == 0;
			i += w->io->after_ack;
			w->io->after_rd = (r >> 18 & 3) == 0;
			w->io->fpga(1, (r >> 20 & 3) == 0);
		}
		//every few : nothing more till it was seen (a lost one stops both)
		if ((r >> 24 & 7) == 0)
			while (w->seen < w->io->done())
				plat_thread_yield();
	}
	return 0;
}

struct cons
{
	prod* p;
	bool blk, unblk, ok;
	u32 mail;
};

//the emulation thread's part
static u32 t_cpu(void* p)
{
	cons* c = (cons*)p;
	fi_io* io = c->p->io;
	c->blk = blocked(SIGUSR1) && blocked(SIGUSR2);
	fpga_irq_thread();
	//(w/o signals nobody touches them)
	c->unblk = flags ? blocked(SIGUSR1) && blocked(SIGUSR2) && is_dfl(SIGUSR1) && is_dfl(SIGUSR2) : !blocked(SIGUSR1) && !blocked(SIGUSR2) && io->iq.l[0].tid == (int)syscall(SYS_gettid);
	plat_thread* f = plat_thread_create(t_fpga, c->p);
	u32 last = 0;
	c->ok = true;
	while (last < c->p->n)
	{
		if (!fpga_irq_wait(3, 5000000000ull))
		{
			printf("fpga_irq: a lost one : saw %u of %u\n", last, io->rd(CLIPPER_FENCE_DONE));
			c->ok = false;
			break;
		}
		if (fpga_irq_take(FPGA_IRQ_DSP))
			c->mail = io->rd(CLIPPER_DSP_PEEKL);
		if (fpga_irq_take(FPGA_IRQ_GX))
		{
			u32 v = io->rd(CLIPPER_FENCE_DONE);
			c->ok = c->ok && v >= last;
			last = v;
			c->p->seen = v;
		}
	}
	c->p->seen = ~0u;
	plat_thread_join(f);
	if (fpga_irq_take(FPGA_IRQ_DSP))
		c->mail = io->rd(CLIPPER_DSP_PEEKL);
	return 0;
}

static void t_threads()
{
	fi_io io;
	prod p = { &io, 100000, { 0 } };
	cons c = { &p, false, false, false, 0 };
	CHECK(fpga_irq_open(FPGA_IRQ_GX, &io) && fpga_irq_open(FPGA_IRQ_DSP, &io));
	plat_thread_join(plat_thread_create(t_cpu, &c));
	CHECK(c.blk && c.unblk && c.ok && c.mail == io.mail && io.mail);
	if (flags)
	{
		//whoever looks , the thread doesn't matter
		io.fpga(1, 0);
		CHECK(fpga_irq_take(FPGA_IRQ_GX));
		fpga_irq_close(FPGA_IRQ_GX);
		fpga_irq_close(FPGA_IRQ_DSP);
		return;
	}
	//its thread is gone (the kernel's done w/ it a little after the join) : masked at the next one
	mem_wc_irq_stat s;
	for (u32 i = 0; i < 2000; i++)
	{
		io.fpga(1, 0);
		if (!io.irq_stat(FPGA_IRQ_GX, &s) || !s.armed)
			break;
		plat_sleep_ms(1);
	}
	CHECK(!s.armed && s.n_mask == 1 && s.n_sig + 1 == s.n_irq);
	//a new one (gc_start again) gets them
	fpga_irq_thread();
	io.fpga(1, 0);
	CHECK(fpga_irq_take(FPGA_IRQ_GX));
	fpga_irq_close(FPGA_IRQ_GX);
	fpga_irq_close(FPGA_IRQ_DSP);
}

//---- torn down : one still pending doesn't kill , the action is what it was , the next open starts clean
static void t_close()
{
	fi_io io;
	CHECK(is_dfl(SIGUSR1) && is_dfl(SIGUSR2));
	CHECK(fpga_irq_open(FPGA_IRQ_GX, &io) && !is_dfl(SIGUSR1) && fpga_irq_on(FPGA_IRQ_GX) && !fpga_irq_on(FPGA_IRQ_DSP));
	sigset_t b, o;
	sigemptyset(&b);
	sigaddset(&b, SIGUSR1);
	pthread_sigmask(SIG_BLOCK, &b, &o);
	io.fpga(1, 0);
	CHECK(!fpga_irq_pending(FPGA_IRQ_GX));
	fpga_irq_close(FPGA_IRQ_GX);
	pthread_sigmask(SIG_SETMASK, &o, 0);
	CHECK(is_dfl(SIGUSR1) && !fpga_irq_on(FPGA_IRQ_GX) && !fpga_irq_flags);
	io.fpga(1, 0);
	fpga_irq_raise(FPGA_IRQ_GX);
	CHECK(!fpga_irq_flags && !fpga_irq_wait(3, 1000) && io.ist);
	fpga_irq_close(FPGA_IRQ_GX);
	//the level from before is up : it comes w/ the open
	CHECK(fpga_irq_open(FPGA_IRQ_GX, &io) && fpga_irq_take(FPGA_IRQ_GX) && !io.ist);
	fpga_irq_close(FPGA_IRQ_GX);
}

//.. w/o signals : what comes after the close isn't written , an open starts clean
static void t_close_flags()
{
	fi_io io;
	CHECK(fpga_irq_open(FPGA_IRQ_GX, &io) && is_dfl(SIGUSR1) && fpga_irq_on(FPGA_IRQ_GX) && !fpga_irq_on(FPGA_IRQ_DSP));
	io.fpga(1, 0);
	CHECK(fpga_irq_pending(FPGA_IRQ_GX));
	fpga_irq_close(FPGA_IRQ_GX);
	CHECK(!fpga_irq_on(FPGA_IRQ_GX) && !fpga_irq_flags);
	io.fpga(1, 0);
	CHECK(!fpga_irq_flags && !fpga_irq_wait(3, 1000) && io.ist);
	CHECK(fpga_irq_open(FPGA_IRQ_GX, &io) && fpga_irq_take(FPGA_IRQ_GX) && !io.ist);
	fpga_irq_close(FPGA_IRQ_GX);
}

//---- the other word (AN_QUIET's way) : who stores 1 there , then looks at the flag and finds none , has the 0 later
struct quiet
{
	u32 flag = 0, q = 1;
	clipper_irq_sw iq;
	fi_io io;
	u32 n;
	std::atomic<u32> seen{ 0 };
};
static u32 t_writer(void* p)
{
	quiet* w = (quiet*)p;
	for (u32 i = 0; i < w->n; i++)
	{
		w->io.dint = 1;
		w->iq.run(&w->io);
		while (w->seen.load(std::memory_order_acquire) <= i)
			plat_cpu_relax();
	}
	return 0;
}
static void t_quiet()
{
	quiet* w = new quiet;
	w->n = 20000;
	CHECK(w->iq.on_mem(CLIPPER_IRQ_DSP, &w->flag, 2, &w->q));
	plat_thread* f = plat_thread_create(t_writer, w);
	u32 n = 0, k = 0;
	for (u64 t = w->io.ns(); n < w->n && w->io.ns() - t < 60000000000ull; k++)
	{
		//the cpu's turn (gx_poll_irq) , then it only looks at q
		__atomic_store_n(&w->q, 1, __ATOMIC_RELAXED);
		__atomic_thread_fence(__ATOMIC_SEQ_CST);
		if (!(__atomic_load_n(&w->flag, __ATOMIC_RELAXED) & 2))
			for (u32 i = 1; __atomic_load_n(&w->q, __ATOMIC_RELAXED); i++)
				if (!(i & 0xFFFFF) && w->io.ns() - t > 60000000000ull)
					break;
		if (__atomic_fetch_and(&w->flag, ~2u, __ATOMIC_ACQ_REL) & 2)
			w->seen.store(++n, std::memory_order_release);
	}
	CHECK(n == w->n);
	w->seen = ~0u;
	plat_thread_join(f);
	delete w;
}

//an io w/o interrupts (the module missing or old) , the option off
struct no_io : fi_io
{
	bool irq_on_mem(u32, u32*, u32, u32*, char* why, u32 n) override
	{
		snprintf(why, n, "a test's");
		return false;
	}
	bool irq_on(u32, int, char* why, u32 n) override
	{
		snprintf(why, n, "a test's");
		return false;
	}
};

static void t_none()
{
	no_io n;
	fi_io io;
	CHECK(!fpga_irq_open(FPGA_IRQ_GX, &n) && !fpga_irq_on(FPGA_IRQ_GX) && is_dfl(SIGUSR1));
	gc_cfg.fpga_irq = false;
	CHECK(!fpga_irq_open(FPGA_IRQ_GX, &io) && !fpga_irq_on(FPGA_IRQ_GX) && is_dfl(SIGUSR1));
	gc_cfg.fpga_irq = true;
}

static void t_mode()
{
	gc_config c;
	const char* w;
	gc_config_init(&c);
	c.gx_relaxed = true;
	CHECK(!fpga_irq_mode(&c, -1, true, false, &w) && !w);
	CHECK(!fpga_irq_mode(&c, 1, true, false, &w) && w);
	c.gx_backend = "clipper";
	//the board's default ; elsewhere asked for
	CHECK(fpga_irq_mode(&c, -1, true, false, &w) && !fpga_irq_mode(&c, -1, false, false, &w) && !w);
	CHECK(fpga_irq_mode(&c, 1, false, false, &w) && !fpga_irq_mode(&c, 0, true, false, &w) && !w);
	c.clipper_io = "sim";
	CHECK(!fpga_irq_mode(&c, -1, true, false, &w) && fpga_irq_mode(&c, 1, true, false, &w) && !w);
	c.clipper_io = "tape:x";
	CHECK(!fpga_irq_mode(&c, 1, true, false, &w) && w);
	c.clipper_io = "hw";
	CHECK(!fpga_irq_mode(&c, -1, true, true, &w) && !w && !fpga_irq_mode(&c, 1, true, true, &w) && w);
	c.gx_inline = true;
	CHECK(!fpga_irq_mode(&c, -1, true, false, &w) && !w && !fpga_irq_mode(&c, 1, true, false, &w) && w);
	c.gx_inline = c.gx_relaxed = false;
	CHECK(!fpga_irq_mode(&c, -1, true, false, &w) && !w && !fpga_irq_mode(&c, 1, true, false, &w) && w);
	c.gx_relaxed = c.dsp_fpga = true;
	c.gx_backend = 0;
	CHECK(fpga_irq_mode(&c, 1, false, false, &w) && !fpga_irq_mode(&c, -1, true, false, &w) && !w);
}

static int fpga_irq_tests()
{
	fails = 0;
	bool was = gc_cfg.fpga_irq;
	gc_cfg.fpga_irq = true;
	t_mode();
	t_none();
	for (u32 i = 0; i < 2; i++)
	{
		flags = i != 0;
		t_order();
		t_storm();
		t_threads();
	}
	t_close_flags();
	t_quiet();
	flags = false;
	t_close();
	gc_cfg.fpga_irq = was;
	return fails;
}
UNIT_TEST(fpga_irq, fpga_irq_tests);
#endif
