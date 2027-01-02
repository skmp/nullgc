#include "fpga_irq.h"
#include "gc/gc_config.h"
#if NGC_AOT_RUN
#include "gc/aot/aot_run.h"
#include "gc/gc_context.h"
#include "gc/mem/gmem.h"
#endif
#include <stdio.h>
#include <string.h>
#ifdef NGC_CLIPPER_DRV
#include "clipper_drv.h"
#include <signal.h>
#endif

std::atomic<u32> fpga_irq_flags;

bool fpga_irq_mode(const gc_config* c, s32 asked, bool def, bool strict, const char** why)
{
	bool cl = c->gx_backend && !strcmp(c->gx_backend, "clipper");
	*why = 0;
	if (!asked || (asked < 0 && !(def && cl && (!c->clipper_io || !strcmp(c->clipper_io, "hw")))))
		return false;
	const char* s = strict                                                             ? "--test , --jit-lockstep and --frame-crc are deterministic"
	                : c->gx_inline                                                     ? "it needs the gx thread (not --gx-inline)"
	                  : !c->gx_relaxed                                                 ? "it needs --gx-sync relaxed"
	                    : !cl && !c->dsp_fpga                                          ? "only --gx-backend clipper and --dsp fpga have interrupts"
	                      : cl && c->clipper_io && !strncmp(c->clipper_io, "tape:", 5) ? "a tape has no interrupts"
	                                                                                   : 0;
	if (s && asked > 0)
		*why = s;
	return !s;
}

#ifdef NGC_CLIPPER_DRV
static_assert((u32)FPGA_IRQ_GX == CLIPPER_IRQ_GX && (u32)FPGA_IRQ_DSP == CLIPPER_IRQ_DSP && (u32)FPGA_IRQ_N == CLIPPER_IRQ_N, "the lines");
static_assert(std::atomic<u32>::is_always_lock_free, "the handler's");

//a number a line : signals of one number don't queue
static const int sigs[FPGA_IRQ_N] = { SIGUSR1, SIGUSR2 };
static const char* const names[FPGA_IRQ_N] = { "gx", "dsp" };
static struct
{
	std::atomic<bool> on;
	bool mem;//no signal , the flag is set for us
	std::atomic<u32> n;
	clipper_io* io;
	struct sigaction old;
	u32 waits;
	u64 wait_ns;
} L[FPGA_IRQ_N];

//(a program w/o a guest , the simulators' tests , has no context)
static INLINE void wake()
{
#if NGC_AOT_RUN
	if (mem_base)
		an_busy();
#endif
}

//atomics only . somebody's kill is taken for one too : a take w/ nothing new (the kernel's own can come w/o its si_code ,
//when it had no memory for that)
static void on_irq(int sig)
{
	u32 l = sig == sigs[FPGA_IRQ_GX] ? FPGA_IRQ_GX : FPGA_IRQ_DSP;
	L[l].n.fetch_add(1, std::memory_order_relaxed);
	fpga_irq_flags.fetch_or(1u << l, std::memory_order_release);
	wake();
}

//the flag and AN_QUIET written where the interrupt is taken : on_irq w/o a signal
static bool on_mem(u32 l, clipper_io* io, char* why, u32 nwhy)
{
	static_assert(sizeof(fpga_irq_flags) == 4, "the module's word");
	u32* q = 0;
#if NGC_AOT_RUN
	if (mem_base)
		q = &gc_ctx()->AN_QUIET;
#endif
	return io->irq_on_mem(l, (u32*)&fpga_irq_flags, 1u << l, q, why, nwhy);
}

static void unblock(u32 l)
{
	sigset_t s;
	sigemptyset(&s);
	sigaddset(&s, sigs[l]);
	pthread_sigmask(SIG_UNBLOCK, &s, 0);
}

//none is made any more : one that is pending (a thread that blocks it) is dropped by SIG_IGN , then the old action
static void unhandle(u32 l)
{
	signal(sigs[l], SIG_IGN);
	sigaction(sigs[l], &L[l].old, 0);
}

bool fpga_irq_open(u32 l, clipper_io* io)
{
	if (!gc_cfg.fpga_irq || l >= FPGA_IRQ_N || !io)
		return false;
	fpga_irq_close(l);
	char why[200] = "", nom[200] = "";
	L[l].n = 0;
	L[l].waits = 0;
	L[l].wait_ns = 0;
	L[l].io = io;
	fpga_irq_flags.fetch_and(~(1u << l));
	L[l].mem = on_mem(l, io, nom, sizeof(nom));
	if (L[l].mem)
	{
		L[l].on = true;
		printf("%s: fpga : its interrupt sets the flag by itself\n", names[l]);
		return true;
	}
	struct sigaction a;
	memset(&a, 0, sizeof(a));
	a.sa_handler = on_irq;
	a.sa_flags = SA_RESTART;
	sigemptyset(&a.sa_mask);
	for (int s : sigs)
		sigaddset(&a.sa_mask, s);
	snprintf(why, sizeof(why), "sigaction failed");
	bool ok = sigaction(sigs[l], &a, &L[l].old) == 0;
	if (ok)
	{
		unblock(l);
		ok = io->irq_on(l, sigs[l], why, sizeof(why));
		if (!ok)
			unhandle(l);
	}
	if (!ok)
	{
		printf("%s: fpga : no interrupts , it's polled (as --fpga-irq sync) : %s\n", names[l], why);
		return false;
	}
	L[l].on = true;
	printf("%s: fpga : its interrupt comes as a signal : %s\n", names[l], nom);
	return true;
}

void fpga_irq_close(u32 l)
{
	if (l >= FPGA_IRQ_N || !L[l].on)
		return;
	mem_wc_irq_stat s = {};
	L[l].io->irq_stat(l, &s);
	L[l].io->irq_off(l);
	L[l].on = false;
	if (!L[l].mem)
		unhandle(l);
	fpga_irq_flags.fetch_and(~(1u << l));
	printf("%s: fpga : %llu interrupts (%llu for nothing , masked %llu times) , %llu %s ; waited %u times , %.1f ms\n", names[l],
	       (unsigned long long)s.n_irq, (unsigned long long)s.n_none, (unsigned long long)s.n_mask,
	       L[l].mem ? (unsigned long long)s.n_sig : L[l].n.load(), L[l].mem ? "flags set" : "signals seen", L[l].waits, L[l].wait_ns * 1e-6);
	L[l].io = 0;
}

void fpga_irq_thread()
{
	for (u32 l = 0; l < FPGA_IRQ_N; l++)
	{
		if (!L[l].on)
			continue;
		char why[200] = "";
		if (L[l].mem)
		{
			if (on_mem(l, L[l].io, why, sizeof(why)))
				continue;
		}
		else if (unblock(l), L[l].io->irq_on(l, sigs[l], why, sizeof(why)))
			continue;
		printf("%s: fpga : the emulation thread gets no interrupts , it's polled : %s\n", names[l], why);
		fpga_irq_close(l);
	}
}

bool fpga_irq_on(u32 l)
{
	return l < FPGA_IRQ_N && L[l].on.load(std::memory_order_relaxed);
}

void fpga_irq_raise(u32 l)
{
	if (!fpga_irq_on(l))
		return;
	fpga_irq_flags.fetch_or(1u << l, std::memory_order_release);
	wake();
}

static INLINE void relax()
{
#if defined(__i386__) || defined(__x86_64__)
	__builtin_ia32_pause();
#elif defined(__arm__) || defined(__aarch64__)
	__asm__ volatile("yield");
#endif
}

bool fpga_irq_wait(u32 lines, u64 ns)
{
	if (fpga_irq_flags.load(std::memory_order_acquire) & lines)
		return true;
	u32 l = 0;
	while (l < FPGA_IRQ_N && !((lines >> l & 1) && L[l].on))
		l++;
	if (l == FPGA_IRQ_N)
		return false;
	clipper_io* io = L[l].io;
	u64 t0 = io->ns(), t = t0;
	bool got = false;
	while (!got && t - t0 < ns)
	{
		for (u32 k = 0; k < 64 && !got; k++)
		{
			relax();
			got = (fpga_irq_flags.load(std::memory_order_acquire) & lines) != 0;
		}
		//a sim's clocks
		if (!got)
			io->irq_spin();
		t = io->ns();
	}
	L[l].waits++;
	L[l].wait_ns += t - t0;
	if (!got)
		for (l = 0; l < FPGA_IRQ_N; l++)
			if ((lines >> l & 1) && L[l].on)
				L[l].io->irq_arm(l);
	return got || (fpga_irq_flags.load(std::memory_order_acquire) & lines);
}

void fpga_irq_get(u32 l, fpga_irq_stat* s)
{
	*s = { L[l].n.load(), L[l].waits, L[l].wait_ns };
	mem_wc_irq_stat m = {};
	if (L[l].mem && L[l].on && L[l].io->irq_stat(l, &m))
		s->n = (u32)m.n_sig;
}
#else
bool fpga_irq_open(u32, clipper_io*)
{
	return false;
}

void fpga_irq_close(u32)
{
}

void fpga_irq_thread()
{
}

bool fpga_irq_on(u32)
{
	return false;
}

void fpga_irq_raise(u32)
{
}

bool fpga_irq_wait(u32, u64)
{
	return false;
}

void fpga_irq_get(u32, fpga_irq_stat* s)
{
	*s = {};
}
#endif
