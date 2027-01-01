//clipper-dumpload : golden vectors (GOLDEN.md) on the board , the run core_sim makes (clipper.cpp) over /dev/mem (or ,
//through core_sim --dumpload , over the verilated core) ; and --selftest , the bring-up checks w/o a vector . after
//polly2-rtl driver/polly2_dumpload.c
//  clipper-dumpload [options] file.ngv | --selftest
#include "clipper.h"
#include <signal.h>
#include <stdarg.h>
#include <string.h>
#include <unistd.h>

static clipper_io* sig_io;
static void on_int(int)
{
	//the core left reset , not half way through a vector
	if (sig_io)
		sig_io->wr(CLIPPER_CTRL, CLIPPER_CTRL_SOFT_RESET);
	_exit(130);
}

static void chk(clipper_run* r, bool ok, const char* f, ...) __attribute__((format(printf, 3, 4)));
static void chk(clipper_run* r, bool ok, const char* f, ...)
{
	r->nchk++;
	if (ok)
		return;
	char b[256];
	va_list a;
	va_start(a, f);
	vsnprintf(b, sizeof(b), f, a);
	va_end(a);
	clipper_mis(r, "%s", b);
}

//the bring-up checks : the bitstream's ID , the registers , the ddr3 window from the ARM , a FENCE (the core's reads of
//the ring and its write of the fence word) , the irq on an IRQ FENCE and on an error , SOFT_RESET , the EFB aperture ,
//colour bars on the VI
static const u32 ST_SCRATCH = 0x33000000;//COMMANDS.md 3.2's free 20 MB , past the efb
static int selftest(clipper_run* r)
{
	clipper_io* io = r->io;
	u32 id = io->rd(CLIPPER_ID);
	printf("%s: ID %08X , VERSION %08X", r->who, id, io->rd(CLIPPER_VERSION));
	if (io->board)
		printf(" , BOARD_REV %u", io->rd(CLIPPER_BOARD_REV));
	printf("\n");
	chk(r, id == CLIPPER_ID_VAL, "ID %08X , not %08X (bitstream loaded? the bridge out of reset?)", id, CLIPPER_ID_VAL);
	if (r->nmis)
		return 1;
	chk(r, clipper_soft_reset(r), "SOFT_RESET never finished (STATUS %08X)", io->rd(CLIPPER_STATUS));
	//the registers
	static const u32 rg[][2] = { { CLIPPER_RING_BASE, CLIPPER_RING }, { CLIPPER_RING_SIZE, CLIPPER_RING_SZ }, { CLIPPER_FENCE_ADDR, CLIPPER_FENCE }, { CLIPPER_GUEST_TOP, CLIPPER_GTOP }, { CLIPPER_GUEST_SIZE, CLIPPER_GSIZE }, { CLIPPER_TMEM_BASE, CLIPPER_TMEM }, { CLIPPER_EFB_BASE, CLIPPER_EFB } };
	io->wr(CLIPPER_CTRL, CLIPPER_CTRL_IRQ_EN);
	for (auto& x : rg)
		io->wr(x[0], x[1]);
	for (auto& x : rg)
	{
		u32 v = io->rd(x[0]);
		chk(r, v == x[1], "register 0x%03X : %08X , wrote %08X", x[0], v, x[1]);
	}
	//the ddr3 window , the ARM alone
	static u32 pw[16384], pr[16384];
	for (u32 i = 0; i < 16384; i++)
		pw[i] = i * 0x9E3779B9u ^ (u32)clipper_ns();
	io->mwr(ST_SCRATCH, pw, sizeof(pw));
	io->mrd(ST_SCRATCH, pr, sizeof(pr));
	u32 nb = 0;
	for (u32 i = 0; i < 16384; i++)
		nb += pw[i] != pr[i];
	chk(r, !nb, "ddr3 0x%08X : %u of 16384 words read back wrong", ST_SCRATCH, nb);
	//a FENCE after a NOP : the core reads the ring , writes the fence word
	u32 z = 0;
	io->mwr(CLIPPER_FENCE, &z, 4);
	io->wr(CLIPPER_IRQ_STATUS, 3);
	io->wr(CLIPPER_IRQ_MASK, 3);
	io->wr(CLIPPER_CTRL, CLIPPER_CTRL_RUN | CLIPPER_CTRL_IRQ_EN);
	u32 c0[] = { GV_CMD_HDR(GV_OP_NOP, 0, 2), 0xDEADBEEF, 0xDEADBEEF, GV_CMD_HDR(GV_OP_FENCE, 0, 1), 0x12345678 };
	io->mwr(CLIPPER_RING, c0, sizeof(c0));
	io->wr(CLIPPER_RING_WPTR, sizeof(c0));
	u32 s = clipper_wait_idle(r), fw;
	io->mrd(CLIPPER_FENCE, &fw, 4);
	chk(r, (s & (CLIPPER_ST_IDLE | CLIPPER_ST_ERROR)) == CLIPPER_ST_IDLE, "FENCE : STATUS %08X", s);
	chk(r, io->rd(CLIPPER_FENCE_DONE) == 0x12345678 && fw == 0x12345678, "FENCE : FENCE_DONE %08X , the fence word %08X",
	    io->rd(CLIPPER_FENCE_DONE), fw);
	chk(r, io->rd(CLIPPER_RING_RPTR) == sizeof(c0), "FENCE : RPTR %X", io->rd(CLIPPER_RING_RPTR));
	chk(r, !io->rd(CLIPPER_IRQ_STATUS), "a FENCE w/o IRQ : IRQ_STATUS %X", io->rd(CLIPPER_IRQ_STATUS));
	//an IRQ FENCE : the line , IRQ_STATUS bit 0 , cleared ; stale interrupts drained first (a line stuck up : 64 , then on)
	u32 nd = 0;
	while (nd < 64 && io->irq_wait(0))
		nd++;
	chk(r, nd < 64, "the interrupt line stuck up (IRQ_STATUS %X , IRQ_MASK %X)", io->rd(CLIPPER_IRQ_STATUS),
	    io->rd(CLIPPER_IRQ_MASK));
	u32 n0 = io->n_irq;
	u32 c1[] = { GV_CMD_HDR(GV_OP_FENCE, 1, 1), 0x9ABCDEF0 };
	io->mwr(CLIPPER_RING + sizeof(c0), c1, sizeof(c1));
	io->wr(CLIPPER_RING_WPTR, sizeof(c0) + sizeof(c1));
	bool got = io->irq_wait(10000000);
	chk(r, got, "an IRQ FENCE : no interrupt in 10 M clocks (IRQ_STATUS %X , STATUS %08X)", io->rd(CLIPPER_IRQ_STATUS),
	    io->rd(CLIPPER_STATUS));
	chk(r, io->rd(CLIPPER_IRQ_STATUS) == 1 && io->rd(CLIPPER_FENCE_DONE) == 0x9ABCDEF0,
	    "an IRQ FENCE : IRQ_STATUS %X , FENCE_DONE %08X", io->rd(CLIPPER_IRQ_STATUS), io->rd(CLIPPER_FENCE_DONE));
	io->wr(CLIPPER_IRQ_STATUS, 1);
	chk(r, !io->rd(CLIPPER_IRQ_STATUS) && !io->irq_wait(1000), "IRQ_STATUS %X after its clear , the line %s",
	    io->rd(CLIPPER_IRQ_STATUS), io->irq_wait(0) ? "up" : "down");
	//the EFB aperture : after SOFT_RESET every tile is a pending clear to 0 ; a poke stores the tile w/ it applied
	io->wr(CLIPPER_APER_ADDR, 5 | 7 << 10);
	io->wr(CLIPPER_APER_DATA, 0xABCDEF);
	io->wr(CLIPPER_APER_ADDR, 5 | 7 << 10);
	u32 a = io->rd(CLIPPER_APER_DATA);
	io->wr(CLIPPER_APER_ADDR, 6 | 7 << 10);
	u32 b = io->rd(CLIPPER_APER_DATA), t[2];
	io->mrd(CLIPPER_EFB + 7 * 128 + 5 * 4, t, 8);
	chk(r, a == 0xABCDEF && !b && (t[0] & 0xFFFFFF) == 0xABCDEF && !(t[1] & 0xFFFFFF),
	    "aperture : poke (5 , 7) 0xABCDEF , peek %06X , (6 , 7) %06X ; the tile in ddr3 %06X %06X", a, b, t[0], t[1]);
	//an error : unknown OP 0x01 at the ring offset , IRQ_STATUS bit 1 , the line ; SOFT_RESET clears it all
	bool er = r->err_reset;
	r->err_reset = false;
	u32 wo = sizeof(c0) + sizeof(c1), c2 = 0xFF000000;
	io->mwr(CLIPPER_RING + wo, &c2, 4);
	io->wr(CLIPPER_RING_WPTR, wo + 4);
	got = io->irq_wait(10000000);
	s = clipper_wait_idle(r);
	r->err_reset = er;
	chk(r, got && (s & CLIPPER_ST_ERROR) && (s >> 8 & 0xFF) == 1 && io->rd(CLIPPER_ERR_INFO) == wo && (io->rd(CLIPPER_IRQ_STATUS) & 2),
	    "unknown OP : interrupt %u , STATUS %08X , ERR_INFO %X , IRQ_STATUS %X", got, s, io->rd(CLIPPER_ERR_INFO),
	    io->rd(CLIPPER_IRQ_STATUS));
	chk(r, io->rd(CLIPPER_PERF(0)) != 0, "PERF 0 still 0 after three commands");
	chk(r, clipper_soft_reset(r), "SOFT_RESET after an error never finished");
	s = io->rd(CLIPPER_STATUS);
	chk(r, !(s & CLIPPER_ST_ERROR) && !io->rd(CLIPPER_RING_RPTR) && !io->rd(CLIPPER_RING_WPTR) && !io->rd(CLIPPER_IRQ_STATUS),
	    "after SOFT_RESET : STATUS %08X , RPTR %X , WPTR %X , IRQ_STATUS %X", s, io->rd(CLIPPER_RING_RPTR),
	    io->rd(CLIPPER_RING_WPTR), io->rd(CLIPPER_IRQ_STATUS));
	//PERF 0 counts the reset's tile state pass too : cleared by PERF_CTRL , idle it stays 0
	io->wr(CLIPPER_PERF_CTRL, 0x0BAD0000);
	io->wait(1000);
	chk(r, !io->rd(CLIPPER_PERF(0)), "PERF 0 %u after PERF_CTRL's clear , idle", io->rd(CLIPPER_PERF(0)));
	//colour bars (75 % , bt.601) , a 640 x 480 xfb at guest 0x100000 , on the VI
	static const u8 bars[8][3] = { { 180, 128, 128 }, { 162, 44, 142 }, { 131, 156, 44 }, { 112, 72, 58 }, { 84, 184, 198 }, { 65, 100, 212 }, { 35, 212, 114 }, { 16, 128, 128 } };
	static u8 line[1280];
	for (u32 x = 0; x < 640; x += 2)
	{
		const u8* c = bars[x / 80];
		u8 q[4] = { c[0], c[1], c[0], c[2] };
		memcpy(line + x * 2, q, 4);
	}
	for (u32 y = 0; y < 480; y++)
	{
		u32 pa = 0x100000 + y * 1280;
		if (r->fwd)
			io->mwr(r->gtop + pa, line, 1280);
		else
		{
			static u8 rv[1280];
			for (u32 i = 0; i < 1280; i++)
				rv[1279 - i] = line[i];
			io->mwr(r->gtop - pa - 1280, rv, 1280);
		}
	}
	io->wr(CLIPPER_CTRL, r->fwd ? CLIPPER_CTRL_FWD : 0);
	io->wr(CLIPPER_GUEST_TOP, r->gtop);
	if (io->board)
	{
		if (clipper_hdmi_15k(r->hdmi))
			clipper_vi_15k(io, r->hdmi, 0x100000, 640, 480, 1280);
		else
		{
			io->wr(CLIPPER_VI_XFB, 0x100000);
			io->wr(CLIPPER_VI_SIZE, 640 | 480 << 16);
			io->wr(CLIPPER_VI_STRIDE, 1280);
			io->wr(CLIPPER_VI_CTRL, 1);
		}
		io->rd(CLIPPER_VI_STATUS);
		u32 l0 = io->rd(CLIPPER_VI_STATUS) & 0x7FF;
		io->wait(2000000);
		u32 vs = io->rd(CLIPPER_VI_STATUS);
		chk(r, (vs & 0x7FF) != l0 && !(vs >> 16 & 1), "VI : the raster's line %u then %u , underrun %u", l0, vs & 0x7FF,
		    vs >> 16 & 1);
		printf("%s: colour bars on HDMI (640 x 480 at guest 0x100000)\n", r->who);
	}
	printf("%s: selftest : %u checks , %u mismatches , %llu interrupts\n", r->who, r->nchk, r->nmis,
	       (unsigned long long)(io->n_irq - n0));
	return r->nmis ? 1 : 0;
}

static int usage()
{
	fprintf(stderr, "usage: clipper-dumpload [options] file.ngv | --selftest\n"
	                "  -q , -v            the summary and counts only , tile maps at a mismatch\n"
	                "  --dump dir         each xfb copy as dir/xfb_<n>.ppm\n"
	                "  --frames n         stop after n frames\n"
	                "  --fwd 0|1          guest ram byte order (GUEST_FWD , default 0)\n"
	                "  --loop n           the vector n times (a SOFT_RESET before each)\n"
	                "  --mhz f            the core's clock (clocks from the wall clock , timeouts ; default : CLK_KHZ\n"
	                "                     of the clock running , else 75 : build.sh)\n"
	                "  --clock base|oc    switch the core clock first (CLK : the overclock isn't timing closed)\n"
	                "  --hdmi-mode m      1080p , 480p or 576p , 480i or 576i (15 kHz) (HDMI_MODE , a bitstream that has it ; default : as it is ,\n"
	                "                     a board nothing has set yet : 1080p)\n"
	                "  --hdmi-csync       480i , 576i : composite sync on hsync's pin\n"
	                "  --clipper-strips m auto (default) : the prims the core takes are by its VERSION , one that says 2 is asked ;\n"
	                "                     on : only a core that takes strip and list records (vectors of --gx-prims strips)\n"
	                "  --max-clk n        stop after n clocks\n"
	                "  --irq dev          /dev/uioN , /dev/mem_wc or /dev/polly2 : the core's interrupt (default : IRQ_STATUS polled)\n"
	                "  --no-vi            leave the VI alone (default : each xfb copy scanned out)\n"
	                "  --no-frame-wait    no idle wait at a frame's end (no frame times)\n");
	return 2;
}

int dumpload_main(int argc, char** argv, clipper_io* io)
{
	const char *path = 0, *irq = 0, *dump = 0;
	bool quiet = false, verbose = false, fwd = false, st = false, vi = true, fw = true, csync = false, strips = false;
	u32 frames = ~0u, loops = 1;
	u64 max_clk = ~0ull;
	double mhz = 0;
	int clk = -1, hdmi = -1;
	for (int i = 1; i < argc; i++)
	{
		if (!strcmp(argv[i], "-q"))
			quiet = true;
		else if (!strcmp(argv[i], "-v"))
			verbose = true;
		else if (!strcmp(argv[i], "--selftest"))
			st = true;
		else if (!strcmp(argv[i], "--no-vi"))
			vi = false;
		else if (!strcmp(argv[i], "--no-frame-wait"))
			fw = false;
		else if (i + 1 < argc && !strcmp(argv[i], "--dump"))
			dump = argv[++i];
		else if (i + 1 < argc && !strcmp(argv[i], "--frames"))
			frames = (u32)strtoul(argv[++i], 0, 0);
		else if (i + 1 < argc && !strcmp(argv[i], "--fwd"))
			fwd = atoi(argv[++i]) != 0;
		else if (i + 1 < argc && !strcmp(argv[i], "--loop"))
			loops = (u32)strtoul(argv[++i], 0, 0);
		else if (i + 1 < argc && !strcmp(argv[i], "--mhz"))
		{
			mhz = atof(argv[++i]);
			if (mhz <= 0)
				return usage();
		}
		else if (i + 1 < argc && !strcmp(argv[i], "--clock") && (!strcmp(argv[i + 1], "base") || !strcmp(argv[i + 1], "oc")))
			clk = !strcmp(argv[++i], "oc");
		else if (i + 1 < argc && !strcmp(argv[i], "--hdmi-mode"))
		{
			hdmi = CLIPPER_576I;
			for (i++; hdmi >= 0 && strcmp(argv[i], clipper_hdmi_name((u32)hdmi)); hdmi--)
			{
			}
			if (hdmi < 0)
				return usage();
		}
		else if (!strcmp(argv[i], "--hdmi-csync"))
			csync = true;
		else if (i + 1 < argc && !strcmp(argv[i], "--clipper-strips") && (!strcmp(argv[i + 1], "auto") || !strcmp(argv[i + 1], "on")))
			strips = !strcmp(argv[++i], "on");
		else if (i + 1 < argc && !strcmp(argv[i], "--max-clk"))
			max_clk = strtoull(argv[++i], 0, 0);
		else if (i + 1 < argc && !strcmp(argv[i], "--irq"))
			irq = argv[++i];
		else if (argv[i][0] != '-' && !path)
			path = argv[i];
		else
			return usage();
	}
	if (!path && !st)
		return usage();
	if (!io)
	{
		io = clipper_hw_open(irq, mhz > 0 ? mhz : 75);
		if (!io)
			return 3;
		sig_io = io;
		signal(SIGINT, on_int);
		signal(SIGTERM, on_int);
	}
	static clipper_run r;
	clipper_init(&r, io, "clipper-dumpload");
	r.quiet = quiet;
	r.verbose = verbose;
	r.fwd = fwd;
	r.dump = dump;
	r.frames_max = frames;
	r.max_clk = max_clk;
	r.frame_wait = fw;
	r.frame_q = true;
	r.err_reset = true;
	r.vi = vi;
	if (fwd)
		r.gtop = CLIPPER_GBASE;
	//the clock : switched if asked , its MHz from CLK_KHZ unless --mhz
	if (clk >= 0 && !clipper_set_clock(&r, (u32)clk))
	{
		printf("clipper-dumpload: --clock : %s\n", clipper_get_clock(&r) < 0 ? "no clock switch in this bitstream (BOARD_REV < 2)"
		                                                                     : "the switch never finished");
		return 3;
	}
	int cur = clipper_get_clock(&r);
	if (cur >= 0)
	{
		u32 k = clipper_clock_khz(&r, (u32)cur);
		printf("clipper-dumpload: core clock %s , %.3f MHz%s\n", cur ? "overclock" : "base", k / 1000.0,
		       mhz > 0 ? " (--mhz given : timeouts at it)" : "");
		if (mhz <= 0 && k)
			io->set_mhz(k / 1000.0);
	}
	if (mhz > 0)
		io->set_mhz(mhz);
	//the output , before the first picture
	r.csync = csync;
	if (hdmi > 0 && clipper_get_hdmi(&r) >= 0 && !clipper_hdmi_can(&r, (u32)hdmi))
	{
		printf("clipper-dumpload: --hdmi-mode %s : this bitstream has no 15 kHz modes (CAPS bit 5)\n", clipper_hdmi_name((u32)hdmi));
		return 3;
	}
	if (hdmi >= 0 && !clipper_set_hdmi(&r, (u32)hdmi) && (hdmi || clipper_get_hdmi(&r) >= 0))
	{
		printf("clipper-dumpload: --hdmi-mode : %s\n", clipper_get_hdmi(&r) < 0 ? "1080p only in this bitstream (CAPS bits 2 , 3)"
		                                                                        : "the switch never finished");
		return 3;
	}
	int hc = clipper_get_hdmi(&r);
	r.hdmi = hc > 0 ? (u32)hc : CLIPPER_1080P;
	if (r.hdmi)
		printf("clipper-dumpload: HDMI out %s\n", clipper_hdmi_name(r.hdmi));
	if (st)
		return selftest(&r);
	char why[256];
	r.kind = clipper_kind(&r, strips, why, sizeof(why));
	if (!r.kind)
	{
		printf("clipper-dumpload: %s\n", why);
		return 3;
	}
	printf("clipper-dumpload: VERSION %u , --gx-prims %s%s\n", io->rd(CLIPPER_VERSION), clipper_kind_name(r.kind),
	       strips ? " (--clipper-strips on)" : "");
	int rc = 0;
	u64 t0 = clipper_ns();
	for (u32 l = 0; l < loops && !r.stop; l++)
	{
		//from a known state : whatever ran before , a run that stopped half way
		if (!clipper_soft_reset(&r))
		{
			printf("clipper-dumpload: SOFT_RESET never finished (STATUS %08X) : no clipper core?\n", io->rd(CLIPPER_STATUS));
			return 3;
		}
		r.wp = r.rp = 0;
		r.frames = r.n_fr = r.n_xfb = 0;
		rc = clipper_pass(&r, path);
		if (rc == 2)
			return 2;
		if (!r.stop)
			clipper_perf(&r);
		clipper_frames(&r);
	}
	double s = (clipper_ns() - t0) * 1e-9;
	printf("clipper-dumpload: %.2f s , %u xfb copies , %llu interrupts\n", s, r.n_xfb, (unsigned long long)io->n_irq);
	return r.nmis ? 1 : rc;
}
