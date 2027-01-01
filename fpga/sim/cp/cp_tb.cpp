//cp_tb : crl_cp , the command processor (docs/fpga/RTL.md 6.12) , alone : everything below it in c
//  cp_tb --gold file.ngv [opts] : the golden vectors through mdl_cmd (hooks tile_begin / tile_end) and the dut on the
//    same ring in a c ddr3 (tb_ddr3) . stubs : the pipe (takes pf_* , reads the setup slots through both ports , keeps
//    the state slots from the broadcast , compares every present word w/ the model's ref , retires refs after random
//    delays , front_idle / pipe_idle , fails on a broadcast to a slot w/ refs in flight or a setup slot reused while
//    the front reads it) , the pe's tile commands (BEGIN values vs the model's state before the tile , SWAP after the
//    eot's retire) , the tile engine (LOAD planes / merge values , STORE writes the model's final planes w/ its dirty
//    bits , ZDEAD , FLUSH as mdl_tile_flush) , the copy (the model's post-copy guest ram , tiles , tile states through
//    ts_* / fl_*) , tex_l1's invalidates (vs the model's tc_drop) , tex_filt's TLUT port . checks : tiles via ddr3 and
//    the DBG tile state , TMEM via ddr3 , PEEK / POKE through the aperture , the tile state after every command
//  cp_tb --rand n [opts] : n random segments (compact prims w/ vertices of every size , shared , a last one that ends at
//    PRIM_SIZE , states from a small pool w/ shared groups , random tile states) , the expected refs from gold_prim / the state words , the tile state rule of 9.1
//  cp_tb --directed [opts] : every error code (vs the model's) , ERR_INFO / ERR_DATA , the IRQ , SOFT_RESET in a
//    segment , JUMP , NOPs , a ring that wraps , FENCE , the aperture and DBG
//  a core w/ STRIPS (the define STRIPS , crl_cp_rec.sv) : --rand makes strip (and list) records too and refs w/ a bit a triangle , what
//    each must give is a prim of its own w/ the box as xc_test makes it ; --directed their errors , no golden vectors (they have
//    today's refs)
//  opts : --far (the pe far behind , few refs w/ a pixel) , --seed s , --stall p , --lat lo:hi , --wait p , --long (long retire delays : many drains) , --fwd (GUEST_FWD 1)
//    , --ring bytes , -v , +verilator+...
#include "tb.h"
#include "tb_ddr3.h"
#include "mdl_suc.h"
#include "gold_read.h"
#include "Vcrl_cp.h"
#include <stdarg.h>
#include <deque>
#include <vector>

#ifndef SETUP_SLOTS
#define SETUP_SLOTS 64
#endif

//the dut's address map (COMMANDS.md 3.2 , RTL.md 4.10)
static const u32 RING_BASE = 0x30000000, FENCE_A = 0x30040000, TMEM_B = 0x30100000, EFB_B = 0x32C00000,
                 GTOP = 0x35800000;
static u32 RING_SZ = 0x40000, GSIZE = 0x1800000;

//registers (byte offset >> 2)
enum
{
	R_ID = 0x00,
	R_CTRL = 0x02,
	R_STATUS = 0x03,
	R_RBASE = 0x04,
	R_RSIZE = 0x05,
	R_WPTR = 0x06,
	R_RPTR = 0x07,
	R_FDONE = 0x08,
	R_FADDR = 0x09,
	R_IST = 0x0A,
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
	R_PCTRL = 0x1F,
	R_PERF = 0x20
};

static Vcrl_cp* V;
static tb<Vcrl_cp>* T;
static tb_ddr3* D;
static tb_rng R(1);
static u32 nfail, stall = 25, dmul = 1;
static bool fwd, verbose, longd;
static u64 n_refs, n_tiles, n_segs, n_cmds, n_loads;

static bool nfail_mute;//the directed error tests : the stubs see what the dut did before the error
static void fail(const char* f, ...)
{
	if (nfail_mute)
		return;
	nfail++;
	if (nfail > 30)
		return;
	va_list a;
	va_start(a, f);
	printf("cp_tb: clock %llu : ", (unsigned long long)T->clk);
	vprintf(f, a);
	printf("\n");
	va_end(a);
}
//a hang : the bench stops (the next accesses would hang too)
static void hang(const char* f, ...)
{
	va_list a;
	va_start(a, f);
	printf("cp_tb: clock %llu : ", (unsigned long long)T->clk);
	vprintf(f, a);
	printf(" : stopped\n");
	va_end(a);
	exit(1);
}

static u32 txy(u32 t)
{
	return (t / 20) << 5 | (t % 20);
}
static u32 gphys(u32 pa)
{
	return fwd ? GTOP + pa : GTOP - 1 - pa;
}
static void g_wr(u32 pa, const u8* b, u32 n)
{
	for (u32 i = 0; i < n; i++)
		D->wr(gphys(pa + i), &b[i], 1);
}
static u8 g_rd(u32 pa)
{
	u8 v;
	D->rd(gphys(pa), &v, 1);
	return v;
}
static u32 efb_a(u32 t, bool z)
{
	return EFB_B + (z ? 0x200000 : 0) + t * 4096;
}
static u32 rows(u32 t)
{
	return t >= 320 ? 16 : 32;
}

//============================================================ what the dut must do (filled by the model's hooks or the
//random generator)
struct xref
{
	u32 w[192];
	u32 ncol, ntex, hdr;
};
static u32 n_tz;//refs that got a coordinate
//a prim w/o a coordinate whose state makes texture requests gets one that is 0 (COMMANDS.md 5.4.1) : its flags word
static void xr_tz(xref* q, const gold_ddr* d, u32 sb)
{
	if (q->ntex)
		return;
	auto rd = [&](u32 a) { return gold_ddr_r32(d, a); };
	u32 g = sb + (rd(sb + q->hdr * 32 + 12) & 0x7FFFFF) * 32, gm = rd(g), e = gm >> 16 & 7;
	for (u32 i = 0; i <= (gm >> 10 & 15); i++)
		e |= rd(g + (29 + i / 2) * 4) >> (i & 1 ? 18 : 6) & 1;
	if (!e)
		return;
	q->ntex = 1;
	q->w[GX_PRIM_W_FLAGS] |= 1 | GX_PF_TC0;
	n_tz++;
}
struct xtile
{
	u32 t = 0;
	mdl_tst pre = {};
	std::vector<xref> refs;
	std::vector<u32> c, z;
	bool cw = false, zw = false, dead = false;
	bool load() const
	{
		return !(pre.cpend && pre.cmask == 0xFFFFFF) || !pre.zpend;
	}
};
static std::vector<xtile> xt;//the running segment's tiles
static mdl_tst tsm[MDL_TILES];//the dut's tile states as they must be (random , directed)
static u32 seg_sb;//its STATE_BASE
static bool seg_on;
static u32 seg_n;

//============================================================ stubs
//---- the pipe
struct pref
{
	int kind;//0 ref , 1 eot , 2 flush
	u32 slot, ss;
	std::vector<u8> qa, qb;//quads still to read
	const xref* x;
	bool hid = false;//no pixel
};
static std::deque<pref> fq;//the front (isp_raster , isp_hsr's open batch , tsp_att)
static std::deque<std::pair<u64, pref>> bq;//behind the front , retire times
static u32 hidp = 25;//% of the refs w/o a pixel (each segment its own , 0 - 98) : the tsp never reads them , the pe never sees them
static bool farm = false;//--far : a state for 150 refs , every 70th ref has a pixel and the pe is 4000 clocks behind : many rounds of the setup ring w/o an idle pipe
static u32 bmax = 8, inflight[4];
static int pe_take = -1;//the pe took a quad of this setup slot the clock before
static u64 eots_done, swaps, swap_at;
static u32 ie, ir_;//the tile the issue is at , its next ref
//read pipelines (PR_LAT 2)
struct prd
{
	bool v;
	u32 q;
	const xref* x;
	u32 slot;
};
static prd pa_p[3], pb_p[3];
//the state slots as the broadcast left them : key addr * 2 + bit 23
struct sslot
{
	u32 isp, wmask;
	u32 r[512];
	bool h[512];
};
static sslot ss[4];

static bool present(const xref* x, u32 w)
{
	if (w < 22)
		return true;
	if (w < 46)
		return (w - 22) / 12 < x->ncol;
	//what the readers don't look at isn't written (docs/fpga/SETUP.md 2.4) : tk w/o a coordinate , a TC0's planes , a
	//TCA's q
	if (w < 48)
		return x->ntex != 0;
	u32 t = (w - 48) / 18, fl = x->w[GX_PRIM_W_FLAGS];
	return t < x->ntex && !(fl & GX_PF_TC0 << t) && !((fl & GX_PF_TCA << t) && (w - 48) % 18 >= 12);
}

static u32 ddr_r32(u32 a)
{
	return D->r32(a);
}

static void check_state(u32 s, u32 hdr)
{
	u32 a = seg_sb + hdr * 32;
	u32 isp = ddr_r32(a), wm = ddr_r32(a + 4) & 0xFFFFFF;
	if (ss[s].isp != isp || ss[s].wmask != wm)
		fail("state slot %u : header %u : isp %08X wmask %06X , expected %08X %06X", s, hdr, ss[s].isp, ss[s].wmask, isp, wm);
	static const u32 gw[4] = { GV_PE_WORDS, GV_TEVC_WORDS, GV_TEVK_WORDS, GV_TEX_WORDS };
	//the later word of a key wins (as the units' registers)
	static u32 xv[512];
	static bool xh[512];
	memset(xh, 0, sizeof(xh));
	for (u32 k = 0; k < 4; k++)
	{
		u32 p = ddr_r32(a + 8 + k * 4) & 0x7FFFFFF;//(STRIPS : the scissor's bits above)
		for (u32 i = 0; i < gw[k]; i++)
		{
			u32 v = ddr_r32(seg_sb + p * 32 + i * 4);
			if (v >> 24 == 0xFF)
				continue;
			u32 key = (v >> 24) * 2 + ((v >> 24) >= 0xE0 && (v >> 24) <= 0xE7 ? (v >> 23 & 1) : 0);
			xv[key] = v & 0xFFFFFF;
			xh[key] = true;
		}
	}
	u32 nb = 0;
	for (u32 k = 0; k < 512; k++)
		if (xh[k] && (!ss[s].h[k] || ss[s].r[k] != xv[k]))
		{
			if (nb++ < 3)
				fail("state slot %u : header %u : bp %02X%s : %06X , expected %06X%s", s, hdr, k >> 1, k & 1 ? " (bit 23)" : "",
				     ss[s].r[k], xv[k], ss[s].h[k] ? "" : " (never sent)");
		}
}

//---- the pe
static u64 busy_to;
static u32 kb;//BEGINs this segment
static bool st_tbf;//a STORE's tbf not seen yet (BEGIN then is a protocol error)

//---- the tile engine
struct teop
{
	bool on;
	u32 op, t;
	u64 t_tbf, t_done;
	bool sc, sz, tbf_done;
};
static teop te;
static u32 kl, ks;//LOADs , STOREs this segment
static u32 te_k;//the LOAD's table entry
static std::vector<u64> t_rdy;//per table entry : the clock its buffer is ready for the z port (LOAD's te_tbf , else
//BEGIN's fill done) ; ~0 not yet . its refs and eot only after it
static u64 sw0;//swaps at the segment's start

//---- the copy
struct cact
{
	int kind;//0 flush , 1 ts read check , 2 ts write
	u32 t;
	mdl_tst s;
};
static std::vector<u32> cy_w, cy_x;
static std::vector<cact> cy_act;
static size_t cy_i;
static int cy_st;//0 idle , 1 words , 2 acting , 3 wait fl_done , 4 done
static u32 cring[512];
static u32 cr_d[3];
static bool cr_v[3];
static bool tsr_v[3];
static mdl_tst tsr_x[3];
static bool tsr_chk[3];
static std::vector<std::pair<u32, std::vector<u8>>> cy_ram;//guest bytes the copy writes (pa , bytes)
static std::vector<std::pair<u32, std::vector<u32>>> cy_tiles;//ddr words the copy writes (addr , words)

//---- tex_l1 , tex_filt
static std::deque<u32> inv_x;//expected invalidate kinds
static bool inv_chk = true;
static u16 tl[4096];
static bool tl_k[4096];

//---- wr_idle : low a few clocks after a write beat (now and then many : mem's queue behind other masters)
static u32 wr_busy;
static bool wri_p;//wr_idle in the clock before
static bool wr_slow;//every write 20-80 clocks (the directed wr_idle tests)
static bool beat_p;//a beat moved on the port the clock before (mem's beat , PERF 31)

//---- the register port
static bool rg_on, rg_wr_, rg_taken, rg_got;
static u32 rg_a_, rg_wd_, rg_rd_;

static void set_w(VlWide<3>& w, const mdl_tst& s)
{
	u32 b[3] = {};
	//{ZVAL 24 , CVAL 24 , CMASK 24 , ZPEND , CPEND}
	u64 lo = (u64)(s.cpend ? 1 : 0) | (u64)(s.zpend ? 2 : 0) | (u64)(s.cmask & 0xFFFFFF) << 2 | (u64)(s.cval & 0xFFFFFF) << 26 | (u64)(s.zval & 0x3FFF) << 50;
	b[0] = (u32)lo;
	b[1] = (u32)(lo >> 32);
	b[2] = (s.zval & 0xFFFFFF) >> 14;
	w[0] = b[0];
	w[1] = b[1];
	w[2] = b[2];
}
static mdl_tst get_w(const u32* w)
{
	mdl_tst s;
	u64 lo = (u64)w[0] | (u64)w[1] << 32;
	s.cpend = lo & 1;
	s.zpend = lo >> 1 & 1;
	s.cmask = (u32)(lo >> 2) & 0xFFFFFF;
	s.cval = (u32)(lo >> 26) & 0xFFFFFF;
	s.zval = ((u32)(lo >> 50) & 0x3FFF) | (w[2] & 0x3FF) << 14;
	return s;
}
static bool ts_eq(const mdl_tst& a, const mdl_tst& b)
{
	return a.cpend == b.cpend && a.zpend == b.zpend && a.cmask == b.cmask && a.cval == b.cval && a.zval == b.zval;
}

//srst : every unit below the cp reset (the stubs drop what they hold)
static void stub_reset()
{
	fq.clear();
	bq.clear();
	pe_take = -1;
	memset(inflight, 0, sizeof(inflight));
	eots_done = swaps = swap_at = 0;
	busy_to = 0;
	st_tbf = false;
	te.on = false;
	for (u32 i = 0; i < 3; i++)
		pa_p[i].v = pb_p[i].v = false;
	if (cy_st)
		cy_st = 0;
}

//the front's first batch is closed : a flush or an eot behind it , or bmax refs
static bool front_closed()
{
	u32 nr = 0;
	for (const pref& q : fq)
		if (q.kind != 0)
			return true;
		else
			nr++;
	return nr >= bmax;
}

//============================================================ one clock
static void step()
{
	u64 now = T->clk;
	//---- inputs
	tb_ddr3::out o;
	D->pre(&o);
	V->m_wait = o.wait;
	V->m_rv = o.rv;
	for (u32 i = 0; i < 4; i++)
		V->m_rd_d[i] = o.rd[i];
	wri_p = V->wr_idle;
	V->wr_idle = wr_busy == 0;
	V->mem_idle = wr_busy == 0 && !te.on;//mem's idle : the writes and the tile engine (the cp waits for its reads)
	V->m_beat = beat_p;
	//pipe
	V->pf_rdy = !R.pct(stall) && fq.size() < 24;
	V->front_idle = fq.empty();
	V->pipe_idle = fq.empty() && bq.empty();
	V->batch_only = bq.empty() && (fq.empty() || !front_closed());
	V->pe_v = pe_take >= 0;
	V->pe_p = pe_take >= 0 ? (u32)pe_take : R.u32n(64);
	pe_take = -1;
	//setup store reads : the oldest front ref w/ quads to read (the tsp's port : its batch closed , not a ref w/o a pixel ; a
	//port B read frees the slots before its ref : isp_raster , in ref order , is through w/ their port A by then)
	V->pra_re = 0;
	V->prb_re = 0;
	pa_p[0].v = pb_p[0].v = false;
	for (pref& p : fq)
		if (p.kind == 0 && !p.qa.empty())
		{
			if (R.pct(stall))
				break;
			V->pra_re = 1;
			V->pra_slot = p.slot;
			V->pra_q = p.qa.back();
			pa_p[0] = { true, p.qa.back(), p.x, p.slot };
			p.qa.pop_back();
			break;
		}
	for (pref& p : fq)
		if (p.kind == 0 && !p.qa.empty())
			break;
		else if (p.kind == 0 && !p.qb.empty())
		{
			if (R.pct(stall) || !front_closed())
				break;
			V->prb_re = 1;
			V->prb_slot = p.slot;
			V->prb_q = p.qb.back();
			pb_p[0] = { true, p.qb.back(), p.x, p.slot };
			p.qb.pop_back();
			break;
		}
	//pe
	V->busy = now < busy_to;
	//tile engine
	V->te_rdy = !te.on && !R.pct(stall);
	V->te_tbf = te.on && !te.tbf_done && now >= te.t_tbf;
	V->te_done = te.on && te.tbf_done && now >= te.t_done;
	V->te_sc = V->te_done && te.sc;
	V->te_sz = V->te_done && te.sz;
	//copy
	V->cy_rdy = cy_st == 1 && !R.pct(stall);
	V->cy_done = cy_st == 4;
	V->cr_rd = cr_v[2] ? cr_d[2] : 0;
	V->ts_re = 0;
	V->ts_we = 0;
	V->fl_v = 0;
	bool ts_rq = false, ts_wq = false, fl_q = false;
	if (cy_st == 2 && cy_i < cy_act.size() && !R.pct(stall))
	{
		const cact& a = cy_act[cy_i];
		if (a.kind == 0)
		{
			V->fl_v = 1;
			V->fl_t = a.t;
			fl_q = true;
		}
		else if (a.kind == 1)
		{
			V->ts_re = 1;
			V->ts_t = a.t;
			ts_rq = true;
		}
		else
		{
			V->ts_we = 1;
			V->ts_wt = a.t;
			set_w(V->ts_wd, a.s);
			ts_wq = true;
		}
	}
	//tex_l1 , tex_filt
	//(busy w/ an invalidate the clock after it took one , as tex_l1 : the cp's valid falls a clock late)
	static bool inv_p;
	V->inv_rdy = !inv_p && !R.pct(stall);
	//register port
	V->rg_rd = rg_on && !rg_taken && !rg_wr_;
	V->rg_wr = rg_on && !rg_taken && rg_wr_;
	V->rg_a = rg_a_;
	V->rg_wd = rg_wd_;
	V->eval();
	//tc_rdy : SWAP once the render tile's eot retired (and a delay) ; BEGIN when the fill is done
	V->tc_rdy = V->tc_swap ? (eots_done + 1 > swaps && now >= swap_at && !R.pct(stall)) : (!V->busy && !R.pct(stall));
	V->eval();

	//---- sample
	bool pf = V->pf_v && V->pf_rdy;
	u32 pf_prim = V->pf_prim, pf_slot = V->pf_slot, pf_tile = V->pf_tile;
	bool pf_eot = V->pf_eot, pf_fl = V->pf_flush;
	bool tc = V->tc_v && V->tc_rdy;
	bool tc_swap = V->tc_swap, tc_cc = V->tc_cc, tc_zc = V->tc_zc;
	u32 tc_cv = V->tc_cv, tc_zv = V->tc_zv;
	bool tev = V->te_v && V->te_rdy;
	u32 te_op = V->te_op, te_t = V->te_t, te_cm = V->te_cm, te_cv = V->te_cv, te_zv = V->te_zv;
	bool te_c = V->te_c, te_z = V->te_z;
	bool cy = V->cy_v && V->cy_rdy;
	u32 cy_d = V->cy_d;
	bool inv = V->inv_v && V->inv_rdy;
	inv_p = inv;
	u32 inv_kind = V->inv_kind;
	bool bp_v = V->bp_v, bp_h = V->bp_h;
	u32 bp_slot = V->bp_slot, bp_d = V->bp_d, st_isp = V->st_isp, st_wm = V->st_wmask;
	bool tl_we = V->tl_we;
	u32 tl_a = V->tl_a, tl_d = V->tl_d;
	bool cr_we = V->cr_we, cr_re = V->cr_re;
	u32 cr_a = V->cr_a, cr_wd = V->cr_wd;
	bool fl_done = V->fl_done, fl_rdy = V->fl_rdy;
	bool te_tbf_p = V->te_tbf, te_done_p = V->te_done;
	u32 tsr[3] = { V->ts_rd[0], V->ts_rd[1], V->ts_rd[2] };
	bool rg_t = V->rg_rd || V->rg_wr ? !V->rg_wait : false;
	tb_ddr3::in in;
	in.rd = V->m_rd;
	in.wr = V->m_wr;
	in.a = V->m_a >> 4;
	in.n = V->m_n;
	for (u32 i = 0; i < 4; i++)
		in.wd[i] = V->m_wd[i];
	in.be = V->m_be;
	if (in.wr && !o.wait && in.a == FENCE_A >> 4 && wr_busy)
		fail("the fence word written before the earlier writes were taken");
	if (in.wr && !o.wait)
		wr_busy = wr_slow ? 20 + R.u32n(60) : R.pct(10) ? R.u32n(64) + 1
		                                                : R.u32n(4) + 1;
	else if (wr_busy)
		wr_busy--;
	//setup store data (issued 2 clocks ago)
	for (int k = 0; k < 2; k++)
	{
		prd& p = k ? pb_p[2] : pa_p[2];
		if (!p.v)
			continue;
		for (u32 j = 0; j < 4; j++)
		{
			u32 w = p.q * 4 + j, d = k ? V->prb_d[j] : V->pra_d[j];
			if (present(p.x, w) && d != p.x->w[w])
			{
				fail("setup slot %u port %c word %u : %08X , expected %08X", p.slot, k ? 'B' : 'A', w, d, p.x->w[w]);
				break;
			}
		}
	}
	if (tsr_v[2] && tsr_chk[2])
	{
		mdl_tst s = get_w(tsr), x = tsr_x[2];
		if (!ts_eq(s, x))
			fail("copy ts read : tile state c %u z %u cm %06X cv %06X zv %06X , expected %u %u %06X %06X %06X", s.cpend, s.zpend,
			     s.cmask, s.cval, s.zval, x.cpend, x.zpend, x.cmask, x.cval, x.zval);
	}
	bool rg_v = V->rg_rdv;
	u32 rg_d = V->rg_rd_d;
	bool srst_s = V->srst;
	//the order rules of wr_idle (RTL.md 6.12 , COMMANDS.md 7.6) : a command retires , a COPY starts , the fence word
	//is written only after every earlier write beat was taken
	if (V->dbg_ev_v && V->dbg_ev_end && !wri_p)
		fail("a command (op %02X) retired before wr_idle", V->dbg_ev_op);
	if (cy && cy_w.empty() && !wri_p)
		fail("a COPY started before wr_idle");
	//SOFT_RESET's gate : no tile engine op , no COPY word and no memory request taken under it ; srst only after mem's
	//idle (it stays : nothing new starts)
	static bool srst_p, mi_p;
	if (V->sgate && ((V->te_v && V->te_rdy) || (V->cy_v && V->cy_rdy)))
		fail("a tile engine op or a COPY word under SOFT_RESET's gate");
	if (srst_s && !srst_p && !mi_p)
		fail("srst w/o mem's idle");
	srst_p = srst_s;
	mi_p = V->mem_idle;

	//---- the edge
	beat_p = o.rv || (in.wr && !o.wait);
	D->post(in);
	T->tick();
	now = T->clk;

	//---- update
	if (srst_s)
		stub_reset();
	//read pipelines
	pa_p[2] = pa_p[1];
	pa_p[1] = pa_p[0];
	pb_p[2] = pb_p[1];
	pb_p[1] = pb_p[0];
	cr_v[2] = cr_v[1];
	cr_d[2] = cr_d[1];
	cr_v[1] = cr_re;
	cr_d[1] = cring[cr_a & 511];
	if (cr_we)
		cring[cr_a & 511] = cr_wd;
	tsr_v[2] = tsr_v[1];
	tsr_x[2] = tsr_x[1];
	tsr_chk[2] = tsr_chk[1];
	tsr_v[1] = false;
	tsr_chk[1] = false;
	//register port
	if (rg_t)
	{
		rg_taken = true;
		if (rg_wr_)
			rg_on = false;
	}
	if (rg_v && rg_on && rg_taken && !rg_wr_)
	{
		rg_rd_ = rg_d;
		rg_got = true;
		rg_on = false;
	}
	//state broadcast
	if (bp_v)
	{
		if (bp_slot > 3)
			fail("bp_slot %u", bp_slot);
		else
		{
			if (inflight[bp_slot])
				fail("a state word to slot %u w/ %u refs in flight", bp_slot, inflight[bp_slot]);
			if (bp_h)
			{
				if (bp_d != 0xFF000000)
					fail("header beat w/ bp_d %08X", bp_d);
				ss[bp_slot].isp = st_isp;
				ss[bp_slot].wmask = st_wm;
			}
			else
			{
				u32 a = bp_d >> 24, key = a * 2 + (a >= 0xE0 && a <= 0xE7 ? (bp_d >> 23 & 1) : 0);
				if (a == 0xFF)
					fail("a pad word broadcast");
				ss[bp_slot].r[key] = bp_d & 0xFFFFFF;
				ss[bp_slot].h[key] = true;
			}
		}
	}
	//prim refs
	if (pf && verbose)
		printf("  pf %s slot %u ss %u tile %03X (entry %u ref %u)\n", pf_fl ? "flush" : pf_eot ? "eot"
		                                                                                       : "ref",
		       pf_prim, pf_slot, pf_tile, ie, ir_);
	if (pf)
	{
		pref p;
		p.kind = pf_fl ? 2 : pf_eot ? 1
		                            : 0;
		p.slot = pf_prim;
		p.ss = pf_slot;
		p.x = 0;
		if (pf_fl && pf_eot)
			fail("pf_flush w/ pf_eot");
		if (p.kind != 2 && seg_on && ie < xt.size() && ie < t_rdy.size() && (t_rdy[ie] == ~0ull || t_rdy[ie] >= now - 1))
			fail("tile %u : a%s before its tile was loaded", xt[ie].t, p.kind ? "n eot" : " ref");
		if (p.kind == 1)
		{
			if (!seg_on)
				fail("an eot outside a segment");
			else if (ie < xt.size())
			{
				if (ir_ != xt[ie].refs.size())
					fail("tile %u : eot after %u of %zu refs", xt[ie].t, ir_, xt[ie].refs.size());
				if (pf_tile != txy(xt[ie].t))
					fail("tile %u : eot w/ pf_tile %03X", xt[ie].t, pf_tile);
				ie++;
				ir_ = 0;
			}
			else if (ie == xt.size())
				ie++;//the drain tile
			else
				fail("an eot after the drain tile");
		}
		else if (p.kind == 0)
		{
			if (!seg_on || ie >= xt.size() || ir_ >= xt[ie].refs.size())
			{
				fail("a ref not expected (table entry %u (tile %u , %zu refs) , ref %u , pf_tile %03X)", ie, ie < xt.size() ? xt[ie].t : 0,
				     ie < xt.size() ? xt[ie].refs.size() : 0, ir_, pf_tile);
				p.ss = 4;
			}
			else
			{
				const xtile& t = xt[ie];
				const xref* x = &t.refs[ir_++];
				p.x = x;
				n_refs++;
				if (pf_tile != txy(t.t))
					fail("tile %u ref %u : pf_tile %03X", t.t, ir_ - 1, pf_tile);
				if (pf_prim >= SETUP_SLOTS)
					fail("pf_prim %u", pf_prim);
				for (const pref& q : fq)
					if (q.kind == 0 && q.slot == pf_prim && !(q.qa.empty() && q.qb.empty()))
						fail("setup slot %u given out while the front holds it", pf_prim);
				check_state(pf_slot, x->hdr);
				for (u32 q = 0; q < 6; q++)
					p.qa.push_back((u8)q);
				for (u32 q = 0; q < 48; q++)
				{
					bool any = false;
					for (u32 j = 0; j < 4; j++)
						any |= present(x, q * 4 + j);
					if (any)
						p.qb.push_back((u8)q);
				}
				if (farm ? n_refs % 70 != 0 : R.pct(hidp))
				{
					p.hid = true;
					p.qb.clear();
				}
				//read in random order
				for (size_t i = p.qa.size(); i > 1; i--)
					std::swap(p.qa[i - 1], p.qa[R.u32n((u32)i)]);
				for (size_t i = p.qb.size(); i > 1; i--)
					std::swap(p.qb[i - 1], p.qb[R.u32n((u32)i)]);
				inflight[pf_slot]++;
			}
		}
		fq.push_back(p);
	}
	//the front : the head leaves once read and its batch closed (a flush or eot behind it , or bmax refs)
	if (!fq.empty())
	{
		pref& h = fq.front();
		if (h.qa.empty() && h.qb.empty() && front_closed() && !R.pct(stall))
		{
			u64 t = now + (farm ? 4000 : R.u32n(longd ? 400 : 24) * dmul);
			if (!bq.empty() && bq.back().first > t)
				t = bq.back().first;
			bq.push_back({ t, h });
			fq.pop_front();
			if (h.kind != 0 && R.pct(30))
				bmax = 1 + R.u32n(16);
		}
	}
	while (!bq.empty() && bq.front().first <= now)
	{
		pref& p = bq.front().second;
		if (p.kind == 0 && p.ss < 4)
		{
			inflight[p.ss]--;
			if (!p.hid)
				pe_take = (int)p.slot;
		}
		if (p.kind == 1)
		{
			eots_done++;
			swap_at = now + R.u32n(longd ? 64 : 8);
		}
		bq.pop_front();
	}
	//the pe's tile commands
	if (tc)
	{
		if (tc_swap)
		{
			swaps++;
			if (!seg_on)
				fail("a SWAP outside a segment");
			//the other buffer becomes the render one : no STORE may still read it (the drain tile's SWAP too)
			if (st_tbf)
				fail("a SWAP while a STORE reads the other buffer");
		}
		else
		{
			if (st_tbf)
				fail("BEGIN while a STORE reads the other buffer");
			if (!seg_on || kb >= xt.size())
			{
				fail("a BEGIN not expected");
				if (tc_cc || tc_zc)
					busy_to = now + 1 + R.u32n(longd ? 256 : 32);
			}
			else
			{
				const mdl_tst& s = xt[kb].pre;
				bool cc = s.cpend && s.cmask == 0xFFFFFF;
				if (tc_cc != cc || tc_zc != s.zpend || tc_cv != (s.cval & 0xFFFFFF) || tc_zv != (s.zval & 0xFFFFFF))
					fail("tile %u BEGIN : cc %u cv %06X zc %u zv %06X , expected %u %06X %u %06X", xt[kb].t, tc_cc, tc_cv, tc_zc,
					     tc_zv, cc, s.cval, s.zpend, s.zval);
				if (tc_cc || tc_zc)
					busy_to = now + 1 + R.u32n(longd ? 256 : 32);
				if (!xt[kb].load() && kb < t_rdy.size())
					t_rdy[kb] = tc_cc || tc_zc ? busy_to : now - 1;
				kb++;
				n_tiles++;
			}
		}
	}
	//the tile engine
	if (te_tbf_p)
	{
		te.tbf_done = true;
		if (te.op == 1)
			st_tbf = false;
		if (te.op == 0 && seg_on && te_k < t_rdy.size())
			t_rdy[te_k] = now - 1;
	}
	if (te_done_p)
		te.on = false;
	if (tev)
	{
		te.on = true;
		te.op = te_op;
		te.t = te_t;
		te.tbf_done = false;
		te.t_tbf = now + 1 + R.u32n(longd ? 300 : 20);
		te.t_done = te.t_tbf + 1 + R.u32n(longd ? 100 : 10);
		te.sc = te.sz = false;
		if (te_op == 0)
		{
			while (kl < xt.size() && !xt[kl].load())
				kl++;
			if (!seg_on || kl >= xt.size())
				fail("a LOAD not expected (tile %u)", te_t);
			else
			{
				te_k = kl;
				const xtile& t = xt[kl++];
				const mdl_tst& s = t.pre;
				bool cc = s.cpend && s.cmask == 0xFFFFFF;
				if (te_t != t.t || te_c != !cc || te_z != !s.zpend || (te_c && (te_cm != (s.cpend ? s.cmask : 0) || te_cv != s.cval)))
					fail("tile %u LOAD : t %u c %u z %u cm %06X cv %06X , expected c %u z %u cm %06X cv %06X", t.t, te_t, te_c, te_z,
					     te_cm, te_cv, !cc, !s.zpend, s.cpend ? s.cmask : 0, s.cval);
				n_loads++;
			}
		}
		else if (te_op == 1)
		{
			st_tbf = true;
			if (!seg_on || ks >= xt.size())
				fail("a STORE not expected (tile %u)", te_t);
			else
			{
				const xtile& t = xt[ks++];
				if (te_t != t.t || !te_c || te_z != !t.dead)
					fail("tile %u STORE : t %u c %u z %u , expected z %u", t.t, te_t, te_c, te_z, !t.dead);
				te.sc = t.cw;
				te.sz = t.zw && te_z;
				for (u32 y = 0; y < rows(t.t); y++)
				{
					if (te.sc)
						D->wr(efb_a(t.t, false) + y * 128, &t.c[y * 32], 128);
					if (te.sz)
						D->wr(efb_a(t.t, true) + y * 128, &t.z[y * 32], 128);
				}
			}
		}
		else if (te_op == 2)
		{
			if (seg_on)
				fail("a FLUSH in a segment");
			for (u32 y = 0; y < rows(te_t); y++)
				for (u32 x = 0; x < 32; x++)
				{
					u32 o = y * 128 + x * 4;
					if (te_c)
					{
						u32 w = D->r32(efb_a(te_t, false) + o);
						D->w32(efb_a(te_t, false) + o, (w & ~te_cm) | (te_cv & te_cm));
					}
					if (te_z)
						D->w32(efb_a(te_t, true) + o, te_zv);
				}
		}
		else
			fail("te_op %u", te_op);
	}
	//the copy
	if (cy)
	{
		if (cy_st != 1 || cy_w.size() >= 14)
			fail("a copy word not expected");
		else
		{
			cy_w.push_back(cy_d);
			if (cy_w.size() == 14)
			{
				for (u32 i = 0; i < 14; i++)
					if (cy_w[i] != cy_x[i])
						fail("copy word %u : %08X , expected %08X", i, cy_w[i], cy_x[i]);
				cy_st = 2;
				cy_i = 0;
			}
		}
	}
	if (cy_st == 2)
	{
		if (fl_q && fl_rdy)
			cy_st = 3;
		else if (ts_rq)
		{
			tsr_v[1] = true;
			tsr_chk[1] = true;
			tsr_x[1] = cy_act[cy_i].s;
			cy_i++;
		}
		else if (ts_wq)
			cy_i++;
		if (cy_i == cy_act.size() && cy_st == 2)
		{
			//the copy's own writes : guest ram , tiles (after its flushes)
			for (auto& r : cy_ram)
				g_wr(r.first, r.second.data(), (u32)r.second.size());
			for (auto& t : cy_tiles)
				D->wr(t.first, t.second.data(), (u32)t.second.size() * 4);
			cy_st = 4;
		}
	}
	else if (cy_st == 3)
	{
		if (fl_done)
		{
			cy_i++;
			cy_st = 2;
		}
	}
	else if (cy_st == 4)
		cy_st = 0;
	if (fl_done && cy_st != 2 && cy_st != 0)
		;
	//invalidates
	if (inv)
	{
		if (inv_chk)
		{
			if (inv_x.empty())
				fail("an invalidate (kind %u) not expected", inv_kind);
			else
			{
				if (inv_x.front() != inv_kind)
					fail("invalidate kind %u , expected %u", inv_kind, inv_x.front());
				inv_x.pop_front();
			}
		}
	}
	if (tl_we)
	{
		tl[tl_a & 4095] = (u16)tl_d;
		tl_k[tl_a & 4095] = true;
	}
}

//============================================================ register access
static u32 reg_rd(u32 a)
{
	rg_on = true;
	rg_wr_ = false;
	rg_taken = false;
	rg_got = false;
	rg_a_ = a;
	u64 t0 = T->clk;
	while (rg_on)
	{
		step();
		if (T->clk - t0 > 200000)
		{
			hang("register read 0x%03X never answered", a * 4);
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
			hang("register write 0x%03X never taken", a * 4);
		}
	}
}
static void clocks(u32 n)
{
	for (u32 i = 0; i < n; i++)
		step();
}

//the dut's tile states through DBG (target 2)
static void dut_ts(mdl_tst* o)
{
	reg_wr(R_DBA, 2u << 28);
	for (u32 t = 0; t < MDL_TILES; t++)
	{
		u32 w[4];
		for (u32 k = 0; k < 4; k++)
			w[k] = reg_rd(R_DBD);
		o[t].cpend = w[0] & 1;
		o[t].zpend = w[0] >> 1 & 1;
		o[t].cmask = w[1];
		o[t].cval = w[2];
		o[t].zval = w[3];
	}
}
static void dut_ts_set(u32 t, const mdl_tst& s)
{
	reg_wr(R_DBA, 2u << 28 | t * 4);
	reg_wr(R_DBD, (s.cpend ? 1 : 0) | (s.zpend ? 2 : 0));
	reg_wr(R_DBD, s.cmask & 0xFFFFFF);
	reg_wr(R_DBD, s.cval & 0xFFFFFF);
	reg_wr(R_DBD, s.zval & 0xFFFFFF);
}

//waits for STATUS.IDLE or ERROR , returns STATUS
static u32 wait_idle(u64 lim = 10000000, bool ok_err = true)
{
	u64 t0 = T->clk;
	for (;;)
	{
		clocks(16);
		u32 s = reg_rd(R_STATUS);
		if ((s & 2) || (ok_err && (s & 4)))
			return s;
		if (T->clk - t0 > lim)
		{
			hang("the dut never went idle (STATUS %08X , RPTR %X)", s, reg_rd(R_RPTR));
		}
	}
}

//the ring : commands written at wp (a JUMP to 0 or a NOP when one doesn't fit before the end) , the doorbell
static u32 wp;
static bool zd_next;//the last SEGMENT set ZDEAD : no NOP before the next command
static void ring_wrap(u32 n)
{
	if (wp + n * 4 > RING_SZ)
	{
		u32 j[2] = { GV_CMD_HDR(GV_OP_JUMP, 0, 1), 0 };
		if (RING_SZ - wp >= 8)
			D->wr(RING_BASE + wp, j, 8);
		else
		{
			u32 nop = GV_CMD_HDR(GV_OP_NOP, 0, 0);
			D->wr(RING_BASE + wp, &nop, 4);
		}
		wp = 0;
	}
}
static void ring_put(const u32* w, u32 n)
{
	//a ZDEAD SEGMENT : room for the COPY after it too (a JUMP between them is an error 0x05)
	ring_wrap(n + (n == 9 && w[0] >> 24 == GV_OP_SEGMENT && (w[7] >> 31) ? 15 : 0));
	D->wr(RING_BASE + wp, w, n * 4);
	wp += n * 4;
	if (wp == RING_SZ)
		wp = 0;
}
static void ring_go()
{
	reg_wr(R_WPTR, wp);
}

static void dut_reset_regs()
{
	reg_wr(R_CTRL, 0);
	reg_wr(R_RBASE, RING_BASE);
	reg_wr(R_RSIZE, RING_SZ);
	reg_wr(R_FADDR, FENCE_A);
	reg_wr(R_GTOP, GTOP);
	reg_wr(R_GSIZE, GSIZE);
	reg_wr(R_TMEM, TMEM_B);
	reg_wr(R_EFB, EFB_B);
	reg_wr(R_IMASK, 3);
	inv_chk = false;
	reg_wr(R_CTRL, 2 | (fwd ? 4 : 0));//SOFT_RESET
	wait_idle(10000000, false);
	inv_chk = true;
	reg_wr(R_CTRL, 1 | (fwd ? 4 : 0) | 0x10);
	//the bases stand while RUN
	const u32 b[6][2] = { { R_RBASE, RING_BASE }, { R_RSIZE, RING_SZ }, { R_GTOP, GTOP }, { R_GSIZE, GSIZE }, { R_TMEM, TMEM_B }, { R_EFB, EFB_B } };
	for (auto& i : b)
	{
		const u32 o = reg_rd(i[0]);
		reg_wr(i[0], ~i[1]);
		if (o != i[1] || reg_rd(i[0]) != o)
			fail("register %02X : %08X , then %08X written w/ RUN ; expected %08X", i[0], o, reg_rd(i[0]), i[1]);
	}
	wp = 0;
	zd_next = false;
	for (u32 i = 0; i < 4096; i++)
		tl[i] = 0, tl_k[i] = true;
	for (u32 t = 0; t < MDL_TILES; t++)
		tsm[t] = { true, true, 0xFFFFFF, 0, 0 };
}

static void sim_init(u64 seed, const tb_ddr3::cfg& dc)
{
	T = new tb<Vcrl_cp>([](Vcrl_cp* v) {
		v->rg_rd = v->rg_wr = 0;
		v->pf_rdy = 0;
		v->pra_re = v->prb_re = 0;
		v->pe_v = 0;
		v->tc_rdy = 0;
		v->busy = 0;
		v->te_rdy = 0;
		v->te_tbf = v->te_done = 0;
		v->cy_rdy = v->cy_done = 0;
		v->ts_re = v->ts_we = v->fl_v = 0;
		v->inv_rdy = 0;
		v->front_idle = v->pipe_idle = v->batch_only = 1;
		v->m_wait = 1;
		v->m_rv = 0;
		v->wr_idle = 1;
		v->mem_idle = 1;
		v->m_beat = 0;
	});
	V = T->v;
	D = new tb_ddr3(dc);
	R = tb_rng(seed);
	//the power-on pass : the inv (kind 2)
	inv_chk = false;
	clocks(6000);
	inv_chk = true;
}

//============================================================ checks
static void cmp_ts(const mdl_tst* x, const char* when)
{
	static mdl_tst d[MDL_TILES];
	dut_ts(d);
	u32 nb = 0;
	for (u32 t = 0; t < MDL_TILES; t++)
	{
		mdl_tst a = d[t], b = x[t];
		b.cmask &= 0xFFFFFF;
		b.cval &= 0xFFFFFF;
		b.zval &= 0xFFFFFF;
		//CMASK / CVAL / ZVAL are kept only while pending ... compare all , the model keeps them too
		if (!ts_eq(a, b))
		{
			if (nb++ < 3)
				fail("%s : tile %u state : c %u z %u cm %06X cv %06X zv %06X , expected %u %u %06X %06X %06X", when, t, a.cpend,
				     a.zpend, a.cmask, a.cval, a.zval, b.cpend, b.zpend, b.cmask & 0xFFFFFF, b.cval & 0xFFFFFF, b.zval & 0xFFFFFF);
		}
	}
}
static void cmp_tmem(const u8* x, const char* when)
{
	static u8 b[MDL_TMEM];
	D->rd(TMEM_B, b, MDL_TMEM);
	u32 nb = 0, f = 0;
	for (u32 i = 0; i < MDL_TMEM; i++)
		if (b[i] != x[i] && nb++ == 0)
			f = i;
	if (nb)
		fail("%s : TMEM : %u bytes differ , the first at 0x%05X (%02X , expected %02X)", when, nb, f, b[f], x[f]);
}

//============================================================ golden vectors
static mdl* M;
static bool hk_on;
static void hk_tile_begin(mdl* m)
{
	if (!hk_on)
		return;
	xtile t;
	t.t = m->tile;
	t.pre = m->ts[m->tile];
	t.pre.cmask &= 0xFFFFFF;
	t.pre.cval &= 0xFFFFFF;
	t.pre.zval &= 0xFFFFFF;
	xt.push_back(t);
}
static void hk_tile_end(mdl* m)
{
	if (!hk_on)
		return;
	xtile& t = xt.back();
	for (const mdl_prim& pr : m->prims)
	{
		xref x;
		memcpy(x.w, &pr.p, sizeof(x.w));
		x.ncol = (pr.p.flags >> GX_PF_NCOL_SH) & 3;
		x.ntex = pr.p.flags & GX_PF_NTEX;
		x.hdr = pr.p.st;
		xr_tz(&x, &m->ddr, m->seg.state_base);
		t.refs.push_back(x);
	}
	t.c.assign(m->tb_c, m->tb_c + 1024);
	t.z.assign(m->tb_z, m->tb_z + 1024);
	t.cw = m->tb_cw;
	t.zw = m->tb_zw;
	u32 tx = m->tile % MDL_TX, ty = m->tile / MDL_TX;
	u32 x0 = tx * 32, y0 = ty * 32, y1 = y0 + 31 < MDL_EFB_H - 1 ? y0 + 31 : MDL_EFB_H - 1;
	const gold_seg* sg = &m->seg;
	t.dead = sg->zdead && x0 >= sg->zx0 && x0 + 31 <= sg->zx1 && y0 >= sg->zy0 && y1 <= sg->zy1;
}
static void hk_isp_z(mdl*, u32, u32, u32, bool, bool)
{
}
static void hk_pe_px(mdl*, const mdl_state*, u32, u32, const u8*, u32, u32, bool)
{
}
static bool cmd_copy;
static void hk_tc_drop(mdl*, u32 kind, u32, u32)
{
	if (!cmd_copy)
		inv_x.push_back(kind);
}

//runs one command (n words) on the dut ; the model ran it already . returns STATUS
static u32 dut_cmd(const u32* w, u32 n)
{
	bool zd = zd_next;
	zd_next = w[0] >> 24 == GV_OP_SEGMENT && n == 9 && (w[7] >> 31);
	if (R.pct(5) && !zd)
	{
		//a NOP w/ a random payload first
		u32 nw = R.u32n(20);
		std::vector<u32> nop(nw + 1);
		nop[0] = GV_CMD_HDR(GV_OP_NOP, R.u32n(256), nw);
		for (u32 i = 1; i <= nw; i++)
			nop[i] = (u32)R.next();
		ring_put(nop.data(), nw + 1);
	}
	ring_put(w, n);
	ring_go();
	n_cmds++;
	return wait_idle();
}

static void tiles_snapshot(std::vector<u32>& c, std::vector<u32>& z, const mdl* m)
{
	c.assign(&m->sd_c[0][0], &m->sd_c[0][0] + MDL_TILES * 1024);
	z.assign(&m->sd_z[0][0], &m->sd_z[0][0] + MDL_TILES * 1024);
}

static int gold(const char* path)
{
	gold_file g;
	if (!gold_open(&g, path))
	{
		gold_open_err(&g, "cp_tb", path);
		return 2;
	}
	if (g.hdr[3] != MDL_EFB_W || g.hdr[4] != MDL_EFB_H || g.hdr[5] != MDL_TS || g.hdr[2] > 0x4000000 || (g.hdr[2] & 31))
	{
		printf("cp_tb: unexpected header\n");
		return 2;
	}
	GSIZE = g.hdr[2];
	mdl_cfg cfg;
	mdl_cfg_default(&cfg);
	M = new mdl;
	if (!mdl_init(M, &cfg, g.hdr[2]))
		return 2;
	static mdl_hooks hk = { hk_tile_begin, hk_isp_z, hk_pe_px, hk_tile_end, 0, hk_tc_drop };
	M->hk = &hk;
	dut_reset_regs();
	inv_x.clear();
	gold_rec r;
	u32 n_rec = 0, n_chk = 0, si_flags = 0;
	std::vector<u8> ram0;
	std::vector<u32> c0, z0;
	static mdl_tst ts0[MDL_TILES];
	static u32 tc[1024], tz[1024];
	bool init = false;
	u32 g_cp = 0, g_tm = 0, pc0 = reg_rd(R_PERF + 26), pt0 = reg_rd(R_PERF + 27);
	while (gold_next(&g, &r) && !M->err && nfail < 30 && !(reg_rd(R_STATUS) & 4))
	{
		n_rec++;
		switch (r.type)
		{
		case GV_INIT: {
			if (r.n != GV_TILES * 2048 + MDL_TMEM / 4 + GV_RING_BYTES / 4)
			{
				fail("bad INIT");
				break;
			}
			mdl_init_efb(M, r.w, gold_init_tmem(&r), gold_init_ring(&r));
			for (u32 t = 0; t < MDL_TILES; t++)
			{
				D->wr(efb_a(t, false), M->sd_c[t], 4096);
				D->wr(efb_a(t, true), M->sd_z[t], 4096);
				mdl_tst s = {};
				dut_ts_set(t, s);
			}
			D->wr(TMEM_B, M->tmem, MDL_TMEM);
			memcpy(cring, M->cring, sizeof(cring));
			inv_x.clear();
			init = true;
			break;
		}
		case GV_MEM: {
			u32 pa = r.w[0], n = r.w[1];
			if ((pa & 31) || (n & 31) || !mdl_ram_ok(M, pa, n) || r.n < 2 + n / 4)
			{
				fail("bad MEM record");
				break;
			}
			memcpy(&M->ram[pa], r.b + 8, n);
			g_wr(pa, r.b + 8, n);
			break;
		}
		case GV_DDR:
			gold_ddr_write(&M->ddr, r.w[0], r.b + 8, r.w[1]);
			D->wr(r.w[0], r.b + 8, r.w[1]);
			break;
		case GV_SEGINFO:
			si_flags = r.n >= 2 ? r.w[1] : 0;
			break;
		case GV_CMD: {
			u32 op = r.w[0] >> 24;
			cmd_copy = op == GV_OP_COPY;
			if (cmd_copy)
			{
				ram0 = M->ram;
				tiles_snapshot(c0, z0, M);
				memcpy(ts0, M->ts, sizeof(ts0));
			}
			xt.clear();
			hk_on = op == GV_OP_SEGMENT;
			mdl_cmd(M, r.w, r.n, r.recs);
			hk_on = false;
			if (op == GV_OP_SEGMENT)
			{
				seg_on = true;
				seg_sb = r.w[3];
				seg_n = (u32)xt.size();
				ie = ir_ = kb = kl = ks = 0;
				t_rdy.assign(seg_n, ~0ull);
				sw0 = swaps;
				n_segs++;
			}
			if (cmd_copy)
			{
				//the copy's effects : flushed tiles (pending before , not after) , tile states , tile words , guest bytes
				cy_x.assign(r.w + 1, r.w + 15);
				cy_w.clear();
				cy_act.clear();
				cy_ram.clear();
				cy_tiles.clear();
				for (u32 t = 0; t < MDL_TILES; t++)
				{
					const mdl_tst &a = ts0[t], &b = M->ts[t];
					bool flushed = (a.cpend && !b.cpend) || (a.zpend && !b.zpend);
					bool chg = !ts_eq(a, b) || memcmp(&c0[t * 1024], M->sd_c[t], 4096) || memcmp(&z0[t * 1024], M->sd_z[t], 4096);
					if (!chg)
						continue;
					cact k;
					k.t = t;
					k.kind = 1;
					k.s = a;
					k.s.cmask &= 0xFFFFFF;
					k.s.cval &= 0xFFFFFF;
					k.s.zval &= 0xFFFFFF;
					cy_act.push_back(k);
					if (flushed)
					{
						k.kind = 0;
						cy_act.push_back(k);
					}
					k.kind = 2;
					k.s = b;
					cy_act.push_back(k);
					if (memcmp(&c0[t * 1024], M->sd_c[t], 4096) || flushed)
						cy_tiles.push_back({ efb_a(t, false), std::vector<u32>(M->sd_c[t], M->sd_c[t] + 1024) });
					if (memcmp(&z0[t * 1024], M->sd_z[t], 4096) || flushed)
						cy_tiles.push_back({ efb_a(t, true), std::vector<u32>(M->sd_z[t], M->sd_z[t] + 1024) });
				}
				for (u32 i = 0; i < M->ram.size();)
				{
					if (ram0[i] == M->ram[i])
					{
						i++;
						continue;
					}
					u32 j = i;
					while (j < M->ram.size() && ram0[j] != M->ram[j])
						j++;
					cy_ram.push_back({ i, std::vector<u8>(&M->ram[i], &M->ram[j]) });
					i = j;
				}
				memcpy(cring, M->cring, sizeof(cring));
				cy_st = 1;
			}
			if (verbose && op == GV_OP_SEGMENT)
			{
				for (const xtile& t : xt)
					printf("  seg tile %u : pre c %u z %u , %zu refs , cw %u zw %u\n", t.t, t.pre.cpend, t.pre.zpend, t.refs.size(), t.cw, t.zw);
				static mdl_tst d[MDL_TILES];
				dut_ts(d);
				for (const xtile& t : xt)
					if (!ts_eq(d[t.t], t.pre))
						printf("  tile %u : dut state before the segment differs\n", t.t);
			}
			u32 st = dut_cmd(r.w, r.n);
			cmd_copy = false;
			u32 de = st >> 8 & 0xFF;
			if (!de)
			{
				g_cp += op == GV_OP_COPY;
				g_tm += op == GV_OP_PRELOAD || op == GV_OP_TLUT_LOAD;
			}
			if (de != M->err)
			{
				fail("record %u (op %02X) : dut error 0x%02X (ERR_INFO %X , ERR_DATA %08X) , model 0x%02X (%s)", n_rec, op, de,
				     reg_rd(R_EINFO), reg_rd(R_EDATA), M->err, M->errs);
				if (verbose && op == GV_OP_SEGMENT)
					for (u32 i = 0; i < M->seg.ntiles; i++)
						printf("  entry %u : tile %u (ddr %u)\n", i, gold_seg_tile(&M->ddr, &M->seg, i).t, D->r32(M->seg.tt + i * 16));
				break;
			}
			if (seg_on)
			{
				if (ie != seg_n + 1 || kb != seg_n || ks != seg_n || swaps - sw0 != seg_n + 1)
					fail("segment : %u eots , %u BEGINs , %u STOREs , %llu SWAPs of %u tiles", ie, kb, ks,
					     (unsigned long long)(swaps - sw0), seg_n);
				seg_on = false;
			}
			if (cy_st != 0 && op == GV_OP_COPY)
			{
				fail("the copy didn't finish (stub state %d)", cy_st);
				cy_st = 0;
			}
			if (!inv_x.empty())
			{
				fail("record %u (op %02X) : %zu invalidates not seen", n_rec, op, inv_x.size());
				inv_x.clear();
			}
			if (op == GV_OP_SEGMENT || op == GV_OP_COPY || op == GV_OP_EFB_RESET)
				cmp_ts(M->ts, "after a command");
			if (op == GV_OP_PRELOAD || op == GV_OP_TLUT_LOAD || op == GV_OP_EFB_RESET)
				cmp_tmem(M->tmem, "after a command");
			if (op == GV_OP_TLUT_LOAD || op == GV_OP_EFB_RESET)
			{
				//the TLUT : each entry as the last TMEM line it went to (the model keeps TMEM only)
				u32 pa = (r.w[1] & 0xFFFFFF) << 5, v = r.w[2], nl = (v >> 10) & 0x7FF;
				if (op == GV_OP_EFB_RESET)
				{
					for (u32 i = 0; i < 4096; i++)
						if (tl[i])
							fail("TLUT entry %u not zeroed", i);
				}
				else if (nl)
				{
					nl = ((nl - 1) & 0x3FF) + 1;
					for (u32 e = nl * 16 > 4096 ? nl * 16 - 4096 : 0; e < nl * 16; e++)
					{
						u32 i = (((v & 0x3FF) << 4) + e) & 0xFFF;
						const u8* d = &M->tmem[0x80000 + ((((v & 0x3FF) << 4) + e) & 0x3FFF) * 32];
						(void)pa;
						if (tl[i] != (u16)(d[0] << 8 | d[1]))
						{
							fail("TLUT entry %u : %04X , expected %04X", i, tl[i], d[0] << 8 | d[1]);
							break;
						}
					}
				}
			}
			if (op == GV_OP_FENCE && !M->err)
			{
				u32 fd = reg_rd(R_FDONE), fw = D->r32(FENCE_A);
				if (fd != r.w[1] || fw != r.w[1])
					fail("FENCE %08X : FENCE_DONE %08X , fence word %08X", r.w[1], fd, fw);
			}
			break;
		}
		case GV_CHECK_TILES: {
			bool seg = r.flags == GV_CK_SEGMENT;
			bool soft = seg && (si_flags & (GV_SI_INEXACT | GV_SI_SPLIT));
			u32 n = gold_ctiles(&r);
			for (u32 i = 0; i < n; i++)
			{
				gold_ctile t = gold_ctile_get(&r, i);
				if (t.t >= MDL_TILES)
					continue;
				n_chk++;
				bool zc = !(t.flags & GV_CT_ZDEAD);
				//the dut's tile : ddr3 w/ its pending state (the model's : compared after every command)
				const mdl_tst& s = M->ts[t.t];
				D->rd(efb_a(t.t, false), tc, 4096);
				D->rd(efb_a(t.t, true), tz, 4096);
				u32 nb = 0;
				for (u32 k = 0; k < rows(t.t) * 32; k++)
				{
					u32 c = s.cpend ? (tc[k] & ~s.cmask) | (s.cval & s.cmask) : tc[k];
					u32 z = s.zpend ? s.zval : tz[k];
					nb += ((c & 0xFFFFFF) != (t.c[k] & 0xFFFFFF)) + (zc && (z & 0xFFFFFF) != (t.z[k] & 0xFFFFFF));
				}
				if (!nb)
					continue;
				if (soft)
				{
					//as the model : the expected tile taken , pending cleared
					mdl_tile_set(M, t.t, t.c, zc ? t.z : 0);
					D->wr(efb_a(t.t, false), t.c, 4096);
					if (zc)
						D->wr(efb_a(t.t, true), t.z, 4096);
					dut_ts_set(t.t, M->ts[t.t]);
				}
				else
				{
					//the model's own compare decides whether it is the dut's
					mdl_tile_get(M, t.t, tc, tz);
					u32 nm = 0;
					for (u32 k = 0; k < rows(t.t) * 32; k++)
						nm += (tc[k] != t.c[k]) + (zc && tz[k] != t.z[k]);
					fail("tile %u : %u words differ from the record (the model : %u) , record %u", t.t, nb, nm, n_rec);
				}
			}
			if (seg)
				si_flags = 0;
			break;
		}
		case GV_CHECK_RAM: {
			u32 pa = r.w[0], n = r.w[1], nb = 0;
			n_chk++;
			for (u32 i = 0; i < n; i++)
				nb += g_rd(pa + i) != r.b[8 + i];
			if (nb)
				fail("guest ram 0x%08X (%u bytes) : %u differ", pa, n, nb);
			break;
		}
		case GV_CHECK_TMEM: {
			u32 a = r.w[0], n = r.w[1], nb = 0;
			n_chk++;
			for (u32 i = 0; i < n; i++)
			{
				u8 b;
				D->rd(TMEM_B + ((a + i) & MDL_TMEM_MASK), &b, 1);
				nb += b != r.b[8 + i];
			}
			if (nb)
				fail("TMEM 0x%05X (%u bytes) : %u differ", a, n, nb);
			break;
		}
		case GV_PEEK:
		case GV_POKE: {
			u32 x = r.w[0], y = r.w[1];
			bool z = r.w[2] != 0;
			if (x >= MDL_EFB_W || y >= MDL_EFB_H)
				break;
			reg_wr(R_APA, x | y << 10 | (z ? 1u << 20 : 0));
			if (r.type == GV_POKE)
			{
				mdl_efb_wr(M, x, y, z, r.w[3]);
				reg_wr(R_APD, r.w[3]);
			}
			else
			{
				n_chk++;
				u32 d = reg_rd(R_APD);
				if (d != r.w[3] || d != mdl_efb_rd(M, x, y, z))
					fail("peek (%u , %u , %c) : %08X , expected %08X (model %08X)", x, y, z ? 'z' : 'c', d, r.w[3], mdl_efb_rd(M, x, y, z));
			}
			break;
		}
		case GV_END:
			break;
		}
	}
	if (!init)
		fail("no INIT record");
	if (reg_rd(R_PERF + 26) - pc0 != g_cp || reg_rd(R_PERF + 27) - pt0 != g_tm)
		fail("PERF 26 / 27 : %u copies , %u TMEM loads ; expected %u %u", reg_rd(R_PERF + 26) - pc0, reg_rd(R_PERF + 27) - pt0, g_cp, g_tm);
	//the end : every tile state , then every tile
	cmp_ts(M->ts, "at the end");
	u32 nb = 0;
	for (u32 t = 0; t < MDL_TILES; t++)
	{
		mdl_tile_get(M, t, tc, tz);
		static u32 dc[1024], dz[1024];
		D->rd(efb_a(t, false), dc, 4096);
		D->rd(efb_a(t, true), dz, 4096);
		const mdl_tst& s = M->ts[t];
		for (u32 k = 0; k < rows(t) * 32; k++)
		{
			u32 c = s.cpend ? (dc[k] & ~s.cmask) | (s.cval & s.cmask) : dc[k];
			u32 z = s.zpend ? s.zval : dz[k];
			nb += (c != tc[k]) + (z != tz[k]);
		}
	}
	if (nb)
		fail("at the end : %u efb words differ from the model's", nb);
	gold_close(&g);
	printf("cp_tb gold %s: %u records , %llu commands , %llu segments , %llu tiles , %llu refs , %llu loads , %u checks , %llu clocks : %u failures\n",
	       path, n_rec, (unsigned long long)n_cmds, (unsigned long long)n_segs, (unsigned long long)n_tiles, (unsigned long long)n_refs,
	       (unsigned long long)n_loads, n_chk, (unsigned long long)T->clk, nfail);
	return nfail ? 1 : 0;
}

//============================================================ random segments
//arenas (COMMANDS.md 3.2) : states , tables + chunks , prims
#ifndef STRIPS
#define STRIPS 0
#endif
//the prims a record's triangles stand for , for gold_prim alone (GD , not the dut's ddr3) : words from PB
static const u32 VP = 0x400000;
static u32 n_rec_[3], n_rtri, n_rref;//refs to prims , strips , lists ; triangles in them
static const u32 SB = 0x30200000, TT = 0x30400000, CH = 0x30402000, PB = 0x30C00000;
static gold_ddr GD;//the arenas for gold_prim
static void put32(u32 a, u32 v)
{
	D->w32(a, v);
	gold_ddr_write(&GD, a, (const u8*)&v, 4);
}
static u32 rnd24()
{
	return (u32)R.next() & 0xFFFFFF;
}

//what to break (directed) : 0 nothing
enum
{
	X_NONE,
	X_T340,
	X_TWICE,
	X_CHMIS,
	X_N0,
	X_NEXT0,
	X_PSIZE,
	X_NCOL3,
	X_NTEX9,
	X_BBOX,
	X_HDR,
	X_GBYTE,
	X_GPTR,
	X_PBMIS,
	X_NT0,
	X_FLAGS,
	X_PALIGN,
	X_VTX,
	X_VTXST,
	X_N,
	//STRIPS : the kinds of a bad ref or record
	X_S0,//no triangle
	X_SKIND,//the ref's kind isn't the record's
	X_SBOTH,//both kinds
	X_SPRIM,//a prim's second triangle
	X_SVTX,//a vertex past PRIM_SIZE
	X_SEND,//the record ends past PRIM_SIZE
	X_SMISS,//a triangle that isn't in the tile
	X_SEMPTY,//one w/ an empty box
	X_SN
};
static const char* x_name[X_N] = { "none", "tile 340", "tile twice", "chunk misaligned", "n 0", "next pointer 0",
                                   "prim past PRIM_SIZE", "ncol 3", "ntex 9", "bbox misses the tile", "header past STATE_SIZE",
                                   "group address byte", "group past STATE_SIZE", "PRIM_BASE misaligned", "ntiles 0",
                                   "SEGMENT flags", "prim not on 4 words", "vertex past PRIM_SIZE",
                                   "vertex past PRIM_SIZE and a bad state" };
//a strip's or a list's record
struct grec
{
	u32 ref, h;//its place and kind , without triangles
	u32 b[8][4];//the boxes : x0 y0 x1 y1
	u8 dr;//the triangles w/ an area and a box
	u32 vp;//their prims
	//the ones in the tile
	u32 in(u32 tx, u32 ty) const
	{
		u32 m = 0;
		for (u32 k = 0; k < 8; k++)
			if (dr >> k & 1 && b[k][0] / 32 <= tx && tx <= b[k][2] / 32 && b[k][1] / 32 <= ty && ty <= b[k][3] / 32)
				m |= 1u << k;
		return m;
	}
};
static s32 fd12(s32 v)
{
	return v >= 0 ? v / 12 : -((11 - v) / 12);
}
//a ref to the prim at word o
static u32 pref_(u32 o)
{
	return STRIPS ? o / 4 << 8 | 1 : o;
}
struct gprim
{
	u32 ref, x0, y0, x1, y1;
};
//safe : states of zeros (the model's state setup) , prims w/o colours , texcoords or area (the model's run is cheap)
//compact prims (COMMANDS.md 5.4) : a draw a state header , its vertices as the arm writes them (suc_vtx) from random ones ,
//shared between its prims , in between them in the arena ; the boxes any in the efb
//big : many tiles and refs
static u32 x_rep, x_ref;//x_ref : ERR_DATA expected , ~0 : not known here
static void gen_seg(u32* cmd, bool safe, int brk, bool big)
{
	x_ref = ~0u;
	gold_ddr_write(&GD, 0, 0, 0);
	GD.pg.clear();
	u32 nt = 1 + R.u32n(big ? 340 : R.pct(10) ? 120
	                                          : 16);
	std::vector<u32> tl(MDL_TILES);
	for (u32 i = 0; i < MDL_TILES; i++)
		tl[i] = i;
	for (u32 i = MDL_TILES; i > 1; i--)
		std::swap(tl[i - 1], tl[R.u32n(i)]);
	tl.resize(nt);
	//groups : 1-3 instances of each , then the headers
	static const u32 gw[4] = { GV_PE_WORDS, GV_TEVC_WORDS, GV_TEVK_WORDS, GV_TEX_WORDS };
	std::vector<u32> gp[4];
	u32 su = 0;//state arena units (32 bytes)
	unsigned bp[256] = {};
	for (u32 k = 0; k < 4; k++)
	{
		u32 ng = 1 + R.u32n(3);
		for (u32 j = 0; j < ng; j++)
		{
			gp[k].push_back(su);
			bool quiet = false;
			u32 nst1 = 0;
			for (u32 i = 0; i < gw[k]; i++)
			{
				u32 a = k == 0 ? gv_pe_regs[i] : k == 1   ? gv_tevc_reg(i)
				                                 : k == 2 ? gv_tevk_reg(i)
				                                          : gv_tex_reg(i);
				u32 v = a == GV_PAD ? 0xFF000000 | (safe ? 0 : rnd24()) : a << 24 | (safe ? 0 : rnd24());
				if (safe && a >= 0xE0 && a <= 0xE7 && i >= 8)
					v |= 0x800000;
				//a third w/o texture requests : no indirect stage , no texture in the stages there are (the ones past them say so)
				if (a == 0)
				{
					quiet = R.pct(33);
					v &= quiet ? ~(7u << 16) : ~0u;
					nst1 = v >> 10 & 15;
				}
				if (quiet && a >= 0x28 && a <= 0x2F)
					v &= ~(((a & 7) * 2 <= nst1 ? 1u << 6 : 0) | ((a & 7) * 2 + 1 <= nst1 ? 1u << 18 : 0));
				if (brk == X_GBYTE && k == 1 && i == 40)
					v ^= 0x01000000;
				put32(SB + su * 32 + i * 4, v);
			}
			su += gw[k] / 8;
		}
	}
	u32 nst = 1 + R.u32n(safe ? 3 : 9), h0 = su;
	suc_draw dr[9];
	std::vector<u32> vl[9];//the vertices of each , 8 byte units
	//some states' headers 256 apart (the header cache's sets)
	u32 hst[9], scs[9][4] = {};
	bool al = brk == X_NONE && R.pct(30);
	for (u32 s = 0; s < nst; s++)
	{
		if (al && s)
			su += 255;
		hst[s] = su;
		u32 isp = safe ? gv_isp_word(bp) : (u32)R.next(), wm = safe ? gv_wmask(0, 0) : rnd24();
		put32(SB + su * 32, isp);
		put32(SB + su * 32 + 4, wm);
		for (u32 k = 0; k < 4; k++)
			put32(SB + su * 32 + 8 + k * 4, gp[k][R.u32n((u32)gp[k].size())]);
		suc_draw& d = dr[s];
		d.ncol = safe ? 0 : R.u32n(3);
		d.ntex = safe ? 0 : R.pct(20) ? 0
		                              : R.u32n(9);
		d.flags = d.ntex && R.pct(30) ? SUC_QO : 0;
		if (brk == X_VTX && (x_rep & 1))
		{
			//the W pairs count too
			d.ntex = d.ntex ? d.ntex : 1;
			d.flags = SUC_QO;
		}
		d.ofs_x = (s32)R.u32n(350) * 2;
		d.ofs_y = (s32)R.u32n(400) * 2;
		u32 dw[2];
		suc_hdr(&d, dw);
		put32(SB + su * 32 + 24, dw[0]);
		if (STRIPS)
		{
			//the scissor : the screen , or any box
			u32* c = scs[s];
			c[0] = c[1] = 0, c[2] = 639, c[3] = 527;
			if (R.pct(60))
			{
				c[0] = R.u32n(640), c[2] = R.u32n(640), c[1] = R.u32n(528), c[3] = R.u32n(528);
				if (c[0] > c[2])
					std::swap(c[0], c[2]);
				if (c[1] > c[3])
					std::swap(c[1], c[3]);
			}
			dw[0] |= c[0] << 9 | c[1] << 19 | (c[3] & 7) << 29 | (c[3] >> 3 & 3) << 6;
			dw[1] |= (c[2] & 31) << 11 | (c[2] >> 5) << 27;
			put32(SB + su * 32 + 20, D->r32(SB + su * 32 + 20) | (c[3] >> 5) << 27);
			put32(SB + su * 32 + 24, dw[0]);
		}
		put32(SB + su * 32 + 28, dw[1]);
		su++;
	}
	//a prim w/ a bad vertex and a bad state (the vertex's error is the one) ; x_rep's bit 0 : a good prim of that state
	//before it (the state's)
	u32 bst = su;
	if (brk == X_VTXST)
		su += 1 + GV_TEVC_WORDS / 8;
	u32 ssize = su * 32 + (R.pct(50) ? 0 : R.u32n(64));
	//a group past STATE_SIZE whose words are good (only the bound catches it) : a copy of a tex group after the arena ,
	//or a good one's pointer w/ a bit 23-31 set (x_rep's bit 0)
	if (brk == X_GPTR)
	{
		if (!(x_rep & 1))
		{
			for (u32 i = 0; i < GV_TEX_WORDS; i++)
				put32(SB + su * 32 + i * 4, D->r32(SB + gp[3][0] * 32 + i * 4));
			put32(SB + h0 * 32 + 8 + 12, su);
		}
		else
			put32(SB + h0 * 32 + 8 + 12, gp[3][0] | 1u << (23 + R.u32n(STRIPS ? 4 : 9)));
	}
	//prims , per tile its refs (some prims in several tiles)
	std::vector<gprim> pr;
	std::vector<std::vector<u32>> refs(nt);//(a record's : 1 << 31 | which << 8 | its triangles)
	std::vector<grec> rc;
	u32 cur = R.u32n(4) * 2, send = 0;
	//a vertex of draw h at cur (on 8 bytes)
	s32 vat[3] = { 0, 0, 0 };//[2] : around these , su , else anywhere
	auto vput = [&](u32 h) {
		const suc_draw& d = dr[h];
		gx_rs rs;
		memset(&rs, 0, sizeof(rs));
		gx_svtx v;
		memset(&v, 0, sizeof(v));
		//(safe : a corner of a 1 su triangle , no pixel's center in it)
		v.x = safe ? R.u32n(2) : (s32)R.u32n(640 * 12) + d.ofs_x * 12;
		v.y = safe ? R.u32n(2) : (s32)R.u32n(528 * 12) + d.ofs_y * 12;
		if (vat[2])
		{
			const s32 r = vat[2];
			v.x = vat[0] + (s32)R.u32n((u32)r * 2 + 1) - r, v.y = vat[1] + (s32)R.u32n((u32)r * 2 + 1) - r;
			if (R.pct(98))
				v.x = v.x < 0 ? 0 : v.x, v.y = v.y < 0 ? 0 : v.y;
		}
		v.z = (f32)rnd24();
		v.w = R.pct(50) ? 1.0f : (f32)(1 + R.u32n(1 << 16)) / 256;
		for (u32 k = 0; k < 8; k++)
			v.clr[k >> 2][k & 3] = (f32)R.u32n(256);
		for (u32 t = 0; t < d.ntex; t++)
		{
			rs.tcs[t][0] = 1 + R.u32n(1024), rs.tcs[t][1] = 1 + R.u32n(1024);
			f32 sc = R.pct(20) ? 0 : R.pct(50) ? 1.0f / 4096
			                                   : 1.0f / 64;
			v.tex[t][0] = (f32)((s32)R.u32n(65536) - 32768) * sc;
			v.tex[t][1] = (f32)((s32)R.u32n(65536) - 32768) * sc;
			v.tex[t][2] = d.flags & SUC_QO ? (f32)(1 + R.u32n(512)) / 128 : 1;
		}
		u32 w[SUC_VMAX], n = suc_vwords(&d);
		suc_vtx(&rs, &d, &v, w);
		cur = (cur + 1) & ~1u;
		for (u32 k = 0; k < n; k++)
			put32(PB + (cur + k) * 4, w[k]);
		vl[h].push_back(cur / 2);
		cur += n;
		return cur / 2 - n / 2;
	};
	u32 lp = 0, lh = 0;//the last prim , its draw
	//a record w/ a triangle in the tile , false : none after some tries
	auto rput = [&](u32 tx, u32 ty) {
		const u32 h = R.u32n(nst), vs = suc_vwords(&dr[h]) / 2;
		const suc_draw& d = dr[h];
		const bool list = STRIPS == 2 && R.pct(50);
		static const s32 far[4] = { 30, 200, 900, 5000 };
		u32 A = 0, B = 0, nv = 0, ix[24], fl = 0;
		vat[0] = (s32)(tx * 32 + 16) * 12 + d.ofs_x * 12, vat[1] = (s32)(ty * 32 + 16) * 12 + d.ofs_y * 12, vat[2] = far[R.u32n(4)];
		if (list)
		{
			nv = R.pct(4) ? 256 : 3 + R.u32n(22);
			for (u32 i = 0; i < nv; i++)
				A = i ? (vput(h), A) : vput(h);
			for (u32& i : ix)
				i = R.pct(2) ? nv - 1 : R.u32n(nv);
		}
		else
		{
			A = vput(h), vput(h);
			const bool on = R.pct(40);//all 10 in a row
			if (!on && R.pct(50))
				vput(h);
			B = vput(h);
			for (u32 i = 1; i < 8; i++)
				vput(h);
			fl = R.pct(50) ? R.pct(50) ? 0x55 : 0xAA : R.u32n(256);
		}
		vat[2] = 0;
		cur = (cur + 3) & ~3u;
		grec g;
		memset(&g, 0, sizeof(g));
		g.h = h;
		g.ref = cur / 4 << 8 | (list ? 1u << 28 : 0);
		g.vp = VP + (u32)rc.size() * 32;
		for (u32 k = 0; k < 8; k++)
		{
			suc_prim p;
			s32 x[3], y[3];
			for (u32 j = 0; j < 3; j++)
			{
				const u32 q = k + j;
				p.v[j] = list ? A + ix[k * 3 + j] * vs : q < 2 ? A + q * vs
				                                               : B + (q - 2) * vs;
			}
			if (fl >> k & 1)
				std::swap(p.v[0], p.v[1]);
			for (u32 j = 0; j < 3; j++)
			{
				u32 q = D->r32(PB + p.v[j] * 8);
				x[j] = (s16)q, y[j] = (s16)(q >> 16);
			}
			const s32 b[4] = { std::max(fd12(std::min({ x[0], x[1], x[2] }) + 5) - d.ofs_x, (s32)scs[h][0]), std::max(fd12(std::min({ y[0], y[1], y[2] }) + 5) - d.ofs_y, (s32)scs[h][1]),
			                   std::min(fd12(std::max({ x[0], x[1], x[2] }) - 6) - d.ofs_x, (s32)scs[h][2]), std::min(fd12(std::max({ y[0], y[1], y[2] }) - 6) - d.ofs_y, (s32)scs[h][3]) };
			if (!((x[1] - x[0]) * (y[2] - y[0]) - (x[2] - x[0]) * (y[1] - y[0])))
				continue;
			for (u32 j = 0; j < 4; j++)
				g.b[k][j] = (u32)b[j];
			if (b[0] > b[2] || b[1] > b[3])
				continue;
			g.dr |= 1u << k;
			p.x0 = (u32)b[0], p.y0 = (u32)b[1], p.x1 = (u32)b[2], p.y1 = (u32)b[3], p.st = hst[h];
			u32 w[4];
			suc_pack(&p, w);
			gold_ddr_write(&GD, PB + (g.vp + k * 4) * 4, (const u8*)w, 16);
		}
		//(what is free is anything)
		const u32 st = hst[h] << 8 | ((u32)R.next() & 0x3F8000FF);
		if (list)
		{
			put32(PB + cur * 4, A | ((u32)R.next() & 0xFFE00000));
			put32(PB + cur * 4 + 4, st | 1u << 30);
			for (u32 i = 0; i < 6; i++)
				put32(PB + cur * 4 + 8 + i * 4, ix[i * 4] | ix[i * 4 + 1] << 8 | ix[i * 4 + 2] << 16 | ix[i * 4 + 3] << 24);
		}
		else
		{
			put32(PB + cur * 4, fl | ((u32)R.next() & 0xFFFFFF00));
			put32(PB + cur * 4 + 4, st | 1u << 31);
			put32(PB + cur * 4 + 8, A | B << 21);
			put32(PB + cur * 4 + 12, B >> 11 | ((u32)R.next() & 0xFFFFFC00));
		}
		cur += list ? 8 : 4;
		rc.push_back(g);
		return g.in(tx, ty) != 0;
	};
	bool sdone = brk < X_S0;//the bad ref is there
	for (u32 i = 0; i < nt; i++)
	{
		u32 t = tl[i], tx = t % 20, ty = t / 20;
		u32 nr = 1 + R.u32n(big ? 40 : R.pct(20) ? 50
		                                         : 6);
		for (u32 j = 0; j < nr; j++)
		{
			if (STRIPS && (brk >= X_S0 || (brk == X_NONE && !safe && R.pct(60))))
			{
				//one of the last records , or a new one
				int w = -1;
				if (R.pct(40) && brk != X_SEND)//(its end is the arena's)
					for (u32 k = 0; k < rc.size() && k < 64 && w < 0; k++)
						w = rc[rc.size() - 1 - k].in(tx, ty) && R.pct(50) ? (int)(rc.size() - 1 - k) : -1;
				for (u32 k = 0; k < 6 && w < 0 && cur < VP / 2; k++)
					w = rput(tx, ty) ? (int)rc.size() - 1 : -1;
				if (w >= 0)
				{
					const u32 all = rc[(u32)w].in(tx, ty);
					u32 m = R.pct(60) ? all : all & R.u32n(256);
					m = m ? m : all;
					if (!sdone && rc.size() > 1)
					{
						//STRIPS : a bad one
						grec& g = rc[(u32)w];
						const u32 a = PB + (g.ref >> 8 & 0xFFFFF) * 16, no = ~g.dr & 0xFF;
						u32 mm = 0;
						for (u32 k = 0; k < 8; k++)
							if (g.dr >> k & 1 && !(all >> k & 1))
								mm |= 1u << k;
						for (u32 k = 0; k < 8 && brk == X_SEMPTY; k++)
							if (no >> k & 1 && ((s32)g.b[k][0] > (s32)g.b[k][2] || (s32)g.b[k][1] > (s32)g.b[k][3]))
								mm |= 1u << k;
						if (brk == X_SMISS || brk == X_SEMPTY)
						{
							if (brk == X_SEMPTY)
								mm &= no;
							sdone = mm != 0;
							if (mm)
							{
								m = mm & (0 - mm);
								x_ref = hst[g.h] << 10 | ty << 5 | tx;
							}
						}
						else
						{
							sdone = true;
							if (brk == X_S0)
								m = 0;
							if (brk == X_SKIND)
								g.ref ^= STRIPS == 2 ? 1u << 28 : 0, put32(a + 4, D->r32(a + 4) ^ (STRIPS == 2 ? 0 : 3u << 30));
							if (brk == X_SBOTH)
								put32(a + 4, D->r32(a + 4) | 3u << 30);
							if (brk == X_SPRIM)
								put32(a + 4, D->r32(a + 4) & 0x3FFFFFFF), g.ref &= ~(1u << 28), m = 2 << R.u32n(7);
							if (brk == X_SVTX)
							{
								//(its places from the arena's end on)
								put32(a, g.ref >> 28 ? 0x1FFF00 : D->r32(a));
								if (!(g.ref >> 28))
									put32(a + 8, 0x1FFF00 | D->r32(a + 8)), put32(a + 12, D->r32(a + 12) | 0x3FF);
							}
							if (brk == X_SEND)
								send = a - PB + (g.ref >> 28 ? 32 : 16) - 4;
							x_ref = (g.ref | m) & 0x1FFFFFFF;
						}
					}
					refs[i].push_back(1u << 31 | (u32)w << 8 | m);
					continue;
				}
			}
			int use = -1;
			if (!farm && R.pct(30))
				for (u32 k = 0; k < pr.size() && k < 64; k++)
				{
					const gprim& g = pr[pr.size() - 1 - k];
					if (g.x0 / 32 <= tx && tx <= g.x1 / 32 && g.y0 / 32 <= ty && ty <= g.y1 / 32)
					{
						bool dup = false;
						for (u32 r : refs[i])
							dup |= r == g.ref;
						if (!dup)
						{
							use = (int)(pr.size() - 1 - k);
							break;
						}
					}
				}
			if (use < 0)
			{
				gprim g;
				g.x0 = tx * 32 - (tx ? R.u32n(2) * 32 : 0) + R.u32n(32);
				g.x1 = tx * 32 + R.u32n(64);
				g.y0 = ty * 32 - (ty ? R.u32n(2) * 32 : 0) + R.u32n(32);
				g.y1 = ty * 32 + R.u32n(64);
				if (g.x0 > g.x1)
					std::swap(g.x0, g.x1);
				if (g.y0 > g.y1)
					std::swap(g.y0, g.y1);
				u32 hs = farm ? (u32)(pr.size() / 150) % nst : R.u32n(nst);
				suc_prim c;
				//(the arm culls the triangles w/o area)
				auto area = [&]() {
					s32 x[3], y[3];
					for (u32 k = 0; k < 3; k++)
					{
						u32 q = D->r32(PB + c.v[k] * 8);
						x[k] = (s16)q, y[k] = (s16)(q >> 16);
					}
					return (x[1] - x[0]) * (y[2] - y[0]) - (x[2] - x[0]) * (y[1] - y[0]);
				};
				for (u32& v : c.v)
				{
					//one of the draw's last ones , any of them , or a new one
					const std::vector<u32>& l = vl[hs];
					v = !l.empty() && R.pct(50)   ? l[l.size() - 1 - R.u32n(l.size() < 4 ? (u32)l.size() : 4)]
					    : !l.empty() && R.pct(20) ? l[R.u32n((u32)l.size())]
					                              : vput(hs);
				}
				while (!area())
					c.v[R.u32n(3)] = vput(hs);
				if (R.pct(30))
					vput(hs);//one nobody uses , or a later prim does
				cur = (cur + 3) & ~3u;
				g.ref = cur + (!STRIPS && brk == X_PALIGN && pr.size() == 1 ? 1 + R.u32n(3) : 0);
				c.x0 = g.x0, c.x1 = g.x1, c.y0 = g.y0, c.y1 = g.y1;
				if (brk == X_BBOX && pr.empty())
				{
					//the first prim : the box next to the tile , right left below above it (x_rep) , at the efb's edge the other way
					const u32 e = x_rep & 2 ? ty * 32 : tx * 32, l = x_rep & 2 ? c.y1 - c.y0 : c.x1 - c.x0;
					const bool up = x_rep & 1 ? !e : e < (x_rep & 2 ? 16u : 19u) * 32;
					const u32 a = up ? e + 32 : e > l ? e - 1 - l
					                                  : 0,
					          z = up ? a + l : e - 1;
					if (x_rep & 2)
						c.y0 = a, c.y1 = z;
					else
						c.x0 = a, c.x1 = z;
				}
				c.st = hst[hs];
				if (brk == X_HDR && pr.size() == 2)
				{
					//what's there may look good or bad (x_rep's bit 0 : ncol 3) : its draw words are read before the resolver sees
					//the offset
					c.st = ssize / 32 + R.u32n(3);
					put32(SB + c.st * 32 + 24, x_rep & 1 ? 0x30 : 0);
					x_ref = x_rep & 1 ? pref_(g.ref) : c.st;
				}
				if ((brk == X_NCOL3 || brk == X_NTEX9) && pr.size() == 1)
				{
					u32 a = SB + c.st * 32 + 24, v = D->r32(a);
					put32(a, brk == X_NCOL3 ? v | 0x30 : (v & ~0xFu) | (9 + R.u32n(7)));
				}
				u32 pw[4];
				suc_pack(&c, pw);
				pw[1] |= (u32)R.next() & (STRIPS ? 0x3F800000 : 0xFF800000);//the free bits
				pw[3] |= (u32)R.next() & 0x80000000;
				for (u32 k = 0; k < 4; k++)
					put32(PB + (cur + k) * 4, pw[k]);
				lp = cur;
				lh = hs;
				if ((brk == X_PALIGN && pr.size() == 1) || (brk == X_BBOX && pr.empty()))
					x_ref = pref_(g.ref);
				cur += 4;
				pr.push_back(g);
				use = (int)pr.size() - 1;
				cur += R.pct(50) ? 0 : R.u32n(4);
			}
			refs[i].push_back(pr[use].ref);
		}
	}
	u32 psize = cur * 4 + (R.pct(50) ? 0 : R.u32n(32));
	if (brk == X_PSIZE)
		psize = lp * 4 + 12, x_ref = pref_(lp);
	if (send)
		psize = send;
	if (brk == X_VTX || brk == X_VTXST || (brk == X_NONE && lp && R.pct(30)))
	{
		//the last prim's last vertex ends at PRIM_SIZE ; or a word past it , any of the three
		const u32 vi = brk == X_VTX ? x_rep % 3 : 2;
		const u64 vw = D->r32(PB + (lp + 2) * 4) | (u64)D->r32(PB + (lp + 3) * 4) << 32;
		u32 v, o[2] = { (u32)(vw >> 21 * ((vi + 1) % 3)) & 0x1FFFFF, (u32)(vw >> 21 * ((vi + 2) % 3)) & 0x1FFFFF };
		if (brk == X_VTXST)
		{
			//the good prim : the last one's copy , both of the new header
			u32 a = PB + (lp + 1) * 4;
			put32(a, (D->r32(a) & ~0x7FFF00u) | bst << 8);
			u32 gp0 = cur = (cur + 3) & ~3u;
			for (u32 k = 0; k < 4; k++)
				put32(PB + (cur + k) * 4, D->r32(PB + (lp + k) * 4));
			cur += 4;
			for (std::vector<u32>& l : refs)
				if (x_rep & 1)
					for (size_t k = 0; k < l.size(); k++)
						if (l[k] == lp)
							l.insert(l.begin() + (long)k++, gp0);
		}
		for (;;)
		{
			v = vput(lh);
			u32 a = D->r32(PB + o[0] * 8), b = D->r32(PB + o[1] * 8), q = D->r32(PB + v * 8);
			if (((s16)b - (s16)a) * ((s16)(q >> 16) - (s16)(a >> 16)) - ((s16)q - (s16)a) * ((s16)(b >> 16) - (s16)(a >> 16)))
				break;
		}
		u32 w2 = D->r32(PB + (lp + 2) * 4), w3 = D->r32(PB + (lp + 3) * 4);
		u64 q = (w2 | (u64)w3 << 32) & ~(0x1FFFFFull << 21 * vi);
		q |= (u64)v << 21 * vi;
		put32(PB + (lp + 2) * 4, (u32)q);
		put32(PB + (lp + 3) * 4, (u32)(q >> 32));
		psize = cur * 4 - (brk == X_VTX || brk == X_VTXST ? 4 : 0);
		if (brk == X_VTX)
			x_ref = pref_(lp);
		if (brk == X_VTXST)
		{
			u32 h = SB + hst[lh] * 32;
			for (u32 i = 0; i < 8; i++)
				put32(SB + bst * 32 + i * 4, i == 3 ? bst + 1 : D->r32(h + i * 4) + (i == 6));//ntex 1 : the good prim doesn't wait for the load
			for (u32 i = 0; i < GV_TEVC_WORDS; i++)
				put32(SB + (bst + 1) * 32 + i * 4, D->r32(SB + (D->r32(h + 12) & 0x7FFFFF) * 32 + i * 4) ^ (i == 40 ? 0x01000000 : 0));
		}
	}
	//chunks , the table
	u32 ca = CH;
	for (u32 i = 0; i < nt; i++)
	{
		u32 n = (u32)refs[i].size(), nch = (n + 14) / 15, c0 = ca;
		for (u32 c = 0; c < nch; c++)
		{
			u32 a = ca;
			ca += 64 * (1 + (R.pct(20) ? R.u32n(3) : 0));
			for (u32 k = 0; k < 15; k++)
			{
				const u32 q = c * 15 + k < n ? refs[i][c * 15 + k] : 0;
				put32(a + k * 4, c * 15 + k >= n ? (u32)R.next() : ((u32)R.next() & (STRIPS == 2 ? 0xE0000000 : 0xF0000000)) | (q >> 31 ? rc[q >> 8 & 0x7FFFFF].ref | (q & 255) : pref_(q)));
			}
			u32 nx = c + 1 < nch ? ca : (u32)R.next();
			if (brk == X_NEXT0 && c == 0 && nch > 1)
				nx = 0;
			put32(a + 60, nx);
		}
		u32 t = tl[i];
		if (brk == X_T340 && i == nt / 2)
			t = 340 + R.u32n(172);
		if (brk == X_TWICE && i == nt - 1 && nt > 1)
			t = tl[R.u32n(nt - 1)];
		put32(TT + i * 16, t | (u32)(R.next() & 0xFFFFFE00));
		put32(TT + i * 16 + 4, brk == X_CHMIS && i == nt / 2 ? c0 + 4 * (1 + R.u32n(15)) : c0);
		put32(TT + i * 16 + 8, brk == X_N0 && i == nt / 2 ? 0 : n);
		put32(TT + i * 16 + 12, (u32)R.next());
	}
	bool zd = R.pct(30);
	cmd[0] = GV_CMD_HDR(GV_OP_SEGMENT, brk == X_FLAGS ? 2 + R.u32n(254) : GV_SEG_COMPACT, 8);
	cmd[1] = PB + (brk == X_PBMIS ? 4 : 0);
	cmd[2] = psize;
	cmd[3] = SB;
	cmd[4] = ssize;
	cmd[5] = TT;
	cmd[6] = (brk == X_NT0 ? 0 : nt) | R.u32n(65536) << 16;
	u32 zx0 = R.u32n(640), zy0 = R.u32n(528);
	cmd[7] = (zd ? 0x80000000 : 0) | zx0 | zy0 << 10;
	cmd[8] = (zx0 + R.u32n(1024 - zx0)) | (zy0 + R.u32n(1024 - zy0)) << 10;
	if (R.pct(30))
	{
		//the screen , exactly (the bottom tiles end at y 527)
		cmd[7] = (zd ? 0x80000000 : 0) | (R.u32n(4) * 32) << 10;
		cmd[8] = (639 - R.u32n(2) * 32) | (527 - R.u32n(2) * 5) << 10;
	}
	if (brk != X_NONE)
		return;
	//what the dut must do
	gold_seg sg;
	if (!gold_seg_parse(cmd, 9, &sg, STRIPS == 2))
	{
		fail("gen : a bad SEGMENT");
		return;
	}
	xt.clear();
	gold_seg vg = sg;
	vg.recs = false;
	vg.prim_size = 0x3000000;//(the records' prims are past the arena)
	for (u32 i = 0; i < nt; i++)
	{
		xtile x;
		x.t = tl[i];
		x.pre = tsm[x.t];
		//rl : the same as the segment has them , a triangle each (gold_read)
		std::vector<u32> pl, rl;
		for (u32 r : refs[i])
		{
			n_rref++;
			if (!(r >> 31))
			{
				n_rec_[0]++;
				pl.push_back(r);
				rl.push_back(pref_(r));
				continue;
			}
			const grec& g = rc[r >> 8 & 0x7FFFFF];
			n_rec_[1 + (g.ref >> 28)]++;
			for (u32 k = 0; k < 8; k++)
				if (r >> k & 1)
					pl.push_back(g.vp + k * 4), rl.push_back(g.ref | 1u << k), n_rtri++;
		}
		if (STRIPS == 2)
		{
			const gold_tile gt = gold_seg_tile(&GD, &sg, i);
			std::vector<u32> gr;
			if (!gold_tile_tris(&GD, &sg, &gt, &gr) || gr != rl)
				fail("gen : gold_read has other refs");
		}
		for (u32 j = 0; j < pl.size(); j++)
		{
			const u32 r = pl[j];
			gx_prim p, p2;
			if (!gold_prim(&GD, &vg, r, &p))
				fail("gen : a bad prim");
			if (STRIPS == 2 && (!gold_prim(&GD, &sg, rl[j], &p2) || memcmp(&p, &p2, sizeof(p))))
				fail("gen : gold_read has another prim for ref %08X", rl[j]);
			xref q;
			memcpy(q.w, &p, sizeof(q.w));
			q.ncol = (p.flags >> GX_PF_NCOL_SH) & 3;
			q.ntex = p.flags & GX_PF_NTEX;
			q.hdr = p.st;
			xr_tz(&q, &GD, sg.state_base);
			x.refs.push_back(q);
		}
		x.cw = R.pct(80);
		x.zw = R.pct(70);
		x.c.assign(1024, (u32)R.next() & 0xFFFFFF);
		x.z.assign(1024, (u32)R.next() & 0xFFFFFF);
		u32 tx = x.t % 20, ty = x.t / 20, x0 = tx * 32, y0 = ty * 32, y1 = ty == 16 ? 527 : y0 + 31;
		x.dead = sg.zdead && x0 >= sg.zx0 && x0 + 31 <= sg.zx1 && y0 >= sg.zy0 && y1 <= sg.zy1;
		xt.push_back(x);
	}
}

static void rnd_ts(u32 t)
{
	mdl_tst& s = tsm[t];
	s.cpend = R.pct(50);
	s.zpend = R.pct(50);
	u32 k = R.u32n(10);
	s.cmask = k < 4 ? 0xFFFFFF : k < 6 ? 0
	                                   : rnd24();
	s.cval = rnd24();
	s.zval = rnd24();
	dut_ts_set(t, s);
}

static void seg_begin(const u32* cmd)
{
	seg_on = true;
	seg_sb = cmd[3];
	seg_n = (u32)xt.size();
	ie = ir_ = kb = kl = ks = 0;
	t_rdy.assign(seg_n, ~0ull);
	sw0 = swaps;
	n_segs++;
}
static void seg_end()
{
	if (ie != seg_n + 1 || kb != seg_n || ks != seg_n || swaps - sw0 != seg_n + 1)
		fail("segment : %u eots , %u BEGINs , %u STOREs , %llu SWAPs of %u tiles", ie, kb, ks, (unsigned long long)(swaps - sw0),
		     seg_n);
	seg_on = false;
	for (const xtile& x : xt)
	{
		if (x.cw)
			tsm[x.t].cpend = false;
		if (x.zw && !x.dead)
			tsm[x.t].zpend = false;
	}
}

static int rnd_segs(u32 n, bool big)
{
	dut_reset_regs();
	for (u32 t = 0; t < MDL_TILES; t++)
		tsm[t] = { true, true, 0xFFFFFF, 0, 0 };
	u32 p0 = reg_rd(R_PERF + 3), s0 = reg_rd(R_PERF + 1), t0 = reg_rd(R_PERF + 2);
	u64 r0 = n_refs, k0 = n_tiles;
	for (u32 i = 0; i < n && nfail < 30; i++)
	{
		u32 cmd[9];
		gen_seg(cmd, false, X_NONE, big);
		for (const xtile& x : xt)
			if (R.pct(70))
				rnd_ts(x.t);
		for (xtile& x : xt)
			x.pre = tsm[x.t];
		if (R.pct(10))
			bmax = 1 + R.u32n(16);
		static const u32 hp[4] = { 0, 25, 60, 98 };
		hidp = hp[R.u32n(4)];
		seg_begin(cmd);
		u32 st = dut_cmd(cmd, 9);
		if (st & 4)
		{
			fail("segment %u : error 0x%02X (ERR_DATA %08X)", i, st >> 8 & 0xFF, reg_rd(R_EDATA));
			break;
		}
		seg_end();
		if (cmd[7] >> 31)
		{
			//ZDEAD : the next command a COPY that clears , writes z , not Z24 (the copy stub takes it , no effect)
			u32 cp[15] = { GV_CMD_HDR(GV_OP_COPY, 0, 14), 0x49000000, 0x4A000000, 0x4B000000, 0x4D000000, 0x4E000000, 0x4F000000,
			               0x50000000, 0x51000000, 0x53000000, 0x54000000, 0x43000000, 0x41000000, 0x40000010, 0x52000800 };
			cy_x.assign(cp + 1, cp + 15);
			cy_w.clear();
			cy_act.clear();
			cy_ram.clear();
			cy_tiles.clear();
			cy_st = 1;
			cmd_copy = true;
			st = dut_cmd(cp, 15);
			cmd_copy = false;
			if (st & 4)
				fail("the COPY after a ZDEAD segment : error 0x%02X", st >> 8 & 0xFF);
		}
		if (R.pct(30) || i + 1 == n)
			cmp_ts(tsm, "after a random segment");
	}
	u32 p1 = reg_rd(R_PERF + 3), s1 = reg_rd(R_PERF + 1), t1 = reg_rd(R_PERF + 2);
	if (p1 - p0 != (u32)(n_refs - r0) || s1 - s0 != n || t1 - t0 != (u32)(n_tiles - k0))
		fail("PERF : %u refs , %u segments , %u tiles ; expected %llu %u %llu", p1 - p0, s1 - s0, t1 - t0,
		     (unsigned long long)(n_refs - r0), n, (unsigned long long)(n_tiles - k0));
	printf("cp_tb rand: %u segments , %llu tiles , %llu refs , %llu loads , %u setup drains , %u state drains , %u drain clocks , %llu clocks : %u failures\n",
	       n, (unsigned long long)n_tiles, (unsigned long long)n_refs, (unsigned long long)n_loads, reg_rd(R_PERF + 28),
	       reg_rd(R_PERF + 29), reg_rd(R_PERF + 30), (unsigned long long)T->clk, nfail);
	return nfail ? 1 : 0;
}

//============================================================ directed
static u32 x_ddr[2][1024];
static u32 put_cmd(const u32* w, u32 n)
{
	ring_wrap(n);
	u32 o = wp;
	ring_put(w, n);
	return o;
}
//one command expected to fail w/ code ec (ERR_INFO its offset , ERR_DATA ed unless ~0)
static void x_err(const char* what, const u32* w, u32 n, u32 ec, u32 ed = ~0u)
{
	dut_reset_regs();
	u32 o = put_cmd(w, n);
	ring_go();
	u32 st = wait_idle();
	u32 c = st >> 8 & 0xFF, ei = reg_rd(R_EINFO), d = reg_rd(R_EDATA), is = reg_rd(R_IST);
	if (c != ec || !(st & 4) || ei != o || (ed != ~0u && d != ed) || !(is & 2) || !V->irq)
		fail("%s : error 0x%02X (STATUS %08X , ERR_INFO %X , ERR_DATA %08X , IRQ_STATUS %X , irq %u) , expected 0x%02X at %X , %08X", what,
		     c, st, ei, d, is, V->irq, ec, o, ed);
	//SOFT_RESET clears it
	dut_reset_regs();
	if (reg_rd(R_STATUS) != 2 || reg_rd(R_IST) != 0 || reg_rd(R_RPTR) != 0)
		fail("%s : SOFT_RESET left STATUS %08X IRQ_STATUS %X RPTR %X", what, reg_rd(R_STATUS), reg_rd(R_IST), reg_rd(R_RPTR));
	seg_on = false;
	cy_st = 0;
}

//a segment that ends w/ error ec and ERR_DATA x_ref . the dut runs the tiles before the bad one : the stubs take anything
static void x_seg(const char* what, const u32* cmd, u32 ec)
{
	xt.clear();
	seg_on = false;
	inv_chk = true;
	dut_reset_regs();
	u32 o = put_cmd(cmd, 9);
	ring_go();
	nfail_mute = true;
	u32 st = wait_idle();
	stub_reset();
	nfail_mute = false;
	const u32 c = st >> 8 & 0xFF, i = reg_rd(R_EINFO), d = reg_rd(R_EDATA);
	if (c != ec || i != o || d != x_ref)
		fail("%s : error 0x%02X (ERR_INFO %X , ERR_DATA %08X) , expected 0x%02X at %X , %08X", what, c, i, d, ec, o, x_ref);
}
//STRIPS 2 : what the model says of the segment (GD has it) , the same error and ERR_DATA . false : no error
static mdl* MX;
static bool x_mdl(const char* what, const u32* cmd, u32 ec, u32 ed)
{
	mdl_cfg cfg;
	mdl_cfg_default(&cfg);
	mdl_init(MX, &cfg, GSIZE);
	MX->hk = 0;
	MX->ddr = GD;
	mdl_cmd(MX, cmd, 9, true);
	const u32 e = MX->err, d = MX->err_d;
	if (e && ((ec && e != ec) || (ed != ~0u && d != ed)))
		fail("%s : the model has error 0x%02X (%s) , data %08X , not 0x%02X , %08X", what, e, MX->errs, d, ec, ed);
	mdl_term(MX);
	return e != 0;
}
//STRIPS : each kind of bad ref , its error and ERR_DATA ; then a good segment
static void directed_strips()
{
	static const char* const nm[] = { "a ref w/o a triangle", "a ref of another kind", "a record of both kinds", "a prim's second triangle", "a record's vertex past PRIM_SIZE", "a record past PRIM_SIZE", "a triangle outside the tile", "a triangle w/ an empty box" };
	u32 done[X_SN] = {};
	for (int b = X_S0; b < X_SN && STRIPS; b++)
		for (u32 rep = 0; rep < 60 && done[b] < 8; rep++)
		{
			u32 cmd[9];
			gen_seg(cmd, STRIPS == 2 && (rep & 1), b, false);
			if (x_ref == ~0u)
				continue;
			done[b]++;
			if (STRIPS == 2 && (rep & 1) && !x_mdl(nm[b - X_S0], cmd, b == X_SMISS || b == X_SEMPTY ? 9 : 4, x_ref))
				fail("%s : the model runs it", nm[b - X_S0]);
			x_seg(nm[b - X_S0], cmd, b == X_SMISS || b == X_SEMPTY ? 9 : 4);
		}
	for (int b = X_S0; b < X_SN && STRIPS; b++)
	{
		printf("cp_tb directed : %u x %s\n", done[b], nm[b - X_S0]);
		if (!done[b])
			fail("%s : never made", nm[b - X_S0]);
	}
	stub_reset();
	dut_reset_regs();
}

static int directed_t()
{
	u32 nf0 = nfail;
	MX = new mdl;
	directed_strips();
	//---- commands : unknown OP , NW , address bytes , JUMP
	{
		u32 w[16] = { GV_CMD_HDR(0x55, 0, 2), 1, 2 };
		x_err("unknown OP", w, 3, 0x01, w[0]);
		u32 f[3] = { GV_CMD_HDR(GV_OP_FENCE, 0, 2), 1, 2 };
		x_err("FENCE NW 2", f, 3, 0x02, f[0]);
		u32 s[8] = { GV_CMD_HDR(GV_OP_SEGMENT, 0, 7) };
		x_err("SEGMENT NW 7", s, 8, 0x02, s[0]);
		u32 e[2] = { GV_CMD_HDR(GV_OP_EFB_RESET, 0, 1), 0 };
		x_err("EFB_RESET NW 1", e, 2, 0x02, e[0]);
		u32 p[5] = { GV_CMD_HDR(GV_OP_PRELOAD, 0, 4), 0x60000000, 0x61000000, 0x60000000, 0x63000000 };
		x_err("PRELOAD address byte", p, 5, 0x03, 0x60000000);
		u32 t[3] = { GV_CMD_HDR(GV_OP_TLUT_LOAD, 0, 2), 0x64000000, 0x66000001 };
		x_err("TLUT_LOAD address byte", t, 3, 0x03, 0x66000001);
		u32 iv[2] = { GV_CMD_HDR(GV_OP_TEX_INVAL, 0, 1), 0x65000000 };
		x_err("TEX_INVAL address byte", iv, 2, 0x03, 0x65000000);
		u32 cp[15] = { GV_CMD_HDR(GV_OP_COPY, 0, 14), 0x49000000, 0x4A000000, 0x4B000000, 0x4D000000, 0x4E000000, 0x4F000000,
		               0x50000000, 0x51000000, 0x53000000, 0x54000000, 0x43000000, 0x41000000, 0x40000010, 0x52000800 };
		cp[7] = 0x55000007;
		x_err("COPY address byte", cp, 15, 0x03, 0x55000007);
		u32 j[2] = { GV_CMD_HDR(GV_OP_JUMP, 0, 1), 0x102 };
		x_err("JUMP misaligned", j, 2, 0x08, 0x102);
		j[1] = RING_SZ;
		x_err("JUMP past the ring", j, 2, 0x08, RING_SZ);
	}
	//---- segments (the model's code)
	for (int b = X_T340; b < X_N; b++)
	{
		//both kinds , each vertex , each side
		u32 kinds = b == X_GPTR || b == X_VTXST || b == X_HDR ? 2 : 1;
		if (b == X_VTX || b == X_BBOX)
			kinds = b == X_VTX ? 6 : 4;
		for (u32 rep = 0, done = 0; rep < 12 && done < kinds; rep++)
		{
			u32 cmd[9];
			x_rep = rep;
			gen_seg(cmd, true, b, false);
			if (STRIPS == 1)
			{
				//(the model has no core w/o lists : the ones whose ref is known)
				if (x_ref == ~0u || (b != X_PSIZE && b != X_BBOX && b != X_VTX))
					continue;
				x_seg(x_name[b], cmd, 4);
				done++;
				continue;
			}
			mdl_cfg cfg;
			mdl_cfg_default(&cfg);
			mdl_init(MX, &cfg, GSIZE);
			MX->hk = 0;
			MX->ddr = GD;
			mdl_cmd(MX, cmd, 9, STRIPS == 2);
			u32 ec = MX->err;
			if (!ec)
			{
				//the break didn't take (eg one tile , one chunk) : nothing to test
				mdl_term(MX);
				continue;
			}
			//the dut runs the tiles before the bad one : the stubs take anything (no expectations)
			xt.clear();
			seg_on = false;
			inv_chk = true;
			dut_reset_regs();
			u32 o = put_cmd(cmd, 9);
			ring_go();
			nfail_mute = true;
			u32 st = wait_idle();
			stub_reset();//what the dut issued before the error
			nfail_mute = false;
			u32 c = st >> 8 & 0xFF, ei = reg_rd(R_EINFO), is = reg_rd(R_IST);
			if (x_ref != ~0u && reg_rd(R_EDATA) != x_ref)
				fail("SEGMENT , %s : ERR_DATA %08X , not the ref %08X", x_name[b], reg_rd(R_EDATA), x_ref);
			if (c != ec || ei != o || !(is & 2))
				fail("SEGMENT , %s : error 0x%02X (ERR_INFO %X , ERR_DATA %08X) , model 0x%02X (%s)", x_name[b], c, ei, reg_rd(R_EDATA), ec,
				     MX->errs);
			mdl_term(MX);
			done++;
		}
	}
	//a segment of prim records (GV_SEG_COMPACT not set) : this core doesn't take it
	{
		u32 cmd[9];
		gen_seg(cmd, true, X_NONE, false);
		cmd[0] = GV_CMD_HDR(GV_OP_SEGMENT, 0, 8);
		xt.clear();
		x_err("SEGMENT of records", cmd, 9, 0x04, cmd[0]);
	}
	//ZDEAD : the next command must be a matching COPY
	{
		u32 cmd[9];
		gen_seg(cmd, true, X_NONE, false);
		cmd[7] |= 0x80000000;
		dut_reset_regs();
		xt.clear();
		put_cmd(cmd, 9);
		u32 nop[1] = { GV_CMD_HDR(GV_OP_NOP, 0, 0) };
		u32 o = put_cmd(nop, 1);
		ring_go();
		nfail_mute = true;
		u32 st = wait_idle();
		stub_reset();
		nfail_mute = false;
		if ((st >> 8 & 0xFF) != 5 || reg_rd(R_EINFO) != o)
			fail("ZDEAD then NOP : error 0x%02X at %X , expected 0x05 at %X", st >> 8 & 0xFF, reg_rd(R_EINFO), o);
		u32 cp[15] = { GV_CMD_HDR(GV_OP_COPY, 0, 14), 0x49000000, 0x4A000000, 0x4B000000, 0x4D000000, 0x4E000000, 0x4F000000,
		               0x50000000, 0x51000000, 0x53000000, 0x54000000, 0x43000003, 0x41000000, 0x40000010, 0x52000800 };
		dut_reset_regs();
		put_cmd(cmd, 9);
		o = put_cmd(cp, 15);
		ring_go();
		nfail_mute = true;
		st = wait_idle();
		stub_reset();
		nfail_mute = false;
		if ((st >> 8 & 0xFF) != 5 || reg_rd(R_EINFO) != o)
			fail("ZDEAD then a Z24 COPY : error 0x%02X at %X , expected 0x05 at %X", st >> 8 & 0xFF, reg_rd(R_EINFO), o);
		seg_on = false;
	}
	//---- FENCE , IRQ , MARK , NOP , JUMP , a ring that wraps (a small ring)
	{
		u32 rs = RING_SZ;
		RING_SZ = 0x1000;
		dut_reset_regs();
		u32 last = reg_rd(R_FDONE);
		bool fen = false;
		for (u32 i = 0; i < 400 && nfail < 30; i++)
		{
			u32 k = R.u32n(10), w[40];
			u32 n = 0;
			if (k < 4)
			{
				last = (u32)R.next();
				fen = true;
				w[0] = GV_CMD_HDR(GV_OP_FENCE, 0, 1);
				w[1] = last;
				n = 2;
			}
			else if (k < 6)
			{
				w[0] = GV_CMD_HDR(GV_OP_MARK, R.u32n(2), 1);
				w[1] = (u32)R.next();
				n = 2;
			}
			else if (k < 8)
			{
				n = 1 + R.u32n(30);
				w[0] = GV_CMD_HDR(GV_OP_NOP, R.u32n(256), n - 1);
				for (u32 j = 1; j < n; j++)
					w[j] = (u32)R.next();
			}
			else
			{
				//a JUMP forward over garbage
				ring_wrap(2 + 16 + 16);
				u32 o = wp + 8 + 4 * R.u32n(16);
				if (o + 64 >= RING_SZ)
					continue;
				w[0] = GV_CMD_HDR(GV_OP_JUMP, 0, 1);
				w[1] = o;
				ring_put(w, 2);
				for (u32 a = wp; a < o; a += 4)
					D->w32(RING_BASE + a, 0x55000000);
				wp = o;
				continue;
			}
			ring_put(w, n);
			if (R.pct(40))
			{
				ring_go();
				u32 st = wait_idle();
				if (st & 4)
					fail("ring : error 0x%02X at %X", st >> 8 & 0xFF, reg_rd(R_EINFO));
				if (reg_rd(R_RPTR) != wp)
					fail("ring : RPTR %X , WPTR %X", reg_rd(R_RPTR), wp);
				if (reg_rd(R_FDONE) != last || (fen && D->r32(FENCE_A) != last))
					fail("ring : FENCE_DONE %08X , word %08X , expected %08X", reg_rd(R_FDONE), D->r32(FENCE_A), last);
			}
		}
		//FENCE w/ IRQ ; RW1C ; w/o IRQ_EN no bit
		u32 f[2] = { GV_CMD_HDR(GV_OP_FENCE, 1, 1), 0x1234 };
		ring_put(f, 2);
		ring_go();
		wait_idle();
		if (reg_rd(R_IST) != 1 || !V->irq)
			fail("FENCE w/ IRQ : IRQ_STATUS %X irq %u", reg_rd(R_IST), V->irq);
		reg_wr(R_IMASK, 2);
		clocks(2);
		if (V->irq)
			fail("irq w/ the bit masked");
		reg_wr(R_IST, 1);
		reg_wr(R_IMASK, 3);
		clocks(2);
		if (reg_rd(R_IST) != 0 || V->irq)
			fail("IRQ_STATUS RW1C : %X , irq %u", reg_rd(R_IST), V->irq);
		reg_wr(R_CTRL, 1);//IRQ_EN 0
		reg_wr(R_FADDR, 0);
		D->w32(FENCE_A, 0);
		ring_put(f, 2);
		ring_go();
		wait_idle();
		if (reg_rd(R_IST) != 0 || V->irq || D->r32(FENCE_A) != 0 || reg_rd(R_FDONE) != 0x1234)
			fail("FENCE w/o IRQ_EN , FENCE_ADDR 0 : IRQ_STATUS %X irq %u word %X", reg_rd(R_IST), V->irq, D->r32(FENCE_A));
		//RING_BASE ignored while RUN
		reg_wr(R_RBASE, 0x31000000);
		if (reg_rd(R_RBASE) != RING_BASE)
			fail("RING_BASE written while RUN");
		RING_SZ = rs;
	}
	//---- SOFT_RESET in a segment , then a segment runs
	for (u32 rep = 0; rep < 24; rep++)
	{
		dut_reset_regs();
		for (u32 t = 0; t < MDL_TILES; t++)
			tsm[t] = { true, true, 0xFFFFFF, 0, 0 };
		u32 cmd[9];
		gen_seg(cmd, false, X_NONE, true);
		seg_begin(cmd);
		put_cmd(cmd, 9);
		ring_go();
		nfail_mute = true;
		clocks(rep & 1 ? 300 + R.u32n(3000) : 2000 + R.u32n(30000));
		inv_chk = false;
		reg_wr(R_CTRL, 2 | 0x10);
		u32 st = wait_idle(10000000, false);
		inv_chk = true;
		stub_reset();
		nfail_mute = false;
		seg_on = false;
		if (st != 2 || reg_rd(R_RPTR) != 0 || reg_rd(R_WPTR) != 0 || reg_rd(R_IST) != 0 || reg_rd(R_PERF + 3) != 0 || reg_rd(R_PERF + 1) != 0)
			fail("SOFT_RESET in a segment : STATUS %08X RPTR %X WPTR %X IRQ_STATUS %X PERF 3 %u", st, reg_rd(R_RPTR), reg_rd(R_WPTR),
			     reg_rd(R_IST), reg_rd(R_PERF + 3));
		cmp_ts(tsm, "after SOFT_RESET");
		wp = 0;
		reg_wr(R_CTRL, 1 | 0x10);
		gen_seg(cmd, false, X_NONE, false);
		seg_begin(cmd);
		st = dut_cmd(cmd, 9);
		if (st & 4)
			fail("a segment after SOFT_RESET : error 0x%02X", st >> 8 & 0xFF);
		seg_end();
		if (cmd[7] >> 31)
			continue;//ZDEAD : the next command must be a copy
		cmp_ts(tsm, "a segment after SOFT_RESET");
	}
	//---- TMEM loads : PRELOAD (every type , counts , ranges partly or wholly outside RAM) , TLUT_LOAD (n 0 , the
	//& 0x3FF wrap , the 4096 entry TLUT) , EFB_RESET's TMEM clear : TMEM vs the model's , the TLUT , the invalidates
	{
		dut_reset_regs();
		mdl_cfg cfg;
		mdl_cfg_default(&cfg);
		mdl_init(MX, &cfg, GSIZE);
		static mdl_hooks hk = { hk_tile_begin, hk_isp_z, hk_pe_px, hk_tile_end, 0, hk_tc_drop };
		MX->hk = &hk;
		//guest ram : random lines here and there , the last 64 KB
		std::vector<u8> b(65536);
		for (u32 pa = 0; pa < GSIZE; pa += 65536)
			g_wr(pa, b.data(), 65536);//the model's ram is zeros
		for (u32 k = 0; k < 6; k++)
		{
			u32 pa = k == 5 ? GSIZE - 65536 : R.u32n(GSIZE / 65536) * 65536;
			for (u32 i = 0; i < 65536; i++)
				b[i] = (u8)R.next();
			memcpy(&MX->ram[pa], b.data(), 65536);
			g_wr(pa, b.data(), 65536);
		}
		u32 er[1] = { GV_CMD_HDR(GV_OP_EFB_RESET, 0, 0) };
		mdl_cmd(MX, er, 1);
		u32 st = dut_cmd(er, 1);
		cmp_tmem(MX->tmem, "EFB_RESET");
		u32 tm0 = reg_rd(R_PERF + 27), ntm = 0;
		for (u32 i = 0; i < 60 && nfail < 30 && !(st & 4); i++, ntm++)
		{
			u32 w[5], n;
			u32 pa = R.pct(10) ? GSIZE - 32 * R.u32n(64) : R.pct(5) ? GSIZE + 32 * R.u32n(64)
			                                                        : R.u32n(GSIZE / 32) * 32;
			if (R.pct(5))
				pa |= 0x08000000;//above MDL_PA_MASK
			if (R.pct(70))
			{
				u32 ty = R.u32n(4), cnt = R.pct(5) ? 0 : R.pct(10) ? R.u32n(4096)
				                                                   : 1 + R.u32n(64);
				w[0] = GV_CMD_HDR(GV_OP_PRELOAD, 0, 4);
				w[1] = 0x60u << 24 | (pa >> 5 & 0xFFFFFF);
				w[2] = 0x61u << 24 | R.u32n(0x8000) | (R.u32n(256) << 16);
				w[3] = 0x62u << 24 | R.u32n(0x8000);
				w[4] = 0x63u << 24 | ty << 15 | cnt | (R.u32n(2) << 17);
				n = 5;
			}
			else
			{
				u32 nl = R.pct(10) ? 0 : R.pct(10) ? 1000 + R.u32n(1047)
				                                   : 1 + R.u32n(32);
				w[0] = GV_CMD_HDR(GV_OP_TLUT_LOAD, 0, 2);
				w[1] = 0x64u << 24 | (pa >> 5 & 0xFFFFFF);
				w[2] = 0x65u << 24 | nl << 10 | R.u32n(1024);
				n = 3;
			}
			cmd_copy = false;
			mdl_cmd(MX, w, n);
			st = dut_cmd(w, n);
			if (st & 4)
				fail("TMEM load : error 0x%02X", st >> 8 & 0xFF);
			if (!inv_x.empty())
			{
				fail("TMEM load : %zu invalidates not seen", inv_x.size());
				inv_x.clear();
			}
			cmp_tmem(MX->tmem, w[0] >> 24 == GV_OP_PRELOAD ? "PRELOAD" : "TLUT_LOAD");
			if (w[0] >> 24 == GV_OP_TLUT_LOAD)
			{
				u32 v = w[2], nl = (v >> 10) & 0x7FF;
				if (nl)
				{
					nl = ((nl - 1) & 0x3FF) + 1;
					for (u32 e = nl * 16 > 4096 ? nl * 16 - 4096 : 0; e < nl * 16; e++)
					{
						u32 k = (((v & 0x3FF) << 4) + e) & 0xFFF;
						const u8* d = &MX->tmem[0x80000 + ((((v & 0x3FF) << 4) + e) & 0x3FFF) * 32];
						if (tl[k] != (u16)(d[0] << 8 | d[1]))
						{
							fail("TLUT entry %u : %04X , expected %04X", k, tl[k], d[0] << 8 | d[1]);
							break;
						}
					}
				}
			}
		}
		if (reg_rd(R_PERF + 27) - tm0 != ntm)
			fail("PERF 27 : %u TMEM loads , expected %u", reg_rd(R_PERF + 27) - tm0, ntm);
		mdl_term(MX);
	}
	//---- DBG : tile states written and read back
	{
		dut_reset_regs();
		for (u32 t = 0; t < MDL_TILES; t++)
			tsm[t] = { true, true, 0xFFFFFF, 0, 0 };
		for (u32 i = 0; i < 100; i++)
			rnd_ts(R.u32n(MDL_TILES));
		cmp_ts(tsm, "DBG tile states");
	}
	//---- the aperture : peek / poke vs ddr3 + the tile state , flushes , the bounds , AUTOINC
	{
		dut_reset_regs();
		for (u32 t = 0; t < MDL_TILES; t++)
			tsm[t] = { true, true, 0xFFFFFF, 0, 0 };
		for (u32 i = 0; i < 300 && nfail < 30; i++)
		{
			u32 x = R.u32n(R.pct(5) ? 1024 : 640), y = R.u32n(R.pct(5) ? 1024 : 528), z = R.u32n(2), t = (y >> 5) * 20 + (x >> 5);
			bool in = x < 640 && y < 528;
			if (in && R.pct(30))
				rnd_ts(t);
			u32 a = efb_a(in ? t : 0, z) + (y & 31) * 128 + (x & 31) * 4;
			if (in && R.pct(20))
				D->w32(a, rnd24());
			reg_wr(R_APA, x | y << 10 | z << 20);
			if (R.pct(50))
			{
				u32 d = reg_rd(R_APD), w = D->r32(a) & 0xFFFFFF;
				const mdl_tst& s = tsm[t];
				u32 xv = !in ? 0 : z         ? (s.zpend ? s.zval : w)
				                   : s.cpend ? (w & ~s.cmask) | (s.cval & s.cmask)
				                             : w;
				if (d != xv)
					fail("peek (%u , %u , %c) : %06X , expected %06X", x, y, z ? 'z' : 'c', d, xv);
			}
			else
			{
				u32 v = (u32)R.next();
				if (in)
				{
					//the tile flushed (as mdl_tile_flush) , then the word (bits 24-31 0)
					mdl_tst& s = tsm[t];
					for (u32 k = 0; k < 1024; k++)
					{
						u32 o = (k / 32) * 128 + (k % 32) * 4, c = D->r32(efb_a(t, false) + o), zz = D->r32(efb_a(t, true) + o);
						x_ddr[0][k] = s.cpend ? (c & ~s.cmask) | (s.cval & s.cmask) : c;
						x_ddr[1][k] = s.zpend ? s.zval : zz;
					}
					x_ddr[z][(y & 31) * 32 + (x & 31)] = v & 0xFFFFFF;
					s.cpend = s.zpend = false;
				}
				reg_wr(R_APD, v);
				reg_rd(R_STATUS);
				for (u32 k = 0; in && k < rows(t) * 32; k++)
					for (u32 p = 0; p < 2; p++)
					{
						u32 g = D->r32(efb_a(t, p) + (k / 32) * 128 + (k % 32) * 4);
						if (g != x_ddr[p][k])
						{
							fail("poke (%u , %u , %c) : tile %u word %u plane %u : %08X , expected %08X", x, y, z ? 'z' : 'c', t, k, p, g,
							     x_ddr[p][k]);
							k = 1024;
							break;
						}
					}
			}
		}
		cmp_ts(tsm, "after the aperture");
		//AUTOINC : x + 1 after each data access
		reg_wr(R_APA, 5 | 7 << 10 | 1u << 31);
		reg_rd(R_APD);
		reg_wr(R_APD, 0);
		if ((reg_rd(R_APA) & 0x3FF) != 7)
			fail("AUTOINC : x %u", reg_rd(R_APA) & 0x3FF);
	}
	//---- wr_idle : an aperture poke (a FLUSH and its word) between two commands , then at once a FENCE (its word only
	//after every earlier write was taken) , a COPY (after wr_idle) or a MARK (retired at wr_idle) ; PERF 0 (busy clocks : not while idle , every
	//EFB_RESET clock) , 26 (copies)
	{
		dut_reset_regs();
		u32 b0 = reg_rd(R_PERF + 0);
		clocks(500);
		reg_rd(R_STATUS);
		u32 b1 = reg_rd(R_PERF + 0);
		if (b1 != b0)
			fail("PERF 0 : %u busy clocks while idle", b1 - b0);
		u32 c0 = reg_rd(R_PERF + 26), ncp = 0;
		u64 k0 = T->clk;
		wr_slow = true;
		for (u32 i = 0; i < 24 && nfail < 30; i++)
		{
			u32 er[1] = { GV_CMD_HDR(GV_OP_EFB_RESET, 0, 0) };
			ring_put(er, 1);
			u32 kd = R.u32n(10);
			bool cpy = kd < 4;
			if (kd >= 8)
			{
				u32 mk[2] = { GV_CMD_HDR(GV_OP_MARK, 0, 1), i };
				ring_put(mk, 2);
			}
			else if (cpy)
			{
				u32 cp[15] = { GV_CMD_HDR(GV_OP_COPY, 0, 14), 0x49000000, 0x4A000000, 0x4B000000, 0x4D000000, 0x4E000000, 0x4F000000,
				               0x50000000, 0x51000000, 0x53000000, 0x54000000, 0x43000000, 0x41000000, 0x40000010, 0x52000800 };
				ring_put(cp, 15);
				cy_x.assign(cp + 1, cp + 15);
				cy_w.clear();
				cy_act.clear();
				cy_ram.clear();
				cy_tiles.clear();
				cy_st = 1;
				ncp++;
			}
			else
			{
				u32 f[2] = { GV_CMD_HDR(GV_OP_FENCE, 0, 1), 0x5000 + i };
				ring_put(f, 2);
			}
			inv_chk = false;
			ring_go();
			clocks(400);//EFB_RESET runs : the poke waits for its end
			reg_wr(R_APA, R.u32n(640) | R.u32n(528) << 10 | R.u32n(2) << 20);
			reg_wr(R_APD, (u32)R.next());
			u32 st = wait_idle();
			inv_chk = true;
			if (st & 4)
				fail("a poke between commands : error 0x%02X", st >> 8 & 0xFF);
			if (cpy && cy_st != 0)
				fail("a poke then a COPY : the copy didn't finish");
			if (kd >= 4 && kd < 8 && (reg_rd(R_FDONE) != 0x5000 + i || D->r32(FENCE_A) != 0x5000 + i))
				fail("a poke then a FENCE : FENCE_DONE %08X , word %08X , expected %08X", reg_rd(R_FDONE), D->r32(FENCE_A), 0x5000 + i);
		}
		wr_slow = false;
		u32 b2 = reg_rd(R_PERF + 0), c1 = reg_rd(R_PERF + 26);
		if (b2 - b1 < 24 * 65536 || b2 - b1 > T->clk - k0)
			fail("PERF 0 : %u busy clocks for 24 EFB_RESETs in %llu clocks", b2 - b1, (unsigned long long)(T->clk - k0));
		if (c1 - c0 != ncp)
			fail("PERF 26 : %u copies , expected %u", c1 - c0, ncp);
		cy_st = 0;
	}
	//---- DBG : the copy ring , the TLUT , other targets
	{
		dut_reset_regs();
		u32 b = R.u32n(256);
		std::vector<u32> v(64);
		reg_wr(R_DBA, b);
		for (u32 i = 0; i < 64; i++)
			reg_wr(R_DBD, v[i] = (u32)R.next());
		reg_wr(R_DBA, b);
		for (u32 i = 0; i < 64; i++)
		{
			u32 d = reg_rd(R_DBD);
			if (d != v[i] || cring[(b + i) & 511] != v[i])
			{
				fail("DBG ring word %u : %08X , expected %08X", b + i, d, v[i]);
				break;
			}
		}
		reg_wr(R_DBA, 1u << 28 | 4000);
		for (u32 i = 0; i < 200; i++)
			reg_wr(R_DBD, 0xAB00 + i);
		reg_rd(R_STATUS);
		for (u32 i = 0; i < 200; i++)
			if (tl[(4000 + i) & 4095] != 0xAB00 + i)
			{
				fail("DBG TLUT entry %u : %04X", (4000 + i) & 4095, tl[(4000 + i) & 4095]);
				break;
			}
		reg_wr(R_DBA, 1u << 28);
		if (reg_rd(R_DBD) != 0)
			fail("DBG TLUT read not 0");
		reg_wr(R_DBA, 5u << 28);
		if (reg_rd(R_DBD) != 0)
			fail("DBG target 5 read not 0");
		if (reg_rd(R_ID) != 0x4E475831 || reg_rd(0x01) != (STRIPS == 2 ? GV_VERSION_RECS : GV_VERSION_COMPACT))
			fail("ID / VERSION");
		reg_wr(R_PCTRL, 0x0BAD0000);
		if (reg_rd(R_PERF + 31) > 8)
			fail("PERF_CTRL didn't clear");
	}
	printf("cp_tb directed: %llu clocks : %u failures\n", (unsigned long long)T->clk, nfail - nf0);
	return nfail ? 1 : 0;
}

//============================================================ main
int main(int argc, char** argv)
{
	const char* gpath = 0;
	u32 nrand = 0, seed = 1;
	bool directed = false, big = false;
	tb_ddr3::cfg dc;
	dc.lat_min = 20;
	dc.lat_max = 80;
	dc.wait_pct = 10;
	for (int i = 1; i < argc; i++)
	{
		if (!strcmp(argv[i], "--gold") && i + 1 < argc)
			gpath = argv[++i];
		else if (!strcmp(argv[i], "--rand") && i + 1 < argc)
			nrand = (u32)strtoul(argv[++i], 0, 0);
		else if (!strcmp(argv[i], "--directed"))
			directed = true;
		else if (!strcmp(argv[i], "--big"))
			big = true;
		else if (!strcmp(argv[i], "--far"))
			farm = true;
		else if (!strcmp(argv[i], "--seed") && i + 1 < argc)
			seed = (u32)strtoul(argv[++i], 0, 0);
		else if (!strcmp(argv[i], "--stall") && i + 1 < argc)
			stall = (u32)strtoul(argv[++i], 0, 0);
		else if (!strcmp(argv[i], "--wait") && i + 1 < argc)
			dc.wait_pct = (u32)strtoul(argv[++i], 0, 0);
		else if (!strcmp(argv[i], "--bw") && i + 1 < argc)//(gaps between a burst's beats)
			dc.bw = atof(argv[++i]);
		else if (!strcmp(argv[i], "--lat") && i + 1 < argc)
		{
			if (sscanf(argv[++i], "%u:%u", &dc.lat_min, &dc.lat_max) != 2)
				return 2;
		}
		else if (!strcmp(argv[i], "--ring") && i + 1 < argc)
			RING_SZ = (u32)strtoul(argv[++i], 0, 0);
		else if (!strcmp(argv[i], "--long"))
			longd = true;
		else if (!strcmp(argv[i], "--fwd"))
			fwd = true;
		else if (!strcmp(argv[i], "-v"))
			verbose = true;
		else if (argv[i][0] == '+')
		{
			tb_argc = argc;
			tb_argv = argv;
		}
		else
		{
			printf("usage: cp_tb (--gold file | --rand n | --directed) [--seed s] [--stall p] [--lat lo:hi] [--wait p] [--bw beats] [--long] [--fwd] [--ring bytes]\n");
			return 2;
		}
	}
	dc.seed = seed;
	gold_su = suc_setup;
	tb_argc = argc;
	tb_argv = argv;
	sim_init(seed, dc);
	int rc = 0;
	if (gpath)
		rc = gold(gpath);
	else if (nrand)
		rc = rnd_segs(nrand, big);
	else if (directed)
		rc = directed_t();
	D->stats("cp_tb");
	if (STRIPS)
		printf("cp_tb: refs : %u to prims , %u to strips , %u to lists , %u triangles in these\n", n_rec_[0], n_rec_[1], n_rec_[2], n_rtri);
	if (n_tz)
		printf("cp_tb: %u refs w/o a coordinate got one for their state's texture requests\n", n_tz);
	if (D->errs)
		printf("cp_tb: %llu port errors : failures\n", (unsigned long long)D->errs);
	return rc || D->errs ? 1 : 0;
}
