//board_sim [--lw] [--vi w:h:fwd:dbl[:stride]] [--aud n] [--irq] [--seed s] [--iters n] [--stall p] [--lat a:b]
//          [--wait p] [--frames n] [--dump f.ppm] [--urun] [--hole at:n] [--wchg] [--restart]
//          [--band] [--scan 1|3] [--fields] [--480p | --576p] [--trim h:v] [--switch n] [--totals n] [--lock n] [-v] [+verilator+...] :
//the board (fpga/rtl/board , docs/fpga/RTL.md
//6.14) , crl_board w/ CORE_STUB (crl_board_cstub) and its three clocks (100 , 148.5 , 24.576 MHz) , the ddr3 model
//(tb_ddr3.h) on the f2sdram port . w/o a test flag every test runs :
//  --lw   an axi-3 master on the lightweight bridge : random single beats and bursts (2 - 16 beats , the address up
//         4 a beat ; rlast) (aw and w in either order w/ random gaps ,
//         the next request offered while a response is pending , random bready / rready) over the core's window
//         (the stub's echo , its wait states and read latency) , the board's registers , the reserved and the
//         outside offsets , partial writes ; every read against a c model of the registers , irq after each op
//  --vi   a random xfb in guest ram (GUEST_FWD 0 : reversed below GUEST_TOP , 1 : forward) , VI_* programmed , the
//         output raster checked for --frames frames after the first (2475000 clk_hdmi clocks each) : the syncs'
//         timing (periods , widths and porches) and every active pixel against board_yuv_rgb of the xfb (the window) or black (the borders) ;
//         VI_STATUS : no underrun (--urun : a ddr3 too slow for the vi , the underrun must be flagged and some pixels
//         wrong ; --hole at:n : the port waits from clock at for n clocks , a few lines late , flagged , then
//         clean frames flag nothing)
//  --wchg     VI_SIZE's width changed between the raster's frame latch and the fetch's first request
//  --restart  VI_XFB moved , then frame 2's line 0 request dropped : line 1 restarts the frame at the new xfb
//  --scan 1|3 w/ --vi : alternating fields (VI_XFB bits 0-1) , the xfb the upper (1) or the lower (3) field : its lines lit
//         on their own places , the other field's black
//  --fields   two xfbs , an upper and a lower field , VI_XFB written at random lines from the raster's latch (line
//         1080) to past the frame's first request , and mid picture : every frame all of one field w/ its own lines lit
//  --aud  n samples pushed through AUDIO_DATA (past 2048 : the writes to the full fifo wait , checked) , the i2s
//         pins decoded : the samples in order after the silence ; the fill level read back
//  --xfb f.ngv  as --vi w/ a homebrew frame : the last xfb copy of golden vectors (its CHECK_RAM before an end of
//         frame MARK , the width and lines from the COPY's stride) , recorded at test time
//  --irq  IRQ_EN / IRQ_MASK / IRQ_STATUS through the stub -> f2h_irq[1] ; f2h_irq[0] is the raster's vsync
//  --band w/ --vi : the stats band on too (VI_BAND , VI_CTRL bit 2) : a random 640 x 30 yuyv band at 0x30080000 , the
//         output's lines 0-59 its lines 2x each way at x 320-1599 , black around it , over the xfb where they meet
//  --480p  the vi tests w/ the output in 480p (HDMI_MODE 1 , asked before the vi is set up) : clk_hdmi 27 MHz , 858 x 525 ,
//         the syncs negative ; the xfb 1:1 , the band 640 x 30 at x 40-679
//  --576p  as --480p w/ 864 x 625 (HDMI_MODE 5) . --trim h:v  the totals h pixels and v lines off the standard's
//  --totals n  480p and 576p , the totals changed n times each while a picture is shown : anywhere in the frame , around the
//         raster's latch , a few times in one frame : each frame has one pair of totals from its line 0 to its last , the one
//         asked at the latch , nothing else moves , every pixel right , no underrun , no line or vsync missing
//  --lock n  AUD_CNT and AUD_VS against lrclk's falling edges on the pins , over n random mode switches , changes of the
//         totals and core clock switches (its reset , clk stopped 0.5 us , 100 / 140 MHz) , the sound's queue full or dry ;
//         then whole frames of each mode in samples (BOARD_DSP : the counter set near its end first)
//  --switch n  the mode changed n times at random places of the frame , some again in the middle of a switch , through
//         crl_de10_csw and crl_de10_adv as crl_de10 has them (a model of the clock control block , both pll outputs at
//         random phases) : no clock or reset edge that shouldn't be , the registers go on , and what comes after a switch is a
//         whole frame of that mode w/ every pixel right and no underrun
//  --k15 60|50 w/ --vi w:h:fwd:dx  15 kHz : 480i (--trim h:1 and the other odd ones : 240p , progressive) , 576i / 288p ; w , h a field's , dx pixels
//         right of the middle ; --two the two fields in two buffers , else lines of one ; --csync composite sync ; --band ; every pin
//         at every clock against CEA-861's figures , VI_STATUS's field
//  --k15fields n , --k15safe n , --k15totals n  the two fields' addresses ; nothing but 15 kHz from load to unload ; 480i <-> 240p , rates
//  --avlock n  nullGC's lock of the picture to the game's fields (cb_sync.cpp) by the registers , n fields
//clk_hdmi is always behind that switch here , whatever the test
//the summary line : board_sim: <tests> : n failures
#include "Vcrl_board.h"
#ifdef BOARD_DSP
#include "Vcrl_board___024root.h"
#endif
#include "Vcrl_de10_adv.h"
#include "Vcrl_de10_csw.h"
#include "board_vi.h"
#include "gc/gx/clipper/cb_sync.h"
#include "gold_read.h"
#include "tb.h"
#include "tb_ddr3.h"
#include <array>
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

//BOARD_DSP : crl_board w/ the audio dsp's registers (DSP_KHZ) , the dsp's side of them the bench's (dsp_side)
#ifdef BOARD_DSP
#define DSP_ON 1
#else
#define DSP_ON 0
#endif

//the c model of the register window (crl_board_lw , crl_board_cstub)
struct regs
{
	u32 ctrl = 0, xfb = 0, size = 0, stride = 0, clk = 0, band = 0, hdmi = 0;
	u32 e = 0, ist = 0, imk = 0, gtop = 0;
	bool ien = false, fwd = false, von = false;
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
			ctrl = d & 7, von |= ctrl != 0;
		else if (a == 0x118)
			clk = d & 1;
		else if (a == 0x128)
			band = d & ~31u;
		else if (a == 0x134)
			hdmi = (d & 0x7F01) | (d & 1 ? d & 12 : 0), von = !(d >> 15 & 1);
		else if (a == 0x104)
			xfb = d & 4 ? xfb : d & ~0x1Cu;
		else if (a == 0x108)
			size = d & 0x03FFFFFF;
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
			*v = 0, *m = ~0x117FFu;
		else if (a == 0x118)//the sequencer is the bench's loop back : the clock asked runs
			*v = clk | clk << 4;
		else if (a == 0x11C)
			*v = 3;
		else if (a == 0x120)
			*v = 75000;
		else if (a == 0x124)
			*v = 105000;
		else if (a == 0x128)
			*v = band;
		else if (a == 0x12C)
			*v = DSP_ON | 0x3E;
		else if (a == 0x130)
			*v = DSP_ON ? 90000 : 0;
		else if (a == 0x134)//switching , the mode running : --switch
			*v = hdmi | (von ? 0 : 0x8000), *m = ~0xD2u;
		else if (a == 0x138 || a == 0x13C)//the sound's frames : --lock
			*v = 0, *m = 0;
		else if (DSP_ON && a == 0x150)
			*v = 0xA5;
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
	u32 len, wn, rn;//a burst : len + 1 beats (the address up 4 a beat) , w beats given , r beats taken
	u32 bd[16], be[16], bm[16];//each beat's data (writes) , expected value and mask (reads)
	u32 aw_dly, w_dly;//clocks before each valid
	bool aw_ok, w_ok;
	u64 t0, t1;//clk count at its first valid , at its response
	u32 got;
	int tag;
	bool irq;//the model's irq after it
};

//the output's modes (CEA-861 : 1080p60 vic 16 , 480p59.94 vic 2 / 3 , 576p50 vic 17 / 18) : active , front porch , sync , back porch ; the
//syncs' polarity ; clk_hdmi's period in ps
struct vmode
{
	u32 ha, hfp, hsy, hbp, va, vfp, vsy, vbp, neg;
	u64 ps;
	u32 ht() const
	{
		return ha + hfp + hsy + hbp;
	}
	u32 vt() const
	{
		return va + vfp + vsy + vbp;
	}
	u64 frame() const
	{
		return (u64)ht() * vt();
	}
	u64 px() const
	{
		return (u64)ha * va;
	}
};
//(the last two : 15 kHz , a field as k15_bench has it ; their clock is what counts)
static const vmode VM[5] = { { 1920, 88, 44, 148, 1080, 4, 5, 36, 0, 6734 }, { 720, 16, 62, 60, 480, 9, 6, 30, 1, 37037 }, { 720, 12, 64, 68, 576, 5, 5, 39, 1, 37037 }, { 1440, 38, 124, 114, 240, 4, 3, 15, 1, 37037 }, { 1440, 24, 126, 138, 288, 2, 3, 19, 1, 37037 } };
//as HDMI_MODE has them , as crl_de10_csw's select (its bits 4 and 6) does
static const u32 VM_REG[5] = { 0, 1, 5, 9, 13 };
static u32 vm_of(u32 sel)
{
	return sel & 4 ? 3 + (sel >> 1 & 1) : sel == 3 ? 2
	                                               : sel & 1;
}

struct bench
{
	VerilatedContext* ctx;
	Vcrl_board* v;
	tb_ddr3 ddr;
	tb_rng r;
	u32 stall;
	bool verbose;
	//ps , the next rising edge of each clock
	static const u64 PA = 40690, PV = 20000;
	u64 PC = 10000;
	//clk's switch (--lock) : stopped till tc , the core's reset for a while after it
	u32 rcore = 0;
	u64 tc = 0, th = 0, ta = 0, nclk = 0, nh = 0, na = 0;
	//clk_hdmi's switch as crl_de10 has it : its sequencer and the ADV7513's setup on FPGA_CLK1_50 (tv) ; the clock control
	//block : the pll output selected (its next rising edge th , falling tf) , the clkena's register (gen , on the falling
	//edge) ; crl_board_rsync (rs , rn , rr)
	Vcrl_de10_csw* cs;
	Vcrl_de10_adv* ad;
	u64 tv = 0, tf = ~0ull;
	bool gen = true;
	u32 rs = 0, rn = 0, rr = 0, nsw = 0;
	regs m;
	//the axi master : ops not yet offered , the one offered (req) , the one waiting for its response (rsp) , done
	std::deque<op> q;
	bool has_req = false, has_rsp = false;
	op req{}, rsp{};
	std::vector<op> done;
	bool bready = false, rready = false;
	bool in_rst = true;//the port is idle during the reset (the dut's outputs are don't care)
	//the dsp's registers : the accesses that must come , in order , each once ; its answer
	struct dacc
	{
		bool we;
		u32 a, d, q;
	};
	std::deque<dacc> dq;
	u32 d_dly = 0;
	bool d_on = false;
	u64 hole0 = 0, hole1 = 0;//clocks [hole0 , hole1) : waitrequest high
	u32 wait0 = 0, nvs = 0;

	bench(const tb_ddr3::cfg& c, u64 seed, u32 st, bool vb) : ddr(c), r(seed), stall(st), verbose(vb), wait0(c.wait_pct)
	{
		ctx = new VerilatedContext;
		if (tb_argc)
			ctx->commandArgs(tb_argc, tb_argv);
		v = new Vcrl_board(ctx);
		cs = new Vcrl_de10_csw(ctx);
		ad = new Vcrl_de10_adv(ctx);
		cs->clk = ad->clk = 0;
		cs->sel_a = cs->quiet_a = 0;
		ad->rst = 1;
		ad->mode = ad->sw = ad->en_a = ad->prog_a = 0;
		cs->eval();
		ad->eval();
		tv = 1 + seed * 7919 % PV;
		v->vid_busy = v->vid_cur = 0;
		//inputs at rest before the reset
		v->awvalid = v->wvalid = v->arvalid = v->bready = v->rready = 0;
		v->av_wait = 0;
		v->av_rv = 0;
		v->clk = v->clk_hdmi = v->clk_aud = 0;
		v->rst = v->rst_core = v->rst_hdmi = v->rst_aud = 1;
		v->clk_busy = v->clk_cur = 0;
		v->dsp_ack = v->dsp_irq = 0;
		v->dsp_q = 0;
		v->dsp_st = 0xA5;
		v->eval();
		//every domain >= 4 clocks of reset
		while (na < 6 || nclk < 40)
			step();
		v->rst = v->rst_core = v->rst_hdmi = v->rst_aud = 0;
		ad->rst = 0;
		in_rst = false;
	}
	virtual ~bench()
	{
		if (ddr.errs)
			FAIL("%llu ddr3 protocol errors\n", (unsigned long long)ddr.errs);
		v->final();
		cs->final();
		ad->final();
		delete v;
		delete cs;
		delete ad;
		delete ctx;
	}

	//CLK's select : the clock asked runs at once
	virtual void on_clk()
	{
		v->clk_cur = v->clk_sel;
	}
	//the raster starts over in the mode that runs now
	virtual void on_mode()
	{
	}
	virtual void on_i2c()
	{
	}
	//FPGA_CLK1_50's edge
	void vsw_edge()
	{
		u32 sel = cs->sel;
		cs->sel_a = v->vid_sel;
		cs->quiet_a = ad->off;
		ad->sw = cs->rq;
		ad->en_a = v->vid_en;
		ad->prog_a = v->vid_prog;
		ad->mode = cs->sel;
		cs->clk = ad->clk = 0;
		cs->eval();
		ad->eval();
		cs->clk = ad->clk = 1;
		cs->eval();
		ad->eval();
		if (cs->sel != sel)
		{
			if (gen)
				FAIL("switch : the clock selected moved w/ the gate open\n");
			if (!v->rst_hdmi)
				FAIL("switch : the clock selected moved w/ the raster running\n");
			if (!ad->off)
				FAIL("switch : the clock selected moved w/ the ADV7513 up\n");
			nsw++;
			//the other output , at any phase (480p <-> 576p : the same one)
			if ((cs->sel ^ sel) & 1)
			{
				th = tv + 1 + r.u32n((u32)vm().ps);
				tf = ~0ull;
			}
		}
		v->vid_busy = cs->busy;
		v->vid_cur = cs->sel;
		tv += PV;
		on_i2c();
	}
	const vmode& vm() const
	{
		return VM[vm_of(cs->sel)];
	}
	//no switch asked , none running , the raster out of its reset
	bool settled() const
	{
		return !cs->busy && cs->sel == v->vid_sel && !v->rst_hdmi && !cs->rq;
	}
	void mode(u32 mi, bool wait = true)
	{
		const u32 m = VM_REG[mi];
		const bool sw = settled() && vm_of(cs->sel) != mi;
		wr(0x134, m | (this->m.hdmi & 0x7F00));
		drain();
		//(switching from the first read on , before the sequencer says so)
		if (sw && !(rd_now(0x134) & 2))
			FAIL("switch : HDMI_MODE 0x%X right after the write\n", done.back().got);
		//the sequencer sees it
		for (u32 k = 0; k < 40; k++)
			step();
		//a write lands , then : 2 I2C writes at most (0.6 ms) , the sequencer
		u64 t = nclk + 100000;
		while (wait && !settled() && nclk < t)
			step();
		if (wait && (!settled() || vm_of(cs->sel) != mi))
			FAIL("switch : mode %u not running after 1 ms\n", mi);
		//(HDMI_MODE says so : bit 1 off , bits 4 and 6)
		if (wait && (rd_now(0x134) & 0xFF) != (m | m << 4))
			FAIL("switch : HDMI_MODE 0x%X , expected 0x%X\n", done.back().got, m | m << 4);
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
		v->awlen = req.len;
		v->wvalid = has_req && req.wr && !req.w_ok && req.w_dly == 0;
		v->wdata = req.bd[req.wn & 15];
		v->wstrb = req.strb;
		v->arvalid = has_req && !req.wr && !req.aw_ok && req.aw_dly == 0;
		v->araddr = req.a;
		v->arlen = req.len;
		v->arid = req.id;
		v->bready = bready;
		v->rready = rready;
	}
	//the edge's handshakes (pre-edge values) -> the master's next state
	void axi_post(bool haw, bool hw, bool har, bool hb, bool hr, u32 bid, u32 rid, u32 rdata, bool rlast)
	{
		if (has_req)
		{
			if (req.wr)
			{
				req.aw_ok |= haw;
				if (hw && ++req.wn > req.len)
					req.w_ok = true;
				else if (hw && stall)
					req.w_dly = r.u32n(4);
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
				bool last = true;
				if (hr)
				{
					u32 k = rsp.rn++;
					last = k >= rsp.len;
					if (!k)
						rsp.got = rdata;
					if (rlast != last)
						FAIL("axi : rlast %u on beat %u of %u\n", rlast, k, rsp.len + 1);
					if ((rdata & rsp.bm[k & 15]) != (rsp.be[k & 15] & rsp.bm[k & 15]))
						FAIL("axi : read 0x%06X = 0x%08X , expected 0x%08X (mask 0x%08X)\n", rsp.a + 4 * k, rdata,
						     rsp.be[k & 15], rsp.bm[k & 15]);
				}
				if (last)
				{
					if ((bool)(v->f2h_irq >> 1 & 1) != rsp.irq)
						FAIL("irq %u , expected %u after op at 0x%X\n", v->f2h_irq >> 1 & 1, rsp.irq, rsp.a);
					done.push_back(rsp);
				}
				else
					hb = hr = false;
			}
			if (hb || hr)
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
			req.wn = req.rn = 0;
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
		if (tv <= t || tf <= t)
		{
			//between the others' edges : the clkena's register , the 50 MHz clock
			if (tf <= tv)
			{
				gen = cs->ena;
				tf = ~0ull;
			}
			else
				vsw_edge();
			return;
		}
		bool c = tc == t, h = th == t, a = ta == t, hs = h;
		if (h)
		{
			tf = th + vm().ps / 2;
			h = gen;
		}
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
			v->eval();
			dsp_side();
		}
		on_clk();
		v->clk = v->clk_hdmi = v->clk_aud = 0;
		v->eval();
		bool haw = 0, hw = 0, har = 0, hb = 0, hr = 0;
		u32 bid = 0, rid = 0, rdata = 0;
		bool rlast = false;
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
			rlast = v->rlast;
		}
		if (h && !in_rst)
			v->rst_hdmi = rr;
		v->clk = c;
		v->clk_hdmi = h;
		v->clk_aud = a;
		v->eval();
		if (c)
		{
			tc += PC;
			nclk++;
			axi_post(haw, hw, har, hb, hr, bid, rid, rdata, rlast);
		}
		if (hs)
			th += vm().ps;
		if (h)
		{
			nh++;
			if (!v->rst_hdmi)
				on_hdmi();
			else if (!in_rst)
			{
				if (v->f2h_irq & 1)
					nvs++;
				else
					nvs = 0;
				if (nvs > 2)
					FAIL("switch : the vsync interrupt up in the raster's reset\n");
				on_mode();
			}
			//crl_board_rsync
			u32 s1 = rs >> 1 & 1;
			rr = s1 || rn;
			rn = s1 ? 15 : rn ? rn - 1
			                  : 0;
			rs = rs << 1 | cs->rq;
		}
		if (a)
		{
			ta += PA;
			na++;
			on_aud();
		}
	}

	static bool dsp_at(u32 a)
	{
		return DSP_ON && a >= 0x140 && a < 0x200 && a != 0x150;
	}
	//register a of the dsp's (docs/fpga/DSP.md 9) , an access more it must see ; what it answers
	u32 dsp_exp(bool we, u32 a, u32 d)
	{
		u32 n = a >> 2 & 31;
		dacc x = { we, a >= 0x180 ? 7 : n & 15, we ? d : n, (u32)r.next() };
		dq.push_back(x);
		return x.q;
	}
	//the dsp's side , before the edge : held as it is till the answer , then gone for a clock at least
	void dsp_side()
	{
		if (v->dsp_ack)
		{
			v->dsp_ack = 0;
			return;
		}
		if (!v->dsp_v)
		{
			if (d_on)
				FAIL("dsp : a request dropped\n");
			return;
		}
		if (!d_on)
		{
			d_on = true;
			d_dly = r.u32n(12);
		}
		if (dq.empty())
		{
			FAIL("dsp : an access nobody made (%u at %u)\n", v->dsp_we, v->dsp_a);
			return;
		}
		dacc x = dq.front();
		if (v->dsp_we != x.we || v->dsp_a != x.a || (v->dsp_d != x.d && (x.we || x.a == 7)))
			FAIL("dsp : access %u %u %08X , expected %u %u %08X\n", v->dsp_we, v->dsp_a, v->dsp_d, x.we, x.a, x.d);
		if (d_dly)
		{
			d_dly--;
			return;
		}
		v->dsp_ack = 1;
		v->dsp_q = x.q;
		dq.pop_front();
		d_on = false;
	}

	//enqueue ; the model's expectation at enqueue time (ops run in order) ; a burst : n beats from d[] (len n - 1)
	void wr(u32 a, u32 d, u8 strb = 0xF, int tag = 0, u32 n = 1, const u32* bd = 0)
	{
		op o{};
		o.wr = true;
		o.a = a;
		o.d = d;
		o.strb = strb;
		o.id = (u16)r.u32n(4096);
		o.tag = tag;
		o.len = n - 1;
		for (u32 k = 0; k < n; k++)
		{
			o.bd[k] = bd ? bd[k] : d;
			m.wr(a + 4 * k, o.bd[k], strb);
			if (dsp_at(a + 4 * k) && strb == 0xF)
				dsp_exp(true, a + 4 * k, o.bd[k]);
		}
		o.irq = m.irq();
		q.push_back(o);
	}
	void rd(u32 a, int tag = 0, u32 n = 1)
	{
		op o{};
		o.a = a;
		o.id = (u16)r.u32n(4096);
		o.tag = tag;
		o.len = n - 1;
		for (u32 k = 0; k < n; k++)
		{
			m.rd(a + 4 * k, &o.be[k], &o.bm[k]);
			if (dsp_at(a + 4 * k))
				o.be[k] = dsp_exp(false, a + 4 * k, 0);
		}
		o.exp = o.be[0];
		o.mask = o.bm[0];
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
	u32 nb = 0;
	for (u32 i = 0; i < iters; i++)
	{
		u32 k = r.u32n(100), a;
		if (k < 45)
			a = r.u32n(64) * 4;
		else if (k < 80)
			a = 0x100 + r.u32n(16) * 4;
		else if (k < 88)
			a = 0x140 + r.u32n(48) * 4;
		else
			a = 0x200 + r.u32n((0x200000 - 0x200) / 4) * 4;
		bool w = r.pct(50);
		//a burst (strd / ldrd : 2 beats , a neon copy : up to 16) , not past the window
		u32 n = r.pct(15) ? (r.pct(50) ? 2 : 1 + r.u32n(16)) : 1;
		if (a + 4 * n > 0x200000)
			n = 1;
		bool aud = false;
		for (u32 k = 0; k < n; k++)
			aud |= a + 4 * k == 0x110;
		if (aud)//no pushes here (the audio test)
			w = false;
		if (w)
		{
			u32 bd[16];
			for (u32 k = 0; k < n; k++)
			{
				bd[k] = (u32)r.next();
				if (a + 4 * k == 0x100)//scan out and the band stay off
					bd[k] &= ~5u;
			}
			b.wr(a, bd[0], r.pct(10) ? (u8)r.u32n(15) : 0xF, 0, n, bd);
			nb += n > 1;
		}
		else
		{
			b.rd(a, 0, n);
			nb += n > 1;
		}
		//a burst of ops back to back , then let it drain sometimes
		if (r.pct(5))
			b.drain();
	}
	b.drain();
	if (!b.dq.empty())
		FAIL("dsp : %u accesses never came\n", (u32)b.dq.size());
	u32 n = 0;
	for (const op& o : b.done)
		n += !o.wr;
	printf("board_sim lw: %u ops (%u reads , %u bursts) , %llu clocks\n", (u32)b.done.size(), n, nb,
	       (unsigned long long)b.nclk);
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
	u32 w = 0, h = 0, stride = 0, xfb = 0, gtop = 0, frames = 0;
	bool fwd = false, dbl = false;//vi_setup's tests leave them (GUEST_FWD 0 , no line double)
	std::vector<u8> exp, exp2, out;//the mode's screen , rgb : expected (exp2 : from frame 2 , if set) , the first checked frame
	u32 f0 = 1, sk0 = 0, sk1 = 0;//the first frame checked ; rows [sk0 , sk1) not checked
	//the raster as it comes out ; clocks since the last de fall , hs fall , vs rise , vs fall (cdf , chf , cvr , cvf)
	u32 hs_p = 0, vs_p = 0, de_p = 0, hrun = 0, hper = 0, x = 0, y = 0, run = 0, frame = 0, hsn = 0;
	u32 cdf = 0, chf = 0, cvr = 0, cvf = 0;
	bool hs_seen = false, quiet = false, df_seen = false, hf_seen = false, vf_seen = false, deline = false;
	u64 px = 0, bad = 0, tbad = 0;
	bool active = false;
	//--fields : each frame's pixels unlike either of two screens , at its end into res
	const std::vector<u8>* alt[2] = {};
	u64 ab[2] = {};
	std::vector<std::array<u64, 2>> res;
	//the totals : the running line's , what the next frame may have (one , two when HDMI_MODE is written as the raster takes
	//it) , asked before / now (amb : on its way till nh amb_to) ; when the raster takes them ; the frame's line 0 to come ,
	//seen , its period known w/ the next hs
	u32 ht = 0, vt = 0, ntot = 0;
	std::vector<std::pair<u32, u32>> tc_n, tc_v;
	u32 tr0 = 0, tr1 = 0;
	bool amb = false, first = true;
	u64 amb_to = 0, lat_at = ~0ull;
	u32 l0 = 0;

	vi_bench(const tb_ddr3::cfg& c, u64 seed, u32 st, bool vb) : bench(c, seed, st, vb)
	{
		on_mode();
	}
	u64 phys(u32 g) const
	{
		return fwd ? (u64)gtop + g : (u64)gtop - 1 - g;
	}
	void on_mode() override
	{
		hs_p = vs_p = de_p = hrun = hper = x = y = run = frame = hsn = 0;
		hs_seen = df_seen = hf_seen = vf_seen = deline = false;
		first = true;
		l0 = 0;
		lat_at = ~0ull;
		tot_cands();
	}
	std::pair<u32, u32> tot(u32 reg) const
	{
		const vmode& T = vm();
		if (!T.neg)
			return { T.ht(), T.vt() };
		return { T.ht() + ((s32)(reg << 21) >> 29), T.vt() + ((s32)(reg << 17) >> 29) };
	}
	void tot_cands()
	{
		tc_n.assign(1, tot(tr1));
		if (amb)
			tc_n.push_back(tot(tr0));
	}
	//HDMI_MODE's totals , the mode as it is
	void totals(s32 h, s32 l)
	{
		tr0 = tr1;
		tr1 = (u32)(h & 7) << 8 | (u32)(l & 7) << 12;
		amb = true;
		amb_to = ~0ull;
		wr(0x134, (m.hdmi & 5) | tr1);
		drain();
		amb_to = nh + 8;
	}
	void tfail(const char* what, u32 n)
	{
		if (tbad++ < 10)
			fprintf(stderr, "FAIL: vi timing : %s %u (frame %u , line %u)\n", what, n, frame, y);
		fails++;
	}
	void on_hdmi() override
	{
		const vmode& T = vm();
		if (amb && nh > amb_to)
			amb = false;
		if (nh == lat_at)
			tot_cands();
		u32 hs = v->hdmi_hs ^ T.neg, vs = v->hdmi_vs ^ T.neg, de = v->hdmi_de;
		if ((v->f2h_irq & 1) != vs)
			tfail("the vsync interrupt", vs);
		//where the syncs sit (CEA-861 , VM ; 1080p's numbers) : hs rises 88 after a
		//line's de , de rises 148 after hs falls ; vs rises 5 lines + 88 after the last de (4 blank lines) , is 5
		//lines , de rises 36 lines - 2008 after it falls
		cdf++, chf++, cvr++, cvf++;
		if (hs && !hs_p)
		{
			if (deline && cdf != T.hfp)
				tfail("hs front porch", cdf);
			deline = false;
			hsn++;
		}
		if (!hs && hs_p)
			chf = 0, hf_seen = true;
		if (de && !de_p)
		{
			//(line 1's : the new frame's period , not measured yet)
			bool ok = false;
			for (const auto& c : tc_v)
				ok |= chf + T.ha + T.hfp + T.hsy == (l0 == 2 ? c.first : ht);
			if (hf_seen && !ok)
				tfail("hs back porch", chf);
			if (first)
			{
				ok = !vf_seen;
				for (const auto& c : tc_v)
					if (c.first == ht && cvf == (c.second - T.va - T.vfp - T.vsy) * ht - T.ha - T.hfp)
						ok = true, vt = c.second;
				if (!ok)
					tfail("vs back porch", cvf);
				ntot++;
				first = false;
				tc_v = tc_n;
				l0 = 1;
			}
			vf_seen = false;
		}
		if (!de && de_p)
			cdf = 0, df_seen = deline = true;
		if (vs && !vs_p)
		{
			if (df_seen && cdf != (T.vfp + 1) * ht + T.hfp)
				tfail("vs front porch", cdf);
			cvr = 0;
			hsn = 0;
			first = true;
		}
		if (!vs && vs_p)
		{
			if (cvr != T.vsy * ht)
				tfail("vs width", cvr);
			cvf = 0;
			vf_seen = true;
		}
		//hs : its period , its width
		hper++;
		if (hs)
			hrun++;
		if (hs && !hs_p)
		{
			if (l0 == 2)
			{
				bool ok = false;
				for (const auto& c : tc_v)
					ok |= c.first == hper;
				if (!ok)
					tfail("the new frame's hs period", hper);
				ht = hper;
			}
			else if (hs_seen && hper != ht)
				tfail("hs period", hper);
			l0 = l0 == 1 ? 2 : 0;
			hs_seen = true;
			hper = 0;
		}
		if (!hs && hs_p && hrun != T.hsy)
			tfail("hs width", hrun);
		if (!hs)
			hrun = 0;
		//vs rises w/ hs ; a frame is va de lines
		if (vs && !vs_p)
		{
			if (!(hs && !hs_p))
				tfail("vs not w/ hs", 0);
			if (frame && y != T.va)
				tfail("de lines", y);
			frame++;
			y = 0;
			res.push_back({ ab[0], ab[1] });
			ab[0] = ab[1] = 0;
		}
		if (de)
		{
			if (frame >= f0 && frame <= frames && !(y >= sk0 && y < sk1))
			{
				const u8* e = &(frame >= 2 && !exp2.empty() ? exp2 : exp)[(y * T.ha + x) * 3];
				u32 d = v->hdmi_d, er = e[0], eg = e[1], eb = e[2];
				u32 ev = er << 16 | eg << 8 | eb;
				if (frame == f0)
				{
					u8* o = &out[(y * T.ha + x) * 3];
					o[0] = (u8)(d >> 16);
					o[1] = (u8)(d >> 8);
					o[2] = (u8)d;
				}
				px++;
				if (d != ev && bad++ < 10 && !quiet)
					fprintf(stderr, "FAIL: vi : frame %u pixel %u,%u = 0x%06X , expected 0x%06X\n", frame, x, y, d,
					        ev);
			}
			for (u32 k = 0; alt[0] && k < 2; k++)
			{
				const u8* e = &(*alt[k])[(y * T.ha + x) * 3];
				ab[k] += v->hdmi_d != (u32)(e[0] << 16 | e[1] << 8 | e[2]);
			}
			x++;
		}
		if (!de && de_p)
		{
			//(the pins open w/ the signal wanted , VI_CTRL's write : anywhere in the first line)
			if (x != T.ha && (frame || y))
				tfail("de run", x);
			x = 0;
			y++;
			//the first blank line's first clock (the pins are 9 clocks behind the counters)
			if (y == T.va)
				lat_at = nh + (l0 ? vm().ht() : ht) - T.ha - 9;
		}
		hs_p = hs;
		vs_p = vs;
		de_p = de;
	}
};

static bool g_band;
static u32 g_m;//--480p 1 , --576p 2
static s32 g_th, g_tv;//--trim
static u32 g_scan;//VI_XFB bits 0-1
static const u32 BAND_PA = 0x30080000;

//the expected screen of an xfb (g : its bytes from line 0) ; its first row (y0) . bd : the band's bytes over it . sc : VI_XFB's bits 0-1
static u32 vi_exp(const std::vector<u8>& g, u32 w, u32 h, u32 stride, bool dbl, std::vector<u8>* e,
                  const std::vector<u8>* bd = 0, u32 sc = 0)
{
	const vmode& T = VM[g_m];
	//output pixels a source pixel , output lines a source line
	const u32 sx = g_m ? 1 : 2, sy = sx * (dbl ? 2 : 1);
	u32 wc = w > 640 ? 640 : w & ~1u, oh = sy * h;
	if (oh > T.va)
		oh = T.va;
	u32 x0 = (T.ha - sx * wc) / 2, y0 = (T.va - oh) / 2;
	e->assign(T.px() * 3, 0);
	for (u32 yy = y0; yy < y0 + oh; yy++)
	{
		//the first half of a source line's output lines is the upper field's , the second the lower one's (one line : both)
		if ((sc & 1) && sy > 1 && (yy - y0) / (sy / 2) % 2 != sc >> 1)
			continue;
		for (u32 xx = x0; xx < x0 + sx * wc; xx++)
		{
			u32 px = (xx - x0) / sx;
			const u8* p = &g[(yy - y0) / sy * stride + (px & ~1u) * 2];
			board_yuv_rgb(px & 1 ? p[2] : p[0], p[1], p[3], &(*e)[(yy * T.ha + xx) * 3]);
		}
	}
	u32 b0 = (T.ha - sx * 640) / 2;
	if (bd)
		for (u32 yy = 0; yy < 30 * sx; yy++)
			for (u32 xx = 0; xx < T.ha; xx++)
			{
				u8* o = &(*e)[(yy * T.ha + xx) * 3];
				if (xx < b0 || xx >= b0 + sx * 640)
				{
					o[0] = o[1] = o[2] = 0;
					continue;
				}
				u32 px = (xx - b0) / sx;
				const u8* p = &(*bd)[yy / sx * 1280 + (px & ~1u) * 2];
				board_yuv_rgb(px & 1 ? p[2] : p[0], p[1], p[3], o);
			}
	return y0;
}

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
	//the band
	std::vector<u8> bd(1280 * 30);
	for (u8& x : bd)
		x = (u8)r.next();
	if (g_band)
		b.ddr.wr(BAND_PA, bd.data(), (u32)bd.size());
	//the expected screen
	vi_exp(g, w, h, stride, dbl, &b.exp, g_band ? &bd : 0, g_scan);
	b.out.assign(VM[g_m].px() * 3, 0);
	if (g_m)
		b.mode(g_m);
	if (g_th || g_tv)
		b.totals(g_th, g_tv);
	//as the arm : the core's guest translation , then the vi
	b.wr(0x030, b.gtop);
	b.wr(0x008, fwd ? 4 : 0);
	b.wr(0x104, b.xfb | g_scan);
	b.wr(0x108, h << 16 | w);
	b.wr(0x10C, stride);
	b.wr(0x128, BAND_PA);
	b.wr(0x100, 1 | (dbl ? 2 : 0) | (g_band ? 4 : 0));
	b.drain();
	u64 lim = b.nh + (u64)(frames + 2) * VM[g_m].frame() + 100000;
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
	if (hole_n && b.bad > (u64)frames * VM[g_m].px() / 20)
		FAIL("vi : %llu wrong pixels : no recovery after the hole\n", (unsigned long long)b.bad);
	if ((st >> 16 & 1) != urun)
		FAIL("vi : underrun %u , expected %u (VI_STATUS 0x%08X)\n", st >> 16 & 1, urun, st);
	//after a hole the check is right again : cleared by the read above , clean frames flag nothing
	if (hole_n)
		for (u32 k = 0; k < 3; k++)
		{
			u32 f = b.frame;
			while (b.frame < f + 2)
				b.step();
			if (b.rd_now(0x114) >> 16 & 1)
				FAIL("vi : underrun flagged %u frames after the hole\n", 2 * k + 2);
		}
	//scan out off (from the next frame) , then the sticky bit is cleared by a read
	if (urun)
	{
		b.wr(0x100, 0);
		b.drain();
		u64 t = b.nh + VM[g_m].frame() + 300000;
		while (b.nh < t)
			b.step();
		b.rd_now(0x114);
		if (b.rd_now(0x114) >> 16 & 1)
			FAIL("vi : underrun not cleared by the read\n");
	}
	if ((st & 0x7FF) >= VM[g_m].vt() + g_tv)
		FAIL("vi : VI_STATUS line %u\n", st & 0x7FF);
	if (b.px != (u64)frames * VM[g_m].px())
		FAIL("vi : %llu pixels checked , expected %llu\n", (unsigned long long)b.px,
		     (unsigned long long)(frames * VM[g_m].px()));
	if (!urun)
		fails += (u32)b.bad;
	if (dump)
	{
		FILE* f = fopen(dump, "wb");
		if (f)
		{
			fprintf(f, "P6\n%u %u\n255\n", VM[g_m].ha, VM[g_m].va);
			fwrite(b.out.data(), 1, b.out.size(), f);
			fclose(f);
		}
	}
	printf("board_sim vi %u:%u:%u:%u:%u: %llu pixels , %llu mismatches , %llu clk_hdmi clocks , ddr3 %llu beats , "
	       "longest wait %u\n",
	       w, h, fwd, dbl, stride, (unsigned long long)b.px, (unsigned long long)b.bad, (unsigned long long)b.nh,
	       (unsigned long long)b.ddr.rd_beats, b.ddr.wait_max);
}

//--wchg , --restart : 640 x 480 , GUEST_FWD 0 , a random xfb (and another for --restart)
static void vi_setup(vi_bench& b, u32 xfb, std::vector<u8>* g)
{
	b.w = 640;
	b.h = 480;
	b.stride = 1280;
	b.gtop = 0x35800000;
	b.xfb = xfb;
	g->resize(480 * 1280 + 64);
	for (u8& x : *g)
		x = (u8)b.r.next();
	for (u32 i = 0; i < g->size(); i++)
		b.ddr.wr(b.phys(xfb + i), &(*g)[i], 1);
}
static void vi_start(vi_bench& b)
{
	b.out.assign(VM[g_m].px() * 3, 0);
	if (g_m)
		b.mode(g_m);
	b.wr(0x030, b.gtop);
	b.wr(0x008, 0);
	b.wr(0x104, b.xfb);
	b.wr(0x108, b.h << 16 | b.w);
	b.wr(0x10C, b.stride);
	b.wr(0x100, 1);
	b.drain();
}
static void vi_run(vi_bench& b, u32 f)
{
	u64 lim = b.nh + (u64)(f - b.frame + 1) * b.vm().frame() + 100000;
	while (b.frame < f && b.nh < lim)
		b.step();
	if (b.frame < f)
		FAIL("vi : frame %u after %llu clk_hdmi clocks\n", b.frame, (unsigned long long)b.nh);
}

//--wchg : VI_SIZE's width 640 -> 320 at frame 1's vsync , after the raster's latch (line 1080) and before the
//fetch's first request : frame 1 all at 640 , frame 2 all at 320 (the fetch takes the raster's width)
static void test_wchg(const tb_ddr3::cfg& c, u64 seed, u32 stall, bool vb)
{
	vi_bench b(c, seed, stall, vb);
	std::vector<u8> g;
	vi_setup(b, 0x123400, &g);
	vi_exp(g, 640, 480, 1280, false, &b.exp);
	vi_exp(g, 320, 480, 1280, false, &b.exp2);
	b.frames = 2;
	vi_start(b);
	vi_run(b, 1);
	b.wr(0x108, 480 << 16 | 320);
	b.drain();
	vi_run(b, 3);
	u32 st = b.rd_now(0x114);
	if (st >> 16 & 1)
		FAIL("wchg : underrun (VI_STATUS 0x%08X)\n", st);
	if (b.px != 2 * VM[g_m].px())
		FAIL("wchg : %llu pixels checked\n", (unsigned long long)b.px);
	fails += (u32)b.bad;
	printf("board_sim wchg: %llu pixels , %llu mismatches\n", (unsigned long long)b.px, (unsigned long long)b.bad);
}

//--restart : VI_XFB moved during frame 1 , then a hole in the port from frame 1's line 950 to frame 2's line 60 :
//the fetch is held on a frame 1 line while frame 2's line 0 and 1 are requested , line 0's request is dropped (the
//newest kept) , line 1's restarts the frame : frame 2 from source line 2 on is the new xfb , line 0 flagged ; then
//clean frames flag nothing
static void test_restart(const tb_ddr3::cfg& c, u64 seed, u32 stall, bool vb)
{
	vi_bench b(c, seed, stall, vb);
	std::vector<u8> g, g2;
	vi_setup(b, 0x123400, &g);
	u32 xfb2 = 0x400000;
	{
		u32 a = b.xfb;
		vi_setup(b, xfb2, &g2);
		b.xfb = a;
	}
	vi_exp(g, 640, 480, 1280, false, &b.exp);
	u32 y0 = vi_exp(g2, 640, 480, 1280, false, &b.exp2);
	b.frames = 2;
	b.f0 = 2;
	b.sk0 = y0;
	//(line 0 and the first of line 1's , w/ the port just back)
	b.sk1 = y0 + (g_m ? 2 : 4);
	b.quiet = true;
	vi_start(b);
	vi_run(b, 1);
	static const u32 at[3][3] = { { 900, 950, 101 }, { 400, 425, 36 }, { 440, 470, 92 } };
	while (b.y < at[g_m][0])
		b.step();
	b.wr(0x104, xfb2);
	b.drain();
	while (b.y < at[g_m][1])
		b.step();
	b.hole0 = b.nclk;
	b.hole1 = ~0ull;
	vi_run(b, 2);
	while (b.hsn < at[g_m][2])
		b.step();
	b.hole1 = b.nclk;
	vi_run(b, 3);
	u32 st = b.rd_now(0x114);
	if (!(st >> 16 & 1))
		FAIL("restart : no underrun for the dropped line 0 (VI_STATUS 0x%08X)\n", st);
	vi_run(b, 5);
	u32 st2 = b.rd_now(0x114);
	if (st2 >> 16 & 1)
		FAIL("restart : underrun flagged in clean frames (VI_STATUS 0x%08X)\n", st2);
	if (b.px != VM[g_m].px() - VM[g_m].ha * (g_m ? 2 : 4))
		FAIL("restart : %llu pixels checked\n", (unsigned long long)b.px);
	if (b.bad)
		FAIL("restart : %llu mismatches in frame 2 past its line 1\n", (unsigned long long)b.bad);
	printf("board_sim restart: %llu pixels , %llu mismatches , VI_STATUS 0x%08X then 0x%08X\n",
	       (unsigned long long)b.px, (unsigned long long)b.bad, st, st2);
}

//--fields : 640 x 240 , line double (the first request on line 58) , alternating fields
static void test_fields(const tb_ddr3::cfg& c, u64 seed, u32 stall, bool vb)
{
	vi_bench b(c, seed, stall, vb);
	std::vector<u8> g[2], e[2];
	const u32 pa[2] = { 0x400000 | 1, 0x123400 | 3 };
	for (u32 k = 0; k < 2; k++)
	{
		vi_setup(b, pa[k] & ~31u, &g[k]);
		vi_exp(g[k], 640, 240, 1280, true, &e[k], 0, pa[k] & 3);
		b.alt[k] = &e[k];
	}
	b.f0 = ~0u;
	if (g_m)
		b.mode(g_m);
	b.wr(0x030, b.gtop);
	b.wr(0x008, 0);
	b.wr(0x104, pa[0]);
	b.wr(0x108, 240 << 16 | 640);
	b.wr(0x10C, 1280);
	b.wr(0x100, 3);
	b.drain();
	vi_run(b, 1);
	//a write a frame : after hsn lines from vsync's (1084 ; 41 : line 0) . the first request is line 58's , hsn 99
	//480p : from 489 , 35 : line 524 ; line 0's request is on line 524 , hsn 35 . 576p : from 581 , line 48's on line 47 , 91
	static const u32 ats[3][8] = { { 0, 20, 60, 97, 98, 101, 102, 600 }, { 0, 10, 20, 33, 34, 36, 37, 300 }, { 0, 10, 60, 89, 90, 92, 93, 300 } };
	static const u32 first[3] = { 99, 35, 91 };
	const u32* at = ats[g_m];
	u32 cur = 0, early = 0, late = 0;
	const u32 n = 8;
	for (u32 i = 0; i < n; i++)
	{
		u32 f = b.frame;
		while (b.frame == f && b.hsn < at[i])
			b.step();
		b.wr(0x104, pa[cur ^ 1]);
		b.drain();
		vi_run(b, f + 1);
		//this frame : the new field when written before the request , else the old one to its end
		bool nw = at[i] < first[g_m];
		(nw ? early : late)++;
		const std::array<u64, 2>& r = b.res.back();
		u32 w = nw ? cur ^ 1 : cur;
		if (r[w] || !r[w ^ 1])
			FAIL("fields : written %u lines after vsync : %llu pixels unlike the upper field , %llu unlike the lower , expected "
			     "the %s\n",
			     at[i], (unsigned long long)r[0], (unsigned long long)r[1], w ? "lower" : "upper");
		cur ^= 1;
	}
	u32 st = b.rd_now(0x114);
	if (st >> 16 & 1)
		FAIL("fields : underrun (VI_STATUS 0x%08X)\n", st);
	printf("board_sim fields: %u frames , %u written before the first request , %u after\n", n, early, late);
}

//--switch n
static void test_switch(const tb_ddr3::cfg& c, u64 seed, u32 stall, bool vb, u32 n)
{
	vi_bench b(c, seed, stall, vb);
	tb_rng& r = b.r;
	std::vector<u8> g, e[3], bd(1280 * 30);
	vi_setup(b, 0x123400, &g);
	for (u8& x : bd)
		x = (u8)r.next();
	b.ddr.wr(BAND_PA, bd.data(), (u32)bd.size());
	for (g_m = 0; g_m < 3; g_m++)
		vi_exp(g, 640, 480, 1280, false, &e[g_m], &bd);
	g_m = 0;
	b.out.assign(VM[0].px() * 3, 0);
	b.frames = 0;
	b.wr(0x128, BAND_PA);
	vi_start(b);
	b.wr(0x100, 5);
	b.drain();
	vi_run(b, 1);
	u32 m = 0, mid = 0, full = 0;
	for (u32 i = 0; i < n; i++)
	{
		//somewhere in the frame , or right after the last switch
		u64 t = b.nclk + (r.pct(70) ? r.u32n(1700000) : r.u32n(3000));
		while (b.nclk < t)
			b.step();
		m = (m + 1 + r.u32n(2)) % 3;
		if (r.pct(30))
		{
			//changed again before it's over
			for (u32 k = 1 + r.u32n(3); k; k--)
			{
				b.mode(m, false);
				u64 u = b.nclk + (r.pct(50) ? r.u32n(65000) : r.u32n(200));
				while (b.nclk < u)
					b.step();
				m = (m + 1 + r.u32n(2)) % 3;
				mid++;
			}
		}
		b.mode(m);
		//the core's window and the board's registers : answered all along (rd_now's drain)
		b.rd(0x40);
		b.rd(0x108);
		b.drain();
		if (i % 4 && i + 1 < n)
			continue;
		full++;
		b.rd_now(0x114);
		b.exp = e[m];
		b.out.assign(VM[m].px() * 3, 0);
		u64 p0 = b.px;
		//the next whole one (asked back to the mode that ran : the raster may not have started over)
		b.f0 = b.frames = b.frame + 1;
		vi_run(b, b.f0 + 1);
		b.frames = 0;
		if (b.px - p0 != VM[m].px())
			FAIL("switch : %llu pixels checked in mode %u\n", (unsigned long long)(b.px - p0), m);
		u32 st = b.rd_now(0x114);
		if (st >> 16 & 1)
			FAIL("switch : an underrun in mode %u (VI_STATUS 0x%08X)\n", m, st);
		if ((st & 0x7FF) >= VM[m].vt())
			FAIL("switch : VI_STATUS line %u in mode %u\n", st & 0x7FF, m);
	}
	fails += (u32)b.bad;
	if (b.nsw < n / 2)
		FAIL("switch : %u switches\n", b.nsw);
	printf("board_sim switch: %u asked (%u more in the middle of one) , %u made , %u whole frames , %llu mismatches\n", n, mid,
	       b.nsw, full, (unsigned long long)b.bad);
}

//15 kHz (HDMI_MODE bit 3 : 480i , 240p , 576i , 288p) : the pins against a raster drawn from CEA-861's figures 5 , 9 , 10 and 15 ,
//clock by clock . a period is a field's picture and the blank lines after it , the next field's vsync in them
struct kmode
{
	u32 ht, hfp, hsy, va, half, vb;//clocks a line , front porch , sync ; lines a field ; half lines a field ; lines from vsync's start to the picture
};
static const kmode KM[2] = { { 1716, 38, 124, 240, 525, 18 }, { 1728, 24, 126, 288, 625, 22 } };
struct k15_bench : bench
{
	const kmode* K = KM;
	bool csync = false, on = false, chk = false;
	//the config the raster takes at the first blank line , the running period's
	s32 th = 0, tv = 0, rth = 0, rtv = 0;
	bool rcs = false, fl = false, nfl = false;//the period's field , the next one's
	u32 x = 0, y = 0, lines = 0, ht = 0;//in the period
	u64 vs0 = 0, vs1 = 0;//the next vsync , in clocks from the period's start
	u32 fields = 0, start = 0;
	u64 px = 0, bad = 0, tbad = 0, clks = 0;
	//what each field shows (0 : not checked) ; at each picture's end : taken as it was at its first request
	std::vector<u8> img[2];
	const std::vector<u8>* scr[2] = {};
	u32 ab[4] = {};
	const std::vector<u8>* alt[4] = {};
	struct fres
	{
		bool low;
		u32 ab[4];
	};
	std::vector<fres> res;
	//edges , for the figures' own numbers
	u32 hs_p = 1, vs_p = 1, de_p = 0;
	u64 t_vs = 0, t_de = 0, t_hs = 0;
	std::vector<std::array<u64, 5>> ev;//a field : vsync's start to the first de , the last de's end before it to vsync's start , vsync's length , its distance from hsync's start , the lower one
	std::array<u64, 5> e{};
	k15_bench(const tb_ddr3::cfg& c, u64 seed, u32 st, bool vb) : bench(c, seed, st, vb)
	{
	}
	bool il(s32 v) const
	{
		return (K->half + v) & 1;
	}
	void on_mode() override
	{
		on = false;
	}
	void begin(bool first)
	{
		if (first)
		{
			nfl = false;
			fields = 0;
			rth = th;
			rtv = tv;
			rcs = csync;
			ev.clear();
			t_de = t_vs = 0;
			vs_p = hs_p = 1;
			de_p = 0;
			K = &KM[cs->sel >> 1 & 1];
		}
		fl = nfl;
		x = y = 0;
		ht = K->ht + 2 * rth;
		const u32 n = K->half + rtv;
		//263 lines from the upper field's first line to the lower's , 262 from there on (at the standard's 525)
		lines = !il(rtv) ? n / 2 : fl ? n / 2
		                              : n / 2 + 1;
		vs0 = vs1 = ~0ull;
		start = 0;
	}
	void bad_t(const char* what, u32 v, u32 e)
	{
		if (tbad++ < 10)
			fprintf(stderr, "FAIL: 15 kHz : %s %u , expected %u (field %u , line %u , clock %u)\n", what, v, e, fields, y, x);
		fails++;
	}
	virtual void on_field()
	{
	}
	void on_hdmi() override
	{
		if (!(cs->sel & 4))
			return;
		//the pins are 9 clocks behind the counters
		if (!on)
		{
			if (start++ < 8)
				return;
			on = true;
			begin(true);
		}
		clks++;
		//the first blank line : what the next period is , where its vsync starts
		if (y == K->va && x == 0)
		{
			rth = th;
			rtv = tv;
			rcs = csync;
			nfl = il(tv) && !fl;
			vs0 = (u64)(lines - 1 - K->vb) * ht + 1440 + K->hfp - (nfl ? ht / 2 : 0);
			vs1 = vs0 + 3 * ht;
		}
		const u64 p = (u64)y * ht + x;
		const bool de = y < K->va && x < 1440, vs = p >= vs0 && p < vs1;
		bool hs = x >= 1440 + K->hfp && x < 1440 + K->hfp + K->hsy;
		if (rcs && vs)
			hs = (p - vs0) % (ht / 2) < ht / 2 - 128;
		if (chk)
		{
			if (v->hdmi_de != de)
				bad_t("de", v->hdmi_de, de);
			if (v->hdmi_hs != !hs)
				bad_t("hsync", v->hdmi_hs, !hs);
			if (v->hdmi_vs != !vs)
				bad_t("vsync", v->hdmi_vs, !vs);
			if ((v->f2h_irq & 1) != vs)
				bad_t("the vsync interrupt", v->f2h_irq & 1, vs);
			if (!de && v->hdmi_d)
				bad_t("a colour in the blank", v->hdmi_d, 0);
			const u32 o = (y * 720 + x / 2) * 3;
			if (de && scr[fl])
			{
				const u8* c = &(*scr[fl])[o];
				const u32 w = c[0] << 16 | c[1] << 8 | c[2];
				px++;
				if (v->hdmi_d != w && bad++ < 10)
					fprintf(stderr, "FAIL: 15 kHz : field %u (%s) pixel %u,%u = 0x%06X , expected 0x%06X\n", fields, fl ? "lower" : "upper", x,
					        y, v->hdmi_d, w);
			}
			for (u32 k = 0; de && k < 4; k++)
				if (alt[k])
				{
					const u8* c = &(*alt[k])[o];
					ab[k] += v->hdmi_d != (u32)(c[0] << 16 | c[1] << 8 | c[2]);
				}
		}
		//the edges
		if (hs_p && !v->hdmi_hs)
			t_hs = clks;
		if (vs_p && !v->hdmi_vs)
		{
			e = {};
			e[1] = t_de ? clks - t_de : 0;
			e[3] = clks - t_hs;
			t_vs = clks;
		}
		if (!vs_p && v->hdmi_vs)
			e[2] = clks - t_vs;
		if (!de_p && v->hdmi_de && y == 0 && t_vs)
		{
			e[0] = clks - t_vs;
			e[4] = fl;
			ev.push_back(e);
		}
		if (de_p && !v->hdmi_de)
			t_de = clks;
		hs_p = v->hdmi_hs, vs_p = v->hdmi_vs, de_p = v->hdmi_de;
		if (++x == ht)
		{
			x = 0;
			if (++y == K->va)
			{
				res.push_back({ fl, { ab[0], ab[1], ab[2], ab[3] } });
				memset(ab, 0, sizeof(ab));
				fields++;
				on_field();
			}
			if (y == lines)
				begin(false);
		}
	}
	//HDMI_MODE : the mode as it is , the totals and the sync . not near the first blank line (vi_sim has those)
	void cfg(s32 h, s32 v, bool cs)
	{
		while (on && y + 3 > K->va && y < K->va + 2)
			step();
		wr(0x134, (m.hdmi & 13) | (u32)(h & 7) << 8 | (u32)(v & 7) << 12 | (cs ? 0x800 : 0));
		drain();
		for (u32 k = 0; k < 40; k++)
			step();
		th = h, tv = v, csync = cs;
	}
	void run(u32 n)
	{
		const u32 f = fields;
		const u64 lim = nh + (u64)(n + 2) * 1732 * 320;
		while (fields < f + n && nh < lim)
			step();
		if (fields < f + n)
			FAIL("15 kHz : no %u fields\n", n);
	}
	void until(u32 l, u32 c)
	{
		while (!on || y != l || x < c)
			step();
	}
};

//a field's picture of w x h at dx pixels from the middle , 720 pixels a line
static void k15_exp(const std::vector<u8>& g, u32 w, u32 h, u32 stride, s32 dx, u32 va, std::vector<u8>* e, const std::vector<u8>* bd = 0)
{
	const u32 n = h > va ? va : h, y0 = (va - n) / 2, x0 = (u32)((s32)(720 - (w & ~1u)) / 2 + dx);
	e->assign(720 * va * 3, 0);
	for (u32 y = 0; y < n; y++)
		for (u32 x = 0; x < (w & ~1u); x++)
		{
			const u8* p = &g[y * stride + (x & ~1u) * 2];
			board_yuv_rgb(x & 1 ? p[2] : p[0], p[1], p[3], &(*e)[((y0 + y) * 720 + x0 + x) * 3]);
		}
	for (u32 y = 0; bd && y < 30; y++)
		for (u32 x = 0; x < 720; x++)
		{
			u8* o = &(*e)[(y * 720 + x) * 3];
			o[0] = o[1] = o[2] = 0;
			if (x < 40 || x >= 680)
				continue;
			const u8* p = &(*bd)[y * 1280 + ((x - 40) & ~1u) * 2];
			board_yuv_rgb((x - 40) & 1 ? p[2] : p[0], p[1], p[3], o);
		}
}

//--k15 60|50 w/ --vi w:h:fwd:dx[:stride] : two random fields in one frame buffer (the lower a line on) or , w/ --two , in two :
//whole frames of both fields , every pin at every clock ; the figures' numbers w/ the standard's totals
static u32 g_km;
static bool g_two, g_csync;
static void test_k15(const tb_ddr3::cfg& c, u64 seed, u32 stall, bool vb, u32 w, u32 h, bool fwd, s32 dx, u32 stride, u32 frames)
{
	k15_bench b(c, seed, stall, vb);
	const kmode& K = KM[g_km];
	if (!stride)
		stride = (w * 2 + 31) & ~31u;
	const u32 fs = g_two ? stride : 2 * stride, sz = h * fs + 64, gtop = fwd ? 0x34000000 : 0x35800000;
	const u32 pa[2] = { 0x123400, g_two ? 0x800000u : 0x123400 + stride };
	std::vector<u8> g[2], bd(1280 * 30), all(pa[1] - pa[0] + sz);
	for (u8& x : all)
		x = (u8)b.r.next();
	for (u8& x : bd)
		x = (u8)b.r.next();
	for (u32 i = 0; i < all.size(); i++)
		if (i < sz || i >= pa[1] - pa[0])
			b.ddr.wr(fwd ? (u64)gtop + pa[0] + i : (u64)gtop - 1 - pa[0] - i, &all[i], 1);
	b.ddr.wr(BAND_PA, bd.data(), (u32)bd.size());
	const bool il = (K.half + g_tv) & 1;
	for (u32 k = 0; k < 2; k++)
	{
		g[k].assign(all.begin() + (il ? pa[k] - pa[0] : 0), all.begin() + (il ? pa[k] - pa[0] : 0) + sz);
		k15_exp(g[k], w, h, fs, dx, K.va, &b.img[k], g_band ? &bd : 0);
		b.scr[k] = &b.img[k];
	}
	b.th = g_th, b.tv = g_tv, b.csync = g_csync;
	b.wr(0x134, (g_km ? 13 : 9) | (u32)(g_th & 7) << 8 | (u32)(g_tv & 7) << 12 | (g_csync ? 0x800 : 0));
	b.wr(0x030, gtop);
	b.wr(0x008, fwd ? 4 : 0);
	b.wr(0x104, pa[0]);
	b.wr(0x104, pa[1] | 4);
	b.wr(0x108, h << 16 | (u32)(dx & 63) << 10 | w);
	b.wr(0x10C, fs);
	b.wr(0x128, BAND_PA);
	b.wr(0x100, g_band ? 5 : 1);
	b.drain();
	while (!b.settled() || !b.on)
		b.step();
	b.run(2);
	b.rd_now(0x114);
	b.chk = true;
	//(from the line after : a whole number of frames)
	const u32 f0 = b.fields;
	while (b.fields < f0 + 2 * frames)
	{
		b.step();
		if (!b.has_req && !b.has_rsp && b.q.empty() && b.r.pct(1) && b.r.pct(1) && b.y > 2 && b.x > 100 && b.x < 1500 && b.y != b.K->va)
		{
			//which field , which line
			const bool low = b.y > b.K->va ? b.nfl : b.fl;
			const u32 y = b.y, s = b.rd_now(0x114);
			if ((s >> 12 & 1) != low || (s & 0x7FF) != y || s >> 16 & 1)
				FAIL("15 kHz : VI_STATUS 0x%08X , expected line %u , field %u\n", s, y, low);
		}
	}
	const u64 want = 2ull * frames * 1440 * K.va;
	if (b.px < want - 1440 || b.px > want + 1440 * 4)
		FAIL("15 kHz : %llu pixels checked , expected %llu\n", (unsigned long long)b.px, (unsigned long long)want);
	fails += (u32)b.bad;
	//the figures : vsync to the first de , the last de to vsync , vsync's length , its place in the line . fig 5 : line 4 to 22 , 524 to 4 ;
	//266 1/2 to 285 , 261 to 266 1/2 . fig 9 : 1 to 23 , 623 to 1 ; 313 1/2 to 336 , 310 to 313 1/2 . fig 10 , 15 : the lines as counted there
	if (!g_th)
	{
		const u64 H = K.ht, bp = g_km ? 264 : 238, fp = K.hfp;
		u32 seen[2] = {};
		for (size_t i = 1; i < b.ev.size(); i++)
		{
			const std::array<u64, 5>& e = b.ev[i];
			const bool low = e[4];
			seen[low]++;
			const u64 a = g_km ? 22 : 18;
			//lines from the last one shown to the vsync's : what the total leaves
			const u64 f = !il ? (K.half + g_tv) / 2 - K.va - a : (K.half + g_tv - 1) / 2 - K.va - a;
			const std::array<u64, 5> x = { a * H + bp + (low ? H / 2 : 0), f * H + fp + (low ? H / 2 : 0), 3 * H, low && !g_csync ? H / 2 : 0, low };
			if (e != x)
				FAIL("15 kHz : field %u : vsync %llu before the picture , %llu after the last , %llu long , %llu into its line\n", (u32)i,
				     (unsigned long long)e[0], (unsigned long long)e[1], (unsigned long long)e[2], (unsigned long long)e[3]);
		}
		if (!seen[0] || (seen[1] != 0) != il)
			FAIL("15 kHz : %u fields w/ vsync on hsync , %u between\n", seen[0], seen[1]);
	}
	printf("board_sim k15 %s: %llu clocks , %llu pixels , %llu mismatches , %zu fields measured\n", g_km ? "50 Hz" : "60 Hz",
	       (unsigned long long)b.clks, (unsigned long long)b.px, (unsigned long long)b.bad, b.ev.size());
}

//--k15fields n : four fields in four buffers , the two addresses written at random places of the frame , apart or together , or not at
//all for a while (a slow game) : a field on the wire is always one of its own kind , whole , the one written last before
//its first request , and w/o a write the one before of its kind
static void test_k15_fields(const tb_ddr3::cfg& c, u64 seed, u32 stall, bool vb, u32 n)
{
	k15_bench b(c, seed, stall, vb);
	tb_rng& r = b.r;
	const u32 pa[4] = { 0x100000, 0x280000, 0x400000, 0x580000 };//upper , lower , upper , lower
	std::vector<u8> g[4], e[4];
	for (u32 k = 0; k < 4; k++)
	{
		g[k].resize(240 * 1280 + 64);
		for (u8& x : g[k])
			x = (u8)r.next();
		for (u32 i = 0; i < g[k].size(); i++)
			b.ddr.wr(0x35800000ull - 1 - pa[k] - i, &g[k][i], 1);
		k15_exp(g[k], 640, 240, 1280, 0, 240, &e[k]);
		b.alt[k] = &e[k];
	}
	b.wr(0x134, 9);
	b.wr(0x030, 0x35800000);
	b.wr(0x008, 0);
	b.wr(0x104, pa[0]);
	b.wr(0x104, pa[1] | 4);
	b.wr(0x108, 240 << 16 | 640);
	b.wr(0x10C, 1280);
	b.wr(0x100, 1);
	b.drain();
	while (!b.settled() || !b.on)
		b.step();
	b.run(3);
	b.chk = true;
	b.run(1);
	u32 cur[2] = { 0, 1 }, wrs = 0, held = 0;
	for (u32 i = 0; i < n; i++)
	{
		//from the first blank line on : the next field's request is on the last line of the period
		b.until(240, 5);
		const bool low = b.nfl;
		const u32 lines = b.lines;
		u32 want = cur[low];
		if (r.pct(70))
		{
			const u32 k = r.u32n(4), l = 241 + r.u32n(lines - 243);
			b.until(l, r.u32n(1200));
			b.wr(0x104, pa[k] | (k & 1 ? 4 : 0));
			b.drain();
			cur[k & 1] = k;
			wrs++;
			want = cur[low];
			if (r.pct(40))
			{
				//too late for this one : the next of its kind
				const u32 j = r.u32n(4);
				b.until(3 + r.u32n(200), 0);
				b.wr(0x104, pa[j] | (j & 1 ? 4 : 0));
				b.drain();
				cur[j & 1] = j;
				wrs++;
			}
		}
		else
			held++;
		const size_t s = b.res.size();
		while (b.res.size() == s)
			b.step();
		const k15_bench::fres& f = b.res.back();
		if (f.low != low || f.ab[want])
			FAIL("15 kHz fields : %s field %u : %u %u %u %u pixels unlike the four , expected %u\n", low ? "lower" : "upper", i, f.ab[0], f.ab[1], f.ab[2],
			     f.ab[3], want);
	}
	if (b.rd_now(0x114) >> 16 & 1)
		FAIL("15 kHz fields : an underrun\n");
	printf("board_sim k15 fields: %u fields , %u addresses written , %u fields w/o one\n", n, wrs, held);
}

//--k15safe n : what a 15 kHz display gets , over the bitstream's load , n runs (15 kHz modes , their switches , the totals , the end or
//a kill) and the loader's reset : the ADV7513 as its I2C writes leave it (up : after 0x41 0x10) ; while it's up the clock is
//27 MHz , the raster a 15 kHz one and hsync's starts a 15 kHz line apart . then a program that knows none of it : 1080p
struct safe_bench : k15_bench
{
	bool up = false, armed = true, ever = false;
	u32 scl = 1, sda = 1, sh = 0, nb = 0, r17 = 0, r3b = 0, r3c = 0, r56 = 0, r57 = 0, rises = 0;
	u64 lead = 0, nl = 0, quiet = 0, pins = 0;
	bool hp = true, in = false;
	safe_bench(const tb_ddr3::cfg& c, u64 seed, u32 st, bool vb) : k15_bench(c, seed, st, vb)
	{
	}
	void on_i2c() override
	{
		const u32 s = !ad->scl_lo, d = !ad->sda_lo;
		if (s && scl && d != sda)
		{
			if (!d)
				in = true, sh = nb = 0;
			else if (in)
			{
				in = false;
				//(the stop's own scl edge is a bit more)
				const u32 a = sh >> 11 & 0xFF, x = sh >> 2 & 0xFF;
				if (a == 0x41)
				{
					const bool u = !(x & 0x40);
					if (u && !up)
						rises++, lead = 0;
					up = u;
				}
				(a == 0x17 ? r17 : a == 0x3B       ? r3b
				                   : a == 0x3C     ? r3c
				                     : a == 0x56   ? r56
				                       : a == 0x57 ? r57
				                                   : sh) = x;
			}
		}
		if (s && !scl && in)
			sh = sh << 1 | d, nb++;
		scl = s, sda = d;
		if (up && armed)
		{
			ever = true;
			if (!(cs->sel & 4))
				FAIL("15 kHz safe : the ADV7513 up in mode %u\n", cs->sel);
		}
	}
	void on_mode() override
	{
		k15_bench::on_mode();
		lead = 0;
	}
	void on_hdmi() override
	{
		k15_bench::on_hdmi();
		const bool h = v->hdmi_hs;
		//1080p's raster behind no signal : not at the pins either (the ADV7513 may have missed its power down)
		quiet = cs->sel & 4 || in_rst ? 0 : quiet + 1;
		if (armed && quiet > 4 && (h || v->hdmi_vs || v->hdmi_de))
			pins++;
		if (hp && !h && up && armed)
		{
			const u64 t = bench::th;
			//(1708 .. 1734 clocks of 27 MHz)
			if (lead && (t - lead < 1708ull * 37037 || t - lead > 1735ull * 37037))
				FAIL("15 kHz safe : hsync %llu ps after the last\n", (unsigned long long)(t - lead));
			lead = t;
			nl++;
		}
		hp = h;
	}
};
static void test_k15_safe(const tb_ddr3::cfg& c, u64 seed, u32 stall, bool vb, u32 n)
{
	safe_bench b(c, seed, stall, vb);
	tb_rng& r = b.r;
	auto wait = [&](u64 k) {
		for (u64 t = b.nclk + k; b.nclk < t;)
			b.step();
	};
	//(the I2C is slow : a pass is 25 writes of 0.29 ms , the reset values' 4 may be on their way before it)
	const u64 pass = 29 * 29000 + 60000;
	auto vi = [&] {
		b.wr(0x030, 0x35800000);
		b.wr(0x008, 0);
		b.wr(0x104, 0x100000);
		b.wr(0x104, 0x100500 | 4);
		b.wr(0x108, 240 << 16 | 640);
		b.wr(0x10C, 2560);
		b.wr(0x100, 1);
		b.drain();
	};
	auto regs = [&](u32 md, s32 v) {
		const u32 vic = md == 13 ? ((625 + v) & 1 ? 21 : 23) : ((525 + v) & 1 ? 6 : 8);
		if (!b.up || b.r17 != 0 || b.r3b != 0x42 || b.r3c != vic || b.r57 != 8)
			FAIL("15 kHz safe : the ADV7513 %s , 0x17 %02X 0x3B %02X 0x3C %02X (vic %u) 0x57 %02X\n", b.up ? "up" : "down", b.r17, b.r3b, b.r3c, vic,
			     b.r57);
	};
	u32 kills = 0, sws = 0;
	//the load : no program for a while
	wait(200000 + r.u32n(300000));
	if (b.ever || !(b.rd_now(0x134) >> 15 & 1))
		FAIL("15 kHz safe : a signal w/o a mode set\n");
	for (u32 i = 0; i < n; i++)
	{
		u32 md = r.u32n(2) ? 13 : 9;
		s32 v = (s32)r.u32n(7) - 3;
		b.th = (s32)r.u32n(8) - 4, b.tv = v;
		b.wr(0x134, md | (u32)(b.th & 7) << 8 | (u32)(v & 7) << 12);
		vi();
		wait(pass);
		regs(md, v);
		for (u32 k = r.u32n(4); k; k--)
		{
			if (r.pct(50))
			{
				//its own totals : 240p <-> 480i , no switch
				v = r.pct(50) ? 0 : 1;
				b.wr(0x134, md | (u32)(v & 7) << 12);
			}
			else
			{
				md ^= 4;
				v = 0;
				b.wr(0x134, md);
				sws++;
				if (r.pct(40))
				{
					b.drain();
					wait(r.u32n(60000));
					md ^= 4;
					b.wr(0x134, md);
				}
			}
			b.drain();
			wait(pass * 2 + r.u32n(300000));
			regs(md, v);
		}
		const u32 how = r.u32n(3);
		if (how == 0)
		{
			//the end : the vi off , no signal , the mode 1080p
			b.wr(0x100, 0);
			b.wr(0x134, 0x8000);
			b.drain();
			//(long enough for the switch and the first writes of a pass there should be none of)
			wait(300000);
			if (b.up || b.cs->sel || !(b.rd_now(0x134) >> 15 & 1))
				FAIL("15 kHz safe : %s after the end , mode %u\n", b.up ? "up" : "down", b.cs->sel);
			//(as after a reset : a program that doesn't write them comes next)
			if (b.r3b || b.r3c || b.r56 || b.r57)
				FAIL("15 kHz safe : left in the ADV7513 : 0x3B %02X 0x3C %02X 0x56 %02X 0x57 %02X\n", b.r3b, b.r3c, b.r56, b.r57);
		}
		if (how < 2 || r.pct(50))
		{
			//the loader's reset , as it is before a new bitstream (10 ms there)
			kills += how != 0;
			b.drain();
			while (b.has_req || b.has_rsp)
				b.step();
			b.in_rst = true;
			b.v->rst = b.v->rst_core = b.v->rst_hdmi = b.v->rst_aud = 1;
			b.rr = 1;
			wait(80000);
			if (b.up)
				FAIL("15 kHz safe : up 0.8 ms into the loader's reset\n");
			b.v->rst = b.v->rst_core = b.v->rst_hdmi = b.v->rst_aud = 0;
			b.in_rst = false;
			b.m = ::regs();
			wait(r.u32n(200000));
			if (b.up || !(b.rd_now(0x134) >> 15 & 1))
				FAIL("15 kHz safe : a signal after the reset\n");
		}
	}
	if (!b.nl || !b.rises)
		FAIL("15 kHz safe : nothing seen\n");
	if (b.pins)
		FAIL("15 kHz safe : 1080p's raster at the pins w/o a signal wanted , %llu clocks\n", (unsigned long long)b.pins);
	const u64 nl = b.nl;
	//an older program : down till its picture , then 1080p
	b.wr(0x100, 0);
	b.wr(0x134, 0x8000);
	b.drain();
	wait(300000);
	b.armed = false;
	b.wr(0x100, 1);
	b.drain();
	wait(pass);
	if (!b.up || b.cs->sel || b.r3b || b.r3c || b.r57 || b.r17 != 2 || (b.rd_now(0x134) & 0x8000))
		FAIL("15 kHz safe : VI_CTRL alone : the ADV7513 %s , mode %u , 0x3B %02X\n", b.up ? "up" : "down", b.cs->sel, b.r3b);
	printf("board_sim k15 safe: %u runs , %u killed , %u switches , the ADV7513 up %u times , %llu lines seen by the display\n", n, kills, sws, b.rises,
	       (unsigned long long)nl);
}

//--k15totals n : 480i to 240p and back , the rate's trims , the sync's kind , while a picture is shown : no line but whole ones , each
//field w/ its own vsync , every pixel
static void test_k15_totals(const tb_ddr3::cfg& c, u64 seed, u32 stall, bool vb, u32 n)
{
	k15_bench b(c, seed, stall, vb);
	tb_rng& r = b.r;
	std::vector<u8> g(576 * 1280 + 64);
	for (u8& x : g)
		x = (u8)r.next();
	for (u32 i = 0; i < g.size(); i++)
		b.ddr.wr(0x35800000ull - 1 - 0x100000 - i, &g[i], 1);
	for (g_km = 0; g_km < 2; g_km++)
	{
		const u32 va = KM[g_km].va;
		b.chk = false;
		b.th = b.tv = 0, b.csync = false;
		for (u32 k = 0; k < 2; k++)
		{
			k15_exp(std::vector<u8>(g.begin() + k * 1280, g.end()), 640, va, 2560, 0, va, &b.img[k]);
			b.scr[k] = &b.img[k];
		}
		b.wr(0x134, g_km ? 13 : 9);
		b.wr(0x030, 0x35800000);
		b.wr(0x008, 0);
		b.wr(0x104, 0x100000);
		b.wr(0x104, 0x100500 | 4);
		b.wr(0x108, va << 16 | 640);
		b.wr(0x10C, 2560);
		b.wr(0x100, 1);
		b.drain();
		for (u32 k = 0; k < 1000; k++)
			b.step();
		while (!b.settled() || !b.on)
			b.step();
		b.run(2);
		b.chk = true;
		for (u32 i = 0; i < n; i++)
		{
			//(50 Hz : 621 half lines leave no line for the front porch)
			b.cfg((s32)r.u32n(8) - 4, g_km ? (s32)r.u32n(7) - 3 : (s32)r.u32n(8) - 4, r.u32n(2));
			b.run(1 + r.u32n(3));
		}
	}
	fails += (u32)b.bad;
	if (b.rd_now(0x114) >> 16 & 1)
		FAIL("15 kHz totals : an underrun\n");
	printf("board_sim k15 totals: %u changes a rate , %llu clocks , %llu pixels , %llu mismatches\n", n, (unsigned long long)b.clks,
	       (unsigned long long)b.px, (unsigned long long)b.bad);
}

//--avlock n : nullGC's lock (gc/gx/clipper/cb_sync.cpp) on the registers : a game of 480i whose fields are due by AUD_CNT , 20 samples off
//where they should be , n fields : it moves the raster there , a pixel or two a line , every line and pin right on the way , then holds it ; the
//upper field's vsync is the one after the game's upper field
static void test_avlock(const tb_ddr3::cfg& c, u64 seed, u32 stall, bool vb, u32 n)
{
	k15_bench b(c, seed, stall, vb);
	b.wr(0x134, 9);
	b.drain();
	while (!b.settled() || !b.on)
		b.step();
	b.run(3);
	b.chk = true;
	const u64 p = 8108100, sf = CB_SYNC_SF;
	cb_sync s = {};
	cb_sync_mode(&s, 858, 525, 525 - 480 - 36, true);
	const s64 want = (s64)cb_sync_want(&s);
	//(from the next upper field's vsync : a game's upper field so long before it , 20 samples too early)
	u32 vp = 1;
	auto vsync = [&](bool* low) {
		for (;;)
		{
			b.step();
			const u32 v = b.v->hdmi_vs;
			const bool f = vp && !v;
			vp = v;
			if (f)
				break;
		}
		*low = b.nfl;
		//(AUD_VS there)
		for (u32 k = 0; k < 60; k++)
			b.step();
		return (u64)b.rd_now(0x13C) * sf + sf / 2;
	};
	bool low;
	u64 vs = vsync(&low);
	while (low)
		vs = vsync(&low);
	//(the bench's clocks aren't 1125 : 1024 to the last digit : what they are off is a few trims an hour)
	const u64 at0 = vs + 4 * p - (u64)want - 20 * sf;
	s32 trim = 0;
	u32 moved = 0, lock = 0;
	s64 far = 0;
	s.ok = CB_SYNC_OK;
	for (u32 i = 0; i < n; i++)
	{
		cb_sync_in in = {};
		in.due = in.il = true;
		in.at = i * p;
		in.off = at0;
		in.ht = 858;
		in.vt = 525;
		in.low = i & 1;
		do
		{
			for (u32 k = 0; k < 400; k++)
				b.step();
			in.now = (u64)b.rd_now(0x138) * sf + sf / 2;
		}
		while (in.now < at0 + in.at);
		if (!i)
		{
			s.q = 2 * p;
			s.off = at0;
			s.skip = 0;
		}
		vp = b.v->hdmi_vs;
		const u32 a = b.rd_now(0x13C), l = b.rd_now(0x114);
		cb_sync_vs(&s, &in, (u64)a * sf + sf / 2, l, b.rd_now(0x13C) == a);
		const s32 t = cb_sync_field(&s, &in);
		if (t != trim)
			b.cfg(t, 0, false);
		trim = t;
		moved += t != 0;
		vs = vsync(&low);
		const s64 e = (s64)(vs - at0 - in.at) - want;
		if (s.st == CB_SYNC_LOCK)
		{
			lock = lock ? lock : i;
			far = e > far ? e : -e > far ? -e
			                             : far;
			if (low != (in.low != 0))
				FAIL("avlock : field %u : the vsync after it is the %s one's\n", i, low ? "lower" : "upper");
		}
	}
	fails += (u32)b.bad;
	if (s.st != CB_SYNC_LOCK || far > 3 * (s64)sf || moved < 8 || moved > 16)
		FAIL("avlock : %s , off by %.1f samples , %u fields trimmed\n", cb_sync_name(&s), (double)far / sf, moved);
	printf("board_sim avlock: %u fields , locked after %u , %u trimmed , then off by %.1f samples at most , %llu clocks w/ every pin right\n", n, lock, moved,
	       (double)far / sf, (unsigned long long)b.clks);
}

//--totals n
static void test_totals(const tb_ddr3::cfg& c, u64 seed, u32 stall, bool vb, u32 n)
{
	vi_bench b(c, seed, stall, vb);
	tb_rng& r = b.r;
	std::vector<u8> g, bd(1280 * 30);
	vi_setup(b, 0x123400, &g);
	for (u8& x : bd)
		x = (u8)r.next();
	b.ddr.wr(BAND_PA, bd.data(), (u32)bd.size());
	b.frames = 0;
	b.wr(0x128, BAND_PA);
	u32 nw = 0, near = 0, nv = 0;
	for (g_m = 1; g_m < 3; g_m++)
	{
		vi_exp(g, 640, 480, 1280, false, &b.exp, &bd);
		vi_start(b);
		b.wr(0x100, 5);
		b.drain();
		vi_run(b, 2);
		b.rd_now(0x114);
		//every frame from the next one on
		b.f0 = b.frame + 1;
		b.frames = ~0u;
		u32 nsw = b.nsw, f0 = b.frame, k0 = b.ntot;
		u64 t0 = b.nh;
		for (u32 i = 0; i < n; i++)
		{
			u32 k = r.u32n(4);
			u64 t = b.nh + (k == 0 ? r.u32n(3000) : r.u32n(500000));
			if (k == 1)
			{
				//around the latch : the last line shown , then up to it
				while (!(b.y == b.vm().va - 1 && b.de_p))
					b.step();
				while (b.y == b.vm().va - 1)
					b.step();
				t = b.lat_at - 40 + r.u32n(50);
				near++;
			}
			while (b.nh < t)
				b.step();
			//(one on its way at a time)
			while (b.amb)
				b.step();
			b.totals((s32)r.u32n(8) - 4, (s32)r.u32n(8) - 4);
			nw++;
		}
		vi_run(b, b.frame + 2);
		//the frame on its way ends
		b.frames = b.frame;
		vi_run(b, b.frame + 1);
		if (b.nsw != nsw)
			FAIL("totals : the raster was started over\n");
		nv += b.frame - f0;
		//as many frames as the clocks say , at the shortest and the longest
		u64 lo = (b.nh - t0) / ((u64)(b.vm().ht() + 3) * (b.vm().vt() + 3)), hi = (b.nh - t0) / ((u64)(b.vm().ht() - 4) * (b.vm().vt() - 4)) + 1;
		if (b.frame - f0 < lo || b.frame - f0 > hi || b.ntot - k0 != b.frame - f0)
			FAIL("totals : %u frames , %u line 0s\n", b.frame - f0, b.ntot - k0);
		u32 st = b.rd_now(0x114);
		if (st >> 16 & 1)
			FAIL("totals : an underrun (VI_STATUS 0x%08X)\n", st);
		b.frames = 0;
		b.totals(0, 0);
		b.wr(0x100, 0);
		b.drain();
		b.mode(0);
	}
	g_m = 0;
	fails += (u32)b.bad;
	printf("board_sim totals: %u written (%u around the latch) , %u frames , %llu pixels , %llu mismatches\n", nw, near, nv,
	       (unsigned long long)b.px, (unsigned long long)b.bad);
}

//--lock n
struct lock_bench : vi_bench
{
	u32 lr_p = 0, n = 0, vs_p = 0, sel_p = 0, ncsw = 0;
	std::deque<std::pair<u64, u32>> e;//lrclk's last falling edges , the count from each on
	u64 vs_t = 0, gap = 0;//the last vsync , the end of clk's last stop
	u64 rc_n = 0;
	lock_bench(const tb_ddr3::cfg& c, u64 seed, u32 st, bool vb) : vi_bench(c, seed, st, vb)
	{
		e.push_back({ 0, n });
		lr_p = v->i2s_lrclk;
	}
	void on_aud() override
	{
		if (lr_p && !v->i2s_lrclk)
		{
			e.push_back({ ta - PA, ++n });
			if (e.size() > 8000)
				e.pop_front();
		}
		lr_p = v->i2s_lrclk;
	}
	void on_hdmi() override
	{
		vi_bench::on_hdmi();
		u32 vs = v->f2h_irq & 1;
		if (vs && !vs_p)
			vs_t = th - vm().ps;
		vs_p = vs;
	}
	void on_mode() override
	{
		vi_bench::on_mode();
		vs_p = 0;
	}
	//a clock switch (crl_de10_csw's : the core's reset , clk stopped 24 clocks of 50 MHz , the other clock , the reset off)
	void on_clk() override
	{
		if (v->clk_sel != sel_p)
		{
			sel_p = v->clk_sel;
			v->rst_core = 1;
			v->clk_busy = 1;
			rcore = 40;
			tc += 24 * PV;
			gap = tc;
			PC = sel_p ? 7143 : 10000;
			v->clk_cur = sel_p;
			ncsw++;
		}
		else if (rcore && nclk != rc_n)
		{
			//(clocks of clk : on_clk is called at every clock's edge)
			rc_n = nclk;
			if (!--rcore)
			{
				v->rst_core = 0;
				v->clk_busy = 0;
			}
		}
	}
	//the count at time t
	u32 at(u64 t) const
	{
		u32 k = e.front().second;
		for (const auto& x : e)
			if (x.first <= t)
				k = x.second;
		return k;
	}
	void cnt(const char* what)
	{
		//(the synchronizer's clocks ; clk stopped : what came meanwhile is counted once it runs)
		u64 t0 = tc, w = tc < gap + 60000 ? 600000 : 60000;
		u32 a = rd_now(0x138), lo = at(t0 - w), hi = at(tc);
		if (a - lo > hi - lo)
			FAIL("lock : AUD_CNT %08X %s , expected %08X .. %08X\n", a, what, lo, hi);
		//(a sync just now : either)
		if (tc - vs_t > 700000)
		{
			u64 s0 = vs_t;
			w = vs_t < gap + 60000 && vs_t + 600000 > gap ? 600000 : 60000;
			u32 g = rd_now(0x13C), l = at(vs_t - w), h = at(vs_t + w);
			if (vs_t == s0 && g - l > h - l)
				FAIL("lock : AUD_VS %08X %s , expected %08X .. %08X\n", g, what, l, h);
		}
	}
};

static void test_lock(const tb_ddr3::cfg& c, u64 seed, u32 stall, bool vb, u32 n)
{
	lock_bench b(c, seed, stall, vb);
	tb_rng& r = b.r;
	b.frames = 0;
	b.f0 = ~0u;
	auto run = [&](u64 k) {
		u64 t = b.tc + k * 1000;
		while (b.tc < t)
			b.step();
	};
	//(1080p asked for : the vsyncs are counted at the pins)
	b.wr(0x134, 0);
	b.drain();
	//past a few lrclk periods
	run(100000);
	b.cnt("after the reset");
#ifdef BOARD_DSP
	//the counter's end , a few hundred frames on
	{
		const u32 o = 0xFFFFFF00u - b.n;
		run(3000);
		b.v->rootp->crl_board__DOT__u_lw__DOT__acnt = 0xFFFFFF00u;
		b.n += o;
		for (auto& x : b.e)
			x.second += o;
		//(AUD_VS from the next vsync on)
		u32 f = b.frame;
		while (b.frame < f + 1)
			b.step();
		run(100);
		b.cnt("before the wrap");
	}
#endif
	u32 m = 0, nm = 0, nt = 0, np = 0;
	for (u32 i = 0; i < n; i++)
	{
		run(r.pct(30) ? r.u32n(3000) : r.u32n(6000000));
		b.cnt("");
		u32 k = r.u32n(4);
		if (k == 0)
		{
			m = (m + 1 + r.u32n(2)) % 3;
			b.mode(m, r.pct(50));
			nm++;
			b.cnt("in a mode switch");
		}
		else if (k == 1)
		{
			while (b.amb)
				b.step();
			b.totals((s32)r.u32n(8) - 4, (s32)r.u32n(8) - 4);
			nt++;
		}
		else if (k == 2)
		{
			b.wr(0x118, b.m.clk ^ 1);
			b.drain();
			b.cnt("in a clock switch");
		}
		else
		{
			//sound : a few samples , dry again soon
			for (u32 j = r.u32n(300); j; j--, np++)
				b.wr(0x110, (u32)r.next());
			b.drain();
		}
	}
	while (!b.settled() || b.amb || b.rcore)
		b.step();
	//frames in samples , AUD_VS's own numbers : 480p and 240p's 526 lines 5 frames , 576p and 288p's 624 2 , 1080p 3
	static const struct
	{
		u32 m;
		s32 v;
		u32 f, exp;
	} t[] = { { 1, 0, 5, 4004 }, { 1, 1, 5, 4012 }, { 2, 0, 2, 1920 }, { 2, -1, 2, 1917 }, { 0, 0, 3, 2400 } };
	u32 got[5], k = 0;
	for (const auto& x : t)
	{
		b.mode(x.m);
		b.totals(0, x.v);
		u32 f = b.frame;
		while (b.frame < f + 3)
			b.step();
		run(1000);
		u32 a = b.rd_now(0x13C);
		f = b.frame;
		while (b.frame < f + x.f)
			b.step();
		run(1000);
		got[k] = b.rd_now(0x13C) - a;
		if (got[k] + 1 < x.exp || got[k] > x.exp + 1)
			FAIL("lock : %u frames of mode %u (%d lines) are %u samples , expected %u\n", x.f, x.m, x.v, got[k], x.exp);
		k++;
		b.cnt("at the end");
	}
#ifdef BOARD_DSP
	if (b.n > 0x80000000u)
		FAIL("lock : the counter didn't wrap\n");
#endif
	printf("board_sim lock: %u mode switches , %u totals , %u clock switches , %u samples ; samples in frames %u %u %u %u %u\n", nm,
	       nt, b.ncsw, np, got[0], got[1], got[2], got[3], got[4]);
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
	bool vb = false, lw = false, irq = false, any = false, urun = false, wchg = false, rst = false, flds = false;
	u32 nswt = 0, ntot = 0, nlock = 0, nkf = 0, nks = 0, nkt = 0, nav = 0;
	bool k15 = false;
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
		else if (!strcmp(argv[i], "--band"))
			g_band = true;
		else if (!strcmp(argv[i], "--480p"))
			g_m = 1;
		else if (!strcmp(argv[i], "--576p"))
			g_m = 2;
		else if (i + 1 < argc && !strcmp(argv[i], "--trim"))
		{
			if (sscanf(argv[++i], "%d:%d", &g_th, &g_tv) != 2)
				return fprintf(stderr, "--trim h:v\n"), 2;
		}
		else if (i + 1 < argc && !strcmp(argv[i], "--k15"))
			k15 = true, g_km = !strcmp(argv[++i], "50");
		else if (!strcmp(argv[i], "--two"))
			g_two = true;
		else if (!strcmp(argv[i], "--csync"))
			g_csync = true;
		else if (i + 1 < argc && !strcmp(argv[i], "--k15fields"))
			nkf = (u32)strtoul(argv[++i], 0, 0), any = true;
		else if (i + 1 < argc && !strcmp(argv[i], "--k15safe"))
			nks = (u32)strtoul(argv[++i], 0, 0), any = true;
		else if (i + 1 < argc && !strcmp(argv[i], "--k15totals"))
			nkt = (u32)strtoul(argv[++i], 0, 0), any = true;
		else if (i + 1 < argc && !strcmp(argv[i], "--avlock"))
			nav = (u32)strtoul(argv[++i], 0, 0), any = true;
		else if (i + 1 < argc && !strcmp(argv[i], "--totals"))
		{
			ntot = (u32)strtoul(argv[++i], 0, 0);
			any = true;
		}
		else if (i + 1 < argc && !strcmp(argv[i], "--lock"))
		{
			nlock = (u32)strtoul(argv[++i], 0, 0);
			any = true;
		}
		else if (i + 1 < argc && !strcmp(argv[i], "--switch"))
		{
			nswt = (u32)strtoul(argv[++i], 0, 0);
			any = true;
		}
		else if (!strcmp(argv[i], "--wchg"))
			wchg = any = true;
		else if (!strcmp(argv[i], "--restart"))
			rst = any = true;
		else if (!strcmp(argv[i], "--fields"))
			flds = any = true;
		else if (i + 1 < argc && !strcmp(argv[i], "--scan"))
			g_scan = (u32)strtoul(argv[++i], 0, 0) & 3;
		else if (i + 1 < argc && !strcmp(argv[i], "--hole"))
		{
			if (sscanf(argv[++i], "%llu:%llu", &hole_at, &hole_n) != 2)
				return fprintf(stderr, "--hole at:n\n"), 2;
		}
		else if (i + 1 < argc && !strcmp(argv[i], "--vi"))
		{
			vic c{};
			if (sscanf(argv[++i], "%u:%u:%u:%i:%u", &c.w, &c.h, &c.fwd, (int*)&c.dbl, &c.stride) < 4)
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
		if (k15)
			test_k15(c, seed, stall, vb, x.w, x.h, x.fwd, (s32)x.dbl, x.stride, frames);
		else
			test_vi(c, seed, stall, vb, x.w, x.h, x.fwd, x.dbl, x.stride, frames, dump, urun, hole_at, hole_n);
		what += k15 ? " k15" : " vi";
	}
	if (nkf)
	{
		test_k15_fields(c, seed, stall, vb, nkf);
		what += " k15fields";
	}
	if (nks)
	{
		test_k15_safe(c, seed, stall, vb, nks);
		what += " k15safe";
	}
	if (nkt)
	{
		test_k15_totals(c, seed, stall, vb, nkt);
		what += " k15totals";
	}
	if (nav)
	{
		test_avlock(c, seed, stall, vb, nav);
		what += " avlock";
	}
	if (wchg)
	{
		test_wchg(c, seed, stall, vb);
		what += " wchg";
	}
	if (rst)
	{
		test_restart(c, seed, stall, vb);
		what += " restart";
	}
	if (flds)
	{
		test_fields(c, seed, stall, vb);
		what += " fields";
	}
	if (nswt)
	{
		test_switch(c, seed, stall, vb, nswt);
		what += " switch";
	}
	if (ntot)
	{
		test_totals(c, seed, stall, vb, ntot);
		what += " totals";
	}
	if (nlock)
	{
		test_lock(c, seed, stall, vb, nlock);
		what += " lock";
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
