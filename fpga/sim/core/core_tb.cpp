//core_sim : crl_core , every r0 unit (docs/fpga/RTL.md 6.16 , 7.5) against the golden vectors (GOLDEN.md) : the ARM's
//side in c (COMMANDS.md 12 : registers , the ring , INIT through DBG) , the hps ddr3 in c (tb_ddr3 on av_*) , every
//check bit for bit from ddr3 and the registers
//  core_sim file.ngv [-q] [-v] [--dump dir] [--frames n] [--ddr-lat a:b] [--ddr-wait pct] [--ddr-bw f] [--fwd 0|1]
//    [--model] [--max-clk n] [--seed n] [--sr n[:k]] [+verilator+...]
//  --sr n:k : a SOFT_RESET in the run , from clock n at the first clock (between records , 20000 clocks looked at
//  each time) a copy write beat (k 0) , a tex_l1 or copy read (k 1) or anything (k 2) is taken : it must finish
//  (STATUS.IDLE , RPTR = WPTR = 0 , no error) w/ mem idle all through srst ; then the vector again from the start
//  commands queue in the ring ; the bench waits for STATUS.IDLE (polled every 256 clocks) before a check and before it
//  writes memory a queued command may still read (MEM , DDR : the arenas alternate , as the ARM's fences would) . it
//  never inserts a command (a FENCE after a ZDEAD SEGMENT is an error 0x05)
#include "tb.h"
#include "tb_ddr3.h"
#include "mdl.h"
#include "gold_read.h"
#include "board/board_vi.h"
#include "Vcrl_core.h"
#include "Vcrl_core___024root.h"
#include <stdarg.h>
#include <time.h>
#include <deque>
#include <string>
#include <vector>

//the layout (COMMANDS.md 3.2 , RTL.md 4.10 , 7.5)
static const u32 RING_BASE = 0x30000000, RING_SZ = 0x40000, FENCE_A = 0x30040000, TMEM_B = 0x30100000,
                 EFB_B = 0x32C00000;
static u32 GTOP = 0x35800000, GSIZE = 0x1800000;

//registers (byte offset >> 2)
enum
{
	R_CTRL = 0x02,
	R_STATUS = 0x03,
	R_RBASE = 0x04,
	R_RSIZE = 0x05,
	R_WPTR = 0x06,
	R_RPTR = 0x07,
	R_FDONE = 0x08,
	R_FADDR = 0x09,
	R_IMASK = 0x0B,
	R_GTOP = 0x0C,
	R_GSIZE = 0x0D,
	R_TMEM = 0x0E,
	R_EFB = 0x0F,
	R_EINFO = 0x10,
	R_EDATA = 0x11,
	R_APA = 0x14,
	R_APD = 0x15,
	R_DBA = 0x16,
	R_DBD = 0x17,
	R_PERF = 0x20
};

static Vcrl_core* V;
static Vcrl_core___024root* VR;
static tb<Vcrl_core>* T;
static tb_ddr3* D;
static bool fwd, quiet, verbose;
static u32 nmis, nchk;
static u64 max_clk = ~0ull;
static u64 sr_at = ~0ull;//--sr
static u32 sr_k;
static bool sr_fired, sr_hit, sr_bad;//fired , the clock's take matched , mem busy under srst

static void mis(const char* f, ...)
{
	nmis++;
	if (nmis > 20)
		return;
	va_list a;
	va_start(a, f);
	printf("core_sim: clock %llu : ", (unsigned long long)T->clk);
	vprintf(f, a);
	printf("\n");
	va_end(a);
}

static u32 gphys(u32 pa)
{
	return gold_guest_phys(pa, GTOP, fwd);
}
static u32 efb_a(u32 t, bool z)
{
	return EFB_B + (z ? 0x200000 : 0) + t * 4096;
}
static u32 rows(u32 t)
{
	return t >= 320 ? 16 : 32;
}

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
static u64 frame_t0, n_frames;
static u32 frames_max = ~0u;
//the streams (crl_core's public wires)
static u64 c_refs, c_eots, c_flush, c_spans, c_quads, c_taps, c_texels, c_fills, c_pequads, c_px;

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
static bool rg_on, rg_wr_, rg_taken;
static u32 rg_a_, rg_wd_, rg_rd_;

static void step()
{
	tb_ddr3::out o;
	D->pre(&o);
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
			mis("srst w/ mem busy (a burst of masters 1-4 in flight)");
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
					n_frames++;
				}
				marks.pop_front();
			}
			if (verbose)
				printf("  clock %llu : %s retired , %llu clocks\n", (unsigned long long)T->clk, op_name(op),
				       (unsigned long long)d);
		}
	}
	D->post(in);
	T->tick();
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
	printf("core_sim: clock %llu : %s : stopped\n", (unsigned long long)T->clk, what);
	nmis++;
}
static bool stop;

static u32 reg_rd(u32 a)
{
	rg_on = true;
	rg_wr_ = false;
	rg_taken = false;
	rg_a_ = a;
	u64 t0 = T->clk;
	while (rg_on)
	{
		step();
		if (T->clk - t0 > 200000)
		{
			hang("a register read never answered");
			exit(1);
		}
	}
	return rg_rd_;
}
static void reg_wr(u32 a, u32 v)
{
	rg_on = true;
	rg_wr_ = true;
	rg_taken = false;
	rg_a_ = a;
	rg_wd_ = v;
	u64 t0 = T->clk;
	while (rg_on)
	{
		step();
		if (T->clk - t0 > 200000)
		{
			hang("a register write never taken");
			exit(1);
		}
	}
}
static void clocks(u32 n)
{
	for (u32 i = 0; i < n; i++)
		step();
}

//waits for STATUS.IDLE (or ERROR) , polled every 256 clocks ; returns STATUS
static bool pend;//a command written since the last idle
static u32 wait_idle()
{
	u64 t0 = T->clk;
	for (;;)
	{
		u32 s = reg_rd(R_STATUS);
		if (s & 6)
		{
			pend = false;
			return s;
		}
		clocks(256);
		if (T->clk - t0 > 200000000ull || T->clk > max_clk)
		{
			char b[96];
			snprintf(b, sizeof(b), "never idle (STATUS %08X , RPTR %X)", s, reg_rd(R_RPTR));
			hang(b);
			stop = true;
			return s;
		}
	}
}

//============================================================ the ring
static u32 wp, rp;
static void ring_room(u32 nb)
{
	//free bytes : one word kept empty (RPTR == WPTR is empty)
	for (;;)
	{
		u32 fr = (rp - wp - 4) & (RING_SZ - 1);
		if (fr >= nb)
			return;
		clocks(256);
		rp = reg_rd(R_RPTR);
		if (T->clk > max_clk)
		{
			hang("the ring never drained");
			stop = true;
			return;
		}
	}
}
static void ring_cmd(const u32* w, u32 n)
{
	//a ZDEAD SEGMENT : room for the COPY after it too (a JUMP between them is an error 0x05)
	u32 nr = n + (n == 9 && w[0] >> 24 == GV_OP_SEGMENT && (w[7] >> 31) ? 15 : 0);
	if (wp + nr * 4 > RING_SZ)
	{
		//a JUMP to 0 , or a NOP when only a word is left
		ring_room(RING_SZ - wp + n * 4);
		u32 j[2] = { GV_CMD_HDR(GV_OP_JUMP, 0, 1), 0 }, nop = GV_CMD_HDR(GV_OP_NOP, 0, 0);
		if (RING_SZ - wp >= 8)
			D->wr(RING_BASE + wp, j, 8);
		else
			D->wr(RING_BASE + wp, &nop, 4);
		wp = 0;
	}
	ring_room(n * 4);
	D->wr(RING_BASE + wp, w, n * 4);
	wp = (wp + n * 4) & (RING_SZ - 1);
	reg_wr(R_WPTR, wp);
	pend = true;
}

//============================================================ the dut's tile state (DBG target 2)
static void ts_get(u32 t, mdl_tst* s)
{
	reg_wr(R_DBA, 2u << 28 | t * 4);
	u32 w[4];
	for (u32 k = 0; k < 4; k++)
		w[k] = reg_rd(R_DBD);
	s->cpend = w[0] & 1;
	s->zpend = w[0] >> 1 & 1;
	s->cmask = w[1];
	s->cval = w[2];
	s->zval = w[3];
}
static void ts_clear(u32 t)
{
	reg_wr(R_DBA, 2u << 28 | t * 4);
	for (u32 k = 0; k < 4; k++)
		reg_wr(R_DBD, 0);
}

//============================================================ xfb dumps
static const char* dump_dir;
static u32 n_xfb;
static void xfb_dump(const u32* w)
{
	u32 src = 0, sz = 0, dst = 0, stride = 0, ys = 0, ctrl = 0;
	for (u32 i = 0; i < 14; i++)
	{
		u32 a = w[i] >> 24, v = w[i] & 0xFFFFFF;
		if (a == 0x49)
			src = v;
		else if (a == 0x4A)
			sz = v;
		else if (a == 0x4B)
			dst = v;
		else if (a == 0x4D)
			stride = v;
		else if (a == 0x4E)
			ys = v;
		else if (a == 0x52)
			ctrl = v;
	}
	(void)src;
	if (!(ctrl >> 14 & 1))
		return;
	u32 n = n_xfb++, fm = ctrl >> 12 & 3;
	if (!dump_dir || fm == 1)
		return;
	u32 wd = (sz & 0x3FF) + 1, h = (sz >> 10 & 0x3FF) + 1, gw = (wd + 15) & ~15u, s = 256;
	if (ctrl >> 10 & 1)
		s = (ys & 0x1FF) ? ys & 0x1FF : 256;
	u32 pa = (dst << 5) & 0x1FFFFE0, st = (stride & 0x3FF) << 5, nl = 0;
	for (u32 pos = 0, i = 0; pos <= (h - 1) << 8 && nl < 1024; pos += s, i++)
		if (!fm || (i & 1) == fm - 2)
			nl++;
	std::vector<u8> line(gw * 2), rgb(gw * 3 * nl);
	for (u32 y = 0; y < nl; y++)
	{
		for (u32 i = 0; i < gw * 2; i++)
			D->rd(gphys(pa + y * st + i), &line[i], 1);
		board_yuyv_line(line.data(), gw, &rgb[y * gw * 3]);
	}
	char fn[512];
	snprintf(fn, sizeof(fn), "%s/xfb_%u.ppm", dump_dir, n);
	FILE* f = fopen(fn, "wb");
	if (!f)
	{
		printf("core_sim: can't write %s\n", fn);
		return;
	}
	fprintf(f, "P6\n%u %u\n255\n", gw, nl);
	fwrite(rgb.data(), 1, rgb.size(), f);
	fclose(f);
}

//============================================================ the run
static mdl* M;//--model
static bool use_model;

//--sr : looks for the take (20000 clocks at most) , then SOFT_RESET ; false if not seen
static bool sr_try(bool force)
{
	for (u32 i = 0; i < 20000 && !force; i++)
	{
		step();
		if (sr_hit)
			break;
	}
	if (!sr_hit && !force)
		return false;
	sr_fired = true;
	u64 t0 = T->clk;
	reg_wr(R_CTRL, 2 | (fwd ? 4 : 0) | 0x10);
	u32 s = 0;
	while (T->clk - t0 < 400000)
	{
		s = reg_rd(R_STATUS);
		if (s & 2)
			break;
		clocks(64);
	}
	nchk++;
	if (!(s & 2))
	{
		mis("SOFT_RESET never finished (STATUS %08X)", s);
		stop = true;
		return true;
	}
	u32 rpt = reg_rd(R_RPTR), wpt = reg_rd(R_WPTR);
	if ((s & 4) || rpt || wpt)
		mis("after SOFT_RESET : STATUS %08X , RPTR %X , WPTR %X", s, rpt, wpt);
	if (!quiet)
		printf("core_sim: SOFT_RESET at clock %llu , %llu clocks , then the vector again\n", (unsigned long long)t0,
		       (unsigned long long)(T->clk - t0));
	return true;
}

static int run(const char* path)
{
	gold_file g;
	if (!gold_open(&g, path))
	{
		gold_open_err(&g, "core_sim", path);
		return 2;
	}
	if (g.hdr[3] != MDL_EFB_W || g.hdr[4] != MDL_EFB_H || g.hdr[5] != MDL_TS || g.hdr[2] > GSIZE || (g.hdr[2] & 31))
	{
		printf("core_sim: unexpected header\n");
		return 2;
	}
	if (use_model)
	{
		mdl_cfg cfg;
		mdl_cfg_default(&cfg);
		M = new mdl;
		if (!mdl_init(M, &cfg, g.hdr[2]))
			return 2;
	}
	//start (COMMANDS.md 12.1) : the registers , the reset's tile state pass , INIT , RUN
	reg_wr(R_CTRL, 0);
	reg_wr(R_RBASE, RING_BASE);
	reg_wr(R_RSIZE, RING_SZ);
	reg_wr(R_FADDR, FENCE_A);
	reg_wr(R_GTOP, GTOP);
	reg_wr(R_GSIZE, GSIZE);
	reg_wr(R_TMEM, TMEM_B);
	reg_wr(R_EFB, EFB_B);
	reg_wr(R_CTRL, (fwd ? 4 : 0) | 0x10);
	reg_wr(R_IMASK, 3);
	wait_idle();
	gold_rec r;
	u32 n_rec = 0, si_flags = 0, fence = 0;
	bool init = false, fenced = false, end = false, cut = false;//cut : --frames / --max-clk ended the run
	u64 run_t0 = 0;
	static u32 tc[1024], tz[1024];
	while (!stop && gold_next(&g, &r))
	{
		if (!sr_fired && T->clk >= sr_at && sr_try(false))
			break;
		n_rec++;
		if (T->clk > max_clk)
		{
			printf("core_sim: --max-clk reached\n");
			cut = true;
			break;
		}
		switch (r.type)
		{
		case GV_INIT: {
			if (r.n != GV_TILES * 2048 + MDL_TMEM / 4 + GV_RING_BYTES / 4)
			{
				mis("bad INIT");
				break;
			}
			if (pend)
				wait_idle();
			for (u32 t = 0; t < MDL_TILES; t++)
			{
				const u32* w = gold_init_tile(&r, t);
				D->wr(efb_a(t, false), w, 4096);
				D->wr(efb_a(t, true), w + 1024, 4096);
				ts_clear(t);
			}
			const u8* tm = gold_init_tmem(&r);
			D->wr(TMEM_B, tm, MDL_TMEM);
			const u8* ring = gold_init_ring(&r);
			reg_wr(R_DBA, 0);
			for (u32 i = 0; i < GV_RING_BYTES / 4; i++)
			{
				u32 v;
				memcpy(&v, ring + i * 4, 4);
				reg_wr(R_DBD, v);
			}
			reg_wr(R_DBA, 1u << 28);
			for (u32 i = 0; i < 4096; i++)
				reg_wr(R_DBD, (u32)tm[0x80000 + 32 * i] << 8 | tm[0x80000 + 32 * i + 1]);
			if (M)
				mdl_init_efb(M, r.w, tm, ring);
			if (!init)
			{
				reg_wr(R_CTRL, 1 | (fwd ? 4 : 0) | 0x10);
				run_t0 = frame_t0 = T->clk;
			}
			init = true;
			break;
		}
		case GV_MEM: {
			u32 pa = r.w[0], n = r.w[1];
			if ((pa & 31) || (n & 31) || pa + n > GSIZE || r.n < 2 + n / 4)
			{
				mis("bad MEM record");
				break;
			}
			if (pend)
				wait_idle();
			for (u32 i = 0; i < n; i++)
				D->wr(gphys(pa + i), r.b + 8 + i, 1);
			if (M)
				memcpy(&M->ram[pa], r.b + 8, n);
			break;
		}
		case GV_DDR:
			if (pend)
				wait_idle();
			D->wr(r.w[0], r.b + 8, r.w[1]);
			if (M)
				gold_ddr_write(&M->ddr, r.w[0], r.b + 8, r.w[1]);
			break;
		case GV_SEGINFO:
			si_flags = r.n >= 2 ? r.w[1] : 0;
			break;
		case GV_CMD: {
			u32 op = r.w[0] >> 24;
			if (op == GV_OP_MARK)
				marks.push_back(r.w[0] >> 16 & 1);
			if (op == GV_OP_FENCE)
			{
				fence = r.w[1];
				fenced = true;
			}
			ring_cmd(r.w, r.n);
			if (M)
				mdl_cmd(M, r.w, r.n);
			if (op == GV_OP_COPY && r.n >= 15 && dump_dir)
			{
				wait_idle();
				xfb_dump(r.w + 1);
			}
			if (frames_max != ~0u && n_frames >= frames_max)
				stop = cut = true;
			break;
		}
		case GV_CHECK_TILES: {
			if (pend)
				wait_idle();
			bool seg = r.flags == GV_CK_SEGMENT;
			bool soft = seg && (si_flags & (GV_SI_INEXACT | GV_SI_SPLIT));
			u32 n = gold_ctiles(&r);
			for (u32 i = 0; i < n; i++)
			{
				gold_ctile t = gold_ctile_get(&r, i);
				if (t.t >= MDL_TILES)
					continue;
				nchk++;
				bool zc = !(t.flags & GV_CT_ZDEAD);
				mdl_tst s;
				ts_get(t.t, &s);
				D->rd(efb_a(t.t, false), tc, 4096);
				D->rd(efb_a(t.t, true), tz, 4096);
				u32 nb = 0, fk = 0, fp = 0, fd = 0, fx = 0;
				for (u32 k = 0; k < rows(t.t) * 32; k++)
				{
					u32 c = (s.cpend ? (tc[k] & ~s.cmask) | (s.cval & s.cmask) : tc[k]) & 0xFFFFFF;
					u32 z = (s.zpend ? s.zval : tz[k]) & 0xFFFFFF;
					bool bc = c != (t.c[k] & 0xFFFFFF), bz = zc && z != (t.z[k] & 0xFFFFFF);
					if ((bc || bz) && !nb)
					{
						fk = k;
						fp = bc ? 0 : 1;
						fd = bc ? c : z;
						fx = (bc ? t.c[k] : t.z[k]) & 0xFFFFFF;
					}
					nb += bc + bz;
				}
				if (!nb)
					continue;
				if (verbose && !soft)
				{
					//the tile's map : . equal , c colour , z z , b both
					for (u32 y = 0; y < rows(t.t); y++)
					{
						printf("  ");
						for (u32 x = 0; x < 32; x++)
						{
							u32 k = y * 32 + x;
							u32 c = (s.cpend ? (tc[k] & ~s.cmask) | (s.cval & s.cmask) : tc[k]) & 0xFFFFFF;
							u32 z = (s.zpend ? s.zval : tz[k]) & 0xFFFFFF;
							bool bc = c != (t.c[k] & 0xFFFFFF), bz = zc && z != (t.z[k] & 0xFFFFFF);
							putchar(bc && bz ? 'b' : bc   ? 'c'
							                         : bz ? 'z'
							                              : '.');
						}
						printf("\n");
					}
				}
				if (soft)
				{
					printf("core_sim: tile %u : %u words differ in an %s segment (reported , resynced)\n", t.t, nb,
					       si_flags & GV_SI_INEXACT ? "INEXACT" : "SPLIT");
					D->wr(efb_a(t.t, false), t.c, 4096);
					if (zc)
						D->wr(efb_a(t.t, true), t.z, 4096);
					ts_clear(t.t);
					if (M)
						mdl_tile_set(M, t.t, t.c, zc ? t.z : 0);
					continue;
				}
				char mw[64] = "";
				if (M)
				{
					static u32 mc[1024], mz[1024];
					mdl_tile_get(M, t.t, mc, mz);
					u32 nm = 0;
					for (u32 k = 0; k < rows(t.t) * 32; k++)
						nm += (mc[k] != t.c[k]) + (zc && mz[k] != t.z[k]);
					snprintf(mw, sizeof(mw), " , model %06X (%u words off : %s)", (fp ? mz[fk] : mc[fk]) & 0xFFFFFF, nm,
					         nm ? "a model bug" : "the dut's");
				}
				mis("tile %u (record %u , %s) : %u words differ , first x %u y %u %s : dut %06X , expected %06X%s", t.t,
				    n_rec, seg ? "segment" : r.flags == GV_CK_CLEAR ? "clear"
				                                                    : "final",
				    nb, (t.t % 20) * 32 + fk % 32,
				    (t.t / 20) * 32 + fk / 32, fp ? "z" : "c", fd, fx, mw);
			}
			if (seg)
				si_flags = 0;
			break;
		}
		case GV_CHECK_RAM: {
			if (pend)
				wait_idle();
			u32 pa = r.w[0], n = r.w[1], nb = 0, f = 0;
			nchk++;
			for (u32 i = 0; i < n; i++)
			{
				u8 b;
				D->rd(gphys(pa + i), &b, 1);
				if (b != r.b[8 + i] && !nb++)
					f = i;
			}
			if (nb)
				mis("guest ram 0x%08X (%u bytes , record %u) : %u differ , the first at 0x%08X", pa, n, n_rec, nb, pa + f);
			break;
		}
		case GV_CHECK_TMEM: {
			if (pend)
				wait_idle();
			u32 a = r.w[0], n = r.w[1], nb = 0;
			nchk++;
			for (u32 i = 0; i < n; i++)
			{
				u8 b;
				D->rd(TMEM_B + ((a + i) & MDL_TMEM_MASK), &b, 1);
				nb += b != r.b[8 + i];
			}
			if (nb)
				mis("TMEM 0x%05X (%u bytes , record %u) : %u differ", a, n, n_rec, nb);
			break;
		}
		case GV_PEEK:
		case GV_POKE: {
			u32 x = r.w[0], y = r.w[1];
			bool z = r.w[2] != 0;
			if (x >= MDL_EFB_W || y >= MDL_EFB_H)
				break;
			if (pend)
				wait_idle();
			reg_wr(R_APA, x | y << 10 | (z ? 1u << 20 : 0));
			if (r.type == GV_POKE)
			{
				reg_wr(R_APD, r.w[3]);
				if (M)
					mdl_efb_wr(M, x, y, z, r.w[3]);
			}
			else
			{
				nchk++;
				u32 d = reg_rd(R_APD);
				if (d != r.w[3])
					mis("peek (%u , %u , %c) : %08X , expected %08X", x, y, z ? 'z' : 'c', d, r.w[3]);
			}
			break;
		}
		case GV_END:
			end = true;
			if (r.n < GV_END_N || r.w[GV_END_RECORDS] != n_rec)
				mis("END totals don't match the stream (%u records read)", n_rec);
			break;
		default:
			break;
		}
	}
	gold_close(&g);
	if (!sr_fired && sr_at != ~0ull && !stop)
		sr_try(true);
	if (sr_fired && sr_at != ~0ull)
	{
		if (stop)
		{
			printf("core_sim: %s : %u checks , %u mismatches\n", path, nchk, nmis);
			return 1;
		}
		//the vector again from the start (the reset dropped what was queued)
		sr_at = ~0ull;
		wp = rp = 0;
		pend = false;
		marks.clear();
		frame_clk.clear();
		seg_clk.clear();
		n_frames = 0;
		return -1;
	}
	//a vector cut short (a record half written , being recorded again) must not pass on the checks before it
	if (g.err)
		mis("the file ends inside a record (record %u)", n_rec + 1);
	else if (!end && !cut && !stop)
		mis("no END record (%u records)", n_rec);
	if (!init)
		mis("no INIT record");
	u32 st = wait_idle();
	nchk++;
	if (st & 4)
		mis("STATUS %08X : error 0x%02X (ERR_INFO %X , ERR_DATA %08X)", st, st >> 8 & 0xFF, reg_rd(R_EINFO),
		    reg_rd(R_EDATA));
	if (fenced)
	{
		u32 fd = reg_rd(R_FDONE), fw = D->r32(FENCE_A);
		if (fd != fence || fw != fence)
			mis("FENCE %08X : FENCE_DONE %08X , the fence word %08X", fence, fd, fw);
	}
	u64 clk = T->clk - run_t0;
	printf("core_sim: %s : %u checks , %u mismatches\n", path, nchk, nmis);
	//counts
	printf("core_sim: %llu clocks (%llu from RUN) , %llu frames", (unsigned long long)T->clk, (unsigned long long)clk,
	       (unsigned long long)n_frames);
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
	static const u32 pk[] = { 0, 1, 2, 3, 26, 27, 28, 29, 30, 31 };
	printf("core_sim: PERF");
	for (u32 k : pk)
		printf(" %u:%u", k, reg_rd(R_PERF + k));
	printf("\n");
	double mb = (double)(D->rd_beats + D->wr_beats) * 16 / 1048576;
	printf("core_sim: ddr3 : %llu beats read , %llu written , %llu busy clocks , %.1f MB%s", (unsigned long long)D->rd_beats,
	       (unsigned long long)D->wr_beats, (unsigned long long)D->busy, mb, n_frames ? "" : "\n");
	if (n_frames)
		printf(" , %.1f MB a frame\n", mb / n_frames);
	if (D->errs || D->poison)
		printf("core_sim: ddr3 : %llu port errors , %llu poison beats\n", (unsigned long long)D->errs,
		       (unsigned long long)D->poison);
	return nmis ? 1 : 0;
}

int main(int argc, char** argv)
{
	const char* path = 0;
	tb_ddr3::cfg dc;
	//the context takes the args (+verilator+... , and the units' $test$plusargs)
	tb_argc = argc;
	tb_argv = argv;
	u64 seed = 1;
	for (int i = 1; i < argc; i++)
	{
		if (!strcmp(argv[i], "-q"))
			quiet = true;
		else if (!strcmp(argv[i], "-v"))
			verbose = true;
		else if (!strcmp(argv[i], "--model"))
			use_model = true;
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
			                "[--ddr-bw f] [--fwd 0|1] [--model] [--max-clk n] [--seed n] [--sr n[:k]]\n");
			return 2;
		}
	}
	if (!path)
	{
		fprintf(stderr, "core_sim: no file\n");
		return 2;
	}
	if (fwd)
		GTOP = 0x34000000;
	dc.seed = seed;
	D = new tb_ddr3(dc);
	T = new tb<Vcrl_core>([](Vcrl_core* v) {
		v->rg_rd = v->rg_wr = 0;
		v->av_wait = 1;
		v->av_rv = 0;
		v->vi_rd = 0;
		v->vi_a = 0;
		v->vi_n = 1;
	});
	V = T->v;
	VR = V->rootp;
	//16 clocks of reset (the tb's 4 , then 12)
	V->rst = 1;
	for (u32 i = 0; i < 12; i++)
		T->tick();
	V->rst = 0;
	T->clk = 0;
	struct timespec t0, t1;
	clock_gettime(CLOCK_MONOTONIC, &t0);
	int rc = run(path);
	if (rc == -1)
		rc = run(path);
	clock_gettime(CLOCK_MONOTONIC, &t1);
	double s = (t1.tv_sec - t0.tv_sec) + (t1.tv_nsec - t0.tv_nsec) * 1e-9;
	printf("core_sim: %llu clocks in %.1f s , %.0f clocks a second\n", (unsigned long long)T->clk, s, T->clk / (s > 0 ? s : 1));
	delete T;
	return rc;
}
