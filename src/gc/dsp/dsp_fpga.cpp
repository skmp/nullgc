//fpga dsp core (--dsp fpga , docs/fpga/DSP.md 10) : the audio dsp in clipper's bitstream runs the ucodes , w/ the user's rom
//images , over the clipper backend's io . guest ram has to be in the window (DE10.md 3.1) : its dma goes there by itself ;
//aram is 16 MB of the window's ddr3
//
//the registers here (dsp.cpp) stay what the guest sees . the dsp's are read when the guest is about to look (sync) and from an
//event ; its interrupt goes into the guest's csr as it is seen
//w/ --fpga-irq async its interrupt is a flag (host/fpga_irq.h) , looked at where the guest's interrupts are
//(dsp_irq_poll) : at every slice , when it turns them on , before an idle skip . the event is then for the time below , at the
//guest cycle where the guest could be ahead of the dsp , for the counters , and for what has no interrupt (a halt)
//
//time : it runs on the wall clock , the guest on its own . a guest that is slower gets its answers early . one that is faster
//(a frame rushed through , then the limiter) waits in the event while the dsp works and had less time than the guest took :
//never more real time than guest time since the work was given to it
//
//how far ahead (--dsp-sync) . strict : that , not at all . loose (gc_cfg.dsp_loose) : the guest goes on till it is LAG_NS ahead ,
//the mail or interrupt reaches it when it comes , in guest time up to that later than it would . a slow guest gets ahead only
//where an idle skip moves its clock , and waited there for nothing it needs . what stays strict , the lag taken down to 0 first :
//  an ai dma buffer's start : what the dsp mixes is for one of the next , and the guest gives it the next frame there
//  from a start , or a ucode's boot mails , to the next interrupt : uploads by dma , handshakes w/ time outs
//  reset , halt and PIINT : they hit it in the middle of its work
//  a guest that polls (a mailbox w/o the answer , the csr over and over) : till the answer is there
//  a mail over one it hasn't taken : it would be lost
//no wait : the guest's aram dma and its looks at what the dsp wrote . it knows that the dsp is done w/ memory by a mail , an
//interrupt or a new buffer , not by the time
//
//what it can't : dma over code that was translated isn't seen by the dynarec (nothing tells) ; the guest's icbi is
#include "dsp.h"
#include "dsp_core.h"
#include "dsp_lle.h"
#include "gc/cpu_if.h"
#include "gc/gc_config.h"
#include "gc/gc_context.h"
#include "gc/sched.h"
#include "gc/host/fpga_irq.h"
#include "gc/mem/gmem.h"

void* (*dsp_fpga_sim_open)();
dsp_fpga_stat dsp_fst;

#ifdef NGC_CLIPPER_DRV
#include "clipper_drv.h"
#include "gc/gx/clipper/clipper.h"

#define dsp (gc_ctx()->dsp)

//gekko cycles between two looks (each leaves the translated code , reads the bridge and the clock) : while it works , its
//mail or interrupt is seen that late (a sound frame is 5 ms) ; while it waits for a mail , only the cpu can end that and
//kick_end looks again soon : for the counters
#define EV_BUSY (50 * (GEKKO_CLOCK / 1000000))
#define EV_IDLE (5000 * (GEKKO_CLOCK / 1000000))
//DS_IDLE is behind a mail by this much at most (32 of its clocks , its loop) , ns
#define SETTLE 1000
//the interrupt's level is up but not its flag : the module is at it , this long mostly (ns) . a kernel that is busy takes
//longer ; not in IRQ_LOST : it won't come , polled from there on . a slice of the event's wait
#define IRQ_LATE 20000
#define IRQ_LOST (FPGA_IRQ_LOST_US * 1000 - IRQ_LATE)
#define WAIT_NS 25000
//loose : half a sound frame (5 ms) . the ucodes take 1 to 4.7 ms for one (DSP.md 3) : done by half of it there is no wait at all ,
//the buffer's start has the others . a guest that sleeps till the interrupt loses this much at most
#define LAG_NS 2500000
//but for the work's first ns : an answer that comes at once is there in time , an idle skip would be at the bound before it
#define FIRST_NS 50000
//csr looks in a row , each this soon after the one before : a loop (an interrupt's handler has a few)
#define CSR_LOOP 16
#define CSR_NEAR (10 * (GEKKO_CLOCK / 1000000))
//its counters are 32 bits , 47 s of clocks : read this often
#define CNT_NS 4000000000ull

static clipper_io* io;
static bool win_own;//the two views are ours (the simulated one)
static u32 khz;
static u32 csr;//its HALT and boot select as written
static u32 dead_l;//the deadline as written
static bool on;//started since the reset
static u64 ev, ev_at;
static u64 t_g, t_n;//when its work began : guest cycles , ns
static u64 t_k;//the last thing the cpu did to it , ns
static bool idle;
static bool err;

//counters : what was read last , the sums so far (8 , 9 : the largest)
static u32 c_last[32];
static u64 c_sum[32], c_t;
static const char* const w_name[DSPW_COUNT] = { "at the bound", "in its first 50 us", "for a guest that polls", "while it boots", "at a sound buffer's start", "at a reset , halt or interrupt to it", "for a mail's place" };
static bool loose, boot, polls;
static bool ans;//look : an answer
static u32 miss_n, csr_n;
static u64 csr_at;
//looks since the last line : the event's , the guest's (its mailbox and csr reads) and the time in these , its interrupts'
static u32 l_ev, l_gu, l_in;
static u64 n_ev, n_gu, n_in;//all of them
static bool lost;//an interrupt didn't come : polled since
static u64 l_ns;

static void cnt_line(const char* who, const u64* c)
{
	f64 us = khz / 1000.0, n = c[0] ? (f64)c[0] : 1;
	printf("dsp: fpga : %s : %llu reads of ddr3 , latency %.1f clocks (%.2f us) on average , %llu at most ; commands waited %llu clocks , %llu beats ; "
	       "busy %.1f%% of %.2f s , longest stretch %.0f us , %llu past the deadline (%.0f us) by %.0f us\n",
	       who, (unsigned long long)c[0], c[1] / n, c[1] / n / us, (unsigned long long)c[8], (unsigned long long)c[2], (unsigned long long)c[3],
	       c[5] ? c[4] * 100.0 / c[5] : 0, c[5] / us / 1e6, c[9] / us, (unsigned long long)c[7], dead_l * 1024 / us, c[6] / us);
}

static void w_sum(u64* n, u64* ns)
{
	*n = *ns = 0;
	for (auto& x : dsp_fst.w)
		*n += x.n, *ns += x.ns;
}

//the counters go on while they are read : each a little later than the one before
static void cnt_read(bool say)
{
	u64 d[32];
	for (u32 i = 0; i < 32; i++)
	{
		u32 v = i > 9 && i < 16 ? 0 : io->rd(CLIPPER_DSP_CNT(i));
		if (i == 8 || i == 9)
			c_sum[i] = d[i] = v;
		else
			c_sum[i] += d[i] = v - c_last[i];
		c_last[i] = v;
	}
	c_t = io->ns();
	if (say)
	{
		cnt_line("the last 4 s", d);
		u64 w_n, w_ns;
		w_sum(&w_n, &w_ns);
		//(the time of 1 in 16 , the clock isn't free)
		printf("dsp: fpga : %s , %u taken ; looked at %u times by the event , %u by the guest (about %.1f ms) ; waited for it %llu times , %.1f ms so far\n",
		       fpga_irq_on(FPGA_IRQ_DSP) ? "interrupts" : "polled for interrupts", l_in, l_ev, l_gu, l_ns * 16e-6, (unsigned long long)w_n,
		       w_ns * 1e-6);
	}
	n_ev += l_ev;
	n_gu += l_gu;
	n_in += l_in;
	l_ev = l_gu = l_in = 0;
	l_ns = 0;
}

static void cnt_clear()
{
	io->wr(CLIPPER_DSP_CNT(0), 0);
	memset(c_last, 0, sizeof(c_last));
	c_t = io->ns();
}

//its interrupt gets out of it w/ its mask on (the guest's own one is in dsp.csr only)
static void csr_wr(u32 v)
{
	io->wr(CLIPPER_DSP_CSR, v | (fpga_irq_on(FPGA_IRQ_DSP) ? DSP_CSR_DSPMSK : 0));
}

static void fpga_event(u32 param, u32 late);

static void sched_ev(u64 cyc)
{
	sched_cancel(ev);
	ev_at = sched_now() + cyc;
	ev = sched_add(ev_at, fpga_event, 0);
}

//guest time since its work began , ns (a gc_reset's clock starts again : 0)
static u64 gns()
{
	u64 n = sched_now();
	return n > t_g ? (n - t_g) * 1000 / (GEKKO_CLOCK / 1000000) : 0;
}

//.. that it may be ahead
static u64 room()
{
	return loose && !boot && !polls ? LAG_NS : 0;
}

static void lag_see(bool answer)
{
	if (idle)
		return;
	u64 g = gns(), t = io->ns() - t_n, l = g > t ? g - t : 0;
	dsp_fst.lag_max = l > dsp_fst.lag_max ? l : dsp_fst.lag_max;
	dsp_fst.lag_sum += answer ? l : 0;
	dsp_fst.lag_n += answer;
}

//what it did since the last look . the flag first , then what the dsp says (fpga_irq.h)
static u32 look(bool guest)
{
	bool irq = fpga_irq_on(FPGA_IRQ_DSP), in = irq && fpga_irq_take(FPGA_IRQ_DSP);
	u32 s = io->rd(CLIPPER_DSP_STAT);
	if (!on)
		return s;
	bool got = false;
	if (!(s & CLIPPER_DS_CMB) && dspif_cpu_mail_valid())
	{
		dspif_cpu_mail_take();
		got = true;
	}
	//one the guest has seen half of stays as it was till it's taken
	if ((s & CLIPPER_DS_DMB) && (guest || !dspif_mail_busy()))
	{
		got = got || !dspif_mail_busy();
		u32 h = io->rd(CLIPPER_DSP_PEEKH);
		dspif_mail_set(h << 16 | (io->rd(CLIPPER_DSP_PEEKL) & 0xFFFF));
	}
	if (irq && !in && (s & CLIPPER_DS_INT))
	{
		//its flag is on the way : the guest sees it w/ the mail (a wait that ends w/o it unmasks the line)
		if (!fpga_irq_wait(1u << FPGA_IRQ_DSP, IRQ_LATE))
			fpga_irq_wait(1u << FPGA_IRQ_DSP, IRQ_LOST);
		in = fpga_irq_take(FPGA_IRQ_DSP);
		if (!in)
		{
			printf("dsp: fpga : an interrupt didn't come in %u us , it's polled from here on (as --fpga-irq sync)\n",
			       (IRQ_LATE + IRQ_LOST) / 1000);
			lost = true;
			irq = false;
			fpga_irq_close(FPGA_IRQ_DSP);
			//the event may be far
			if (ev && !idle)
				sched_ev(EV_BUSY);
		}
	}
	if (!irq && (s & CLIPPER_DS_INT))
	{
		io->wr(CLIPPER_DSP_DMBL, 0);
		in = true;
	}
	if (in)
	{
		l_in++;
		dspif_raise_int();
		boot = false;
		got = true;
	}
	if (got)
	{
		ans = true;
		miss_n = 0;
		lag_see(true);
	}
	if ((s & CLIPPER_DS_HALT) && dspif_running())
	{
		dspif_halt();
		csr |= DSP_CSR_HALT;
	}
	return s;
}

static bool waits(u32 s)
{
	return (s & CLIPPER_DS_IDLE) && !(s & CLIPPER_DS_RES) && io->ns() - t_k > SETTLE;
}

//w/ interrupts : found idle by another look than the event's
static void rest(u32 s)
{
	if (idle || !dspif_running() || !waits(s))
		return;
	idle = true;
	sched_ev(EV_IDLE);
}

//till it has nothing to do or had g ns since its work began , the guest's less what that may be ahead . t : when this began . once :
//an answer ends it too
static void wait_dsp(u64 g, u64 t, u32 why, bool once)
{
	if (idle || t - t_n >= g || (once && ans))
		return;
	while (!idle && !(once && ans) && io->ns() - t_n < g)
	{
		if (fpga_irq_on(FPGA_IRQ_DSP))
		{
			u64 l = g - (io->ns() - t_n);
			fpga_irq_wait(1u << FPGA_IRQ_DSP, (s64)l < 0 ? 0 : l < WAIT_NS ? l
			                                                               : WAIT_NS);
		}
		else
			io->wait(50);
		idle = waits(look(false));
	}
	dsp_fst.w[why].ns += io->ns() - t;
	dsp_fst.w[why].n++;
}

static void fpga_event(u32 param, u32 late)
{
	ev = 0;
	u64 g = gns(), t = io->ns();
	ans = false;
	u32 s = look(false);
	l_ev++;
	idle = waits(s);
	lag_see(false);
	u64 r = room(), f = g < FIRST_NS ? g : FIRST_NS, n = g > r ? g - r : 0;
	if (n < f)
		wait_dsp(f, t, DSPW_FIRST, false);
	else
		wait_dsp(n, t, !loose || r ? DSPW_EVENT : boot ? DSPW_BOOT
		                                               : DSPW_POLL,
		         loose && !boot && polls);
	polls = false;
	if (idle)
	{
		t_g = sched_now();
		t_n = io->ns();
	}
	if (io->ns() - c_t > CNT_NS)
		cnt_read(gc_cfg.dsp_stats);
	if (!dspif_running())
		return;
	n = idle ? EV_IDLE : EV_BUSY;
	if (!idle && fpga_irq_on(FPGA_IRQ_DSP))
	{
		//the guest can't be ahead before it took all the time that the dsp had more than it
		t = io->ns() - t_n;
		u64 d = t > g ? t - g : 0;
		//loose : nor too far before the rest of that is gone . not there at once , an idle skip would pass an answer that is
		//near : twice the time each
		u64 m = t + room() > g ? t + room() - g : 0;
		m = m < g ? m : g;
		n += (d > m ? d : m) * (GEKKO_CLOCK / 1000000) / 1000;
		n = n < EV_IDLE ? n : EV_IDLE;
	}
	sched_ev(n);
}

//loose : what has to find it as far as the guest is
static void settle(u32 why)
{
	if (!loose || !on || idle)
		return;
	u64 g = gns(), t = io->ns();
	if (t - t_n >= g)
		return;
	idle = waits(look(false));
	lag_see(false);
	wait_dsp(g, t, why, false);
}

//its flag is up (dsp_irq_poll)
void dsp_fpga_irq()
{
	if (io)
		rest(look(false));
	else
		fpga_irq_take(FPGA_IRQ_DSP);
}

//the cpu gives it something to do : what the guest wrote back before is in ddr3 first
static void kick_begin()
{
	gmem_cm_flush();
	gmem_uc_barrier();
	//done w/ what it had and nobody looked since : the time it had more than the guest isn't the new work's
	if (fpga_irq_on(FPGA_IRQ_DSP) && on && !idle)
		idle = waits(io->rd(CLIPPER_DSP_STAT));
}

static void kick_end()
{
	t_k = io->ns();
	polls = false;
	miss_n = 0;
	bool was = idle || !ev;
	if (idle)
	{
		t_g = sched_now();
		t_n = t_k;
		idle = false;
	}
	//(while it works the event is near already)
	if (was && dspif_running())
		sched_ev(EV_BUSY);
}

//dsp_core
static void fpga_reset()
{
	sched_cancel(ev);
	ev = 0;
	on = boot = polls = false;
	csr = DSP_CSR_HALT | DSP_CSR_BOOTROM;
	csr_wr(csr | DSP_CSR_RES);
}

static void fpga_start(bool boot_rom)
{
	kick_begin();
	csr = boot_rom ? DSP_CSR_BOOTROM : 0;
	//(it is in reset since fpga_reset , a mail written since then waits : no RES again , that drops it)
	csr_wr(csr | DSP_CSR_HALT);
	//what it had on its way comes to its end first , then 256 clocks
	u64 t = io->ns();
	while (io->rd(CLIPPER_DSP_STAT) & CLIPPER_DS_RES)
	{
		if (io->ns() - t > 100000000)
		{
			if (!err)
				printf("dsp: fpga : its reset never ends (DSP_STAT %02X) , no sound\n", io->rd(CLIPPER_DSP_STAT));
			err = true;
			return;
		}
	}
	//an interrupt from before the reset (it was at work , or another run's) isn't this one's : RES leaves it
	io->wr(CLIPPER_DSP_DMBL, 0);
	if (fpga_irq_on(FPGA_IRQ_DSP))
	{
		//(nor its flag , maybe on its way)
		fpga_irq_wait(1u << FPGA_IRQ_DSP, IRQ_LATE);
		fpga_irq_take(FPGA_IRQ_DSP);
	}
	csr_wr(csr);
	on = true;
	idle = boot = true;
	kick_end();
}

static void fpga_halt(bool halted)
{
	kick_begin();
	csr = (csr & DSP_CSR_BOOTROM) | (halted ? DSP_CSR_HALT : 0);
	csr_wr(csr);
	if (halted)
	{
		sched_cancel(ev);
		ev = 0;
	}
	else
		idle = true;
	kick_end();
}

static void fpga_cpu_mail()
{
	kick_begin();
	if (loose && on && !idle && (io->rd(CLIPPER_DSP_STAT) & CLIPPER_DS_CMB))
	{
		//(not by looks : the one the guest has written would count as taken)
		u64 g = gns(), t = io->ns();
		if (t - t_n < g)
		{
			while ((io->rd(CLIPPER_DSP_STAT) & CLIPPER_DS_CMB) && io->ns() - t_n < g)
				io->wait(50);
			dsp_fst.w[DSPW_MAIL].ns += io->ns() - t;
			dsp_fst.w[DSPW_MAIL].n++;
		}
	}
	//(another ucode : its dma , then it says that it's there)
	if (((dsp.cmb | 0x80000000) & 0xFFFF0000) == DSP_BOOT_MAIL)
		boot = true;
	io->wr(CLIPPER_DSP_CMBH, dsp.cmb >> 16);
	io->wr(CLIPPER_DSP_CMBL, dsp.cmb & 0xFFFF);
	kick_end();
}

static void fpga_dsp_mail_read()
{
	io->rd(CLIPPER_DSP_DMBL);
	kick_end();
}

static void fpga_nop()
{
}

static void fpga_cpu_int()
{
	kick_begin();
	csr_wr(csr | DSP_CSR_PIINT);
	kick_end();
}

//loose : it looks for something that isn't there , not for the first time (a loop is skipped after its second turn)
static bool in_loop(u32 off)
{
	if (off != DSP_CSR)
	{
		bool none = off == DSP_CMB_HI ? dspif_cpu_mail_valid() : !dspif_mail_busy();
		miss_n += none;
		return none && miss_n > 1;
	}
	u64 n = sched_now();
	csr_n = n - csr_at < CSR_NEAR ? csr_n + 1 : 0;
	csr_at = n;
	return csr_n >= CSR_LOOP;
}

static void fpga_sync(u32 off, s32 v)
{
	if (!on)
		return;
	bool tm = !(l_gu++ & 15);
	u64 t = tm ? io->ns() : 0;
	u32 s = look(true);
	if (tm)
		l_ns += io->ns() - t;
	if (loose)
	{
		if (v >= 0 && ((v & (DSP_CSR_RES | DSP_CSR_PIINT)) || ((v & ~csr) & DSP_CSR_HALT)))
			settle(DSPW_CTL);
		if (in_loop(off))
			polls = true;
	}
	if (!fpga_irq_on(FPGA_IRQ_DSP))
		return;
	rest(s);
	//it polls (strict : any look) : an idle skip of its loop ends soon , the answer may have no interrupt
	if ((!loose || polls || boot) && !idle && ev && ev_at > sched_now() + EV_BUSY)
		sched_ev(EV_BUSY);
}

//out of its cache (32 lines of 64 bytes)
static void fpga_aram_wr(u32 a, u32 n)
{
	gmem_uc_barrier();
	u32 l = a >> 6, k = ((a + n - 1) >> 6) - l + 1;
	io->wr(CLIPPER_DSP_ARAM, k > 64 || a >= ARAM_SIZE ? 0 : k << 24 | l);
}

static void fpga_aid(u64 cyc)
{
	settle(DSPW_BUF);
	u64 k = cyc * khz / (GEKKO_CLOCK / 1000) / 1024;
	u32 d = k > 1023 ? 1023 : (u32)k;
	if (d && d != dead_l)
	{
		io->wr(CLIPPER_DSP_DEADLINE, d);
		dead_l = d;
	}
}

const dsp_core dsp_core_fpga = {
	"fpga",
	fpga_reset,
	fpga_start,
	fpga_halt,
	fpga_cpu_mail,
	fpga_dsp_mail_read,
	fpga_nop,//dsp_mail_poll
	fpga_cpu_int,
	fpga_sync,
	fpga_aram_wr,
	fpga_aid,
};

//gmem's queue to the simulated window (be_clipper.cpp has the board's)
static void sim_cm(const gmem_cr* r, u32 n)
{
	static mem_wc_range b[GMEM_CM_MAX];
	for (u32 i = 0; i < n; i++)
		b[i] = { (u64)(uintptr_t)gptr(r[i].pa, r[i].n), r[i].n, r[i].op };
	io->cm(b, n);
}

static u8* no(const char* why)
{
	printf("dsp: --dsp fpga : %s ; the hle core instead (no sound from most games)\n", why);
	io = 0;
	return 0;
}

u8* dsp_fpga_open()
{
	static u16 rom[DSP_IROM_N], coef[DSP_COEF_N];
	char b[200];
	bool sim = dsp_fpga_sim_open != 0;
	io = (clipper_io*)(sim ? dsp_fpga_sim_open() : gx_clipper_io());
	if (!io)
		return no("it is in clipper's bitstream , that needs --gx-backend clipper on the board");
	u32 rev = io->board ? io->rd(CLIPPER_BOARD_REV) : 0;
	if (rev < 3 || !(io->rd(CLIPPER_CAPS) & CLIPPER_CAPS_DSP))
	{
		snprintf(b, sizeof(b), "this bitstream has no audio dsp (BOARD_REV %u)", rev);
		return no(b);
	}
	if (!gc_cfg.dsp_rom || !gc_cfg.dsp_coef)
		return no("it runs w/ rom images of yours , --dsp-rom and --dsp-coef , both");
	if (!dsp_rom_load(gc_cfg.dsp_rom, rom, DSP_IROM_N) || !dsp_rom_load(gc_cfg.dsp_coef, coef, DSP_COEF_N))
		return no("a rom image that isn't one (above)");
	win_own = false;
	if (sim && !gmem_two_views())
	{
		u8* uc = io->gram(gmem_ram_lo(), CLIPPER_GTOP - RAM_SIZE, RAM_SIZE, b, sizeof(b));
		if (!uc)
			return no(b);
		gmem_views(uc);
		gmem_cm_set(sim_cm);
		win_own = true;
	}
	if (!gmem_two_views())
		return no("guest ram isn't in the core's window (--clipper-mem window , nullGC's mem_wc.ko)");
	u8* a = (u8*)io->map(CLIPPER_ARAM, CLIPPER_ARAM_SPAN);
	if (!a)
		return no("this io has no aram");
	khz = io->rd(CLIPPER_DSP_KHZ);
	on = err = false;
	ev = 0;
	idle = true;
	dead_l = 0;
	l_ns = 0;
	dsp_fst = {};
	loose = gc_cfg.dsp_loose;
	csr_n = miss_n = 0;
	csr_at = 0;
	l_ev = l_gu = l_in = 0;
	n_ev = n_gu = n_in = 0;
	lost = false;
	memset(c_sum, 0, sizeof(c_sum));
	fpga_reset();
	for (u32 i = 0; i < DSP_IROM_N; i++)
		io->wr(CLIPPER_DSP_ROM, i << 16 | rom[i]);
	for (u32 i = 0; i < DSP_COEF_N; i++)
		io->wr(CLIPPER_DSP_ROM, 1u << 28 | i << 16 | coef[i]);
	fpga_aid(5 * (GEKKO_CLOCK / 1000));
	cnt_clear();
	//(one that was up before this : not the guest's , it isn't on)
	io->wr(CLIPPER_DSP_DMBL, 0);
	fpga_irq_open(FPGA_IRQ_DSP, io);
	printf("dsp: fpga : the audio dsp of the bitstream , %.1f MHz , aram at 0x%08X , sync %s\n", khz / 1000.0, CLIPPER_ARAM, loose ? "loose" : "strict");
	return a;
}

//halted : its next user (a process after this one) finds it in reset
void dsp_fpga_close()
{
	if (!io)
		return;
	cnt_read(false);
	bool irq = fpga_irq_on(FPGA_IRQ_DSP);
	fpga_irq_close(FPGA_IRQ_DSP);
	fpga_reset();
	cnt_line("all of it", c_sum);
	printf("dsp: fpga : reads by latency , 16 clocks each :");
	for (u32 i = 16; i < 32; i++)
		printf(" %llu", (unsigned long long)c_sum[i]);
	u64 w_n, w_ns;
	w_sum(&w_n, &w_ns);
	printf(" ; the guest waited for it %llu times , %.1f ms\n", (unsigned long long)w_n, w_ns * 1e-6);
	printf("dsp: fpga : %s , %llu taken ; looked at %llu times by the event , %llu by the guest\n",
	       irq    ? "interrupts"
	       : lost ? "interrupts , polled since one didn't come"
	              : "polled for interrupts",
	       (unsigned long long)n_in, (unsigned long long)n_ev, (unsigned long long)n_gu);
	printf("dsp: fpga : sync %s : the guest %.1f us ahead on average at %llu answers , %.1f us at most", loose ? "loose" : "strict",
	       dsp_fst.lag_n ? dsp_fst.lag_sum / 1e3 / dsp_fst.lag_n : 0, (unsigned long long)dsp_fst.lag_n, dsp_fst.lag_max / 1e3);
	if (loose)
		printf(" (the bound : %u us) ; waits :", LAG_NS / 1000);
	for (u32 i = 0; loose && i < DSPW_COUNT; i++)
		printf("%s %llu %s , %.1f ms", i ? " ;" : "", (unsigned long long)dsp_fst.w[i].n, w_name[i], dsp_fst.w[i].ns * 1e-6);
	printf("\n");
	if (win_own)
	{
		gmem_cm_add(0, RAM_SIZE, GMEM_CM_FLUSH);
		gmem_cm_set(0);
		gmem_views(0);
	}
	io = 0;
}
#else
void dsp_fpga_irq()
{
}

u8* dsp_fpga_open()
{
	printf("dsp: --dsp fpga : linux only ; the hle core instead\n");
	return 0;
}

void dsp_fpga_close()
{
}

const dsp_core dsp_core_fpga = {};
#endif
