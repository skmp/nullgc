//board_sim [--lw] [--vi w:h:fwd:dbl[:stride]] [--aud n] [--irq] [--seed s] [--iters n] [--stall p] [--lat a:b]
//          [--wait p] [--frames n] [--dump f.ppm] [--urun] [--hole at:n] [-v] [+verilator+...] : the board (fpga/rtl/board , docs/fpga/RTL.md
//6.14) , crl_board w/ CORE_STUB (crl_board_cstub) and its three clocks (100 , 148.5 , 24.576 MHz) , the ddr3 model
//(tb_ddr3.h) on the f2sdram port . w/o a test flag every test runs :
//  --lw   an axi-3 master on the lightweight bridge : random single beats (aw and w in either order w/ random gaps ,
//         the next request offered while a response is pending , random bready / rready) over the core's window
//         (the stub's echo , its wait states and read latency) , the board's registers , the reserved and the
//         outside offsets , partial writes ; every read against a c model of the registers , irq after each op
//  --vi   a random xfb in guest ram (GUEST_FWD 0 : reversed below GUEST_TOP , 1 : forward) , VI_* programmed , the
//         output raster checked for --frames frames after the first (2475000 clk_hdmi clocks each) : the syncs'
//         timing and every active pixel against board_yuv_rgb of the xfb (the window) or black (the borders) ;
//         VI_STATUS : no underrun (--urun : a ddr3 too slow for the vi , the underrun must be flagged and some pixels
//         wrong ; --hole at:n : the port waits from clock at for n clocks , a few lines late)
//  --aud  n samples pushed through AUDIO_DATA (past 2048 : the writes to the full fifo wait , checked) , the i2s
//         pins decoded : the samples in order after the silence ; the fill level read back
//  --xfb f.ngv  as --vi w/ a homebrew frame : the last xfb copy of golden vectors (its CHECK_RAM before an end of
//         frame MARK , the width and lines from the COPY's stride) , recorded at test time
//  --irq  IRQ_EN / IRQ_MASK / IRQ_STATUS through the stub -> f2h_irq[1] ; f2h_irq[0] is the raster's vsync
//the summary line : board_sim: <tests> : n failures
#include "Vcrl_board.h"
#include "board_vi.h"
#include "gold_read.h"
#include "tb.h"
#include "tb_ddr3.h"
#include <deque>
#include <string>
#include <vector>

static u32 fails;
#define FAIL(...)                              \
	do                                         \
	{                                          \
		if (fails++ < 20)                      \
			fprintf(stderr, "FAIL: " __VA_ARGS__); \
	} while (0)

//the c model of the register window (crl_board_lw , crl_board_cstub)
struct regs
{
	u32 ctrl = 0, xfb = 0, size = 0, stride = 0;
	u32 e = 0, ist = 0, imk = 0, gtop = 0;
	bool ien = false, fwd = false;
	bool irq() const
	{
		return (ist & imk) && ien;
	}
	//a write's effect (32-bit only)
	void wr(u32 a, u32 d, u8 strb)
	{
		if (strb != 0xF)
			return;
		if (a < 0x100)
		{
			u32 ra = (a >> 2) & 0x3F;
			e = d;
			if (ra == 0x02)
				ien = d >> 4 & 1, fwd = d >> 2 & 1;
			else if (ra == 0x0A)
				ist = d;
			else if (ra == 0x0B)
				imk = d;
			else if (ra == 0x0C)
				gtop = d;
		}
		else if (a == 0x100)
			ctrl = d & 3;
		else if (a == 0x104)
			xfb = d & ~31u;
		else if (a == 0x108)
			size = d & 0x03FF03FF;
		else if (a == 0x10C)
			stride = d & 0xFFE0;
	}
	//a read's expected value and the bits that are checked
	void rd(u32 a, u32* v, u32* m) const
	{
		*m = ~0u;
		if (a < 0x100)
		{
			u32 ra = (a >> 2) & 0x3F;
			*v = e ^ (ra * 0x01010101u);
		}
		else if (a == 0x100)
			*v = ctrl;
		else if (a == 0x104)
			*v = xfb;
		else if (a == 0x108)
			*v = size;
		else if (a == 0x10C)
			*v = stride;
		else if (a == 0x110)//the level : checked by the caller
			*v = 0, *m = ~0xFFFu;
		else if (a == 0x114)//the line moves ; underrun : the vi tests
			*v = 0, *m = ~0x107FFu;
		else if (a == 0x11C)
			*v = 1;
		else
			*v = 0;
	}
};

struct op
{
	bool wr;
	u32 a, d;
	u8 strb;
	u16 id;
	u32 exp, mask;//reads
	u32 aw_dly, w_dly;//clocks before each valid
	bool aw_ok, w_ok;
	u64 t0, t1;//clk count at its first valid , at its response
	u32 got;
	int tag;
	bool irq;//the model's irq after it
};

struct bench
{
	VerilatedContext* ctx;
	Vcrl_board* v;
	tb_ddr3 ddr;
	tb_rng r;
	u32 stall;
	bool verbose;
	//ps , the next rising edge of each clock
	static const u64 PC = 10000, PH = 6734, PA = 40690;
	u64 tc = 0, th = 0, ta = 0, nclk = 0, nh = 0, na = 0;
	regs m;
	//the axi master : ops not yet offered , the one offered (req) , the one waiting for its response (rsp) , done
	std::deque<op> q;
	bool has_req = false, has_rsp = false;
	op req{}, rsp{};
	std::vector<op> done;
	bool bready = false, rready = false;
	bool in_rst = true;//the port is idle during the reset (the dut's outputs are don't care)
	u64 hole0 = 0, hole1 = 0;//clocks [hole0 , hole1) : waitrequest high
	u32 wait0 = 0;

	bench(const tb_ddr3::cfg& c, u64 seed, u32 st, bool vb) : ddr(c), r(seed), stall(st), verbose(vb), wait0(c.wait_pct)
	{
		ctx = new VerilatedContext;
		if (tb_argc)
			ctx->commandArgs(tb_argc, tb_argv);
		v = new Vcrl_board(ctx);
		//inputs at rest before the reset
		v->awvalid = v->wvalid = v->arvalid = v->bready = v->rready = 0;
		v->av_wait = 0;
		v->av_rv = 0;
		v->clk = v->clk_hdmi = v->clk_aud = 0;
		v->rst = v->rst_hdmi = v->rst_aud = 1;
		v->eval();
		//every domain >= 4 clocks of reset
		while (na < 6 || nclk < 40)
			step();
		v->rst = v->rst_hdmi = v->rst_aud = 0;
		in_rst = false;
	}
	virtual ~bench()
	{
		if (ddr.errs)
			FAIL("%llu ddr3 protocol errors\n", (unsigned long long)ddr.errs);
		v->final();
		delete v;
		delete ctx;
	}

	//video and audio samplers , set by the tests
	virtual void on_hdmi()
	{
	}
	virtual void on_aud()
	{
	}

	void axi_drive()
	{
		v->awvalid = has_req && req.wr && !req.aw_ok && req.aw_dly == 0;
		v->awaddr = req.a;
		v->awid = req.id;
		v->wvalid = has_req && req.wr && !req.w_ok && req.w_dly == 0;
		v->wdata = req.d;
		v->wstrb = req.strb;
		v->arvalid = has_req && !req.wr && !req.aw_ok && req.aw_dly == 0;
		v->araddr = req.a;
		v->arid = req.id;
		v->bready = bready;
		v->rready = rready;
	}
	//the edge's handshakes (pre-edge values) -> the master's next state
	void axi_post(bool haw, bool hw, bool har, bool hb, bool hr, u32 bid, u32 rid, u32 rdata)
	{
		if (has_req)
		{
			if (req.wr)
			{
				req.aw_ok |= haw;
				req.w_ok |= hw;
			}
			else
				req.aw_ok |= har;
			if (req.aw_dly)
				req.aw_dly--;
			if (req.w_dly)
				req.w_dly--;
		}
		if (hb || hr)
		{
			if (!has_rsp)
				FAIL("axi : a response w/o a request\n");
			else if (hb != rsp.wr)
				FAIL("axi : a %s response to a %s\n", hb ? "write" : "read", rsp.wr ? "write" : "read");
			else if ((hb ? bid : rid) != rsp.id)
				FAIL("axi : id 0x%X , expected 0x%X\n", hb ? bid : rid, rsp.id);
			else
			{
				rsp.t1 = nclk;
				if (hr)
				{
					rsp.got = rdata;
					if ((rdata & rsp.mask) != (rsp.exp & rsp.mask))
						FAIL("axi : read 0x%06X = 0x%08X , expected 0x%08X (mask 0x%08X)\n", rsp.a, rdata, rsp.exp,
						     rsp.mask);
				}
				if ((bool)(v->f2h_irq >> 1 & 1) != rsp.irq)
					FAIL("irq %u , expected %u after op at 0x%X\n", v->f2h_irq >> 1 & 1, rsp.irq, rsp.a);
				done.push_back(rsp);
			}
			has_rsp = false;
		}
		if (has_req && req.aw_ok && (!req.wr || req.w_ok))
		{
			if (has_rsp)
				FAIL("axi : a request taken while a response is pending\n");
			rsp = req;
			has_rsp = true;
			has_req = false;
		}
		if (!has_req && !q.empty() && !(stall && r.pct(stall)))
		{
			req = q.front();
			q.pop_front();
			req.aw_dly = stall ? r.u32n(4) : 0;
			req.w_dly = stall ? r.u32n(4) : 0;
			req.aw_ok = req.w_ok = false;
			req.t0 = nclk;
			has_req = true;
		}
		bready = !(stall && r.pct(stall));
		rready = !(stall && r.pct(stall));
	}

	//one clock event : the clocks that rise at the earliest next edge
	void step()
	{
		u64 t = tc < th ? tc : th;
		t = t < ta ? t : ta;
		bool c = tc == t, h = th == t, a = ta == t;
		tb_ddr3::out o;
		if (c && in_rst)
		{
			v->av_wait = 0;
			v->av_rv = 0;
		}
		else if (c)
		{
			ddr.c.wait_pct = nclk >= hole0 && nclk < hole1 ? 100 : wait0;
			ddr.pre(&o);
			v->av_wait = o.wait;
			v->av_rv = o.rv;
			for (int i = 0; i < 4; i++)
				v->av_rd_d[i] = o.rd[i];
			axi_drive();
		}
		v->clk = v->clk_hdmi = v->clk_aud = 0;
		v->eval();
		bool haw = 0, hw = 0, har = 0, hb = 0, hr = 0;
		u32 bid = 0, rid = 0, rdata = 0;
		if (c && !in_rst)
		{
			tb_ddr3::in i;
			i.rd = v->av_rd;
			i.wr = v->av_wr;
			i.a = v->av_a;
			i.n = v->av_n;
			for (int k = 0; k < 4; k++)
				i.wd[k] = v->av_wd[k];
			i.be = v->av_be;
			ddr.post(i);
			haw = v->awvalid && v->awready;
			hw = v->wvalid && v->wready;
			har = v->arvalid && v->arready;
			hb = v->bvalid && v->bready;
			hr = v->rvalid && v->rready;
			bid = v->bid;
			rid = v->rid;
			rdata = v->rdata;
		}
		v->clk = c;
		v->clk_hdmi = h;
		v->clk_aud = a;
		v->eval();
		if (c)
		{
			tc += PC;
			nclk++;
			axi_post(haw, hw, har, hb, hr, bid, rid, rdata);
		}
		if (h)
		{
			th += PH;
			nh++;
			on_hdmi();
		}
		if (a)
		{
			ta += PA;
			na++;
			on_aud();
		}
	}

	//enqueue ; the model's expectation at enqueue time (ops run in order)
	void wr(u32 a, u32 d, u8 strb = 0xF, int tag = 0)
	{
		op o{};
		o.wr = true;
		o.a = a;
		o.d = d;
		o.strb = strb;
		o.id = (u16)r.u32n(4096);
		o.tag = tag;
		m.wr(a, d, strb);
		o.irq = m.irq();
		q.push_back(o);
	}
	void rd(u32 a, int tag = 0)
	{
		op o{};
		o.a = a;
		o.id = (u16)r.u32n(4096);
		o.tag = tag;
		m.rd(a, &o.exp, &o.mask);
		o.irq = m.irq();
		q.push_back(o);
	}
	bool axi_idle() const
	{
		return q.empty() && !has_req && !has_rsp;
	}
	bool drain(u64 max = 2000000)
	{
		u64 t = nclk + max;
		while (!axi_idle() && nclk < t)
			step();
		if (!axi_idle())
			FAIL("axi : ops not done after %llu clocks\n", (unsigned long long)max);
		return axi_idle();
	}
	u32 rd_now(u32 a)
	{
		rd(a, 2);
		drain();
		return done.empty() ? 0 : done.back().got;
	}
};

//--lw
static void test_lw(const tb_ddr3::cfg& c, u64 seed, u32 iters, u32 stall, bool vb)
{
	bench b(c, seed, stall, vb);
	tb_rng& r = b.r;
	for (u32 i = 0; i < iters; i++)
	{
		u32 k = r.u32n(100), a;
		if (k < 45)
			a = r.u32n(64) * 4;
		else if (k < 80)
			a = 0x100 + r.u32n(8) * 4;
		else if (k < 88)
			a = 0x120 + r.u32n(56) * 4;
		else
			a = 0x200 + r.u32n((0x200000 - 0x200) / 4) * 4;
		bool w = r.pct(50);
		if (a == 0x110)//no pushes here (the audio test)
			w = false;
		if (w)
		{
			u32 d = (u32)r.next();
			if (a == 0x100)//scan out stays off
				d &= ~1u;
			b.wr(a, d, r.pct(10) ? (u8)r.u32n(15) : 0xF);
		}
		else
			b.rd(a);
		//a burst of ops back to back , then let it drain sometimes
		if (r.pct(5))
			b.drain();
	}
	b.drain();
	u32 n = 0;
	for (const op& o : b.done)
		n += !o.wr;
	printf("board_sim lw: %u ops (%u reads) , %llu clocks\n", (u32)b.done.size(), n, (unsigned long long)b.nclk);
}

//--irq
static void test_irq(const tb_ddr3::cfg& c, u64 seed, u32 stall, bool vb)
{
	bench b(c, seed, stall, vb);
	struct
	{
		u32 a, d;
		bool irq;
	} s[] = { { 0x02C, 1, false }, { 0x028, 1, false }, { 0x008, 0x10, true }, { 0x028, 2, false }, { 0x02C, 3, true }, { 0x008, 0x04, false }, { 0x008, 0x14, true }, { 0x028, 0, false } };
	for (auto& x : s)
	{
		b.wr(x.a, x.d);
		b.drain();
		for (int k = 0; k < 8; k++)
			b.step();
		if ((bool)(b.v->f2h_irq >> 1 & 1) != x.irq)
			FAIL("irq : %u after 0x%03X = 0x%X , expected %u\n", b.v->f2h_irq >> 1 & 1, x.a, x.d, x.irq);
	}
	//f2h_irq[0] : the raster's vsync
	u32 bad = 0;
	for (int k = 0; k < 20000; k++)
	{
		b.step();
		bad += (b.v->f2h_irq & 1) != b.v->hdmi_vs;
	}
	if (bad)
		FAIL("irq : f2h_irq[0] != vsync %u times\n", bad);
	printf("board_sim irq: %u steps\n", (u32)(sizeof(s) / sizeof(s[0])));
}

//--vi
struct vi_bench : bench
{
	u32 w, h, stride, xfb, gtop, frames;
	bool fwd, dbl;
	std::vector<u8> exp, out;//1920 x 1080 rgb : expected , the first checked frame as it came out
	//the raster as it comes out
	u32 hs_p = 0, vs_p = 0, de_p = 0, hrun = 0, hper = 0, x = 0, y = 0, run = 0, frame = 0;
	bool hs_seen = false, quiet = false;
	u64 px = 0, bad = 0, tbad = 0;
	bool active = false;

	vi_bench(const tb_ddr3::cfg& c, u64 seed, u32 st, bool vb) : bench(c, seed, st, vb)
	{
	}
	u64 phys(u32 g) const
	{
		return fwd ? (u64)gtop + g : (u64)gtop - 1 - g;
	}
	void tfail(const char* what, u32 n)
	{
		if (tbad++ < 10)
			fprintf(stderr, "FAIL: vi timing : %s %u (frame %u , line %u)\n", what, n, frame, y);
		fails++;
	}
	void on_hdmi() override
	{
		u32 hs = v->hdmi_hs, vs = v->hdmi_vs, de = v->hdmi_de;
		//hs : period 2200 , width 44
		hper++;
		if (hs)
			hrun++;
		if (hs && !hs_p)
		{
			if (hs_seen && hper != 2200)
				tfail("hs period", hper);
			hs_seen = true;
			hper = 0;
		}
		if (!hs && hs_p && hrun != 44)
			tfail("hs width", hrun);
		if (!hs)
			hrun = 0;
		//vs rises w/ hs ; a frame is 1080 de lines
		if (vs && !vs_p)
		{
			if (!(hs && !hs_p))
				tfail("vs not w/ hs", 0);
			if (frame && y != 1080)
				tfail("de lines", y);
			frame++;
			y = 0;
		}
		if (de)
		{
			if (frame >= 1 && frame <= frames)
			{
				const u8* e = &exp[(y * 1920 + x) * 3];
				u32 d = v->hdmi_d, er = e[0], eg = e[1], eb = e[2];
				u32 ev = er << 16 | eg << 8 | eb;
				if (frame == 1)
				{
					u8* o = &out[(y * 1920 + x) * 3];
					o[0] = (u8)(d >> 16);
					o[1] = (u8)(d >> 8);
					o[2] = (u8)d;
				}
				px++;
				if (d != ev && bad++ < 10 && !quiet)
					fprintf(stderr, "FAIL: vi : frame %u pixel %u,%u = 0x%06X , expected 0x%06X\n", frame, x, y, d,
					        ev);
			}
			x++;
		}
		if (!de && de_p)
		{
			if (x != 1920)
				tfail("de run", x);
			x = 0;
			y++;
		}
		hs_p = hs;
		vs_p = vs;
		de_p = de;
	}
};

static void test_vi(const tb_ddr3::cfg& c, u64 seed, u32 stall, bool vb, u32 w, u32 h, bool fwd, bool dbl, u32 stride,
                    u32 frames, const char* dump, bool urun, u64 hole_at, u64 hole_n,
                    const std::vector<u8>* img = 0, u32 img_pa = 0)
{
	vi_bench b(c, seed, stall, vb);
	b.hole0 = hole_at;
	b.hole1 = hole_at + hole_n;
	tb_rng& r = b.r;
	b.w = w;
	b.h = h;
	b.fwd = fwd;
	b.dbl = dbl;
	b.frames = frames;
	b.quiet = urun;
	if (!stride)
		stride = (w * 2 + 31) & ~31u;
	b.stride = stride;
	b.gtop = fwd ? 0x34000000 : 0x35800000;
	u32 sz = h * stride + 64;
	b.xfb = img ? img_pa : r.u32n((0x1800000 - sz) / 32) * 32;
	//the xfb's bytes (and a margin : whole guest lines past the last pixel are fetched)
	std::vector<u8> g(sz);
	for (u32 i = 0; i < sz; i++)
		g[i] = img && i < img->size() ? (*img)[i] : (u8)r.next();
	for (u32 i = 0; i < sz; i++)
		b.ddr.wr(b.phys(b.xfb + i), &g[i], 1);
	//the expected screen
	u32 wc = w > 640 ? 640 : w & ~1u, oh = dbl ? 4 * h : 2 * h;
	if (oh > 1080)
		oh = 1080;
	u32 x0 = 960 - wc, y0 = (1080 - oh) / 2;
	b.exp.assign(1920 * 1080 * 3, 0);
	b.out.assign(1920 * 1080 * 3, 0);
	for (u32 yy = y0; yy < y0 + oh; yy++)
		for (u32 xx = x0; xx < x0 + 2 * wc; xx++)
		{
			u32 sx = (xx - x0) >> 1, sy = (yy - y0) >> (dbl ? 2 : 1);
			const u8* p = &g[sy * stride + (sx & ~1u) * 2];
			board_yuv_rgb(sx & 1 ? p[2] : p[0], p[1], p[3], &b.exp[(yy * 1920 + xx) * 3]);
		}
	//as the arm : the core's guest translation , then the vi
	b.wr(0x030, b.gtop);
	b.wr(0x008, fwd ? 4 : 0);
	b.wr(0x104, b.xfb);
	b.wr(0x108, h << 16 | w);
	b.wr(0x10C, stride);
	b.wr(0x100, 1 | (dbl ? 2 : 0));
	b.drain();
	u64 lim = (u64)(frames + 2) * 2475000 + 100000;
	while (b.frame <= frames && b.nh < lim)
		b.step();
	if (b.frame <= frames)
		FAIL("vi : %u frames after %llu clk_hdmi clocks\n", b.frame, (unsigned long long)b.nh);
	//another board register read first : only VI_STATUS's read clears the bit
	b.rd(0x100);
	u32 st = b.rd_now(0x114);
	if (urun && !b.bad)
		FAIL("vi : no wrong pixel w/ the slow port\n");
	//a hole : the lines after it are right again (a lost request steps the offset over its line)
	if (hole_n && b.bad > (u64)frames * 1920 * 1080 / 20)
		FAIL("vi : %llu wrong pixels : no recovery after the hole\n", (unsigned long long)b.bad);
	if ((st >> 16 & 1) != urun)
		FAIL("vi : underrun %u , expected %u (VI_STATUS 0x%08X)\n", st >> 16 & 1, urun, st);
	//scan out off (from the next frame) , then the sticky bit is cleared by a read
	if (urun)
	{
		b.wr(0x100, 0);
		b.drain();
		u64 t = b.nh + 2475000 + 300000;
		while (b.nh < t)
			b.step();
		b.rd_now(0x114);
		if (b.rd_now(0x114) >> 16 & 1)
			FAIL("vi : underrun not cleared by the read\n");
	}
	if ((st & 0x7FF) >= 1125)
		FAIL("vi : VI_STATUS line %u\n", st & 0x7FF);
	if (b.px != (u64)frames * 1920 * 1080)
		FAIL("vi : %llu pixels checked , expected %llu\n", (unsigned long long)b.px,
		     (unsigned long long)frames * 1920 * 1080);
	if (!urun)
		fails += (u32)b.bad;
	if (dump)
	{
		FILE* f = fopen(dump, "wb");
		if (f)
		{
			fprintf(f, "P6\n1920 1080\n255\n");
			fwrite(b.out.data(), 1, b.out.size(), f);
			fclose(f);
		}
	}
	printf("board_sim vi %u:%u:%u:%u:%u: %llu pixels , %llu mismatches , %llu clk_hdmi clocks , ddr3 %llu beats , "
	       "longest wait %u\n",
	       w, h, fwd, dbl, stride, (unsigned long long)b.px, (unsigned long long)b.bad, (unsigned long long)b.nh,
	       (unsigned long long)b.ddr.rd_beats, b.ddr.wait_max);
}

//--aud
struct aud_bench : bench
{
	std::vector<u32> got;
	u32 sclk_p = 0, lr_p = 0, k = 0, sh = 0, left = 0;
	aud_bench(const tb_ddr3::cfg& c, u64 seed, u32 st, bool vb) : bench(c, seed, st, vb)
	{
	}
	//i2s : sampled on sclk's rising edge ; a word's msb the second bit after an lrclk edge , 16 bits
	void on_aud() override
	{
		u32 s = v->i2s_sclk, lr = v->i2s_lrclk;
		if (s && !sclk_p)
		{
			if (lr != lr_p)
				k = 0;
			else
				k++;
			if (k >= 1 && k <= 16)
				sh = (sh << 1 | v->i2s_d) & 0xFFFF;
			if (k == 16)
			{
				if (!lr)
					left = sh;
				else
					got.push_back(sh << 16 | left);
			}
			lr_p = lr;
		}
		sclk_p = s;
	}
};

static void test_aud(const tb_ddr3::cfg& c, u64 seed, u32 stall, bool vb, u32 n)
{
	aud_bench b(c, seed, stall, vb);
	tb_rng& r = b.r;
	std::vector<u32> s(n);
	for (u32 i = 0; i < n; i++)
	{
		do
			s[i] = (u32)r.next();
		while (!s[i] || (i && s[i] == s[i - 1]));
		b.wr(0x110, s[i], 0xF, 1);
	}
	b.drain(1000000000);
	//the writes to the full fifo waited for a pop (about 2083 clocks a sample)
	u64 longest = 0;
	for (const op& o : b.done)
		if (o.wr && o.t1 - o.t0 > longest)
			longest = o.t1 - o.t0;
	if (n > 2100 && longest < 1000)
		FAIL("aud : the longest push took %llu clocks : no wait on the full fifo\n", (unsigned long long)longest);
	u32 lvl = b.rd_now(0x110);
	if (lvl > 2048 || (n > 2100 && lvl < 2040))
		FAIL("aud : level %u\n", lvl);
	//the samples out of i2s : the silence (0) , then every sample once , in order ; the fifo drained
	u64 lim = b.nclk + (u64)(n + 8) * 2084;
	while (b.got.size() < (size_t)n + 4 && b.nclk < lim)
		b.step();
	size_t i = 0;
	while (i < b.got.size() && !b.got[i])
		i++;
	u32 ok = 0;
	for (u32 j = 0; j < n; j++, i++)
	{
		if (i >= b.got.size())
		{
			FAIL("aud : %u of %u samples out\n", j, n);
			break;
		}
		if (b.got[i] != s[j])
		{
			FAIL("aud : sample %u = 0x%08X , expected 0x%08X\n", j, b.got[i], s[j]);
			break;
		}
		ok++;
	}
	//empty : the last sample repeats
	for (; i < b.got.size(); i++)
		if (b.got[i] != s[n - 1])
		{
			FAIL("aud : after the last sample 0x%08X , expected a repeat of 0x%08X\n", b.got[i], s[n - 1]);
			break;
		}
	lvl = b.rd_now(0x110);
	if (lvl)
		FAIL("aud : level %u after the drain\n", lvl);
	printf("board_sim aud: %u samples pushed , %u out in order , longest push %llu clocks , level %u\n", n, ok,
	       (unsigned long long)longest, lvl);
}

//the last xfb copy of a golden vector file : guest pa , bytes , stride
static bool xfb_load(const char* path, std::vector<u8>* img, u32* pa, u32* stride)
{
	gold_file g;
	if (!gold_open(&g, path))
	{
		gold_open_err(&g, "board_sim", path);
		return false;
	}
	gold_rec r;
	u32 st = 0, cpa = 0;
	std::vector<u8> c;
	bool got = false;
	while (gold_next(&g, &r))
	{
		if (r.type == GV_CMD && r.n && r.w[0] >> 24 == 0x30)
			for (u32 i = 1; i < r.n; i++)
				if (r.w[i] >> 24 == 0x4D)
					st = (r.w[i] & 0x3FF) << 5;
		if (r.type == GV_CHECK_RAM && r.n >= 2)
		{
			cpa = r.w[0];
			c.assign(r.b + 8, r.b + 8 + r.w[1]);
		}
		if (r.type == GV_CMD && r.n && r.w[0] >> 24 == 0x03 && (r.w[0] >> 16 & GV_MARK_EOF) && !c.empty() && st)
		{
			*img = c;
			*pa = cpa;
			*stride = st;
			got = true;
		}
	}
	gold_close(&g);
	return got;
}

int main(int argc, char** argv)
{
	Verilated::commandArgs(argc, argv);
	u64 seed = 1;
	u32 iters = 3000, stall = 25, frames = 1, aud_n = 0, lat0 = 40, lat1 = 80, wt = 0;
	bool vb = false, lw = false, irq = false, any = false, urun = false;
	unsigned long long hole_at = 0, hole_n = 0;
	const char* dump = 0;
	const char* xfbf = 0;
	struct vic
	{
		u32 w, h, fwd, dbl, stride;
	};
	std::vector<vic> vis;
	for (int i = 1; i < argc; i++)
	{
		if (!strcmp(argv[i], "-v"))
			vb = true;
		else if (!strcmp(argv[i], "--lw"))
			lw = any = true;
		else if (!strcmp(argv[i], "--irq"))
			irq = any = true;
		else if (!strcmp(argv[i], "--urun"))
			urun = true;
		else if (i + 1 < argc && !strcmp(argv[i], "--hole"))
		{
			if (sscanf(argv[++i], "%llu:%llu", &hole_at, &hole_n) != 2)
				return fprintf(stderr, "--hole at:n\n"), 2;
		}
		else if (i + 1 < argc && !strcmp(argv[i], "--vi"))
		{
			vic c{};
			if (sscanf(argv[++i], "%u:%u:%u:%u:%u", &c.w, &c.h, &c.fwd, &c.dbl, &c.stride) < 4)
				return fprintf(stderr, "--vi w:h:fwd:dbl[:stride]\n"), 2;
			vis.push_back(c);
			any = true;
		}
		else if (i + 1 < argc && !strcmp(argv[i], "--aud"))
		{
			aud_n = (u32)strtoul(argv[++i], 0, 0);
			any = true;
		}
		else if (i + 1 < argc && !strcmp(argv[i], "--seed"))
			seed = strtoull(argv[++i], 0, 0);
		else if (i + 1 < argc && !strcmp(argv[i], "--iters"))
			iters = (u32)strtoul(argv[++i], 0, 0);
		else if (i + 1 < argc && !strcmp(argv[i], "--stall"))
			stall = (u32)strtoul(argv[++i], 0, 0);
		else if (i + 1 < argc && !strcmp(argv[i], "--frames"))
			frames = (u32)strtoul(argv[++i], 0, 0);
		else if (i + 1 < argc && !strcmp(argv[i], "--lat"))
		{
			if (sscanf(argv[++i], "%u:%u", &lat0, &lat1) != 2)
				return fprintf(stderr, "--lat a:b\n"), 2;
		}
		else if (i + 1 < argc && !strcmp(argv[i], "--wait"))
			wt = (u32)strtoul(argv[++i], 0, 0);
		else if (i + 1 < argc && !strcmp(argv[i], "--xfb"))
		{
			xfbf = argv[++i];
			any = true;
		}
		else if (i + 1 < argc && !strcmp(argv[i], "--dump"))
			dump = argv[++i];
		else if (!strncmp(argv[i], "+verilator+", 11))
		{
			tb_argc = argc;
			tb_argv = argv;
		}
		else
			return fprintf(stderr, "usage: see board_tb.cpp\n"), 2;
	}
	if (!any)
	{
		lw = irq = true;
		aud_n = 2200;
		vis.push_back({ 640, 480, 0, 0, 0 });
	}
	tb_ddr3::cfg c;
	c.lat_min = lat0;
	c.lat_max = lat1;
	c.wait_pct = wt;
	c.seed = seed;
	std::string what;
	if (lw)
	{
		test_lw(c, seed, iters, stall, vb);
		what += " lw";
	}
	if (irq)
	{
		test_irq(c, seed, stall, vb);
		what += " irq";
	}
	for (const vic& x : vis)
	{
		test_vi(c, seed, stall, vb, x.w, x.h, x.fwd, x.dbl, x.stride, frames, dump, urun, hole_at, hole_n);
		what += " vi";
	}
	if (xfbf)
	{
		std::vector<u8> img;
		u32 pa = 0, st = 0;
		if (!xfb_load(xfbf, &img, &pa, &st))
			FAIL("xfb : no xfb copy in %s\n", xfbf);
		else
		{
			u32 w = st / 2 > 640 ? 640 : st / 2, h = (u32)img.size() / st;
			printf("board_sim xfb: pa 0x%X , %u bytes , stride %u : %ux%u\n", pa, (u32)img.size(), st, w, h);
			test_vi(c, seed, stall, vb, w, h, false, false, st, frames, dump, false, 0, 0, &img, pa);
			test_vi(c, seed, stall, vb, w, h, true, h <= 288, st, frames, 0, false, 0, 0, &img, pa);
		}
		what += " xfb";
	}
	if (aud_n)
	{
		test_aud(c, seed, stall, vb, aud_n);
		what += " aud";
	}
	printf("board_sim:%s : %u failures\n", what.c_str(), fails);
	return fails != 0;
}
