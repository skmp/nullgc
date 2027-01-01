//core_sim : crl_core , every r0 unit (docs/fpga/RTL.md 6.16 , 7.5) against the golden vectors (GOLDEN.md) : the ARM's
//side in c (fpga/clipper-dumpload/clipper.cpp , shared w/ clipper-dumpload : registers , the ring , INIT through DBG) ,
//the hps ddr3 in c (tb_ddr3 on av_* , core_io.cpp w/ the register port and the io) , every check bit for bit from ddr3
//and the registers
//  core_sim file.ngv [-q] [-v] [--dump dir] [--frames n] [--ddr-lat a:b] [--ddr-wait pct] [--ddr-bw f] [--fwd 0|1]
//    [--model] [--max-clk n] [--seed n] [--sr n[:k]] [+verilator+...]
//  core_sim [--ddr-lat a:b] [--ddr-wait pct] [--ddr-bw f] [--seed n] --dumpload <clipper-dumpload's args> : clipper-dumpload
//    on the verilated core (its io this bench's , not /dev/mem)
//  --sr n:k : a SOFT_RESET in the run , from clock n at the first clock (between records , 20000 clocks looked at
//  each time) a copy write beat (k 0) , a tex_l1 or copy read (k 1) or anything (k 2) is taken : it must finish
//  (STATUS.IDLE , RPTR = WPTR = 0 , no error) w/ mem idle all through srst ; then the vector again from the start
#include "core_io.h"
#include "mdl.h"
#include "clipper.h"
#include "Vcrl_core___024root.h"
#include <time.h>
#include <deque>
#include <string>
#include <vector>

static Vcrl_core* V;
static Vcrl_core___024root* VR;
static tb<Vcrl_core>* T;
static tb_ddr3* D;
static clipper_run R;
static bool fwd, quiet, verbose;
static u64 sr_at = ~0ull;//--sr
static u32 sr_k;
static bool sr_fired, sr_hit, sr_bad;//fired , the clock's take matched , mem busy under srst

//============================================================ counts
static const char* op_name(u32 op)
{
	switch (op)
	{
	case GV_OP_NOP:
		return "NOP";
	case GV_OP_JUMP:
		return "JUMP";
	case GV_OP_FENCE:
		return "FENCE";
	case GV_OP_MARK:
		return "MARK";
	case GV_OP_SEGMENT:
		return "SEGMENT";
	case GV_OP_PRELOAD:
		return "PRELOAD";
	case GV_OP_TLUT_LOAD:
		return "TLUT_LOAD";
	case GV_OP_TEX_INVAL:
		return "TEX_INVAL";
	case GV_OP_COPY:
		return "COPY";
	case GV_OP_EFB_RESET:
		return "EFB_RESET";
	}
	return "?";
}
static u64 op_clk[256], op_n[256], op_t0[256];
static std::vector<u64> seg_clk, frame_clk;
static std::deque<bool> marks;//the MARKs in the ring , FLAGS bit 0
static u64 frame_t0;
//the streams (crl_core's public wires)
static u64 c_refs, c_eots, c_flush, c_spans, c_quads, c_taps, c_texels, c_fills, c_pequads, c_px;

//the tev's clocks (all of the run's , the copies' and the drains' under "no quad") : a stage issued , held
//by the fog (or a colour register word) , no quad in its FIFO , the head's texels not there , the order (the
//head would end before the quad ahead of it) ; clocks w/ its quad FIFO full . the quads by stages
//and covered pixels , their texel words , the issue clocks they need at least (stages , x 2 w/ LANES 2)
static u64 v_iss, v_hold, v_noq, v_notx, v_ord, v_full, v_n[17][5], v_pl, v_h[2], v_up[6];
static bool in_copy;

static void tev_clock()
{
#define S(x) VR->crl_core__DOT__u_tev__DOT__##x
	v_full += !S(q_sp);
	if (!S(en))
		v_hold++;
	else if (S(iss))
		v_iss++;
	else if (!S(h_v))
	{
		//who has it : tex_addr (tsp_att waits to give it a coordinate) , tsp_att , the isp , the copy unit , a drain (the
		//cp waits for the rest of the pipe) , the cp alone (records , states , tiles)
		v_noq++;
#define C(x) VR->crl_core__DOT__##x
		v_up[C(c_v) && !C(c_rdy)            ? 0
		     : !C(ta_idle)                  ? 1
		       : !C(ir_idle) || !C(ih_idle) ? 2
		         : in_copy                  ? 3
		           : !C(pipe_idle)          ? 4
		                                    : 5]++;
#undef C
	}
	else if (S(t_av) < S(h_pl))
		v_notx++;
	else
		v_ord++;
	if (VR->crl_core__DOT__q_v && VR->crl_core__DOT__q_rdy)
	{
		u32 s = VR->crl_core__DOT__q_slot, m = VR->crl_core__DOT__q_sm;
		v_n[m ? S(sl_n)[s] : 1][__builtin_popcount(m)]++;
		v_pl += m ? S(sl_pl)[s] : 0;
	}
#undef S
	//the texture front end : a tap word waits for tex_l1 , or is taken
	v_h[0] += VR->crl_core__DOT__tp_v && !VR->crl_core__DOT__tp_rdy;
	v_h[1] += VR->crl_core__DOT__in_v && !VR->crl_core__DOT__in_rdy;
}
static void tev_print()
{
	u64 q = 0, st = 0, px = 0;
	for (u32 n = 1; n <= 16; n++)
		for (u32 p = 0; p <= 4; p++)
			q += v_n[n][p], st += v_n[n][p] * n, px += v_n[n][p] * p;
	if (!q)
		return;
	printf("core_sim: tev : %llu quads , %.2f stages , %.2f pixels , %.2f texel words a quad ; clocks : %llu issue , %llu held , "
	       "%llu no quad (tex_addr full %llu , tsp_att %llu , isp %llu , copy %llu , drain %llu , cp %llu) , %llu no texels , %llu order ; %llu w/ the quad FIFO full ; %llu pe stalls , %llu tex_l1 stalls\n",
	       (unsigned long long)q, (double)st / q, (double)px / q, (double)v_pl / q, (unsigned long long)v_iss,
	       (unsigned long long)v_hold, (unsigned long long)v_noq, (unsigned long long)v_up[0], (unsigned long long)v_up[1],
	       (unsigned long long)v_up[2], (unsigned long long)v_up[3], (unsigned long long)v_up[4], (unsigned long long)v_up[5],
	       (unsigned long long)v_notx, (unsigned long long)v_ord,
	       (unsigned long long)v_full, (unsigned long long)v_h[1], (unsigned long long)v_h[0]);
	printf("core_sim: tev : quads by stages (0 1 2 3 4 pixels) :");
	for (u32 n = 1; n <= 16; n++)
	{
		u64 k = 0;
		for (u32 p = 0; p <= 4; p++)
			k += v_n[n][p];
		if (k)
			printf(" %u : %llu %llu %llu %llu %llu ;", n, (unsigned long long)v_n[n][0], (unsigned long long)v_n[n][1],
			       (unsigned long long)v_n[n][2], (unsigned long long)v_n[n][3], (unsigned long long)v_n[n][4]);
	}
	printf("\n");
}

//============================================================ a clock
static u64 tr_a = ~0ull, tr_b;
static void trace()
{
	static int zl = -1, tl = -1;
	u64 c = T->clk;
#define S(x) VR->crl_core__DOT__##x
	if (S(pf_v) && S(pf_rdy))
		printf("  %llu : pf %s tile %03X\n", (unsigned long long)c, S(pf_eot) ? "eot" : S(pf_flush) ? "flush"
		                                                                                            : "ref",
		       (u32)S(pf_tile));
	if (S(tc_v) && S(tc_rdy))
		printf("  %llu : %s (rb %u)\n", (unsigned long long)c, S(tc_swap) ? "SWAP" : "BEGIN", (u32)S(pe_rb));
	if (S(te_v) && S(te_rdy))
		printf("  %llu : te op %u tile %u\n", (unsigned long long)c, (u32)S(te_op), (u32)S(te_t));
	if (S(te_tbf))
		printf("  %llu : te_tbf\n", (unsigned long long)c);
	if (S(te_done))
		printf("  %llu : te_done\n", (unsigned long long)c);
	int zp = (S(zw_m) || S(zr_re)) ? (int)!S(zb) : -1;
	if (zp >= 0 && zp != zl)
	{
		printf("  %llu : z port on buffer %d (rb %u)\n", (unsigned long long)c, zp, (u32)S(pe_rb));
		zl = zp;
	}
	int tw = S(tb_we) && S(tb_z) ? (int)!S(pe_rb) : -1;
	if (tw != tl)
	{
		if (tw >= 0)
			printf("  %llu : tb z writes start (buffer %d)\n", (unsigned long long)c, tw);
		tl = tw;
	}
#undef S
}
//a clock's counts (core_io.cpp's step , after the eval)
static void step_hook()
{
	//the streams
	if (VR->crl_core__DOT__pf_v && VR->crl_core__DOT__pf_rdy)
	{
		if (VR->crl_core__DOT__pf_eot)
			c_eots++;
		else if (VR->crl_core__DOT__pf_flush)
			c_flush++;
		else
			c_refs++;
	}
	c_spans += VR->crl_core__DOT__sp_v && VR->crl_core__DOT__sp_rdy;
	tev_clock();
	c_quads += VR->crl_core__DOT__q_v && VR->crl_core__DOT__q_rdy;
	c_taps += VR->crl_core__DOT__tp_v && VR->crl_core__DOT__tp_rdy;
	c_texels += VR->crl_core__DOT__f_v;
	c_fills += (VR->crl_core__DOT__m_rd >> 2 & 1) && !(VR->crl_core__DOT__m_wait >> 2 & 1);
	//--sr : the take looked for ; mem idle all through srst
	{
		u32 tk = (VR->crl_core__DOT__m_rd | VR->crl_core__DOT__m_wr) & ~VR->crl_core__DOT__m_wait;
		u32 wr = VR->crl_core__DOT__m_wr;
		sr_hit = sr_k == 2 || (sr_k == 0 ? (tk & wr) >> 4 & 1 : (tk & ~wr & 0x14) != 0);
		if (VR->crl_core__DOT__srst && !VR->crl_core__DOT__mem_idle && !sr_bad)
		{
			sr_bad = true;
			clipper_mis(&R, "srst w/ mem busy (a burst of masters 1-4 in flight)");
		}
	}
	if (VR->crl_core__DOT__in_v && VR->crl_core__DOT__in_rdy)
	{
		c_pequads++;
		c_px += __builtin_popcount(VR->crl_core__DOT__in_m);
	}
	//--trace a:b : the tile sequence's events (refs' tiles , eots , BEGIN / SWAP , tile engine ops , the z port's
	//first use after a buffer change , tb z writes)
	if (T->clk >= tr_a && T->clk < tr_b)
		trace();
	//commands : a start , a retire (one at a time)
	if (V->dbg_ev_v)
	{
		u32 op = V->dbg_ev_op;
		if (op == GV_OP_COPY)
			in_copy = !V->dbg_ev_end;
		if (!V->dbg_ev_end)
			op_t0[op] = T->clk;
		else
		{
			u64 d = T->clk - op_t0[op];
			op_clk[op] += d;
			op_n[op]++;
			if (op == GV_OP_SEGMENT)
				seg_clk.push_back(d);
			if (op == GV_OP_MARK && !marks.empty())
			{
				if (marks.front())
				{
					frame_clk.push_back(T->clk - frame_t0);
					frame_t0 = T->clk;
					R.frames++;
				}
				marks.pop_front();
			}
			if (verbose)
				printf("  clock %llu : %s retired , %llu clocks\n", (unsigned long long)T->clk, op_name(op),
				       (unsigned long long)d);
		}
	}
}

static void clocks(u32 n)
{
	core_clocks(n);
}

static clipper_io* sio;

//============================================================ the run
static mdl* M;//--model
static bool use_model;

//--sr : looks for the take (20000 clocks at most) , then SOFT_RESET ; false if not seen
static bool sr_try(bool force)
{
	for (u32 i = 0; i < 20000 && !force; i++)
	{
		core_step();
		if (sr_hit)
			break;
	}
	if (!sr_hit && !force)
		return false;
	sr_fired = true;
	u64 t0 = T->clk;
	sio->wr(CLIPPER_CTRL, CLIPPER_CTRL_SOFT_RESET | (fwd ? CLIPPER_CTRL_FWD : 0) | CLIPPER_CTRL_IRQ_EN);
	u32 s = 0;
	while (T->clk - t0 < 400000)
	{
		s = sio->rd(CLIPPER_STATUS);
		if (s & CLIPPER_ST_IDLE)
			break;
		clocks(64);
	}
	R.nchk++;
	if (!(s & CLIPPER_ST_IDLE))
	{
		clipper_mis(&R, "SOFT_RESET never finished (STATUS %08X)", s);
		R.stop = true;
		return true;
	}
	u32 rpt = sio->rd(CLIPPER_RING_RPTR), wpt = sio->rd(CLIPPER_RING_WPTR);
	if ((s & CLIPPER_ST_ERROR) || rpt || wpt)
		clipper_mis(&R, "after SOFT_RESET : STATUS %08X , RPTR %X , WPTR %X", s, rpt, wpt);
	if (!quiet)
		printf("core_sim: SOFT_RESET at clock %llu , %llu clocks , then the vector again\n", (unsigned long long)t0,
		       (unsigned long long)(T->clk - t0));
	return true;
}

//the model (--model) alongside , --sr
struct sim_hooks : clipper_hooks
{
	bool sr_fail = false;
	bool begin(const u32* hdr) override
	{
		if (!use_model || M)
			return true;
		mdl_cfg cfg;
		mdl_cfg_default(&cfg);
		M = new mdl;
		return mdl_init(M, &cfg, hdr[2]);
	}
	bool rec() override
	{
		return !sr_fired && T->clk >= sr_at && sr_try(false);
	}
	void init(const gold_rec* r, const u8* tm, const u8* ring) override
	{
		if (M)
			mdl_init_efb(M, r->w, tm, ring);
	}
	void run() override
	{
		frame_t0 = T->clk;
	}
	void mem(u32 pa, const u8* b, u32 n) override
	{
		if (M)
			memcpy(&M->ram[pa], b, n);
	}
	void ddr(u32 pa, const u8* b, u32 n) override
	{
		if (M)
			gold_ddr_write(&M->ddr, pa, b, n);
	}
	void cmd(const u32* w, u32 n, bool recs) override
	{
		if (w[0] >> 24 == GV_OP_MARK)
			marks.push_back(w[0] >> 16 & 1);
		if (M)
			mdl_cmd(M, w, n, recs);
	}
	void tile_set(u32 t, const u32* c, const u32* z) override
	{
		if (M)
			mdl_tile_set(M, t, c, z);
	}
	void tile_why(u32 t, const u32* c, const u32* z, bool zc, u32 fk, bool fp, char* s, size_t n) override
	{
		*s = 0;
		if (!M)
			return;
		static u32 mc[1024], mz[1024];
		mdl_tile_get(M, t, mc, mz);
		u32 nm = 0;
		for (u32 k = 0; k < (t >= 320 ? 16u : 32u) * 32; k++)
			nm += (mc[k] != c[k]) + (zc && mz[k] != z[k]);
		snprintf(s, n, " , model %06X (%u words off : %s)", (fp ? mz[fk] : mc[fk]) & 0xFFFFFF, nm,
		         nm ? "a model bug" : "the dut's");
	}
	void poke(u32 x, u32 y, bool z, u32 v) override
	{
		if (M)
			mdl_efb_wr(M, x, y, z, v);
	}
	int end() override
	{
		if (!sr_fired && sr_at != ~0ull && !R.stop)
			sr_try(true);
		if (!sr_fired || sr_at == ~0ull)
			return 0;
		if (R.stop)
		{
			sr_fail = true;
			return 1;
		}
		sr_at = ~0ull;
		marks.clear();
		frame_clk.clear();
		seg_clk.clear();
		return -1;
	}
};
static sim_hooks shk;

static int run(const char* path)
{
	int rc = clipper_pass(&R, path);
	if (rc == 2 || rc == -1 || shk.sr_fail)
		return rc;
	u64 clk = T->clk - R.run_clk;
	//counts
	printf("core_sim: %llu clocks (%llu from RUN) , %llu frames", (unsigned long long)T->clk, (unsigned long long)clk,
	       (unsigned long long)R.frames);
	for (size_t i = 0; i < frame_clk.size(); i++)
		printf("%s%llu", i ? " " : " : ", (unsigned long long)frame_clk[i]);
	printf("\n");
	for (u32 op = 0; op < 256; op++)
		if (op_n[op])
			printf("core_sim:   %-9s %6llu , %10llu clocks\n", op_name(op), (unsigned long long)op_n[op],
			       (unsigned long long)op_clk[op]);
	if (!quiet)
		for (size_t i = 0; i < seg_clk.size(); i++)
			printf("core_sim:   segment %zu : %llu clocks\n", i, (unsigned long long)seg_clk[i]);
	printf("core_sim: streams : %llu prim refs , %llu eots , %llu flushes , %llu spans , %llu quads , %llu tap words , "
	       "%llu texel words , %llu tex_l1 fills , %llu pe quads , %llu pixels\n",
	       (unsigned long long)c_refs, (unsigned long long)c_eots, (unsigned long long)c_flush,
	       (unsigned long long)c_spans, (unsigned long long)c_quads, (unsigned long long)c_taps,
	       (unsigned long long)c_texels, (unsigned long long)c_fills, (unsigned long long)c_pequads, (unsigned long long)c_px);
	tev_print();
	clipper_perf(&R);
	double mb = (double)(D->rd_beats + D->wr_beats) * 16 / 1048576;
	printf("core_sim: ddr3 : %llu beats read , %llu written , %llu busy clocks , %.1f MB%s", (unsigned long long)D->rd_beats,
	       (unsigned long long)D->wr_beats, (unsigned long long)D->busy, mb, R.frames ? "" : "\n");
	if (R.frames)
		printf(" , %.1f MB a frame\n", mb / R.frames);
	if (D->errs || D->poison)
		printf("core_sim: ddr3 : %llu port errors , %llu poison beats\n", (unsigned long long)D->errs,
		       (unsigned long long)D->poison);
	return R.nmis ? 1 : 0;
}

int main(int argc, char** argv)
{
	const char* path = 0;
	tb_ddr3::cfg dc;
	//the context takes the args (+verilator+... , and the units' $test$plusargs)
	tb_argc = argc;
	tb_argv = argv;
	u64 seed = 1;
	u32 frames_max = ~0u;
	u64 max_clk = ~0ull;
	const char* dump_dir = 0;
	int dl = 0;//--dumpload : its args from here
	for (int i = 1; i < argc && !dl; i++)
	{
		if (!strcmp(argv[i], "-q"))
			quiet = true;
		else if (!strcmp(argv[i], "-v"))
			verbose = true;
		else if (!strcmp(argv[i], "--model"))
			use_model = true;
		else if (!strcmp(argv[i], "--dumpload"))
			dl = i;
		else if (i + 1 < argc && !strcmp(argv[i], "--dump"))
			dump_dir = argv[++i];
		else if (i + 1 < argc && !strcmp(argv[i], "--frames"))
			frames_max = (u32)strtoul(argv[++i], 0, 0);
		else if (i + 1 < argc && !strcmp(argv[i], "--ddr-lat"))
		{
			if (sscanf(argv[++i], "%u:%u", &dc.lat_min, &dc.lat_max) != 2 || dc.lat_max < dc.lat_min)
				return 2;
		}
		else if (i + 1 < argc && !strcmp(argv[i], "--ddr-wait"))
			dc.wait_pct = (u32)strtoul(argv[++i], 0, 0);
		else if (i + 1 < argc && !strcmp(argv[i], "--ddr-bw"))
			dc.bw = atof(argv[++i]);
		else if (i + 1 < argc && !strcmp(argv[i], "--fwd"))
			fwd = atoi(argv[++i]) != 0;
		else if (i + 1 < argc && !strcmp(argv[i], "--max-clk"))
			max_clk = strtoull(argv[++i], 0, 0);
		else if (i + 1 < argc && !strcmp(argv[i], "--trace"))
		{
			unsigned long long a, b;
			if (sscanf(argv[++i], "%llu:%llu", &a, &b) != 2)
				return 2;
			tr_a = a;
			tr_b = b;
		}
		else if (i + 1 < argc && !strcmp(argv[i], "--sr"))
		{
			unsigned long long a;
			u32 k = 0;
			if (sscanf(argv[++i], "%llu:%u", &a, &k) < 1 || k > 2)
				return 2;
			sr_at = a;
			sr_k = k;
		}
		else if (i + 1 < argc && !strcmp(argv[i], "--seed"))
			seed = strtoull(argv[++i], 0, 0);
		else if (!strncmp(argv[i], "+verilator+", 11))
			;
		else if (argv[i][0] != '-' && !path)
			path = argv[i];
		else
		{
			fprintf(stderr, "usage: core_sim file.ngv [-q] [-v] [--dump dir] [--frames n] [--ddr-lat a:b] [--ddr-wait pct] "
			                "[--ddr-bw f] [--fwd 0|1] [--model] [--max-clk n] [--seed n] [--sr n[:k]]\n"
			                "       core_sim [--ddr-* ...] [--seed n] --dumpload <clipper-dumpload args>\n");
			return 2;
		}
	}
	if (!path && !dl)
	{
		fprintf(stderr, "core_sim: no file\n");
		return 2;
	}
	dc.seed = seed;
	core_step_hook = step_hook;
	core_init(tb_argc, tb_argv, dc);
	D = core_d;
	T = core_t;
	V = core_v;
	VR = V->rootp;
	sio = core_io();
	struct timespec t0, t1;
	clock_gettime(CLOCK_MONOTONIC, &t0);
	int rc;
	clipper_init(&R, sio, "core_sim");
	if (dl)
		rc = dumpload_main(argc - dl, argv + dl, sio);
	else
	{
		R.hk = &shk;
		R.fwd = fwd;
		R.quiet = quiet;
		R.verbose = verbose;
		R.dump = dump_dir;
		R.frames_max = frames_max;
		R.max_clk = max_clk;
		if (fwd)
			R.gtop = CLIPPER_GBASE;
		rc = run(path);
		if (rc == -1)
			rc = run(path);
	}
	clock_gettime(CLOCK_MONOTONIC, &t1);
	double s = (t1.tv_sec - t0.tv_sec) + (t1.tv_nsec - t0.tv_nsec) * 1e-9;
	printf("core_sim: %llu clocks in %.1f s , %.0f clocks a second\n", (unsigned long long)T->clk, s, T->clk / (s > 0 ? s : 1));
	core_term();
	return rc;
}
