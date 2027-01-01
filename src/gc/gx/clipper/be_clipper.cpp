//clipper backend (clipper.h , docs/de10/DE10.md 3 , 4) : the draws and bp ops through the ring / arena encoder (crl_enc)
//into clipper-rtl-lite's ring and the ddr3 window , or a tape
//
//guest ram (r0 , DE10.md 3) : gmem stays where it is , the window holds a mirror of the lines the core reads (GUEST_FWD 0 :
//guest ram byte reversed below GUEST_TOP , gmem's own le layout , so a line goes over as it is) . a shadow of what the
//window holds , a bit a line sent : an upload writes the lines that changed , after STATUS.IDLE when commands are queued
//(a queued segment may still read the old bytes) . what is uploaded : the ram maps a state samples (every reachable
//level , tex_map_ram_span) the first time in an epoch (it restarts at TEX_INVAL and sync , the sw cache's decode on
//first use) , a tmem load's source , a copy's destination (the bytes around a partial line) . a copy's destination is
//the core's ("owned") until sync / peek / poke / term read it back into gmem (gmem_dirty , tex_ram_written as sw_copy) ;
//uploads skip owned lines (the core's bytes are newer)
//
//window mode (--clipper-mem , DE10.md 3.1) : gmem's ram IS the window's (the io's gram : the board's mem_wc.ko maps it
//cached over gmem and write combining as gmem's second view , gmem.h) : no shadow , uploads , owned lines or read
//backs . the core reads what the guest flushed (dcbst / dcbf : the host's clean , queued , run at the guest's sync and
//here before every doorbell) and writes its copies where the guest reads them after its dcbi ; dma and 0xC go
//through the write combining view . the tape has no window mode (its MEM records are the uploads)
//
//async (--fpga-irq async , window mode only : the mirror's copies are read back at a sync) : a draw done / token is a FENCE
//w/ an interrupt , nothing waits for it here (gx_fifo.cpp does what comes after) . the arenas : a segment waits for the
//fence behind the last one in its set (the one before the last) , when it's opened
//
//errors (STATUS.ERROR , a ring that never drains , a fence that never comes) : the state line once , SOFT_RESET ,
//EFB_RESET , owned lines and the shadow forgotten , gx_be_failed , and on ; never a hang . one mutex around the io (the
//gx thread , peek/poke on the cpu thread , the vi hook on the emulation thread)
#include "clipper.h"
#include "cb_stats.h"
#include "gc/gx/gx_act.h"
#include "crl_enc.h"
#include "gc/gx/backend.h"
#include "gc/gx/gx_cp.h"
#include "gc/gx/gx_bbox.h"
#include "gc/gx/meas/gx_rec.h"
#include "gc/gx/sw/sw_int.h"
#include "gc/mem/gmem.h"
#include "gc/gc_config.h"
#include "gc/gc_context.h"
#include "gc/host/video_out.h"
#include "gc/host/shot.h"
#include "gc/host/audio_out.h"
#include "gc/host/av_clock.h"
#include "gc/host/fpga_irq.h"
#include "platform/plat.h"
#ifdef NGC_CLIPPER_DRV
#include "clipper_drv.h"
#include "cb_audio.h"
#include "cb_hdmi.h"
#include "cb_sync.h"
#endif

void* (*gx_clipper_sim_open)();

//============================================================ the io
struct cb_io
{
	virtual ~cb_io()
	{
	}
	//guest ram [pa , pa + n) (whole lines) from gmem into the window , the window's into gmem
	virtual void up(u32 pa, u32 n) = 0;
	virtual void down(u32 pa, u32 n) = 0;
	virtual void seginfo(const u32*)
	{
	}
	//down , elsewhere : guest ram [pa , pa + n) as the window has it now , the host bytes as they are ; false : no window
	virtual bool look(u32, u8*, u32)
	{
		return false;
	}
	virtual void ddr(u32 phys, const u32* w, u32 n) = 0;
	virtual void cmd(const u32* w, u32 n) = 0;
	//crl_sink's map , mapped
	virtual u32* map(u32, u32)
	{
		return 0;
	}
	virtual void mapped(u32, u32)
	{
	}
	//the prims it takes : CRL_RECORDS , _COMPACT , _RECS
	virtual u32 kind() = 0;
	//commands queued since the last idle
	virtual bool busy() = 0;
	//every command retired
	virtual void idle() = 0;
	//the next waits are the cpu thread's : the sound goes on in them (audio_out.h)
	virtual void cpu_waits(bool)
	{
	}
	//async : the last fence that retired (any thread , no lock) , fence v waited for , an error the core stopped w/
	virtual u32 fence_done()
	{
		return 0;
	}
	virtual void fence_wait(u32)
	{
	}
	virtual bool error()
	{
		return false;
	}
	virtual u64 clk()
	{
		return 0;
	}
	//the core is given up : nothing retires any more
	virtual bool off()
	{
		return false;
	}
	//the efb aperture : APER_ADDR a
	virtual u32 aper_rd(u32)
	{
		return 0;
	}
	virtual void aper_wr(u32, u32)
	{
	}
	//crl_board's VI , s->height 0 off
	virtual bool board()
	{
		return false;
	}
	virtual void vi(const vo_scan*)
	{
	}
	//a field of the game's , before its vi() : the HDMI out follows its rate (--hdmi-mode guest)
	virtual void field(const vo_field*)
	{
	}
	//its HDMI out is a 15 kHz one : cb_vi gives it vi15 , not vi
	virtual bool k15()
	{
		return false;
	}
	virtual void vi15(const vo_scan15*)
	{
	}
	//a frame's lines on the screen (15 kHz : a field's)
	virtual u32 vi_lines()
	{
		return VO_SCAN_H;
	}
	//it has alternating fields (CAPS)
	virtual bool vi_lit()
	{
		return false;
	}
	//gc_reset : SOFT_RESET , the start registers , RUN
	virtual void restart()
	{
	}
	//term : idle , VI off , RUN 0 (a tape : END)
	virtual void stop() = 0;
	//window mode (clipper_io's gram / cm)
	virtual u8* gram(u8*, u32, char* why, u32 nwhy)
	{
		snprintf(why, nwhy, "a tape has no window mode");
		return 0;
	}
	virtual bool cm(const gmem_cr*, u32)
	{
		return true;
	}
	//the stats band : PERF 0 , the band's pixels into VI_BAND (shown from then on) , the core clock
	virtual u32 perf0()
	{
		return 0;
	}
	virtual void band(const u8*)
	{
	}
	virtual f64 clk_mhz()
	{
		return 0;
	}
	virtual bool clk_oc()
	{
		return false;
	}
	//its sound counter is there : the clock from here on
	virtual void clock()
	{
	}
	//the driver's clipper_io (gx_clipper_io)
	virtual void* drv()
	{
		return 0;
	}
	//a tape's bytes so far
	virtual u64 tell()
	{
		return 0;
	}
};

static void lost();
//the stats band (--stats-band) : the arm's longest wait on the core (idle , ring room) in this second , ns
static u64 st_wmax;

//---------------------------------------------------------------- tape : a golden vector file , no core
struct tape_io : cb_io
{
	FILE* f;
	u8 b[1 << 16];
	u32 n = 0, nrec = 0, nfr = 0;
	u64 total = 0;//written , w/o b
	void flush()
	{
		total += n;
		if (n && fwrite(b, 1, n, f) != n)
			EMUWARN("gx clipper: tape write failed");
		n = 0;
	}
	void put(u32 v)
	{
		if (n + 4 > sizeof(b))
			flush();
		b[n] = (u8)v;
		b[n + 1] = (u8)(v >> 8);
		b[n + 2] = (u8)(v >> 16);
		b[n + 3] = (u8)(v >> 24);
		n += 4;
	}
	//n words as they are in memory (le) , big runs past the buffer
	void puts(const void* w, u32 nw)
	{
#if HOST_BIG_ENDIAN
		for (u32 i = 0; i < nw; i++)
			put(((const u32*)w)[i]);
#else
		u32 nb = nw * 4;
		if (n + nb > sizeof(b))
			flush();
		if (nb > sizeof(b) / 4)
		{
			flush();
			total += nb;
			if (fwrite(w, 1, nb, f) != nb)
				EMUWARN("gx clipper: tape write failed");
			return;
		}
		memcpy(b + n, w, nb);
		n += nb;
#endif
	}
	u32 kind() override
	{
		return gc_cfg.gx_compact;
	}
	u64 tell() override
	{
		return total + n;
	}
	//the prim arenas (mapped) : host memory , like the window's
	u32* arena[2] = { 0, 0 };
	u32* map(u32 phys, u32 nb) override
	{
		u32*& a = arena[phys != GV_PRIM_BASE(0)];
		if (!a)
			a = (u32*)plat_page_alloc(nb);
		return a;
	}
	void mapped(u32 phys, u32 nw) override
	{
		ddr(phys, arena[phys != GV_PRIM_BASE(0)], nw);
	}
	void rec(u32 type, u32 nw)
	{
		put(type << 24);
		put(nw);
		nrec++;
	}
	void up(u32 pa, u32 nb) override
	{
		rec(GV_MEM, 2 + nb / 4);
		put(pa);
		put(nb);
		for (u32 i = 0; i < nb; i += 4)
			put((u32)g_r8(pa + i) | (u32)g_r8(pa + i + 1) << 8 | (u32)g_r8(pa + i + 2) << 16 | (u32)g_r8(pa + i + 3) << 24);
	}
	void down(u32, u32) override
	{
	}
	void seginfo(const u32* w) override
	{
		rec(GV_SEGINFO, 6);
		puts(w, 6);
	}
	void ddr(u32 phys, const u32* w, u32 nw) override
	{
		rec(GV_DDR, 2 + nw);
		put(phys);
		put(nw * 4);
		puts(w, nw);
	}
	void cmd(const u32* w, u32 nw) override
	{
		rec(GV_CMD, nw);
		puts(w, nw);
		nfr += w[0] >> 24 == GV_OP_MARK && (w[0] >> 16 & GV_MARK_EOF);
	}
	bool busy() override
	{
		return false;
	}
	void idle() override
	{
	}
	void stop() override
	{
		rec(GV_END, GV_END_N);
		const crl_tot* t = crl_enc_tot();
		u32 e[GV_END_N] = { nrec, t->segments, t->prims, t->refs, t->copies, t->fences, t->inexact, nfr };
		for (u32 i = 0; i < GV_END_N; i++)
			put(e[i]);
		flush();
		fclose(f);
		for (u32* a : arena)
			if (a)
				plat_page_free(a, GV_PRIM_SIZE);
	}
};

static cb_io* tape_open(const char* fn)
{
	FILE* f = fopen(fn, "wb");
	if (!f)
	{
		printf("gx: clipper : can't write the tape %s\n", fn);
		return 0;
	}
	tape_io* t = new tape_io;
	t->f = f;
	u32 h[8] = { GV_MAGIC, GV_VERSION, RAM_SIZE, SW_EFB_W, SW_EFB_H, GX_TILE, 0, 0 };
	for (u32 i = 0; i < 8; i++)
		t->put(h[i]);
	//INIT : the reset's efb , tmem and copy ring (zeros)
	u32 ni = GV_TILES * 2048 + 0x100000 / 4 + GV_RING_BYTES / 4;
	t->rec(GV_INIT, ni);
	for (u32 i = 0; i < ni; i++)
		t->put(0);
	return t;
}

#ifdef NGC_CLIPPER_DRV
//---------------------------------------------------------------- the core : the board (/dev/mem) or the sim
struct drv_io : cb_io
{
	clipper_drv d;
	bool dead = false;
	f64 mhz = 75;
	bool oc = false;
	u32 hdmi = CLIPPER_1080P;//the HDMI out as asked last
	bool guest = false;//as the game's vi
	bool only15 = false;//a 15 kHz mode asked : no signal at the end
	cb_hdmi hg;
	s32 trim = 0;//pixels a line asked for on top
	u32 knd = CRL_RECORDS;//by VERSION (clipper_kind)
	u32 nerr = 0, ne9 = 0, nhang = 0;//times it stopped : an error , of these 0x09 (a box not in its tile) , no answer
	u32 vc = 0, bnd = 0;//VI_CTRL's scan out bits , the band's
	u32 kind() override
	{
		return knd;
	}
	clipper_io* c()
	{
		return d.io;
	}
	//guest ram [pa , pa + n) in the window : the host bytes as they are (le : reversed below GUEST_TOP , be : forward)
	u32 win(u32 pa, u32 n)
	{
		return d.fwd ? d.gtop + pa : d.gtop - pa - n;
	}
	//an error or a hang (the driver printed it) : SOFT_RESET , the start , EFB_RESET ; the core off if that fails
	void check()
	{
		if (!d.stop || dead)
			return;
		const u32 st = c()->rd(CLIPPER_STATUS), e = st & CLIPPER_ST_ERROR ? st >> 8 & 0xFF : 0;
		nerr += e != 0;
		ne9 += e == GV_ERR_TILE;
		nhang += !e;
		if (!gx_be_failed)
			printf("gx: clipper : the core stopped (above ; its prims : %s) , SOFT_RESET , the efb cleared , going on\n", clipper_kind_name(knd + 1));
		gx_be_failed = true;
		//err_reset stays : every later error stops the waits too (quiet : the lines once)
		d.quiet = true;
		d.stop = false;
		restart();
		//EFB_RESET done before going on : the caller's upload or arena write next (nothing queued)
		u32 w = GV_CMD_HDR(GV_OP_EFB_RESET, 0, 0);
		if (!dead)
			clipper_ring_cmd(&d, &w, 1);
		if (!dead && !d.stop)
			clipper_wait_idle(&d);
		if (d.stop)
		{
			printf("gx: clipper : the core doesn't recover , it's off\n");
			dead = true;
		}
		lost();
	}
	void restart() override
	{
		if (dead)
			return;
		if (!clipper_soft_reset(&d))
		{
			printf("gx: clipper : SOFT_RESET never finished (STATUS %08X) , the core is off\n", c()->rd(CLIPPER_STATUS));
			dead = true;
			return;
		}
		d.wp = d.rp = 0;
		d.pend = false;
		clipper_start(&d);
		c()->wr(CLIPPER_CTRL, CLIPPER_CTRL_RUN | clipper_ctrl(&d));
	}
	void up(u32 pa, u32 n) override
	{
		if (!dead)
			c()->mwr(win(pa, n), gptr(pa, n), n);
	}
	void down(u32 pa, u32 n) override
	{
		if (!dead)
			c()->mrd(win(pa, n), gptr(pa, n), n);
	}
	bool look(u32 pa, u8* d, u32 n) override
	{
		if (dead)
			return false;
		c()->mrd(win(pa, n), d, n);
		return true;
	}
	void ddr(u32 phys, const u32* w, u32 n) override
	{
		if (!dead)
			c()->mwr(phys, w, n * 4);
	}
	//the prims go into the window as they come : the set they're written to is the one of the segment before the last ,
	//which has retired (k_ddr waits for idle at every close , before the last one was queued ; async : k_map waited)
	u32* map(u32 phys, u32 n) override
	{
		return (u32*)c()->map(phys, n);
	}
	void cmd(const u32* w, u32 n) override
	{
		if (dead)
			return;
		u64 t = gc_cfg.stats_band ? clipper_ns() : 0;
		gx_act_set(&gx_act.core, 1);
		clipper_ring_cmd(&d, w, n);
		gx_act_set(&gx_act.core, 0);
		if (t && clipper_ns() - t > st_wmax)
			st_wmax = clipper_ns() - t;
		check();
	}
	bool busy() override
	{
		return d.pend && !dead;
	}
	void idle() override
	{
		if (!d.pend || dead)
			return;
		u64 t = gc_cfg.stats_band ? clipper_ns() : 0;
		gx_act_set(&gx_act.core, 1);
		clipper_wait_idle(&d);
		gx_act_set(&gx_act.core, 0);
		if (t && clipper_ns() - t > st_wmax)
			st_wmax = clipper_ns() - t;
		check();
	}
	void cpu_waits(bool on) override
	{
		d.waits = on ? audio_wait : 0;
	}
	u32 fence_done() override
	{
		return c()->rd(CLIPPER_FENCE_DONE);
	}
	void fence_wait(u32 v) override
	{
		if (dead)
			return;
		u64 t = gc_cfg.stats_band ? clipper_ns() : 0;
		gx_act_set(&gx_act.core, 1);
		clipper_wait_fence(&d, v);
		gx_act_set(&gx_act.core, 0);
		if (t && clipper_ns() - t > st_wmax)
			st_wmax = clipper_ns() - t;
		check();
	}
	bool error() override
	{
		return (c()->rd(CLIPPER_STATUS) & CLIPPER_ST_ERROR) != 0;
	}
	u64 clk() override
	{
		return c()->clk();
	}
	bool off() override
	{
		return dead;
	}
	u32 aper_rd(u32 a) override
	{
		if (dead)
			return 0;
		c()->wr(CLIPPER_APER_ADDR, a);
		return c()->rd(CLIPPER_APER_DATA);
	}
	void aper_wr(u32 a, u32 v) override
	{
		if (dead)
			return;
		c()->wr(CLIPPER_APER_ADDR, a);
		c()->wr(CLIPPER_APER_DATA, v);
	}
	bool board() override
	{
		return c()->board && !dead;
	}
	//as the driver's xfb_vi : 640 x 576 at most , lines doubled up to 270 (1080p shows 540 source lines) , 480p and 576p :
	//every field's , 480p the middle of more than it shows (clipper_vi_fit) . VI_XFB 32
	//byte aligned (RTL.md 6.14) : an xfb that isn't (XOF , a base w/o the shift) starts at the 32 byte boundary before
	//it , the width grown by the pixels in front ; its bits 0-1 the lit lines (an older bitstream drops them)
	void vi(const vo_scan* s) override
	{
		u32 pa = s->xfb, w = s->width, nl = s->height;
		if (!nl)
		{
			vc = 0;
			c()->wr(CLIPPER_VI_CTRL, bnd);
			return;
		}
		w += (pa & 31) >> 1;
		pa &= ~31u;
		w = w > 640 ? 640 : (w + 1) & ~1u;
		nl = nl > 576 ? 576 : nl;
		bool dbl;
		pa += clipper_vi_fit(hdmi, s->frame, &nl, &dbl) * s->stride;
		c()->wr(CLIPPER_VI_XFB, pa | s->lit);
		c()->wr(CLIPPER_VI_SIZE, w | nl << 16);
		c()->wr(CLIPPER_VI_STRIDE, s->stride);
		vc = 1 | (dbl ? 2 : 0);
		c()->wr(CLIPPER_VI_CTRL, vc | bnd);
	}
	bool k15() override
	{
		return clipper_hdmi_15k(hdmi);
	}
	//as vi() , a field at a time , each at its own address ; the picture where the game's vi has it , all of it on the screen
	void vi15(const vo_scan15* s) override
	{
		if (!s->height)
		{
			vc = 0;
			c()->wr(CLIPPER_VI_CTRL, bnd);
			return;
		}
		const u32 fr = (s->up & 31) >> 1;
		u32 w = s->width + fr;
		w = w > 640 ? 640 : (w + 1) & ~1u;
		s32 dx = s->dx - (s32)(fr / 2), m = (s32)(720 - w) / 2;
		m = m > 31 ? 31 : m;
		dx = dx > m ? m : dx < -m ? -m
		                          : dx;
		c()->wr(CLIPPER_VI_XFB, s->up & ~31u);
		c()->wr(CLIPPER_VI_XFB, (s->low & ~31u) | CLIPPER_VI_XFB_LOW);
		c()->wr(CLIPPER_VI_SIZE, w | ((u32)dx & 63) << CLIPPER_VI_DX | s->height << 16);
		c()->wr(CLIPPER_VI_STRIDE, s->stride);
		vc = 1;
		c()->wr(CLIPPER_VI_CTRL, vc | bnd);
	}
	void field(const vo_field* f) override
	{
		follow(f);
		if (avc_on)
			sync(f);
	}
	//--av-lock : the raster to be locked to is the mode as asked . 1080p's has no trims , and no game its rate . both trims have to be in
	//the driver's range (out of it they'd be the standard's) : a game that is off the standard's pixels isn't locked
	void sync_mode(u32 ht, u32 vt)
	{
		const bool k = clipper_hdmi_15k(hdmi), pal = hdmi == CLIPPER_576P || hdmi == CLIPPER_576I;
		const bool can = gc_cfg.av_lock && clipper_hdmi_total(hdmi, ht - 2, vt) && clipper_hdmi_total(hdmi, ht + 2, vt);
		//(BOARD.md 9.9 , 9.10 : 15 kHz's vsync is as far before the picture whatever the total)
		cb_sync_mode(&cb_sy, can ? ht : 0, vt, k ? pal ? vt - 576 - 44 : vt - 480 - 36 : pal ? 5
		                                                                                     : 9,
		             k && (vt & 1));
		trim = 0;
	}
	void sync(const vo_field* f)
	{
		cb_sync_in in = {};
		in.due = avc_good() && vo_due_off(&in.off);
		in.at = f->at;
		in.now = avc_cyc();
		in.ht = f->ht;
		in.vt = f->vt;
		in.il = f->interlaced;
		in.low = f->low;
		if (in.due && cb_sy.ht)
		{
			const u32 vs = c()->rd(CLIPPER_AUD_VS), l = cb_sy.il ? c()->rd(CLIPPER_VI_STATUS) : 0;
			cb_sync_vs(&cb_sy, &in, avc_cnt_cyc(vs), l, !cb_sy.il || c()->rd(CLIPPER_AUD_VS) == vs);
		}
		const s32 t = cb_sync_field(&cb_sy, &in);
		avc_q = cb_sy.q;
		if (t == trim)
			return;
		trim = t;
		clipper_ask_hdmi(&d, hdmi, cb_sy.ht + t, cb_sy.vt);
	}
	//--speed-log
	void sync_log()
	{
		static cb_sync o;
		u64 x;
		//(another run)
		if (cb_sy.n_late < o.n_late || cb_sy.n_lost < o.n_lost)
			o = {};
		if (!avc_good())
			printf("clock : the a9's timer (the sound counter failed)");
		else
			printf("clock : the board's sound , the a9's timer %+.1f ppm", -avc_ppb() * 1e-3);
		if (!vo_due_off(&x))
			printf(" , no speed limit");
		else if (hdmi == CLIPPER_1080P)
			printf(" , 1080p : the picture isn't locked");
		else if (!gc_cfg.av_lock)
			printf(" , --av-lock off");
		else
		{
			printf(" , picture %s", cb_sync_name(&cb_sy));
			if (cb_sy.st == CB_SYNC_LOCK)
				printf(" , the field %.2f ms before its vsync (%.2f wanted)", (cb_sync_want(&cb_sy) + cb_sy.err) / 486e3, cb_sync_want(&cb_sy) / 486e3);
			printf(" , %u trims , %u fields late", cb_sy.n_trim, cb_sy.n_late - o.n_late);
			if (cb_sy.n_lost != o.n_lost)
				printf(" , lost %u times", cb_sy.n_lost - o.n_lost);
		}
		printf("\n");
		o = cb_sy;
	}
	void follow(const vo_field* f)
	{
		if (!guest || !cb_hdmi_field(&hg, f->ht, f->vt, f->rate_mhz, f->interlaced ? CB_HDMI_I : f->prog ? CB_HDMI_P31
		                                                                                                 : CB_HDMI_P))
			return;
		if (hg.odd)
			printf("gx: clipper : HDMI out : the game's video is %u x %u at 27 MHz (%.2f Hz) , not near a standard : %s's own\n",
			       f->ht, f->vt, f->rate_mhz * 1e-3, clipper_hdmi_name(hg.mode, hg.vt));
		if (!hg.change)
			return;
		//not waited for : what the vi gets from here on is the new mode's , and it shows black till that runs
		hdmi = hg.mode;
		clipper_ask_hdmi(&d, hg.mode, hg.ht, hg.vt);
		sync_mode(hg.ht, hg.vt);
		printf("gx: clipper : HDMI out %s , %u x %u (%.2f Hz) , as the game\n", clipper_hdmi_name(hg.mode, hg.vt), hg.ht, hg.vt,
		       27e6 / (hg.ht * hg.vt));
	}
	u32 vi_lines() override
	{
		return k15() ? hdmi == CLIPPER_576I ? 288 : 240 : hdmi == CLIPPER_576P ? VO_MAX_H
		                                                                       : VO_SCAN_H;
	}
	bool vi_lit() override
	{
		return c()->rd(CLIPPER_BOARD_REV) >= 3 && (c()->rd(CLIPPER_CAPS) & CLIPPER_CAPS_FIELDS);
	}
	u32 perf0() override
	{
		return dead ? 0 : c()->rd(CLIPPER_PERF(0));
	}
	//the band's bytes aren't the core's : written whatever is queued
	void band(const u8* b) override
	{
		if (dead)
			return;
		c()->mwr(CLIPPER_BAND, b, CB_BAND_W * CB_BAND_H * 2);
		if (!bnd)
		{
			bnd = CLIPPER_VI_CTRL_BAND;
			c()->wr(CLIPPER_VI_BAND, CLIPPER_BAND);
			c()->wr(CLIPPER_VI_CTRL, vc | bnd);
		}
	}
	static drv_io*& avc_io()
	{
		static drv_io* p;
		return p;
	}
	static u32 aud_cnt()
	{
		return avc_io()->c()->rd(CLIPPER_AUD_CNT);
	}
	void clock() override
	{
		if (c()->rd(CLIPPER_BOARD_REV) < 3 || !(c()->rd(CLIPPER_CAPS) & CLIPPER_CAPS_AUD_CNT))
		{
			printf("gx: clipper : no sound counter in this bitstream (CAPS bit 4) : the a9's timer is the clock\n");
			return;
		}
		avc_io() = this;
		avc_open(aud_cnt);
		avc_log_hook = [] { avc_io()->sync_log(); };
	}
	void* drv() override
	{
		return c();
	}
	f64 clk_mhz() override
	{
		return mhz;
	}
	bool clk_oc() override
	{
		return oc;
	}
	void stop() override
	{
		if (nerr + nhang)
			printf("gx: clipper : the core stopped %u times (the first one's lines are above) : %u errors , %u of them 0x09 , %u hangs ; each cleared the efb\n", nerr + nhang, nerr, ne9, nhang);
		if (!dead)
		{
			idle();
			if (c()->board)
				c()->wr(CLIPPER_VI_CTRL, 0);
			c()->wr(CLIPPER_CTRL, clipper_ctrl(&d));
		}
		//what comes next finds 1080p ; after a 15 kHz run no signal till it has set a mode , whatever that is
		if (only15)
			clipper_hdmi_off(&d);
		else if (hdmi != CLIPPER_1080P)
			clipper_ask_hdmi(&d, CLIPPER_1080P, 0, 0);
		hdmi = CLIPPER_1080P;
		guest = only15 = false;
	}
	//guest ram's part of the window : GUEST_FWD 0 reversed below gtop , 1 forward from it (gmem's layout either way)
	u8* gram(u8* lo, u32 n, char* why, u32 nwhy) override
	{
		return c()->gram(lo, d.fwd ? d.gtop : d.gtop - n, n, why, nwhy);
	}
	//gmem's ranges (GMEM_CM_MAX at most , gmem's lock held) as the cached view's va (gptr) , one batch
	bool cm(const gmem_cr* r, u32 n) override
	{
		static mem_wc_range b[GMEM_CM_MAX];
		n = n > GMEM_CM_MAX ? GMEM_CM_MAX : n;
		for (u32 i = 0; i < n; i++)
			b[i] = { (u64)(uintptr_t)gptr(r[i].pa, r[i].n), r[i].n, r[i].op };
		return c()->cm(b, n);
	}
};

//the core's io open (the io is the caller's , never freed : the sim's is static , the board's mappings go w/ the
//process) : ID , SOFT_RESET , the start registers , the copy ring cleared , RUN , EFB_RESET
static cb_io* drv_open(clipper_io* io)
{
	drv_io* r = new drv_io;
	clipper_drv_init(&r->d, io, "gx: clipper");
	r->d.err_reset = true;
	if (HOST_BIG_ENDIAN)
	{
		r->d.fwd = true;
		r->d.gtop = CLIPPER_GBASE;
	}
	u32 id = io->rd(CLIPPER_ID);
	if (id != CLIPPER_ID_VAL)
	{
		printf("gx: clipper : ID %08X , not %08X (the bitstream loaded ? clipper-load --post ?)\n", id, CLIPPER_ID_VAL);
		delete r;
		return 0;
	}
	//a 15 kHz display : nothing else may reach it . a bitstream that can't (it sends 1080p since it was loaded) : not w/ this one
	const bool k15 = gc_cfg.hdmi_mode >= HDMI_480I;
	if (k15 && io->board && !clipper_hdmi_can(&r->d, CLIPPER_480I))
	{
		printf("gx: clipper : --hdmi-mode %s : THIS BITSTREAM HAS NO 15 kHz MODES (CAPS bit 5) , it sends 1080p (67 kHz) : not started .\n"
		       "gx: clipper : switch a 15 kHz only display off now , load the bitstream that came w/ this nullGC\n",
		       gc_cfg.hdmi_mode == HDMI_480I ? "480i" : gc_cfg.hdmi_mode == HDMI_576I ? "576i"
		                                                                              : "guest15");
		delete r;
		return 0;
	}
	//(what a killed run left on goes off now , not after the core's start , or when it doesn't or isn't started)
	if (k15 && io->board)
		clipper_hdmi_off(&r->d);
	//the prims it takes , before its start : the wrong ones would be an error at the first draw
	static_assert(GV_VERSION_RECORDS == CRL_RECORDS + 1 && GV_VERSION_COMPACT == CRL_COMPACT + 1 && GV_VERSION_RECS == CRL_RECS + 1, "the kinds");
	char why[256];
	const u32 kv = clipper_kind(&r->d, gc_cfg.clipper_strips, why, sizeof(why));
	if (!kv)
	{
		printf("gx: clipper : not started : %s\n", why);
		delete r;
		return 0;
	}
	r->knd = kv - 1;
	printf("gx: clipper : VERSION %u , --gx-prims %s%s\n", io->rd(CLIPPER_VERSION), clipper_kind_name(kv),
	       gc_cfg.clipper_strips ? " (--clipper-strips on)" : "");
	//the core clock (--clipper-clock , CLK : a switch resets crl_core , before the start) , its MHz from CLK_KHZ unless
	//--clipper-mhz
	int cur = clipper_get_clock(&r->d);
	if (cur >= 0 && (u32)cur != gc_cfg.clipper_clock)
	{
		if (!clipper_set_clock(&r->d, gc_cfg.clipper_clock))
			printf("gx: clipper : the core clock switch never finished (CLK %08X)\n", io->rd(CLIPPER_CLK));
		cur = clipper_get_clock(&r->d);
	}
	else if (cur < 0 && gc_cfg.clipper_clock)
		printf("gx: clipper : --clipper-clock oc : no clock switch in this bitstream (BOARD_REV < 2) , as it is\n");
	u32 k = cur >= 0 ? clipper_clock_khz(&r->d, (u32)cur) : 0;
	r->oc = cur == 1;
	r->mhz = gc_cfg.clipper_mhz > 0 ? gc_cfg.clipper_mhz : k ? k / 1000.0
	                                                         : 75;
	io->set_mhz(r->mhz);
	if (cur >= 0)
		printf("gx: clipper : core clock %s , %.3f MHz%s\n", r->oc ? "overclock (not timing closed)" : "base", k / 1000.0,
		       gc_cfg.clipper_mhz > 0 ? " (--clipper-mhz : timeouts at it)" : "");
	r->restart();
	if (!r->dead)
	{
		io->wr(CLIPPER_DBG_ADDR, CLIPPER_DBG_RING);
		for (u32 i = 0; i < GV_RING_BYTES / 4; i++)
			io->wr(CLIPPER_DBG_DATA, 0);
		u32 w = GV_CMD_HDR(GV_OP_EFB_RESET, 0, 0);
		clipper_ring_cmd(&r->d, &w, 1);
		clipper_wait_idle(&r->d);
	}
	if (r->dead || r->d.stop)
	{
		printf("gx: clipper : the core doesn't start\n");
		delete r;
		return 0;
	}
	//the HDMI out (--hdmi-mode) , before the first picture : 1080p too (a run that was killed may have left another) . guest :
	//480p till the game says otherwise , as the console's vi starts
	u32 want = gc_cfg.hdmi_mode;
	if (clipper_get_hdmi(&r->d) < 0)
	{
		if (want != HDMI_1080P)
			printf("gx: clipper : --hdmi-mode : 1080p only in this bitstream (CAPS bits 2 , 3) , the HDMI out stays at 1080p\n");
		return r;
	}
	r->guest = want == HDMI_GUEST || want == HDMI_GUEST15;
	r->only15 = k15;
	r->d.csync = gc_cfg.hdmi_csync;
	const bool conv = want == HDMI_GUEST15 && gc_cfg.hdmi_conv;
	r->hdmi = want == HDMI_GUEST || conv ? CLIPPER_480P : want == HDMI_576I ? CLIPPER_576I
	                                                      : k15             ? CLIPPER_480I
	                                                                        : want;
	if (!clipper_set_hdmi(&r->d, r->hdmi))
		printf("gx: clipper : the HDMI mode switch never finished (HDMI_MODE %08X)\n", io->rd(CLIPPER_HDMI_MODE));
	cb_hdmi_init(&r->hg, r->hdmi, want == HDMI_GUEST15, conv);
	//(a fixed mode : the standard's totals)
	const bool pal = r->hdmi == CLIPPER_576P || r->hdmi == CLIPPER_576I;
	cb_sy = {};
	r->sync_mode(pal ? 864 : 858, pal ? 625 : 525);
	if (r->hdmi != CLIPPER_1080P)
		printf("gx: clipper : HDMI out %s%s%s\n", clipper_hdmi_name(r->hdmi), r->k15() ? gc_cfg.hdmi_csync ? " (15 kHz , composite sync)" : " (15 kHz)" : conv ? " (31 kHz : 15 kHz for 240p and 288p)"
		                                                                                                                                                       : "",
		       r->guest ? " , then as the game's video" : "");
	return r;
}

static_assert(GMEM_CM_CLEAN == MEM_WC_CLEAN && GMEM_CM_INV == MEM_WC_INV && GMEM_CM_FLUSH == MEM_WC_FLUSH, "gmem's ops are mem_wc's");

//linux's ram over the window (/proc/iomem's System RAM reaching 0x30000000) : /dev/mem would map linux's own pages
static bool iomem_ok()
{
	FILE* f = fopen("/proc/iomem", "r");
	if (!f)
		return true;
	char l[256];
	bool ok = true;
	while (fgets(l, sizeof(l), f))
	{
		unsigned long long a, b;
		if (!strstr(l, "System RAM") || sscanf(l, " %llx-%llx", &a, &b) != 2 || (!a && !b))
			continue;
		if (a < CLIPPER_DDR_BASE + CLIPPER_DDR_SPAN && b >= CLIPPER_DDR_BASE)
			ok = false;
	}
	fclose(f);
	return ok;
}
#endif

//============================================================ the backend
static cb_io* io;
static plat_mutex* mx;
//what the window holds (gmem's layout) , a bit a 32 byte line sent
static u8* sh;
static u8* sent;
//the state's maps (st->seq) : the use flags , the ram ranges , the epoch they were sent in
static tev_ctx* tv;
static tex_ctx* tx;
static bool st_ok;
static u32 st_seq, st_tu, st_nr, st_ep;
static u32 st_lo[8], st_hi[8];
//the epoch : the ranges sent in it
static u32 ep;
struct cb_range
{
	u32 lo, hi;
};
static cb_range* ep_r;
static u32 ep_n, ep_cap;
//copy destinations the core wrote , not read back yet : rows of rb bytes , stride apart
struct cb_own
{
	u32 lo, hi, rows, rb, stride;
	bool tex;
};
static cb_own* ow;
static u32 ow_n, ow_cap;
static u32 n_xfb;
static u32 bb[4];
static bool bb_warn;
//window mode : gmem's ram is the window's
static bool win;
//async : set up . f_irq : the last fence has an interrupt ; f_lost : the ones that count as retired (the core was reset) ;
//ar_f : the fence behind the last segment in each arena set , ar_open : it has none yet
static bool as_ok, f_irq;
static u32 f_lost;
static u32 ar_f[2];
static bool ar_open[2];
static INLINE bool as_on()
{
	return as_ok && fpga_irq_on(FPGA_IRQ_GX);
}
static bool cm_warn;

static INLINE u8* shp(u32 pa, u32 n)
{
	return HOST_BIG_ENDIAN ? sh + pa : sh + RAM_SIZE - pa - n;
}

static INLINE bool is_sent(u32 pa)
{
	return sent[pa >> 8] >> ((pa >> 5) & 7) & 1;
}

static void new_epoch()
{
	ep++;
	ep_n = 0;
}

//the fences so far count as retired , no interrupt says so : the flag as if
static void fences_lost()
{
	u32 l = crl_enc_fence_last();
	if (__atomic_exchange_n(&f_lost, l, __ATOMIC_ACQ_REL) != l)
		fpga_irq_raise(FPGA_IRQ_GX);
}

//errors : the window's bytes not what the shadow says any more , owned lines lost
static void lost()
{
	memset(sent, 0, RAM_SIZE / 256);
	ow_n = 0;
	new_epoch();
	fences_lost();
}

static bool owned(u32 pa)
{
	for (u32 i = 0; i < ow_n; i++)
	{
		const cb_own* o = &ow[i];
		if (pa < o->lo || pa >= o->hi)
			continue;
		u32 d = pa - o->lo;
		if (!o->stride || o->stride == o->rb || d % o->stride < o->rb)
			return true;
	}
	return false;
}

//the lines of [lo , hi) the window doesn't have (or has older bytes of) , from gmem now ; owned lines stay
static void sync_range(u32 lo, u32 hi)
{
	if (win)
		return;
	if (hi > RAM_SIZE)
		hi = RAM_SIZE;
	if (lo >= hi)
		return;
	lo &= ~31u;
	hi = (hi + 31) & ~31u;
	bool ov = false;
	for (u32 i = 0; i < ow_n && !ov; i++)
		ov = ow[i].lo < hi && lo < ow[i].hi;
	u32 run = 0, rn = 0;
	for (u32 pa = lo; pa <= hi; pa += 32)
	{
		bool w = pa < hi && (!is_sent(pa) || memcmp(gptr(pa, 32), shp(pa, 32), 32)) && !(ov && owned(pa));
		if (w)
		{
			memcpy(shp(pa, 32), gptr(pa, 32), 32);
			sent[pa >> 8] |= (u8)(1 << ((pa >> 5) & 7));
			if (!rn)
				run = pa;
			rn += 32;
			continue;
		}
		if (!rn)
			continue;
		//a queued command may still read the old bytes
		if (io->busy())
			io->idle();
		io->up(run, rn);
		rn = 0;
	}
}

//the same destination again (an xfb a frame) : the one entry . a game that never syncs (no DRAW_DONE , no token : a
//GXFlush and a VI callback) adds one a copy w/o end : past OW_MAX the copies read back there (cb_op) , so the list ,
//owned()'s scan and the uploads stay short
#define OW_MAX 64
static void own_add(u32 lo, u32 hi, u32 rows, u32 rb, u32 stride, bool tex)
{
	if (win)
		return;
	for (u32 i = 0; i < ow_n; i++)
	{
		cb_own* o = &ow[i];
		if (o->lo == lo && o->hi == hi && o->rows == rows && o->rb == rb && o->stride == stride)
		{
			o->tex |= tex;
			return;
		}
	}
	if (ow_n == ow_cap)
	{
		u32 c = ow_cap * 2 + 16;
		cb_own* m = (cb_own*)realloc(ow, c * sizeof(cb_own));
		if (!m)
			return;
		ow = m;
		ow_cap = c;
	}
	ow[ow_n++] = { lo, hi, rows, rb, stride, tex };
}

static void down(u32 pa, u32 n, bool tex)
{
	if (pa >= RAM_SIZE)
		return;
	n = pa + n > RAM_SIZE ? RAM_SIZE - pa : n;
	GXR(gxr_mem(pa, pa + n));
	io->down(pa, n);
	memcpy(shp(pa, n), gptr(pa, n), n);
	for (u32 a = pa & ~31u; a < pa + n; a += 32)
		sent[a >> 8] |= (u8)(1 << ((a >> 5) & 7));
	if (tex)
		tex_ram_written(pa, n);
	gmem_dirty(pa, n);
}

//the owned lines back into gmem (every command retired first)
static void readback()
{
	if (!ow_n)
		return;
	if (io->busy())
		io->idle();
	for (u32 i = 0; i < ow_n; i++)
	{
		const cb_own* o = &ow[i];
		if (!o->stride || o->stride == o->rb)
			down(o->lo, o->hi - o->lo, o->tex);
		else
			for (u32 r = 0; r < o->rows; r++)
				down(o->lo + r * o->stride, o->rb, o->tex);
	}
	ow_n = 0;
}

//a screenshot (host/shot.h) , the cpu thread . window mode : gmem has it , no lock . mirror : the lines the core copied that
//aren't read back yet are only in the window (as they are : the core isn't waited for , nothing counts as read back) , gmem
//has the others . the lock once for the picture (a row each , the gx thread at the core in between : a wait a row , and a
//readback in the middle of the picture)
static bool cb_shot_lock(bool on)
{
	if (win || !io)
		return false;
	if (on)
		plat_mutex_lock(mx);
	else
		plat_mutex_unlock(mx);
	return true;
}

//locked
static bool cb_shot_row(u8* d, u32 pa, u32 n)
{
	bool any = false, all = false, ok = false;
	for (u32 i = 0; i < ow_n && !all; i++)
	{
		const cb_own* o = &ow[i];
		if (o->lo >= pa + n || pa >= o->hi)
			continue;
		any = true;
		all = pa >= o->lo && pa + n <= o->hi && (!o->stride || o->stride == o->rb || (pa - o->lo) % o->stride + n <= o->rb);
	}
	if (all)
		ok = io->look(pa, d, n);
	else if (any)
	{
		//(copies narrower than the picture) : line by line
		for (u32 o = 0, k; o < n; o += k)
		{
			k = 32 - ((pa + o) & 31);
			k = k > n - o ? n - o : k;
			u8* p = HOST_BIG_ENDIAN ? d + o : d + n - o - k;
			if (!owned(pa + o) || !io->look(pa + o, p, k))
				memcpy(p, gptr(pa + o, k), k);
		}
		ok = true;
	}
	return ok;
}

//the encoder's sink : arenas after STATUS.IDLE (the core may still read the set before last : one wait a segment)
static void k_seginfo(u32 id, u32 flags, u32 nprim, u32 ndraw, u32 nref, u32 nstate)
{
	u32 w[6] = { id, flags, nprim, ndraw, nref, nstate };
	io->seginfo(w);
}

static void k_ddr(u32 phys, const u32* w, u32 n)
{
	if (!as_on() && io->busy())
		io->idle();
	io->ddr(phys, w, n);
}

//window mode : what the guest flushed in the window before the core reads it
static void k_cmd(const u32* w, u32 n)
{
	if (win)
		gmem_cm_flush();
	u32 op = w[0] >> 24;
	if (op == GV_OP_SEGMENT)
		ar_open[w[1] != GV_PRIM_BASE(0)] = true;
	else if (op == GV_OP_FENCE)
	{
		f_irq = (w[0] >> 16 & 1) != 0;
		for (u32 i = 0; i < 2; i++)
			if (ar_open[i])
			{
				ar_f[i] = w[1];
				ar_open[i] = false;
			}
	}
	io->cmd(w, n);
}

//the last fence that retired , or was lost
static u32 fences_done()
{
	u32 v = io->fence_done(), l = __atomic_load_n(&f_lost, __ATOMIC_ACQUIRE);
	return (s32)(v - l) > 0 ? v : l;
}

//async : a segment starts in set s . the other set's , the last one queued , gets its fence now if none came after it
//(behind its COPY : this is a draw) , for the time that set is next ; this set's last one has had its : waited for
static void arena_wait(u32 s)
{
	if (ar_open[0] || ar_open[1])
		crl_enc_fence_raw(false);
	if ((s32)(fences_done() - ar_f[s]) < 0)
		io->fence_wait(ar_f[s]);
}

//gmem's queued maintenance (gmem_cm_set) : the cpu's sync , a doorbell (k_cmd) , dma ; an ioctl that fails is said
//once , the run goes on (the bytes may be stale)
static void cb_cm(const gmem_cr* r, u32 n)
{
	if (!io->cm(r, n) && !cm_warn)
	{
		printf("gx: clipper : window : the cache maintenance failed (above) , guest ram may be stale\n");
		cm_warn = true;
	}
}

static u32* k_map(u32 phys, u32 n)
{
	if (as_on())
		arena_wait(phys != GV_PRIM_BASE(0));
	return io->map(phys, n);
}

static void k_mapped(u32 phys, u32 n)
{
	io->mapped(phys, n);
}

static gx_psink* cb_pbegin(const gx_snap* st);
static gx_csink* cb_cbegin(const gx_snap* st, u32 cnt, u32 flags);
static const crl_sink cb_sink = { k_seginfo, k_ddr, k_cmd, 0, 0, 0, k_map, k_mapped };

//the stats band : a second's fields , copies , PERF 0 (busy clocks) , the most busy clocks in a field
static struct
{
	u64 t0;
	u32 fields, x0, p0, pf, fmax;
	gx_act_cnt act;
} sb;

static void stats_field(const vo_field* f)
{
	u64 now = plat_time_us();
	u32 p = io->perf0();
	f64 mhz = io->clk_mhz();
	cb_stats s = {};
	s.mhz = mhz;
	s.oc = io->clk_oc();
	s.cpu = gc_cfg.cpu_name ? gc_cfg.cpu_name : "interp";
	static u8 b[CB_BAND_W * CB_BAND_H * 2];
	char l0[96], l1[96], l2[96];
	//the first field : the band up w/ zeros , the second starts
	if (!sb.t0 || now < sb.t0)
	{
		sb = {};
		sb.t0 = now;
		sb.x0 = n_xfb;
		sb.p0 = sb.pf = p;
		gx_act_since(&sb.act);
		st_wmax = 0;
		cb_stats_lines(&s, l0, l1, l2, sizeof(l0));
		cb_stats_band(l0, l1, l2, b);
		io->band(b);
		shot_band = b;
		return;
	}
	//PERF 0 cleared (SOFT_RESET after an error) or wrapped : the busy count from here
	if (p < sb.pf)
		sb.p0 = sb.pf = p;
	sb.fields++;
	if (p - sb.pf > sb.fmax)
		sb.fmax = p - sb.pf;
	sb.pf = p;
	if (now - sb.t0 < 1000000)
		return;
	f64 dt = (now - sb.t0) * 1e-6;
	s.fields = sb.fields / dt;
	s.speed = f->rate_mhz ? s.fields * 100000.0 / f->rate_mhz : 0;
	s.copies = (n_xfb - sb.x0) / dt;
	s.busy = mhz > 0 ? (p - sb.p0) * 100.0 / (dt * mhz * 1e6) : 0;
	s.wait_ms = st_wmax * 1e-6;
	gx_act_cnt a = gx_act_since(&sb.act);
	if (a.n)
	{
		s.cpu_wait = (a.room + a.sync) * 100.0 / a.n;
		s.gx_idle = a.idle * 100.0 / a.n;
		s.gx_core = a.core * 100.0 / a.n;
	}
	s.frame_ms = mhz > 0 ? sb.fmax / (mhz * 1000.0) : 0;
	cb_stats_lines(&s, l0, l1, l2, sizeof(l0));
	cb_stats_band(l0, l1, l2, b);
	io->band(b);
	sb.t0 = now;
	sb.fields = sb.fmax = 0;
	sb.x0 = n_xfb;
	sb.p0 = p;
	st_wmax = 0;
}

//--scanlines fields and the board can
static bool vi_fields;

//the board's VI : the field's xfb (a cpu drawn one uploaded , a gx copy is in the window already) , or the whole
//frame's (vo_scan_out) ; the stats band
static void cb_vi(const vo_field* f)
{
	if (!io || !io->board())
		return;
	//(the gx thread may have it , at the core) . async : not waited for , the VI's registers are this thread's alone and
	//in window mode there's nothing to upload
	const bool lk = !as_on();
	if (lk)
	{
		gx_act_set(&gx_act.cpu, ACTC_SYNC);
		plat_mutex_lock(mx);
		gx_act_set(&gx_act.cpu, 0);
	}
	vo_scan s;
	io->field(f);
	if (io->k15())
	{
		//--scanlines and --deinterlace say nothing : the display does both itself
		vo_scan15 k;
		vo_scan_15k(&k, f, io->vi_lines());
		if (k.height)
		{
			const u32 n = (k.height - 1) * k.stride + k.width * 2;
			gmem_cm_flush();
			sync_range(k.up, k.up + n);
			if (k.low != k.up)
				sync_range(k.low, k.low + n);
		}
		io->vi15(&k);
		s.height = 0;
	}
	else
		//(guest15 w/ the interlaced games converted : the frame whenever there is one)
		vo_scan_out(&s, f, vi_fields && gc_cfg.hdmi_mode < HDMI_480I, !gc_cfg.no_weave || gc_cfg.hdmi_mode >= HDMI_480I, io->vi_lines());
	if (s.height)
	{
		//a cpu drawn xfb : uploaded , or flushed by the guest (window)
		gmem_cm_flush();
		sync_range(s.xfb, s.xfb + (s.height - 1) * s.stride + s.width * 2);
	}
	if (!io->k15())
		io->vi(&s);
	if (gc_cfg.stats_band)
		stats_field(f);
	if (lk)
		plat_mutex_unlock(mx);
}

//--clipper-mem : window when asked , or by default on the board when the io can (nullGC's mem_wc.ko) ; mirror else ,
//said why . window asked and not possible : init fails
static bool mem_mode(const char* s)
{
	const char* m = gc_cfg.clipper_mem;
	bool want = m ? !strcmp(m, "window") : s && !strcmp(s, "hw");
	if (!want)
		return true;
	char why[200];
	u8* uc = io->gram(gmem_ram_lo(), RAM_SIZE, why, sizeof(why));
	if (!uc)
	{
		if (m)
		{
			printf("gx: clipper : --clipper-mem window : %s\n", why);
			return false;
		}
		printf("gx: clipper : guest ram : the mirror (%s)\n", why);
		return true;
	}
	gmem_views(uc);
	gmem_cm_st = {};
	gmem_cm_set(cb_cm);
	win = true;
	//no shadow
	free(sh);
	sh = 0;
	printf("gx: clipper : guest ram : the window (cached + write combining views)\n");
	return true;
}

static bool cb_init()
{
	const char* s = gc_cfg.clipper_io;
	double mhz = gc_cfg.clipper_mhz > 0 ? gc_cfg.clipper_mhz : 75;
#if defined(__arm__) || defined(__aarch64__)
	if (!s)
		s = "hw";
#endif
	(void)mhz;
	mx = plat_mutex_create();
	sh = (u8*)calloc(RAM_SIZE, 1);
	sent = (u8*)calloc(RAM_SIZE / 256, 1);
	tv = tev_create();
	tx = tex_create();
	if (!mx || !sh || !sent || !tv || !tx)
		return false;
	if (!s)
		io = 0;
	else if (!strncmp(s, "tape:", 5))
	{
		if (gc_cfg.clipper_strips)
		{
			printf("gx: clipper : --clipper-strips on is about a core , a tape's prims are --gx-prims records|compact|strips\n");
			return false;
		}
		io = tape_open(s + 5);
	}
#ifdef NGC_CLIPPER_DRV
	else if (!strcmp(s, "sim"))
	{
		if (!gx_clipper_sim_open)
		{
			printf("gx: clipper : --clipper-io sim : only nullGC_clipsim has the sim\n");
			return false;
		}
		io = drv_open((clipper_io*)gx_clipper_sim_open());
	}
	else if (!strcmp(s, "hw"))
	{
		if (!iomem_ok())
		{
			printf("gx: clipper : linux's ram covers the core's ddr3 window 0x%08X-0x%08X (/proc/iomem) , not a de10-nano w/ a "
			       "clipper core , not touching it\n",
			       CLIPPER_DDR_BASE, CLIPPER_DDR_BASE + CLIPPER_DDR_SPAN - 1);
			return false;
		}
		char why[160];
		if (!clipper_hw_ready(why, sizeof(why)))
		{
			printf("gx: clipper : no clipper core to talk to : %s , not touching the bridge (clipper-load "
			       "clipper.rbf , clipper-load --post)\n",
			       why);
			return false;
		}
		clipper_hw_who = "gx: clipper";
		clipper_io* c = clipper_hw_open(0, mhz);
		if (!c)
		{
			printf("gx: clipper : the board's io didn't open (/dev/mem , above)\n");
			return false;
		}
		io = drv_open(c);
	}
#else
	else if (!strcmp(s, "sim") || !strcmp(s, "hw"))
	{
		printf("gx: clipper : --clipper-io %s : linux only\n", s);
		return false;
	}
#endif
	else
	{
		printf("gx: clipper : --clipper-io hw , sim (nullGC_clipsim) or tape:<file> , not '%s'\n", s ? s : "");
		return false;
	}
	if (!io)
	{
		if (!s)
			printf("gx: clipper : no io : --clipper-io hw , sim (nullGC_clipsim) or tape:<file> (hw is the default on arm)\n");
		return false;
	}
	win = cm_warn = false;
	if (!mem_mode(s))
	{
		delete io;
		io = 0;
		return false;
	}
	//the core's word for it (a tape's : --gx-prims)
	const u32 knd = io->kind();
	crl_enc_init(&cb_sink, knd);
	as_ok = f_irq = false;
	f_lost = 0;
	ar_open[0] = ar_open[1] = false;
#ifdef NGC_CLIPPER_DRV
	if (gc_cfg.fpga_irq && !win)
		printf("gx: clipper : --fpga-irq async needs guest ram in the window (--clipper-mem) , the gx waits for the core (sync)\n");
	else if (gc_cfg.fpga_irq)
		as_ok = fpga_irq_open(FPGA_IRQ_GX, (clipper_io*)io->drv());
	if (as_ok)
	{
		//(SOFT_RESET leaves FENCE_DONE)
		f_lost = ar_f[0] = ar_f[1] = io->fence_done();
		crl_enc_fence_from(f_lost);
	}
#endif
	gx_be_clipper.pbegin = knd == CRL_RECORDS ? cb_pbegin : 0;
	//(the windows write compact prims , records of 8 triangles come from the vertex at a time)
	gx_be_clipper.cbegin = knd == CRL_COMPACT && !gc_cfg.gx_old_verts ? cb_cbegin : 0;
	st_ok = false;
	ep = ep_n = ow_n = n_xfb = 0;
	sb = {};
	bb_warn = false;
	vo_post_hook = cb_vi;
	shot_lock_hook = cb_shot_lock;
	shot_row_hook = cb_shot_row;
	vi_fields = gc_cfg.scan_fields && io->board() && io->vi_lit();
	if (gc_cfg.scan_fields && io->board() && !vi_fields && gc_cfg.hdmi_mode < HDMI_480I)
		printf("gx: clipper : --scanlines fields : not in this bitstream , off (--deinterlace %s)\n", gc_cfg.no_weave ? "off" : "auto");
#ifdef NGC_CLIPPER_DRV
	io->cpu_waits(gc_cfg.gx_inline);
	if (io->board())
	{
		cb_audio_open((clipper_io*)io->drv());
		if (gc_cfg.av_clock)
			io->clock();
	}
#endif
	return true;
}

static void cb_reset()
{
	if (!io)
		return;
	plat_mutex_lock(mx);
	io->restart();
	__atomic_store_n(&f_lost, crl_enc_fence_last(), __ATOMIC_RELEASE);
	ar_open[0] = ar_open[1] = false;
	crl_enc_efb_reset();
	memset(sent, 0, RAM_SIZE / 256);
	ow_n = 0;
	new_epoch();
	st_ok = false;
	bb[0] = bb[2] = 0x3FE;
	bb[1] = bb[3] = 0;
	plat_mutex_unlock(mx);
}

static void cb_term()
{
	vo_post_hook = 0;
	shot_lock_hook = 0;
	shot_row_hook = 0;
	shot_band = 0;
#ifdef NGC_CLIPPER_DRV
	avc_close();
	cb_audio_close();
#endif
	if (io)
	{
		plat_mutex_lock(mx);
		crl_enc_close(0);
		if (as_ok)
			fpga_irq_close(FPGA_IRQ_GX);
		as_ok = false;
		readback();
		if (win)
		{
			//the window stays gmem's ram (the cached view) , one view again ; no dirty line left to land in the ddr3
			//later (the next core's) : all of it flushed
			gmem_cm_add(0, RAM_SIZE, GMEM_CM_FLUSH);
			gmem_cm_set(0);
			gmem_views(0);
			printf("gx: clipper : window : %llu lines maintained , %llu ranges in %llu batches\n",
			       (unsigned long long)gmem_cm_st.lines, (unsigned long long)gmem_cm_st.ranges,
			       (unsigned long long)gmem_cm_st.batches);
			win = false;
		}
		io->stop();
		delete io;
		io = 0;
		crl_enc_term();
		plat_mutex_unlock(mx);
	}
	if (tv)
		tev_destroy(tv);
	if (tx)
		tex_destroy(tx);
	if (mx)
		plat_mutex_destroy(mx);
	free(sh);
	free(sent);
	free(ep_r);
	free(ow);
	tv = 0;
	tx = 0;
	mx = 0;
	sh = sent = 0;
	ep_r = 0;
	ow = 0;
	ep_n = ep_cap = ow_n = ow_cap = 0;
}

//the texture state of a draw , its ram maps in the window
static void draw_tex(const gx_snap* st)
{
	if (!st_ok || st->seq != st_seq)
	{
		tex_setup(tx, st);
		tev_setup(tv, st);
		st_tu = crl_tex_use(tv, tx, st_lo, st_hi, 8, &st_nr);
		st_seq = st->seq;
		st_ok = true;
		st_ep = ep - 1;
	}
	if (st_ep == ep)
		return;
	//the ram maps not sent in this epoch
	for (u32 i = 0; i < st_nr; i++)
	{
		bool had = false;
		for (u32 k = 0; k < ep_n && !had; k++)
			had = ep_r[k].lo == st_lo[i] && ep_r[k].hi == st_hi[i];
		if (had)
			continue;
		GXR(gxr_mem(st_lo[i], st_hi[i], win));
		sync_range(st_lo[i], st_hi[i]);
		if (ep_n == ep_cap)
		{
			u32 c = ep_cap * 2 + 64;
			cb_range* m = (cb_range*)realloc(ep_r, c * sizeof(cb_range));
			if (!m)
				continue;
			ep_r = m;
			ep_cap = c;
		}
		ep_r[ep_n++] = { st_lo[i], st_hi[i] };
	}
	st_ep = ep;
}

static void cb_draw(const gx_snap* st, const gx_tri* t, u32 n)
{
	plat_mutex_lock(mx);
	draw_tex(st);
	crl_enc_draw(st, t, n, st_tu);
	plat_mutex_unlock(mx);
}

//the lock is held to pend
static gx_psink* cb_pbegin(const gx_snap* st)
{
	plat_mutex_lock(mx);
	draw_tex(st);
	gx_psink* s = crl_enc_pbegin(st, st_tu);
	if (!s)
		plat_mutex_unlock(mx);
	return s;
}

static gx_csink* cb_cbegin(const gx_snap* st, u32 cnt, u32 flags)
{
	plat_mutex_lock(mx);
	draw_tex(st);
	gx_csink* s = crl_enc_cbegin(st, cnt, flags, st_tu);
	if (!s)
		plat_mutex_unlock(mx);
	return s;
}
static void cb_pend()
{
	crl_enc_pend();
	plat_mutex_unlock(mx);
}

static void efb_idle(bool cpu);
static void cb_op(const gx_snap* st, u32 reg)
{
	plat_mutex_lock(mx);
	if (reg == BP_COPY)
	{
		s32 zr[4];
		crl_enc_close(crl_enc_zdead(st, zr) ? zr : 0);
		u32 lo, hi, rows, rb, stride;
		bool rng = crl_copy_range(st, &lo, &hi, &rows, &rb, &stride);
		//(the window has it , the core writes it)
		if (rng && !win)
			GXR(gxr_mem(lo, hi));
		if (rng)
			sync_range(lo, hi);
		crl_enc_copy(st);
		bool xfb = (st->bp[BP_COPY] >> 14) & 1;
		if (rng)
			own_add(lo, hi, rows, rb, stride, !xfb);
		if (xfb)
			crl_enc_mark_eof(n_xfb++);
		if (ow_n >= OW_MAX)
			efb_idle(false);
	}
	else if (reg == BP_PRELOAD || reg == BP_TLUT_LOAD)
	{
		crl_enc_tmem_close();
		u32 lo, hi;
		if (crl_tmem_src(st, reg, &lo, &hi))
		{
			GXR(gxr_mem(lo, hi, win));
			sync_range(lo, hi);
		}
		crl_enc_tmem(st, reg);
	}
	else if (reg == BP_TEX_INVAL)
	{
		crl_enc_tex_inval(st);
		new_epoch();
	}
	plat_mutex_unlock(mx);
}

static void cb_sync()
{
	plat_mutex_lock(mx);
	crl_enc_fence();
	io->idle();
	readback();
	new_epoch();
	plat_mutex_unlock(mx);
}

//locked : the core is given up , its fences are through
static void fence_off()
{
	if (io->off())
		fences_lost();
}

static u32 cb_fence(bool irq)
{
	plat_mutex_lock(mx);
	if (crl_enc_unfenced() || crl_enc_prims() || (irq && !f_irq))
	{
		crl_enc_fence(irq);
		new_epoch();
	}
	u32 v = crl_enc_fence_last();
	fence_off();
	plat_mutex_unlock(mx);
	return v;
}

static bool cb_fence_rest(u32* v)
{
	//(the gx side is idle : read w/o the lock)
	if (!crl_enc_unfenced() && f_irq)
		return false;
	plat_mutex_lock(mx);
	*v = crl_enc_fence_raw(true);
	fence_off();
	plat_mutex_unlock(mx);
	return true;
}

static u32 cb_fence_done()
{
	return fences_done();
}

static void cb_fence_wait(u32 v)
{
	plat_mutex_lock(mx);
	if ((s32)(fences_done() - v) < 0)
		io->fence_wait(v);
	fence_off();
	plat_mutex_unlock(mx);
}

//STATUS.ERROR , or nothing moved for W_CLK clocks (no fence retired , none came) : then the wait , w/ its watchdog
#define W_CLK 50000000
static void cb_fence_watch()
{
	static u32 v0, l0;
	static u64 c0;
	u32 v = fences_done(), l = crl_enc_fence_last();
	u64 c = io->clk();
	if (v != v0 || l != l0 || c < c0)
	{
		v0 = v;
		l0 = l;
		c0 = c;
	}
	if (!io->error() && c - c0 < W_CLK)
		return;
	c0 = c;
	cb_fence_wait(l);
}

//peek / poke : the efb idle (a FENCE when the last command wasn't one) , the copies read back
static void efb_idle(bool cpu)
{
	crl_enc_close(0);
	if (crl_enc_unfenced())
		crl_enc_fence();
	io->cpu_waits(cpu || gc_cfg.gx_inline);
	io->idle();
	io->cpu_waits(gc_cfg.gx_inline);
	readback();
}

static u32 cb_peek(u32 x, u32 y, bool z)
{
	if (x >= SW_EFB_W || y >= SW_EFB_H)
		return 0;
	plat_mutex_lock(mx);
	efb_idle(true);
	u32 r = io->aper_rd(x | y << 10 | (z ? 1u << 20 : 0)) & 0xFFFFFF;
	plat_mutex_unlock(mx);
	if (z)
		return r;
	u8 c[4];
	sw_efb_dec(sw_fmt(&gx_bp), r, c);
	u32 ar = gc_ctx()->pe.cfg[4] & 3;
	u32 a = ar == 0 ? 0 : ar == 1 ? 255
	                              : c[3];
	return a << 24 | (u32)c[0] << 16 | (u32)c[1] << 8 | c[2];
}

static void cb_poke(u32 x, u32 y, bool z, u32 v)
{
	if (x >= SW_EFB_W || y >= SW_EFB_H)
		return;
	u32 e = v & 0xFFFFFF;
	if (!z)
	{
		u8 c[4] = { (u8)(v >> 16), (u8)(v >> 8), (u8)v, (u8)(v >> 24) };
		e = sw_efb_enc(sw_fmt(&gx_bp), c);
	}
	plat_mutex_lock(mx);
	efb_idle(true);
	io->aper_wr(x | y << 10 | (z ? 1u << 20 : 0), e);
	plat_mutex_unlock(mx);
}

//as be_null : the core doesn't count bbox pixels
static void cb_bbox_set(u32 i, u32 lo, u32 hi)
{
	bb[i * 2] = lo;
	bb[i * 2 + 1] = hi;
}

static void cb_bbox_get(u16 v[4])
{
	if (!bb_warn)
		printf("gx: clipper : the game reads the pe bounding box , the core doesn't count it (the values written)\n");
	bb_warn = true;
	gx_bbox_out(bb, v);
}

u32 gx_clipper_owned()
{
	return ow_n;
}

bool gx_clipper_window()
{
	return win;
}

void* gx_clipper_io()
{
	return io ? io->drv() : 0;
}

#if NGC_GX_REC
void gx_clipper_save(gxr_clip* c)
{
	plat_mutex_lock(mx);
	crl_enc_at(&c->id, &c->set, false);
	c->fence = crl_enc_fence_last();
	c->xfb = n_xfb;
	c->compact = io->kind();
	c->window = win;
	//(each copy adds one after it looked at OW_MAX)
	static_assert(GXR_OWN > OW_MAX, "the owned ranges");
	c->nown = ow_n < GXR_OWN ? ow_n : GXR_OWN;
	for (u32 i = 0; i < c->nown; i++)
		c->own[i] = { ow[i].lo, ow[i].hi, ow[i].rows, ow[i].rb, ow[i].stride, ow[i].tex };
	if (!win)
	{
		memset(sent, 0, RAM_SIZE / 256);
		new_epoch();
		st_ok = false;
	}
	plat_mutex_unlock(mx);
}

void gx_clipper_load(const gxr_clip* c)
{
	plat_mutex_lock(mx);
	u32 id = c->id, set = c->set;
	crl_enc_drop();
	crl_enc_at(&id, &set, true);
	//(async : the numbers go on , the arenas' last fences are of this run)
	if (!as_ok)
		crl_enc_fence_from(c->fence);
	n_xfb = c->xfb;
	memset(sent, 0, RAM_SIZE / 256);
	new_epoch();
	st_ok = false;
	ow_n = 0;
	for (u32 i = 0; i < c->nown; i++)
		own_add(c->own[i].lo, c->own[i].hi, c->own[i].rows, c->own[i].rb, c->own[i].stride, c->own[i].tex);
	plat_mutex_unlock(mx);
}

u64 gx_clipper_tape()
{
	return io ? io->tell() : 0;
}
#endif

gx_backend gx_be_clipper = {
	"clipper",
	cb_init,
	cb_reset,
	cb_term,
	cb_draw,
	cb_op,
	cb_sync,
	cb_peek,
	cb_poke,
	cb_bbox_set,
	cb_bbox_get,
	cb_pbegin,
	cb_pend,
	cb_cbegin,
	false,
	cb_fence,
	cb_fence_rest,
	cb_fence_done,
	cb_fence_wait,
	cb_fence_watch,
};
