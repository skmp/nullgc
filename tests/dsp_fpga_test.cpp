//--dsp fpga's time (gc/dsp/dsp_fpga.cpp) , --dsp-sync strict and loose , on a fake dsp w/ a clock of its own : one that answers late ,
//never , in bursts , that is reset , halted and given mails while it works . the guest runs (real time goes by) or skips (none
//does , an idle skip) . polled , by signals and by flags
#include "unit.h"
#ifdef __linux__
#include "gc/gc.h"
#include "gc/gc_config.h"
#include "gc/cpu_if.h"
#include "gc/gc_context.h"
#include "gc/sched.h"
#include "gc/pi/pi.h"
#include "gc/dsp/dsp.h"
#include "gc/dsp/dsp_core.h"
#include "gc/dsp/dsp_lle.h"
#include "gc/host/fpga_irq.h"
#include "gc/mem/mem.h"
#include "../fpga/clipper-dumpload/clipper_drv.h"
#include <string>
#include <vector>
#include <unistd.h>

static int fails;
static const char* now_in = "";
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d : %s : %s\n",__FILE__,__LINE__,now_in,#c); } } while(0)
#define DSPR(o) (0xCC005000 + (o))
#define CYC(us) ((u64)(us) * (GEKKO_CLOCK / 1000000))
#define US 1000ull
#define NEVER (~(u64)0 >> 1)
//a look too late , and what the looks take
#define SLOP (100 * US)

struct fd_io : clipper_io
{
	u64 t = 1000000;
	clipper_irq_sw iq;
	bool flags = true;//irq_on_mem is there
	std::vector<u8> ar, uc;
	//the program : a mail is taken take ns after it is there , n answers (a mail , an interrupt) come after work ns , gap apart
	u64 take = 0, work = 1000 * US, gap = 0, boot = 20 * US;
	u32 burst = 1;
	bool silent = false;//answers w/o an interrupt
	u64 pi = NEVER, pi_at = NEVER;//an interrupt to it is answered this much later , whatever it's at
	//its state
	u32 cmb = 0, dmb = 0, csr = DSP_CSR_HALT, left = 0, seq = 0;
	bool cv = false, dv = false, in = false;
	u64 at = NEVER, tk = NEVER;//the next answer , when the mail is taken
	std::vector<u32> got;
	bool busy()
	{
		return left != 0 || cv;
	}
	void step(u64 ns)
	{
		u64 e = t + ns;
		if (pi_at <= e && !dv)
		{
			pi_at = NEVER;
			dmb = 0x80000000 | ++seq;
			dv = in = true;
		}
		if (csr & DSP_CSR_HALT)
		{
			//(what it does is that much later)
			at = at == NEVER ? at : at + ns;
			t = e;
			return;
		}
		for (;;)
		{
			bool can = cv && !left && tk <= e, ans = left && at <= e && !dv;
			if (can)
			{
				t = tk > t ? tk : t;
				got.push_back(cmb);
				cv = false;
				left = burst;
				at = work == NEVER ? NEVER : t + work;
			}
			else if (ans)
			{
				t = at > t ? at : t;
				dmb = 0x80000000 | ++seq;
				dv = true;
				in = in || !silent;
				left--;
				at = t + gap;
				if (!left && cv)
					tk = t + take;
			}
			else
				break;
		}
		t = e;
	}
	void tick(u64 ns)
	{
		step(ns);
		iq.run(this);
	}
	u32 irq_up() override
	{
		return in && (csr & DSP_CSR_DSPMSK) ? 1u << CLIPPER_IRQ_DSP : 0;
	}
	u32 rd(u32 r) override
	{
		tick(300);
		switch (r)
		{
		case CLIPPER_BOARD_REV:
			return 3;
		case CLIPPER_CAPS:
			return CLIPPER_CAPS_DSP;
		case CLIPPER_DSP_KHZ:
			return 90000;
		case CLIPPER_DSP_STAT:
			return (cv ? CLIPPER_DS_CMB : 0) | (dv ? CLIPPER_DS_DMB : 0) | (in ? CLIPPER_DS_INT : 0) | (csr & DSP_CSR_HALT ? CLIPPER_DS_HALT | CLIPPER_DS_IDLE : busy() ? CLIPPER_DS_RUN
			                                                                                                                                                            : CLIPPER_DS_IDLE);
		case CLIPPER_DSP_PEEKH:
			return dmb >> 16 | (dv ? 0x8000 : 0);
		case CLIPPER_DSP_PEEKL:
			return dmb & 0xFFFF;
		case CLIPPER_DSP_DMBL:
			dv = false;
			tick(0);
			return dmb & 0xFFFF;
		}
		return 0;
	}
	void wr(u32 r, u32 v) override
	{
		tick(300);
		if (r == CLIPPER_DSP_CMBH)
			cmb = v << 16;
		else if (r == CLIPPER_DSP_CMBL)
		{
			cmb |= v;
			cv = true;
			tk = t + take;
		}
		else if (r == CLIPPER_DSP_DMBL)
			in = false;
		else if (r == CLIPPER_DSP_CSR)
		{
			bool was = (csr & DSP_CSR_HALT) != 0;
			if (v & DSP_CSR_RES)
			{
				cv = dv = false;
				left = 0;
				was = true;
				fresh = true;
			}
			csr = v;
			if ((v & DSP_CSR_PIINT) && pi != NEVER)
				pi_at = t + pi;
			if (was && !(v & DSP_CSR_HALT) && fresh)
			{
				fresh = false;
				left = 1;
				at = t + boot;
			}
		}
	}
	bool fresh = true;
	void mwr(u32, const void*, u32) override
	{
	}
	void mrd(u32, void*, u32) override
	{
	}
	void* map(u32, u32 n) override
	{
		ar.resize(n);
		return ar.data();
	}
	u8* gram(u8* lo, u32, u32 n, char*, u32) override
	{
		uc.assign(lo, lo + n);
		return uc.data();
	}
	void wait(u32 n) override
	{
		tick(n * 10);
	}
	u64 clk() override
	{
		return t / 10;
	}
	u64 ns() override
	{
		return t;
	}
	fd_io()
	{
		board = true;
	}
	bool irq_wait(u32) override
	{
		return false;
	}
	bool irq_on(u32 n, int sig, char*, u32) override
	{
		return iq.on(n, sig);
	}
	bool irq_on_mem(u32 n, u32* f, u32 b, u32* z, char* why, u32 nwhy) override
	{
		return flags ? iq.on_mem(n, f, b, z) : clipper_io::irq_on_mem(n, f, b, z, why, nwhy);
	}
	void irq_off(u32 n) override
	{
		iq.off(n);
	}
	bool irq_arm(u32 n) override
	{
		return iq.arm(n);
	}
	bool irq_stat(u32 n, mem_wc_irq_stat* s) override
	{
		return iq.stat(n, s);
	}
	void irq_spin() override
	{
		tick(500);
	}
};

static fd_io* F;
static bool loose;

//n cycles of guest time , from event to event ; real : at the console's speed , else skipped
static void go(u64 n, bool real)
{
	u64 e = sched_now() + n;
	while (sched_now() < e)
	{
		u64 o = sched_now(), x = sched_next < e ? sched_next : e;
		sched_cyc = x > o ? x : o;
		if (real)
			F->tick((sched_cyc - o) * 1000 / (GEKKO_CLOCK / 1000000));
		sched_run_due();
		dsp_irq_poll();
	}
}
static bool up()
{
	return (gc_ctx()->dsp.csr & DSP_CSR_DSPINT) != 0;
}
//to the next event
static void hop()
{
	go(sched_next > sched_now() ? sched_next - sched_now() : 1, false);
}
//skips till the interrupt , us at most
static bool doze(u64 us)
{
	for (u64 e = sched_now() + CYC(us); !up() && sched_now() < e;)
	{
		u64 n = sched_next > sched_now() ? sched_next - sched_now() : 1, r = e - sched_now();
		go(n < r ? n : r, false);
	}
	return up();
}
static void kick(u32 m)
{
	WriteMem16(DSPR(DSP_CMB_HI), (u16)(m >> 16));
	WriteMem16(DSPR(DSP_CMB_LO), (u16)m);
}
static u32 mail()
{
	return ReadMem32(DSPR(DSP_DMB_HI));
}
static void ack()
{
	WriteMem16(DSPR(DSP_CSR), DSP_CSR_DSPINT);
}
static u64 waited()
{
	u64 n = 0;
	for (auto& x : dsp_fst.w)
		n += x.ns;
	return n;
}
static void boot()
{
	WriteMem16(DSPR(DSP_CSR), DSP_CSR_HALT | DSP_CSR_RES | DSP_CSR_DSPINT);
	go(DSP_RES_CYC, true);
	WriteMem16(DSPR(DSP_CSR), 0);
	CHECK(doze(1000) && (mail() & 0x80000000));
	ack();
	go(CYC(10), true);
	CHECK(!up());
}

enum
{
	POLLED,
	SIGNALS,
	FLAGS,
	MODES
};
//a dsp for a test , up
struct on
{
	fd_io io;
	on(u32 mode)
	{
		dsp_term();
		F = &io;
		io.flags = mode == FLAGS;
		gc_cfg.dsp_fpga = true;
		gc_cfg.dsp_loose = loose;
		gc_cfg.fpga_irq = mode != POLLED;
		dsp_fpga_sim_open = [] { return (void*)(clipper_io*)F; };
		dsp_init();
		CHECK(fpga_irq_on(FPGA_IRQ_DSP) == (mode != POLLED));
		gc_reset(0x80003100);
		boot();
		dsp_fst = {};
	}
	~on()
	{
		dsp_term();
		gc_cfg.dsp_fpga = gc_cfg.dsp_loose = gc_cfg.fpga_irq = false;
		dsp_fpga_sim_open = 0;
		dsp_init();
		gc_reset(0x80003100);
	}
};

//---- a guest that only waits for the interrupt , by skips
static void t_late(u32 m)
{
	static const u32 us[] = { 30, 400, 2000, 4700, 12000 };
	for (u32 x : us)
	{
		on o(m);
		o.io.work = x * US;
		u64 g = sched_now(), t = o.io.t;
		kick(0x10000);
		CHECK(doze(30000) && o.io.got.size() == 1);
		g = (sched_now() - g) * 1000 / 486, t = o.io.t - t;
		CHECK(t >= x * US);
		if (!loose)
			CHECK(g <= t + SLOP && dsp_fst.lag_max <= SLOP);
		else
		{
			CHECK(g <= t + 2500 * US + SLOP && dsp_fst.lag_max <= 2500 * US + SLOP);
			//(one that comes at once is in time)
			CHECK(x != 30 || g <= SLOP);
			CHECK((dsp_fst.w[DSPW_EVENT].n != 0) == (x > 30) && t <= x * US + SLOP);
		}
		CHECK(dsp_fst.lag_n >= 1);
		CHECK(mail() == 0x80000002);
	}
}

//---- a guest w/ something else to do , 2 ms of work : skips 2 ms , runs 2 ms . strict waits at the skip , loose doesn't
static void t_skip(u32 m)
{
	on o(m);
	o.io.work = 2000 * US;
	kick(0x10000);
	u64 t = o.io.t;
	go(CYC(2000), false);
	t = o.io.t - t;
	if (loose)
		CHECK(t < SLOP && waited() <= 51 * US && waited() == dsp_fst.w[DSPW_FIRST].ns && !up());
	else
		CHECK(t > 2000 * US - SLOP && waited() > 1800 * US);
	go(CYC(2100), true);
	CHECK(up() && mail() == 0x80000002 && (!loose || waited() <= 51 * US));
	CHECK(loose ? dsp_fst.lag_max > 1800 * US && dsp_fst.lag_max < 2500 * US : dsp_fst.lag_max <= SLOP);
	//a slow guest is never ahead
	ack();
	dsp_fst = {};
	kick(0x10001);
	for (u32 i = 0; i < 40; i++)
	{
		o.io.tick(50 * US);
		go(CYC(50), true);
	}
	CHECK(up() && !waited() && !dsp_fst.lag_max);
}

//---- never an answer : held at real time , less the bound
static void t_never(u32 m)
{
	on o(m);
	o.io.work = NEVER;
	kick(0x10000);
	u64 t = o.io.t;
	go(CYC(60000), false);
	t = o.io.t - t;
	CHECK(!up() && t >= 60000 * US - (loose ? 2500 * US : 0) - SLOP && t <= 60000 * US + SLOP);
	CHECK(dsp_fst.lag_max <= (loose ? 2500 * US : 0) + SLOP && dsp_fst.w[DSPW_EVENT].n > 1);
	//a reset gets it out of that
	boot();
	o.io.work = 100 * US;
	kick(0x10001);
	CHECK(doze(10000) && mail() == 0x80000003);
}

//---- several at once , in a row : all of them , in order
static void t_burst(u32 m)
{
	on o(m);
	o.io.burst = 5;
	for (u32 gap : { 0u, 7u, 90u })
	{
		o.io.gap = gap * US;
		o.io.work = 300 * US;
		u32 first = o.io.seq;
		kick(0x10000);
		for (u32 i = 1; i <= 5; i++)
		{
			CHECK(doze(10000));
			ack();
			CHECK(mail() == (0x80000000 | (first + i)));
		}
		go(CYC(1000), false);
		CHECK(!up() && !(mail() & 0x80000000));
	}
}

//---- a guest that polls , and skips from look to look
static void t_poll(u32 m)
{
	on o(m);
	for (u32 k = 0; k < 2; k++)
	{
		o.io.silent = k == 0;
		o.io.work = 3000 * US;
		kick(0x10000);
		//ahead already , when it begins to
		go(CYC(1500), false);
		u64 g = sched_now();
		u32 n = 0;
		for (; !(ReadMem16(DSPR(DSP_DMB_HI)) & 0x8000) && n < 10000; n++)
			hop();
		u64 l = (sched_now() - g) * 1000 / 486;
		CHECK(n < 10000 && l <= 1500 * US + SLOP && dsp_fst.lag_max <= (loose ? 1600 * US : SLOP));
		CHECK(!loose || dsp_fst.w[DSPW_POLL].n);
		mail();
		ack();
	}
	//the csr , in a loop
	dsp_fst = {};
	o.io.silent = false;
	o.io.work = 2000 * US;
	kick(0x10000);
	u32 n = 0;
	for (; !(ReadMem16(DSPR(DSP_CSR)) & DSP_CSR_DSPINT) && n < 100000; n++)
		go(300, false);
	CHECK(n < 100000 && dsp_fst.lag_max <= SLOP && (!loose || dsp_fst.w[DSPW_POLL].n));
	mail(), ack();
	//a look now and then isn't
	dsp_fst = {};
	kick(0x10000);
	for (u32 i = 0; i < 15; i++)
	{
		go(CYC(100), false);
		ReadMem16(DSPR(DSP_CSR));
	}
	CHECK(!loose == (waited() > 51 * US));
}

//---- the sound's buffers : the work is given at one's start , done before the next as far as the guest sees
static void t_buffer(u32 m)
{
	on o(m);
	//32 blocks , 256 frames
	WriteMem32(DSPR(DSP_AID_HI), 0x00100000);
	WriteMem16(DSPR(DSP_AID_CTL), 0x8000 | 32);
	for (u32 i = 0; i < 6; i++)
	{
		//the last one is too much for it
		u64 len = 256ull * 1000000000 / 32000;
		WriteMem16(DSPR(DSP_CSR), DSP_CSR_AIDINT | DSP_CSR_DSPINT);
		for (u32 k = 0; k < 10000 && !(gc_ctx()->dsp.csr & DSP_CSR_AIDINT); k++)
			hop();
		u64 g = sched_now(), t = o.io.t;
		WriteMem16(DSPR(DSP_CSR), DSP_CSR_AIDINT | DSP_CSR_DSPINT);
		mail();
		o.io.work = i == 5 ? 20000 * US : 4500 * US;
		kick(0x10000 + i);
		u32 k = 0;
		for (; k < 10000 && !(gc_ctx()->dsp.csr & DSP_CSR_AIDINT); k++)
			hop();
		g = (sched_now() - g) * 1000 / 486, t = o.io.t - t;
		CHECK(k < 10000 && g > len / 2 && g < len * 2);
		CHECK(up() == (i < 5));
		CHECK(i < 5 || t + SLOP > g);
	}
	CHECK(!loose || dsp_fst.w[DSPW_BUF].n);
}

//---- n pieces of work in a 5 ms buffer , each given at the answer to the one before , by a guest that only sleeps : the lag is one
//budget for all of them , none is late for the next buffer . returns the buffers that were
static u32 many(fd_io& io, u32 bufs, u32 n, u32 us)
{
	u32 late = 0, done = n;
	io.work = us * US;
	//(what the last buffer of the load before gave it)
	for (u32 i = 0, k = 0; i <= bufs && k < 1000000; k++)
	{
		hop();
		if (up())
		{
			ack(), mail();
			if (++done < n)
				kick(0x10000 + done);
		}
		if (gc_ctx()->dsp.csr & DSP_CSR_AIDINT)
		{
			WriteMem16(DSPR(DSP_CSR), DSP_CSR_AIDINT);
			if (done < n)
			{
				late++;
				i++;
				continue;
			}
			if (++i <= bufs)
			{
				done = 0;
				kick(0x10000);
			}
		}
	}
	return late;
}
static void t_many(u32 m)
{
	static const struct
	{
		u32 n, us;
	} w[] = { { 1, 1000 }, { 1, 4000 }, { 2, 1500 }, { 2, 2000 }, { 3, 500 }, { 4, 300 }, { 4, 1000 }, { 10, 100 } };
	for (auto& x : w)
	{
		on o(m);
		//30 blocks at 48 khz : 5 ms
		WriteMem32(DSPR(DSP_AID_HI), 0x00100000);
		WriteMem16(DSPR(DSP_AID_CTL), 0x8000 | 30);
		WriteMem16(DSPR(DSP_CSR), DSP_CSR_AIDINT);
		u32 l = many(o.io, 60, x.n, x.us);
		if (l)
			printf("%s : %u x %u us : %u late\n", now_in, x.n, x.us, l);
		CHECK(!l && dsp_fst.lag_n >= 60 * x.n);
		//loose is that , not strict by another name
		CHECK(!loose || (dsp_fst.lag_max > 300 * US && dsp_fst.lag_max <= 2500 * US + SLOP));
		CHECK(!loose || dsp_fst.buf_ans >= x.n);
	}
	//a program that does more from some buffer on : one may be late , once , and again only when the lot is forgotten
	on o(m);
	WriteMem32(DSPR(DSP_AID_HI), 0x00100000);
	WriteMem16(DSPR(DSP_AID_CTL), 0x8000 | 30);
	WriteMem16(DSPR(DSP_CSR), DSP_CSR_AIDINT);
	CHECK(!many(o.io, 20, 1, 1000));
	CHECK(many(o.io, 60, 4, 1000) <= (loose ? 1 : 0));
	CHECK(!many(o.io, 20, 1, 1000));
	CHECK(!many(o.io, 60, 4, 1000));
	//w/o a buffer that plays : a time out around a row of them is hardly longer
	on q(m);
	q.io.work = 500 * US;
	u64 g = sched_now();
	for (u32 i = 0; i < 40; i++)
	{
		kick(0x10000 + i);
		CHECK(doze(10000));
		ack(), mail();
	}
	g = (sched_now() - g) * 1000 / 486;
	CHECK(g < (loose ? 28000 : 22500) * US);
}

//---- something given to it while it works : its answer is in time , however far ahead the work's end let the guest be
static void t_pi(u32 m)
{
	on o(m);
	o.io.pi = 20 * US;
	o.io.work = 8000 * US;
	for (u32 i = 0; i < 2; i++)
	{
		kick(0x10000);
		go(CYC(1500), false);
		u64 g = sched_now();
		WriteMem16(DSPR(DSP_CSR), DSP_CSR_PIINT);
		CHECK(doze(20000));
		CHECK((sched_now() - g) * 1000 / 486 <= SLOP);
		ack(), mail();
		//and the work's own
		CHECK(doze(20000));
		ack(), mail();
		go(CYC(1000), false);
	}
}

//---- reset , halt , an interrupt to it , in the middle of its work
static void t_ctl(u32 m)
{
	for (u32 v : { DSP_CSR_RES | DSP_CSR_HALT, DSP_CSR_HALT, DSP_CSR_PIINT })
	{
		on o(m);
		o.io.work = 1500 * US;
		kick(0x10000);
		u64 t = o.io.t;
		go(CYC(1000), false);
		CHECK(!loose || o.io.t - t < SLOP);
		WriteMem16(DSPR(DSP_CSR), (u16)v);
		CHECK(o.io.t - t > 900 * US && !up() && (dsp_fst.w[DSPW_CTL].n != 0) == loose);
		if (v & DSP_CSR_RES)
		{
			//nothing of what was before
			CHECK(!(mail() & 0x80000000));
			go(CYC(3000), true);
			CHECK(!up());
			boot();
		}
		else if (v & DSP_CSR_HALT)
		{
			go(CYC(3000), false);
			CHECK(!up());
			WriteMem16(DSPR(DSP_CSR), 0);
			CHECK(doze(4000) && mail() == 0x80000002);
		}
		else
			CHECK(doze(4000) && mail() == 0x80000002);
		//done before the reset , seen by nobody : there is no interrupt from it after
		if (v & DSP_CSR_RES)
		{
			o.io.work = 200 * US;
			kick(0x10000);
			o.io.tick(150 * US);
			go(CYC(40), false);
			o.io.step(100 * US);
			WriteMem16(DSPR(DSP_CSR), DSP_CSR_RES | DSP_CSR_HALT | DSP_CSR_DSPINT);
			go(CYC(500), true);
			CHECK(!up());
		}
	}
}

//---- a mail over the one before , taken by now as the guest's time goes ; a ucode's boot mails : strict till its interrupt
static void t_mails(u32 m)
{
	on o(m);
	o.io.take = 100 * US;
	o.io.work = 1 * US;
	o.io.silent = true;
	kick(0x10000);
	go(CYC(260), false);
	kick(0x10001);
	go(CYC(1000), true);
	CHECK(o.io.got.size() == 2);
	mail();
	go(CYC(1000), true);
	mail();
	o.io.take = 0;
	o.io.silent = false;
	o.io.work = 2000 * US;
	for (u32 k = 0; k < 2; k++)
	{
		dsp_fst = {};
		kick(k ? 0x10002 : 0x80F3A001);
		u64 t = o.io.t;
		go(CYC(1500), false);
		CHECK(k && loose ? o.io.t - t < SLOP : o.io.t - t > 1400 * US);
		CHECK((dsp_fst.w[DSPW_BOOT].n != 0) == (loose && !k));
		CHECK(doze(5000));
		ack(), mail();
	}
}

static bool zeros(const std::string& n, u32 k)
{
	FILE* f = fopen(n.c_str(), "wb");
	std::vector<u8> b(k);
	bool ok = f && fwrite(b.data(), 1, k, f) == k;
	return f && fclose(f) == 0 && ok;
}

static int dsp_fpga_tests()
{
	fails = 0;
	char pre[] = "dsp_fpga.XXXXXX";
	int fd = mkstemp(pre);
	std::string rn = std::string(pre) + ".rom", cn = std::string(pre) + ".coef";
	const gc_config was = gc_cfg;
	CHECK(fd >= 0 && zeros(rn, DSP_IROM_N * 2) && zeros(cn, DSP_COEF_N * 2));
	gc_cfg.dsp_rom = rn.c_str();
	gc_cfg.dsp_coef = cn.c_str();
	static const char* const names[] = { "strict , polled", "strict , signals", "strict , flags", "loose , polled", "loose , signals", "loose , flags" };
	for (u32 i = 0; i < 6 && !fails; i++)
	{
		loose = i >= 3;
		now_in = names[i];
		u32 m = i % MODES;
		t_late(m);
		t_skip(m);
		t_never(m);
		t_burst(m);
		t_poll(m);
		t_buffer(m);
		t_many(m);
		t_pi(m);
		t_ctl(m);
		t_mails(m);
	}
	gc_cfg = was;
	close(fd);
	unlink(pre), unlink(rn.c_str()), unlink(cn.c_str());
	return fails;
}
UNIT_TEST(dsp_fpga, dsp_fpga_tests);
#endif
