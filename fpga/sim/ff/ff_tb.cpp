//ff_sim : the renderer and the audio dsp at once (crl_ff : crl_board , crl_core , crl_de10_dsp , both terminators) on one ddr3 :
//a golden vector as clipper-dumpload runs it , every check bit for bit , and between its register accesses jobs for the dsp (a
//program of our own in its rom) : a dma in from guest ram , samples out of aram meanwhile , their sums out by dma , mails and the
//interrupt ; every sum checked . --resets n : first n passes cut by a reset at a random moment (all of the board , or the core's
//only , the dsp works on) , a pass after them whole . then the latency counters against the bench's port
//  ff_sim [file.ngv] [--jobs n] [--resets n] [--seed s] [--ddr-lat a:b] [--ddr-wait pct] [--ddr-bw f] [--dsp-lat a:b] [--irq] [-q]
//w/o a file (or built w/ the stub) : the jobs alone
#include "ff_io.h"
#include "gc/gc_config.h"
#include "gc/host/fpga_irq.h"
#include "clipper.h"
#include "gc/dsp/dsp_isa.h"

static const char* const prog =
".org 0x8000\n\tset16\n\tlri $cr, #0xFF\n\tsi @0xFFD1, #0x0A\n\tsi @0xFFD6, #0x7F\n\tsi @0xFFD7, #0xFFFF\n\tlri $ar2, #0xFFD3\n\tjmp l\n"
"g:\tlr $ac0.m, @0xFFFE\n\tandcf $ac0.m, #0x8000\n\tjlnz g\n\tlr $ac0.l, @0xFFFF\n\tandi $ac0.m, #0x7FFF\n\tret\n"
//main memory -> 0x200 , 1 K ; while it goes 512 samples of aram -> 0x600
"l:\tcall g\n\tsr @0xFFCE, $ac0.m\n\tsr @0xFFCF, $ac0.l\n\tsi @0xFFCD, #0x200\n\tsi @0xFFC9, #0\n"
"\tcall g\n\tsr @0xFFD8, $ac0.m\n\tsr @0xFFD9, $ac0.l\n\tsi @0xFFCB, #0x400\n"
"\tlri $ar3, #0x600\n\tlri $ax0.l, #0x200\n\tbloop $ax0.l, b\n\tlrr $ix3, @$ar2\nb:\tsrri @$ar3, $ix3\n"
"w:\tlr $ac0.m, @0xFFC9\n\tandf $ac0.m, #4\n\tjlnz w\n"
"\tlri $ar0, #0x200\n\tlri $ar1, #0x600\n\tlri $ar3, #0xA00\n\tbloop $ax0.l, s\n\tlrri $ac0.m, @$ar0\n\tlrri $ac1.m, @$ar1\n\tadd $ac0, $ac1\ns:\tsrri @$ar3, $ac0.m\n"
//out , the answer
"\tcall g\n\tsr @0xFFCE, $ac0.m\n\tsr @0xFFCF, $ac0.l\n\tsi @0xFFCD, #0xA00\n\tsi @0xFFC9, #1\n\tsi @0xFFCB, #0x400\n"
"v:\tlr $ac0.m, @0xFFC9\n\tandf $ac0.m, #4\n\tjlnz v\n"
"\tsi @0xFFFC, #0x8001\n\tsi @0xFFFD, #0x5678\n\tsi @0xFFFB, #1\n\tjmp l\n";

#define GTOP 0x35800000u
#define ARAM 0x33000000u
//guest ram the vectors don't use (checked)
#define G0 0x01700000u
#define G1 0x01740000u
#define D_REG(k) (0x140 + 4 * (k))
#define D_CNT(k) (0x180 + 4 * (k))

static u32 fails;
#define FAIL(...) do { if (fails++ < 20) { printf("ff_sim: FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

static clipper_io* io;
static tb_rng R(1);

//the jobs : a step is one register access , nothing waits
static struct
{
	u32 st, n, max, sent;
	std::vector<u16> rom;
	u32 rom_i;
	u32 src, dst, ar;
	u16 in[512], add[512];
	u64 t0;
} J;

static u16 g16(u32 pa)
{
	u8 b[2];
	ff_d->rd(GTOP - 2 - pa, b, 2);
	return (u16)(b[1] << 8 | b[0]);
}

static void job_new()
{
	J.src = G0 + R.u32n(0x4000) * 4, J.dst = G1 + R.u32n(0x4000) * 4, J.ar = R.u32n(0x7FFC00);
	for (u32 i = 0; i < 512; i++)
	{
		J.in[i] = (u16)R.next(), J.add[i] = (u16)R.next();
		u8 b[2] = { (u8)J.in[i], (u8)(J.in[i] >> 8) }, a[2] = { (u8)(J.add[i] >> 8), (u8)J.add[i] };
		ff_d->wr(GTOP - 2 - (J.src + i * 2), b, 2);
		ff_d->wr(ARAM + (J.ar + i) * 2, a, 2);
	}
	J.sent = 0;
	J.t0 = ff_dclk;
}

enum
{
	J_ROM,
	J_RES,
	J_RESW,
	J_GO,
	J_INVAL,
	J_CMB,
	J_HI,
	J_LO,
	J_WAIT,
	J_TAKE,
	J_INT,
	J_INT2,
	J_DONE
};

static bool irq;//--irq : the end of a job by its interrupt (gc/host/fpga_irq.h) , taken back by the io

static void job_step()
{
	u32 m[3] = { J.src, J.ar, J.dst }, v;
	switch (J.st)
	{
	case J_ROM:
		io->wr(D_REG(8), J.rom_i << 16 | J.rom[J.rom_i]);
		if (++J.rom_i == J.rom.size())
			J.st = J_RES;
		return;
	case J_RES:
		io->wr(D_REG(5), 0x0905);
		J.st = J_RESW;
		return;
	case J_RESW:
		if (!(io->rd(D_REG(4)) & 0x10))
			J.st = J_GO;
		return;
	case J_GO:
		io->wr(D_REG(5), 0x0900);
		job_new();
		J.st = J_INVAL;
		return;
	case J_INVAL:
		io->wr(D_REG(9), R.pct(30) ? 0 : 17u << 24 | J.ar >> 5);
		J.st = J_CMB;
		return;
	case J_CMB:
		if (J.sent == 3)
			J.st = J_WAIT;
		else if (!(io->rd(D_REG(0)) & 0x8000))
			J.st = J_HI;
		return;
	case J_HI:
		io->wr(D_REG(0), m[J.sent] >> 16);
		J.st = J_LO;
		return;
	case J_LO:
		io->wr(D_REG(1), m[J.sent++] & 0xFFFF);
		J.st = J_CMB;
		return;
	case J_WAIT:
		if (irq && fpga_irq_wait(1u << FPGA_IRQ_DSP, 100000) && fpga_irq_take(FPGA_IRQ_DSP))
		{
			v = io->rd(D_REG(4));
			if ((v & 0xA) != 2)
				FAIL("job %u : DSP_STAT %02X after its interrupt", J.n, v);
			J.st = J_TAKE;
			return;
		}
		v = io->rd(D_REG(4));
		if (!irq && (v & 0xA) == 0xA)
			J.st = J_TAKE;
		else if (ff_dclk - J.t0 > 2000000)
		{
			FAIL("job %u : no answer (DSP_STAT %02X)", J.n, v);
			J.st = J_DONE;
		}
		return;
	case J_TAKE:
		v = io->rd(D_REG(10)) << 16 | io->rd(D_REG(3));
		if (v != 0x80015678)
			FAIL("job %u : mail %08X", J.n, v);
		for (u32 i = 0; i < 512; i++)
			if (g16(J.dst + i * 2) != (u16)(J.in[i] + J.add[i]))
			{
				FAIL("job %u : word %u is %04X , not %04X", J.n, i, g16(J.dst + i * 2), (u16)(J.in[i] + J.add[i]));
				break;
			}
		J.st = J_INT;
		return;
	case J_INT:
		if (!irq)
			io->wr(D_REG(5), 0x0980);
		J.st = J_INT2;
		return;
	case J_INT2:
		if (io->rd(D_REG(4)) & 0xA)
			FAIL("job %u : the interrupt or the mail stays", J.n);
		J.n++;
		if (J.n >= J.max)
			J.st = J_DONE;
		else
		{
			job_new();
			J.st = J_INVAL;
		}
		return;
	}
}

//the renderer's accesses , a job's step after each
struct mix_io : clipper_io
{
	u32 rd(u32 r) override
	{
		u32 v = io->rd(r);
		job_step();
		return v;
	}
	void wr(u32 r, u32 v) override
	{
		io->wr(r, v);
		job_step();
	}
	void mwr(u32 pa, const void* s, u32 n) override
	{
		io->mwr(pa, s, n);
	}
	void mrd(u32 pa, void* d, u32 n) override
	{
		io->mrd(pa, d, n);
	}
	void wait(u32 n) override
	{
		io->wait(n);
		job_step();
	}
	u64 clk() override
	{
		return io->clk();
	}
	bool irq_wait(u32 n) override
	{
		return io->irq_wait(n);
	}
};
static mix_io mio;

struct hooks : clipper_hooks
{
	u64 at = ~0ull;
	bool whole = true, cut = false;
	//the core runs from here on
	void run() override
	{
		if (!whole)
			at = ff_clk + 1000 + R.u32n(900000);
	}
	bool rec() override
	{
		cut = ff_clk >= at;
		return cut;
	}
	void mem(u32 pa, const u8*, u32 n) override
	{
		if (pa < G1 + 0x10400 && pa + n > G0)
			FAIL("the vector writes guest ram at %X , the jobs' place", pa);
	}
};

static void jobs_only()
{
	while (J.st != J_DONE)
		job_step();
}

int main(int argc, char** argv)
{
	const char* path = 0;
	ff_cfg c;
	//the memory has more than one port's peak : at 1 a renderer that streams leaves the dsp's port only the clocks whose edges
	//fall together , one in 10000
	c.ddr.bw = 1.25;
	u32 resets = 0, seed = 1;
	bool quiet = false;
	J.max = 20;
	for (int i = 1; i < argc; i++)
	{
		bool m = i + 1 < argc;
		if (!strcmp(argv[i], "-q"))
			quiet = true;
		else if (!strcmp(argv[i], "--irq"))
			irq = true;
		else if (m && !strcmp(argv[i], "--jobs"))
			J.max = (u32)atoi(argv[++i]);
		else if (m && !strcmp(argv[i], "--resets"))
			resets = (u32)atoi(argv[++i]);
		else if (m && !strcmp(argv[i], "--seed"))
			seed = (u32)atoi(argv[++i]);
		else if (m && !strcmp(argv[i], "--ddr-lat") && sscanf(argv[i + 1], "%u:%u", &c.ddr.lat_min, &c.ddr.lat_max) == 2)
			i++;
		else if (m && !strcmp(argv[i], "--dsp-lat") && sscanf(argv[i + 1], "%u:%u", &c.d_min, &c.d_max) == 2)
			i++;
		else if (m && !strcmp(argv[i], "--ddr-wait"))
			c.d_wait = c.ddr.wait_pct = (u32)atoi(argv[++i]);
		else if (m && !strcmp(argv[i], "--ddr-bw"))
			c.ddr.bw = atof(argv[++i]);
		else if (!strncmp(argv[i], "+verilator+", 11))
			;
		else if (argv[i][0] != '-' && !path)
			path = argv[i];
		else
		{
			fprintf(stderr, "usage: ff_sim [file.ngv] [--jobs n] [--resets n] [--seed s] [--ddr-lat a:b] [--ddr-wait pct] [--ddr-bw f] [--dsp-lat a:b] [--irq] [-q]\n");
			return 2;
		}
	}
	c.ddr.seed = seed;
	R = tb_rng(seed);
	J.rom.resize(0x10000);
	char err[256] = "";
	s32 w = dsp_asm(prog, J.rom.data(), 0x10000, err, sizeof(err));
	if (w < 0)
	{
		printf("ff_sim: %s\n", err);
		return 1;
	}
	J.rom.erase(J.rom.begin(), J.rom.begin() + 0x8000);
	J.rom.resize((u32)w - 0x8000);
	ff_init(argc, argv, c);
	io = ff_io();
	mio.board = true;
	if (!(io->rd(0x12C) & 1) || io->rd(0x130) != 90000 || io->rd(0x11C) != 3)
		FAIL("CAPS %X , DSP_KHZ %u , BOARD_REV %u", io->rd(0x12C), io->rd(0x130), io->rd(0x11C));
	gc_cfg.fpga_irq = irq;
	if (irq && !fpga_irq_open(FPGA_IRQ_DSP, io))
		FAIL("no interrupt");
	static clipper_run run;
	hooks hk;
	u32 chk = 0, all = 0, keep = J.max, ndone = 0;
	u64 span = 0;
	J.max = ~0u;
	for (u32 k = 0; k <= resets; k++)
	{
		bool last = k == resets;
		if (path)
		{
			clipper_init(&run, &mio, "ff_sim");
			run.hk = &hk;
			run.quiet = quiet;
			u64 t = ff_clk;
			hk.at = ~0ull;
			hk.whole = last;
			hk.cut = false;
			int rc = clipper_pass(&run, path);
			//a cut pass has no end record : that one , nothing else
			if (run.nmis != hk.cut || rc == 2)
				FAIL("pass %u : %u mismatches", k, run.nmis);
			if (!last && !hk.cut)
				FAIL("pass %u wasn't cut", k);
			chk += run.nchk;
			span = ff_clk - t;
		}
		else if (!last)
			for (u64 e = ff_clk + 500 + R.u32n(20000); ff_clk < e;)
				job_step();
		if (last)
			break;
		bool a = R.pct(50);
		all += a;
		u32 b0 = J.n;
		ff_reset(a, 1 + R.u32n(60));
		if (a)
		{
			//the rom's and the coefs' RAM stay , nothing else : the rest from its start
			ndone += b0;
			J.n = 0;
			if (J.st != J_ROM)
				J.st = J_RES;
		}
	}
	J.max = J.n + 1 > keep ? J.n + 1 : keep;
	jobs_only();
	//halted and still : the counters against the port's
	io->wr(D_REG(5), 0x0904);
	io->wait(2000);
	if (!resets)
	{
		u64 x[] = { ff_p.reads, ff_p.lat, ff_p.wait, ff_p.beats, ff_p.max };
		static const u8 ix[] = { 0, 1, 2, 3, 8 };
		for (u32 i = 0; i < 5; i++)
			if (io->rd(D_CNT(ix[i])) != (u32)x[i])
				FAIL("counter %u is %u , the port's %llu", ix[i], io->rd(D_CNT(ix[i])), (unsigned long long)x[i]);
	}
	u32 rds = io->rd(D_CNT(0));
	printf("ff_sim: dsp : %u reads , latency %.1f clocks on average , %u at most , %u clocks of waits , busy %u of %u clocks , bins", rds,
	       rds ? (double)io->rd(D_CNT(1)) / rds : 0, io->rd(D_CNT(8)), io->rd(D_CNT(2)), io->rd(D_CNT(4)), io->rd(D_CNT(5)));
	for (u32 i = 16; i < 32; i++)
		printf(" %u", io->rd(D_CNT(i)));
	printf("\n");
	io->wr(D_CNT(0), 0);
	io->wait(200);
	for (u32 i = 0; i < 32; i++)
		if (io->rd(D_CNT(i)))
			FAIL("counter %u isn't 0 after the clear", i);
	if (ff_d->errs)
		FAIL("%llu errors on the ports", (unsigned long long)ff_d->errs);
	printf("ff_sim: %llu clocks (the last pass %llu) , %u checks of the renderer's , %u jobs of the dsp's , %u resets (%u of the whole board) , %u failures\n",
	       (unsigned long long)ff_clk, (unsigned long long)span, chk, ndone + J.n, resets, all, fails);
	ff_term();
	return fails != 0;
}
