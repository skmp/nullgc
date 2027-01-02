//ff_emu_sim : nullGC's --dsp fpga (src/gc/dsp/dsp_fpga.cpp) on the simulated board (crl_ff w/ the renderer's stub) against --dsp
//lle , the same guest side for both : a ucode of ours booted through a loader of ours (boot.s) or as init code , then random
//work : mails , interrupts both ways , dma , aram dma , samples of each format , samples written , halts , resets in the middle .
//every mail and every byte the guest sees is the same
//--pace : a guest slower and faster than real time that also only waits for the interrupt , as an idle skip does ; --irq : that
//w/ its interrupts (--fpga-irq async) , --sig : as signals ; --irq-lost : none ever comes , it goes on polled ; --loose : --dsp-sync
//loose , what the guest sees is the same
//  ff_emu_sim boot.s [--iters n] [--seed s] [--dsp-lat a:b] [--pace | --irq | --irq-lost] [--sig] [--loose] | ff_emu_sim --roms boot.s prefix (writes prefix.rom prefix.coef)
#include "ff_io.h"
#include "gc/gc.h"
#include "gc/gc_config.h"
#include "gc/gc_context.h"
#include "gc/sched.h"
#include "gc/pi/pi.h"
#include "gc/dsp/dsp.h"
#include "gc/dsp/dsp_core.h"
#include "gc/dsp/dsp_isa.h"
#include "gc/dsp/dsp_lle.h"
#include "gc/mem/mem.h"
#include "gc/mem/gmem.h"
#include <string>
#include <unistd.h>

#define DSPR(o) (0xCC005000 + (o))

static u32 fails;
#define FAIL(...) do { if (fails++ < 20) { printf("ff_emu_sim: FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

static const char* const ucode = R"(
	jmp main
	jmp bad
	jmp bad
	jmp bad
	jmp bad
	jmp bad
	jmp bad
	sr @0x0F10, $ac1.m
	lr $ac1.m, @0x0F07
	addis $ac1, #1
	sr @0x0F07, $ac1.m
	lr $ac1.m, @0x0F10
	rti
bad:
	halt
main:
	set16
	lri $ac0.m, #0
	sr @0x0F07, $ac0.m
	lri $cr, #0xFF
	sbset #9
	sbset #11
	si @0xFFFC, #0x8ABC
	si @0xFFFD, #0x0001
	si @0xFFFB, #1
next:
	call get
	mrr $ax0.l, $ac0.l
	clr $ac1
	mrr $ac1.m, $ac0.m
	cmpi $ac1, #1
	jz echo
	cmpi $ac1, #2
	jz job
	cmpi $ac1, #3
	jz put
	cmpi $ac1, #4
	jz stop
	lri $ac1.m, #0x8005
	lr $ac1.l, @0x0F07
	jmp reply
echo:
	lri $ac1.m, #0x8001
	mrr $ac1.l, $ax0.l
	jmp reply
stop:
	si @0xFFFB, #1
	halt
	lri $ac1.m, #0x8004
	mrr $ac1.l, $ax0.l
	jmp reply
; format in ax0.l ; where ; main memory in ; out
job:
	sr @0xFFD1, $ax0.l
	clr $ac0
	mrr $ac0.m, $ax0.l
	lri $ar3, #0xFFA0
	bloopi #16, c
	addi $ac0, #0x0357
c:	srri @$ar3, $ac0.m
	si @0xFFD4, #0
	si @0xFFD5, #0
	si @0xFFD6, #0x07FF
	si @0xFFD7, #0xFFFF
	si @0xFFDE, #0x0800
	call get
	sr @0xFFD8, $ac0.m
	sr @0xFFD9, $ac0.l
	si @0xFFDA, #0x0035
	si @0xFFDB, #0x0123
	si @0xFFDC, #0xFEDC
	call get
	sr @0xFFCE, $ac0.m
	sr @0xFFCF, $ac0.l
	si @0xFFCD, #0x0200
	si @0xFFC9, #0
	si @0xFFCB, #0x0200
	lri $ar3, #0x0600
	lri $ar2, #0xFFDD
	lri $ax0.l, #0x0100
	bloop $ax0.l, b
	lrr $ix3, @$ar2
b:	srri @$ar3, $ix3
	call busy
	lri $ar0, #0x0200
	lri $ar1, #0x0600
	lri $ar3, #0x0A00
	bloop $ax0.l, s
	lrri $ac0.m, @$ar0
	lrri $ac1.m, @$ar1
	add $ac0, $ac1
s:	srri @$ar3, $ac0.m
	call get
	sr @0xFFCE, $ac0.m
	sr @0xFFCF, $ac0.l
	si @0xFFCD, #0x0A00
	si @0xFFC9, #1
	si @0xFFCB, #0x0200
	call busy
	lri $ac1.m, #0x8002
	lr $ac1.l, @0x0AFF
	jmp reply
; 64 words from ax0.l up into aram
put:
	si @0xFFD1, #0x0A
	call get
	ori $ac0.m, #0x8000
	sr @0xFFD8, $ac0.m
	sr @0xFFD9, $ac0.l
	lri $ar2, #0xFFD3
	clr $ac0
	mrr $ac0.m, $ax0.l
	bloopi #64, p
	srr @$ar2, $ac0.m
	nop
p:	addis $ac0, #7
	lri $ac1.m, #0x8003
	mrr $ac1.l, $ax0.l
reply:
	lr $ac0.m, @0xFFFC
	andf $ac0.m, #0x8000
	jlnz reply
	sr @0xFFFC, $ac1.m
	sr @0xFFFD, $ac1.l
	si @0xFFFB, #1
	jmp next
busy:
	lr $ac0.m, @0xFFC9
	andf $ac0.m, #4
	jlnz busy
	ret
get:
	lr $ac0.m, @0xFFFE
	andcf $ac0.m, #0x8000
	jlnz get
	lr $ac0.l, @0xFFFF
	andi $ac0.m, #0x7FFF
	ret
)";

static std::vector<u16> as(const char* src)
{
	std::vector<u16> w(0x10000);
	char err[256] = "";
	s32 n = dsp_asm(src, w.data(), 0x10000, err, sizeof(err));
	if (n < 0)
		FAIL("%s", err);
	w.resize(n < 0 ? 0 : (size_t)n);
	return w;
}

static bool file(const std::string& n, const u16* w, u32 k)
{
	FILE* f = fopen(n.c_str(), "wb");
	for (u32 i = 0; f && i < k; i++)
		fputc(w[i] >> 8, f), fputc(w[i] & 0xFF, f);
	return f && fclose(f) == 0;
}

static bool roms(const char* src, const std::string& pre)
{
	std::string s;
	FILE* f = fopen(src, "rb");
	for (int c; f && (c = fgetc(f)) != EOF;)
		s += (char)c;
	if (!f)
		return false;
	fclose(f);
	std::vector<u16> w = as(s.c_str()), c(DSP_COEF_N);
	if (w.size() < 0x8000)
		return false;
	w.resize(0x8000 + DSP_IROM_N);
	tb_rng r(7);
	for (u16& x : c)
		x = (u16)r.next();
	return file(pre + ".rom", &w[0x8000], DSP_IROM_N) && file(pre + ".coef", c.data(), DSP_COEF_N);
}

static bool pace_opt, irq_opt, loose, paced, irq, lost;
static tb_rng pace(1);
static u32 n_skip;//interrupts waited for w/o a look
static s64 late_max;//ns the guest was ahead of the dsp at one of these

static void run(u64 n)
{
	u64 t = sched_now() + n;
	//a guest that is slower than real time
	if (paced && pace.pct(3))
		ff_io()->wait(pace.u32n(pace.pct(5) ? 200000 : 2000));
	while (sched_next <= t)
	{
		if (sched_next > sched_cyc)
			sched_cyc = sched_next;
		sched_run_due();
		dsp_irq_poll();
	}
	sched_cyc = t;
	sched_run_due();
	dsp_irq_poll();
}

//---- the guest
static std::vector<u32> lg;//all it saw

static void mail_to(u32 m)
{
	WriteMem16(DSPR(DSP_CMB_HI), (u16)(m >> 16));
	WriteMem16(DSPR(DSP_CMB_LO), (u16)m);
	u32 n = 0;
	for (; (ReadMem16(DSPR(DSP_CMB_HI)) & 0x8000) && n < 20000; n++)
		run(300);
	if (n == 20000)
		FAIL("mail %08X is never taken", m);
}
static u32 mail_from()
{
	u32 n = 0;
	for (; !(ReadMem16(DSPR(DSP_DMB_HI)) & 0x8000) && n < 20000; n++)
		run(300);
	if (n == 20000)
		FAIL("no mail");
	u32 m = ReadMem32(DSPR(DSP_DMB_HI));
	lg.push_back(m);
	return m;
}
//the interrupt , taken back
static void int_wait(u16 csr)
{
	u32 n = 0;
	if (paced && pace.pct(60))
	{
		//nothing but the interrupt ends it : from event to event
		for (; !(gc_ctx()->dsp.csr & DSP_CSR_DSPINT) && n < 20000; n++)
		{
			if (sched_next == ~(u64)0)
				break;
			run(sched_next > sched_now() ? sched_next - sched_now() : 0);
		}
		if (!(gc_ctx()->dsp.csr & DSP_CSR_DSPINT))
			FAIL("the interrupt doesn't come by itself");
		n = 0;
		n_skip++;
	}
	for (; !(ReadMem16(DSPR(DSP_CSR)) & DSP_CSR_DSPINT) && n < 20000; n++)
		run(300);
	if (n == 20000)
		FAIL("no interrupt");
	WriteMem16(DSPR(DSP_CSR), csr | DSP_CSR_DSPINT);
	if (ReadMem16(DSPR(DSP_CSR)) & DSP_CSR_DSPINT)
		FAIL("the interrupt stays");
}

//as a game's cpu does it : stores and dcbst , or a dma
static void put(tb_rng& r, u32 pa, const u8* s, u32 n)
{
	if (r.pct(50))
	{
		g_copy_in(pa, s, n);
		return;
	}
	for (u32 i = 0; i < n; i++)
		WriteMem8(0x80000000 + pa + i, s[i]);
	gmem_cm_add(pa, n, GMEM_CM_CLEAN);
}
static void see(tb_rng& r, u32 pa, u32 n)
{
	std::vector<u8> b(n);
	if (r.pct(50))
		g_copy_out(b.data(), pa, n);
	else
	{
		gmem_cm_add(pa, n, GMEM_CM_INV);
		gmem_cm_flush();
		for (u32 i = 0; i < n; i++)
			b[i] = ReadMem8(0x80000000 + pa + i);
	}
	u32 h = 2166136261u;
	for (u8 x : b)
		h = (h ^ x) * 16777619u;
	lg.push_back(h);
}
static void ar_dma(u32 mm, u32 ar, u32 n, bool to_mram)
{
	WriteMem32(DSPR(DSP_AR_MM_HI), mm);
	WriteMem32(DSPR(DSP_AR_AR_HI), ar);
	WriteMem32(DSPR(DSP_AR_CNT_HI), n | (to_mram ? 0x80000000 : 0));
	for (u32 i = 0; (ReadMem16(DSPR(DSP_CSR)) & DSP_CSR_DMA) && i < 10000; i++)
		run(500);
}

//the ucode in main memory , booted by the rom's mails or as the init code . early : a mail to it before HALT goes
static void boot(tb_rng& r, const std::vector<u16>& w, bool rom, u32 early = 0)
{
	std::vector<u8> b((w.size() * 2 + 31) & ~31u);
	for (u32 i = 0; i < w.size(); i++)
		b[i * 2] = (u8)(w[i] >> 8), b[i * 2 + 1] = (u8)w[i];
	u32 at = rom ? 0x00100000 : 0x01000000, m = rom ? DSP_CSR_BOOTROM : 0;
	put(r, at, b.data(), (u32)b.size());
	WriteMem16(DSPR(DSP_CSR), (u16)(m | DSP_CSR_HALT | DSP_CSR_RES | DSP_CSR_DSPINT));
	run(DSP_RES_CYC);
	if (early)
	{
		WriteMem16(DSPR(DSP_CMB_HI), (u16)(early >> 16));
		WriteMem16(DSPR(DSP_CMB_LO), (u16)early);
	}
	WriteMem16(DSPR(DSP_CSR), (u16)m);
	if (rom)
	{
		mail_from();
		const u32 c[] = { 0x80F3A001, at, 0x80F3C002, 0, 0x80F3A002, (u32)b.size(), 0x80F3B002, 0, 0x80F3D001, 0 };
		for (u32 x : c)
			mail_to(x);
	}
	mail_from();
	int_wait((u16)m);
	if (early)
	{
		if (mail_from() != (early | 0x80000000))
			FAIL("a mail from before HALT went");
		int_wait((u16)m);
	}
}

//256 samples of format f from a in aram on , added to as many words
static void job(tb_rng& r, u32 f, u32 a)
{
	u8 b[0x200];
	u32 src = 0x00300000 + r.u32n(0x800) * 32, dst = 0x00380000 + r.u32n(0x800) * 32;
	for (u8& x : b)
		x = (u8)r.next();
	put(r, src, b, 0x200);
	mail_to(2u << 16 | f), mail_to(a), mail_to(src);
	if (r.pct(30))
		run(r.u32n(20000));
	mail_to(dst);
	mail_from();
	see(r, dst, 0x200);
}

static void guest(u32 seed, u32 iters)
{
	tb_rng r(seed);
	lg.clear();
	std::vector<u16> w = as(ucode);
	if (w.empty())
		return;
	if (w.size() > 512)
		FAIL("the ucode is %u words , the init code's 512 at most", (u32)w.size());
	std::vector<u8> b(0x10000);
	for (u8& x : b)
		x = (u8)r.next();
	put(r, 0x00200000, b.data(), 0x10000);
	ar_dma(0x00200000, 0, 0x10000, false);
	bool rom = true;
	for (u32 i = 0; i < iters && !fails; i++)
	{
		if (!i || r.pct(3))
		{
			//one at work , sometimes
			if (i && r.pct(50))
				WriteMem32(DSPR(DSP_CMB_HI), 0x00020000 | 0x0A);
			rom = i ? r.pct(60) : true;
			boot(r, w, rom, !rom && r.pct(50) ? 0x00010000 | r.u32n(0x10000) : 0);
		}
		u16 csr = rom ? DSP_CSR_BOOTROM : 0;
		u32 k = r.u32n(100), x = r.u32n(0x10000);
		if (k < 20)
		{
			u64 g = sched_now(), t = paced ? ff_io()->ns() : 0;
			if (paced && pace.pct(50))
			{
				//the mail w/o a look at the mailbox , the interrupt only
				WriteMem32(DSPR(DSP_CMB_HI), 1u << 16 | x);
				int_wait(csr);
				s64 l = (s64)((sched_now() - g) * 1000 / 486) - (s64)(ff_io()->ns() - t);
				late_max = l > late_max ? l : late_max;
				if (mail_from() != (0x80010000 | x))
					FAIL("echo by interrupt");
				continue;
			}
			mail_to(1u << 16 | x);
			if (mail_from() != (0x80010000 | x))
				FAIL("echo");
		}
		else if (k < 60)
		{
			//0 adpcm , 5 pcm16 , 0x19 pcm8 , as the dsp's format register has them
			static const u8 fm[] = { 0x00, 0x0A, 0x19 };
			u32 f = fm[r.u32n(3)], a = f == 0x0A ? r.u32n(0x7E00) : f ? r.u32n(0xFE00)
			                                                          : r.u32n(0x1C00) * 16 + 2;
			job(r, f, a);
		}
		else if (k < 70)
		{
			u32 a = r.u32n(0x7F00);
			mail_to(3u << 16 | x), mail_to(a);
			mail_from();
			run(2000);
			ar_dma(0x00280000, a * 2 & ~31u, 0x100, true);
			see(r, 0x00280000, 0x100);
		}
		else if (k < 80)
		{
			//aram written under the dsp's cache
			//(what it read right before , again after)
			u32 a = r.u32n(0x7E0) * 32, n = (1 + r.u32n(16)) * 32;
			job(r, 0x0A, a / 2);
			int_wait(csr);
			for (u32 j = 0; j < n; j++)
				b[j] = (u8)r.next();
			put(r, 0x00200000, b.data(), n);
			ar_dma(0x00200000, a, n, false);
			job(r, 0x0A, a / 2);
		}
		else if (k < 90)
		{
			//an interrupt to it , how many so far
			WriteMem16(DSPR(DSP_CSR), csr | DSP_CSR_PIINT);
			run(2000);
			mail_to(5u << 16);
			mail_from();
		}
		else
		{
			mail_to(4u << 16 | x);
			u32 n = 0;
			for (; !(ReadMem16(DSPR(DSP_CSR)) & DSP_CSR_HALT) && n < 10000; n++)
				run(300);
			lg.push_back(n < 10000);
			//its interrupt right before the halt : it stays halted
			int_wait(csr | DSP_CSR_HALT);
			run(20000);
			lg.push_back(ReadMem16(DSPR(DSP_CSR)) & DSP_CSR_HALT);
			lg.push_back(ReadMem16(DSPR(DSP_DMB_HI)) >> 15);
			WriteMem16(DSPR(DSP_CSR), csr);
			mail_from();
		}
		int_wait(csr);
	}
}

//the emulator ends w/ the dsp at work , its interrupt comes when nobody looks : the next run's guest doesn't see it (our boot
//loader raises none)
static void again(u32 seed)
{
	tb_rng r(seed);
	std::vector<u16> w = as(ucode);
	boot(r, w, false);
	WriteMem32(DSPR(DSP_CMB_HI), 0x00010077);
	ff_io()->wait(5000);
	dsp_term();
	dsp_init();
	gc_reset(0x80003100);
	WriteMem16(DSPR(DSP_CSR), DSP_CSR_BOOTROM | DSP_CSR_HALT | DSP_CSR_RES);
	run(DSP_RES_CYC);
	WriteMem16(DSPR(DSP_CSR), DSP_CSR_BOOTROM);
	mail_from();
	run(100000);
	if (ReadMem16(DSPR(DSP_CSR)) & DSP_CSR_DSPINT)
		FAIL("an interrupt of the run before");
}

static ff_cfg cfg;
static void* open_sim()
{
	static char a0[] = "ff_emu_sim";
	static char* av[] = { a0, 0 };
	cfg.video = false;
	if (!ff_d)
		ff_init(1, av, cfg);
	return ff_io();
}

int main(int argc, char** argv)
{
	u32 iters = 300, seed = 1;
	dsp_isa_init();
	if (argc == 4 && !strcmp(argv[1], "--roms"))
		return !roms(argv[2], argv[3]);
	const char* src = 0;
	for (int i = 1; i < argc; i++)
	{
		if (i + 1 < argc && !strcmp(argv[i], "--iters"))
			iters = (u32)atoi(argv[++i]);
		else if (i + 1 < argc && !strcmp(argv[i], "--seed"))
			seed = (u32)atoi(argv[++i]);
		else if (i + 1 < argc && !strcmp(argv[i], "--dsp-lat") && sscanf(argv[i + 1], "%u:%u", &cfg.d_min, &cfg.d_max) == 2)
			i++;
		else if (!strcmp(argv[i], "--pace"))
			pace_opt = true;
		else if (!strcmp(argv[i], "--irq"))
			pace_opt = irq_opt = true;
		else if (!strcmp(argv[i], "--irq-lost"))
			pace_opt = irq_opt = lost = true;
		else if (!strcmp(argv[i], "--loose"))
			loose = true;
		else if (!strcmp(argv[i], "--sig"))
			cfg.sig = true;
		else
			src = argv[i];
	}
	char pre[] = "ff_emu.XXXXXX";
	int fd = mkstemp(pre);
	if (!src || fd < 0 || !roms(src, pre))
	{
		printf("ff_emu_sim boot.s [--iters n] [--seed s] [--dsp-lat a:b] | --roms boot.s prefix\n");
		return 2;
	}
	close(fd);
	std::string rn = std::string(pre) + ".rom", cn = std::string(pre) + ".coef";
	gc_config_init(&gc_cfg);
	gc_cfg.dsp_rom = rn.c_str();
	gc_cfg.dsp_coef = cn.c_str();
	gc_set_cpu_core(GC_CPU_INTERPRETER);
	if (!gc_init())
		return 1;
	std::vector<u32> ref;
	for (u32 k = 0; k < 2; k++)
	{
		dsp_term();
		gc_cfg.dsp_lle = !k;
		gc_cfg.dsp_fpga = k;
		irq = irq_opt && k;
		paced = pace_opt && k;
		gc_cfg.fpga_irq = irq;
		gc_cfg.dsp_loose = loose;
		dsp_fpga_sim_open = open_sim;
		dsp_init();
		if (k && !gmem_two_views())
			FAIL("the fpga core isn't on");
		if (fpga_irq_on(FPGA_IRQ_DSP) != irq)
			FAIL("its interrupt isn't as asked");
		if (irq && lost)
			ff_io()->irq_off(CLIPPER_IRQ_DSP);
		gc_reset(0x80003100);
		guest(seed, iters);
		if (fpga_irq_on(FPGA_IRQ_DSP) != (irq && !lost))
			FAIL("%s", lost ? "no signal comes and it isn't polled" : "its interrupts went off");
		fpga_irq_stat st;
		fpga_irq_get(FPGA_IRQ_DSP, &st);
		if (irq && !lost != (st.n != 0))
			FAIL("%u signals", st.n);
		if (!k)
			ref = lg;
		else
		{
			std::vector<u32> l = lg;
			again(seed);
			lg = l;
		}
	}
	size_t i = 0;
	while (i < ref.size() && i < lg.size() && ref[i] == lg[i])
		i++;
	if (i < ref.size() || i < lg.size())
		FAIL("what the guest sees differs at %zu of %zu : %08X w/ lle , %08X w/ fpga", i, ref.size(), i < ref.size() ? ref[i] : 0,
		     i < lg.size() ? lg[i] : 0);
	gc_term();
	//50 us and what an idle dsp is found late by . polled , what it had more than the guest goes on into the next work : no limit
	//here
	if (pace_opt)
	{
		printf("ff_emu_sim: %u interrupts waited for w/o a look , the guest %.1f us ahead of the dsp at most\n", n_skip, late_max / 1000.0);
		if (!n_skip || (irq_opt && !lost && late_max > 110000 + loose * 2500000))
			FAIL("the guest got ahead");
	}
	if (ff_d->errs)
		FAIL("%llu errors on the ports", (unsigned long long)ff_d->errs);
	unlink(pre), unlink(rn.c_str()), unlink(cn.c_str());
	printf("ff_emu_sim: %zu answers the same w/ lle and fpga , %llu clocks , %u failures\n", ref.size(), (unsigned long long)ff_dclk, fails);
	return fails != 0;
}
