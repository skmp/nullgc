//cp fifo consumer : the gx thread (or inline drain) , doorbell , park handshake , back pressure ,
//cp sr/pointers for the cpu , efb aperture sync
//threaded : the cpu waits for the consumer at every point it can observe it (pe/cp/pi reads , interrupt
//checks , vi fields , efb access) , the gx takes no emulated time . which commands raise or write ram is only
//known once they ran , so the waits stay (skipping one would need the cpu to parse the stream) ; they are
//made cheap instead : both sides spin a while (spin_us) before the condvars , wake ups only for a waiter . A32 : they
//only spin (NO_SLEEP)
//async (--fpga-irq async , a backend w/ fences) : none of these waits but room in the fifo , the efb and the config (park) .
//a draw done / token queues what the pe does behind a fence , the cpu does it once the fpga's interrupt said the fence
//has retired ; the wait is where the guest idles (gx_idle_wait)
#include "gx.h"
#include "gx_cp.h"
#include "gx_fifo.h"
#include "gx_act.h"
#include "gx_note.h"
#include "backend.h"
#include "xf/xk.h"
#include "gc/gc_config.h"
#include "gc/gc_context.h"
#include "gc/cp/cp.h"
#include "gc/pi/pi.h"
#include "gc/pe/pe.h"
#include "gc/pe/pe_gate.h"
#include "gc/mem/gpipe.h"
#include "gc/gekko/bits.h"
#include "gc/sched.h"
#include "gc/cpu_if.h"
#include "gc/host/fpga_irq.h"
#include "gc/host/time_rec.h"
#include "gc/host/audio_out.h"
#if NGC_AOT_RUN
#include "gc/aot/aot_run.h"
#endif
#include "platform/plat.h"
#include "platform/plat_pin.h"
#include "prof/prf.h"
#include "meas/gx_rec.h"
#include "meas/gx_count.h"

#define sh (gc_ctx()->gx)

//sh.status bits
#define GXS_BP 1//stopped at the breakpoint
#define GXS_OVF 2//dist > hiwm , sticky until CP_CLEAR
#define GXS_UNF 4//dist < lowm , sticky until CP_CLEAR
#define GXS_DRAW 8//a draw is half way (vertices missing)
#define GXS_STALL 16//a command (or vertex) is fetched up to wptr but not all there

//the fifo regs : 32 byte aligned , 29 bit (measured , wii) or 26 (pi.h) , dist is kept unmasked (it wraps w/ the u32) and read masked
#define FIFO_ADDR PI_FIFO_ADDR
//the consumer publishes rptr/dist at least every this many bytes
#define PUBLISH_BYTES 1024
//--gx-spin auto , us : a handoff (sync , doorbell) is a few hundred ns while the other side spins , a condvar
//round trip 10-100 us (two wake ups) , gl2gears syncs ~500 times a field . covers the gaps between the
//cpu's bursts and the gx's short drains , a core idles at most this long after its last work before it sleeps
#define SPIN_US 50
//A32 (the de10-nano : a core for each of the two threads) : neither side ever sleeps , so nothing looks for a sleeper or
//wakes one , a burst is seen as soon as wptr moves
#ifdef __arm__
#define NO_SLEEP 1
#else
#define NO_SLEEP 0
#endif

//sh.cpu_waiting
#define CPUW_ROOM 1//gx_fifo_reserve : wake at every publish
#define CPUW_IDLE 2//idle_wait : wake when the consumer is idle

gx_backend* gx_be;
bool gx_be_failed;

static plat_mutex* gx_mtx;
static plat_cond* gx_cv;//consumer waits : doorbell , unpark , stop
static plat_cond* cpu_cv;//cpu waits : room , idle , parked
static plat_thread* gx_thr;
static bool gx_inline;
static bool gx_running;
static u32 spin_us;//0 : no spin (one usable host cpu)

//consumer side , gx thread (or the cpu thread inline) , loaded from sh.xrd / sh.rptr at each drain
//the cp fetches 32 byte lines up to wptr (sh.rptr , dist - 32 each) and executes from its buffer (sh.xrd) : a command
//that isn't all there is fetched anyway , the cpu sees rptr == wptr (sr rd idle) w/ cmd idle clear
static u32 rd;//execute pointer
static u32 fp;//fetch pointer , rd rounded up to a line , up to wptr when stalled
static u32 pend;//bytes fetched , not yet taken off sh.dist
static u32 xmoved;//bytes executed since the last publish
static bool draw_flag;
//cpu thread : gx_poll saw the consumer idle w/ nothing it could run , only the cpu's own writes below change that
//(they clear it)
#define quiet (sh.quiet)
//inline : bytes sent since the last drain , run in batches of INL_BATCH : every place that sees the gx' state syncs
//first (gx_poll , gx_park) , as w/ the thread
#define INL_BATCH 2048
static u32 inl_sent;

static bool warn_ring, warn_ovf, warn_rptr;

//async : what the pe does once each fence has retired , in order . the gx thread puts them in , the cpu thread takes them
//out (the gx thread too when it's full , or the two could wait for each other) , under fq_mx ; w , r , first , .. are
//read w/o it , to see that there's nothing to do
#define FQ_N 64
//that many fences w/ an interrupt on their way : the next ones go w/o , a guest that sends hundreds of tokens a frame would
//only be interrupted . they (and tokens the guest gets no interrupt for) are looked for every FQ_LOOK cycles
#define FQ_IRQS 4
#define FQ_LOOK 16384
//an interrupt that never came
#define FQ_SAFE 486000//1 ms
//a fence was seen retired and its interrupt isn't there FPGA_IRQ_LOST_US after : they don't come , said once , FENCE_DONE is
//looked at every FQ_LOOK cycles from then on , till the end of the run
static_assert((u32)GXF_FINISH == PEG_FINISH && (u32)GXF_TOKEN == PEG_TOKEN && (u32)GXF_TOKEN_INT == PEG_TOKEN_INT, "pe_gate_put's");
struct fq_ent
{
	u32 v;
	u32 xfb;//pe_gate_seq then
	u16 tok;
	u8 act;
	bool irq;
};
static struct
{
	alignas(64) u32 w;//entries ever put in
	u32 r;//taken out
	u32 first;//the oldest one's fence
	u32 first_irq;
	u32 nirq;//w/ an interrupt , in it now
	u32 seen;//FENCE_DONE at the last look
	u32 acts;//what the pe did so far (not GXF_NONE)
	fq_ent e[FQ_N];
} fq;
static plat_mutex* fq_mx;
//the cpu thread's : the last look , fq.acts when the idle guest last looked again
static u64 fq_at;
static u32 fq_idle;
static u64 fq_miss;//when the cpu thread saw a fence whose interrupt is still to come , 0 : none
bool gx_irq_lost;
gx_fence_stat gx_fst;

//inline mode has no other thread on these (sh is the cpu thread's alone) : plain accesses , no barriers (a dmb each on
//armv7 , several a burst)
static INLINE u32 ld(u32* p)
{
	return gx_inline ? __atomic_load_n(p, __ATOMIC_RELAXED) : __atomic_load_n(p, __ATOMIC_ACQUIRE);
}
static INLINE u32 ld_sc(u32* p)
{
	return gx_inline ? __atomic_load_n(p, __ATOMIC_RELAXED) : __atomic_load_n(p, __ATOMIC_SEQ_CST);
}
static INLINE void st(u32* p, u32 v)
{
	if (gx_inline)
		__atomic_store_n(p, v, __ATOMIC_RELAXED);
	else
		__atomic_store_n(p, v, __ATOMIC_RELEASE);
}
static INLINE void st_sc(u32* p, u32 v)
{
	if (gx_inline)
		__atomic_store_n(p, v, __ATOMIC_RELAXED);
	else
		__atomic_store_n(p, v, __ATOMIC_SEQ_CST);
}
//the old value
static INLINE u32 add_sc(u32* p, u32 v)
{
	if (!gx_inline)
		return __atomic_fetch_add(p, v, __ATOMIC_SEQ_CST);
	u32 o = *p;
	*p = o + v;
	return o;
}

bool gx_is_inline()
{
	return gx_inline;
}

//(asked each time : the line is closed when the emulation thread can't have it , before the guest runs)
bool gx_async()
{
	return !gx_inline && gx_be->fence && fpga_irq_on(FPGA_IRQ_GX);
}

//(no barrier : asked at every interrupt check ; what goes on from there takes the lock , or saw the consumer idle first)
static INLINE bool fq_empty()
{
	return __atomic_load_n(&fq.w, __ATOMIC_RELAXED) == __atomic_load_n(&fq.r, __ATOMIC_RELAXED);
}

//locked : the entries whose fence d says has retired . true : one w/ an interrupt , not through at the look before
static bool fq_pop(u32 d)
{
	u32 o = fq.seen;
	bool irq = false;
	st(&fq.seen, d);
	while (fq.r != fq.w)
	{
		const fq_ent* e = &fq.e[fq.r % FQ_N];
		if ((s32)(d - e->v) < 0)
			break;
		//(no finish latency : pe.h)
		if (pe_gate_on && e->act != GXF_NONE)
			pe_gate_put(e->act, e->tok, e->xfb);
		else if (e->act == GXF_FINISH)
			pe_raise_finish();
		else if (e->act == GXF_TOKEN)
			pe_set_token(e->tok);
		else if (e->act == GXF_TOKEN_INT)
			pe_raise_token();
		if (e->act != GXF_NONE)
			st(&fq.acts, fq.acts + 1);
		st(&fq.nirq, fq.nirq - e->irq);
		irq |= e->irq && (s32)(e->v - o) > 0;
		if (fq.r + 1 != fq.w)
		{
			const fq_ent* n = &fq.e[(fq.r + 1) % FQ_N];
			st(&fq.first, n->v);
			st(&fq.first_irq, n->irq);
		}
		st(&fq.r, fq.r + 1);
	}
	return irq;
}

//gx thread , or the cpu's w/ the gx idle
static void fq_push(u32 act, u32 tok, u32 v, bool irq)
{
	//full : the oldest one's wait , and its action , here
	while (ld(&fq.w) - ld(&fq.r) >= FQ_N)
	{
		gx_be->fence_wait(ld(&fq.first));
		plat_mutex_lock(fq_mx);
		fq_pop(gx_be->fence_done());
		plat_mutex_unlock(fq_mx);
	}
	plat_mutex_lock(fq_mx);
	fq.e[fq.w % FQ_N] = { v, pe_gate_seq(), (u16)tok, (u8)act, irq };
	if (fq.r == fq.w)
	{
		st(&fq.first, v);
		st(&fq.first_irq, irq);
	}
	st(&fq.nirq, fq.nirq + irq);
	st(&fq.w, fq.w + 1);
#if NGC_AOT_RUN
	an_busy();
#endif
	plat_mutex_unlock(fq_mx);
	gx_fst.n++;
	gx_fst.nirq += irq;
}

bool gx_fence(u32 act, u32 tok)
{
	if (!gx_async())
		return false;
	//the fence may retire (its interrupt come) before it's in the queue : FENCE_DONE is read or fq.seen has it then
	bool irq = act != GXF_TOKEN && ld(&fq.nirq) < FQ_IRQS;
	u32 v = gx_be->fence(irq);
	fq_push(act, tok, v, irq);
	return true;
}

//an interrupt will tell of the oldest one
static INLINE bool fq_irq_first()
{
	return ld(&fq.first_irq) && !gx_irq_lost;
}

//cpu thread : what has retired goes to the pe . cheap w/ nothing in the queue or nothing new , never waits for the gx thread
//or the fpga . the order (fpga_irq.h) : the flag down , FENCE_DONE read , then act
static void fq_take(bool look)
{
	if (fq_miss)
	{
		//the clock , then the flag : it may come while the thread is scheduled out between the two
		u64 t = plat_time_us() - fq_miss;
		if (fpga_irq_pending(FPGA_IRQ_GX))
			fq_miss = 0;
		else if (t > FPGA_IRQ_LOST_US)
		{
			fq_miss = 0;
			gx_irq_lost = true;
			printf("gx: a fence has retired and its interrupt didn't come : polled from here on (slower)\n");
		}
	}
	if (fq_empty())
		return;
	if (!look && !fpga_irq_pending(FPGA_IRQ_GX) && (s32)(ld(&fq.seen) - ld(&fq.first)) < 0 && sched_now() - fq_at < (fq_irq_first() ? FQ_SAFE : FQ_LOOK))
		return;
	fq_at = sched_now();
	bool irq = fpga_irq_take(FPGA_IRQ_GX);
	plat_mutex_lock(fq_mx);
	u32 d = gx_be->fence_done(), o = fq.seen, r = fq.r;
	//(the gx thread may have looked later)
	if ((s32)(d - o) < 0)
		d = o;
	bool ret = fq_pop(d);
	bool none = irq && d == o && r == fq.r;
	plat_mutex_unlock(fq_mx);
	//it retired after the flag was taken (else the last look had seen it) : its interrupt is still to come
	if (irq)
		fq_miss = 0;
	if (ret && !irq && !gx_irq_lost && !fq_miss)
		fq_miss = plat_time_us();
	//an interrupt for nothing : an error's ? something still to come : a core that hangs says nothing , and the guest may
	//wait in a loop of its own that never gets to gx_idle_wait
	if (none || !fq_empty())
		gx_be->fence_watch();
}

//everything queued (the gx side idle)
static void fq_flush()
{
	while (!fq_empty())
	{
		gx_be->fence_wait(ld(&fq.first));
		fq_take(true);
	}
}

//pi cp line , breakpoint / watermarks & their cr enables , re checked like the pe one
static void cp_irq_update()
{
	u32 s = ld(&sh.status);
	for (;;)
	{
		u32 cr = sh.cr;
		bool on = ((s & GXS_BP) && (cr & CP_CR_BP_INT)) || ((s & GXS_OVF) && (cr & CP_CR_OVF_INT)) || ((s & GXS_UNF) && (cr & CP_CR_UNF_INT));
		pi_irq_set(PI_INT_CP, on);
		u32 n = ld(&sh.status);
		if (n == s)
			break;
		s = n;
	}
}

static void status_set(u32 bits, bool on)
{
	if (on)
		__atomic_fetch_or(&sh.status, bits, __ATOMIC_ACQ_REL);
	else
		__atomic_fetch_and(&sh.status, ~bits, __ATOMIC_ACQ_REL);
}

static INLINE u32 dist_rd()
{
	return ld(&sh.dist) & FIFO_ADDR;
}

static INLINE bool in_ring(u32 a)
{
	return a >= sh.base && a < sh.base + sh.size;
}

//watermarks (measured , wii) : ovf while dist > hi , unf while dist < lo (unsigned , strict) , sticky : set here ,
//cleared only by CP_CLEAR (set again at once if it still holds) , both sides call it when dist moves . ovf : false
//when dist only went down w/o a wrap (the consumer's fetches) , a dist that high was checked when it went up , and
//the threaded consumer's way down depends on the host's timing
static void wm_update(u32 d, bool ovf = true)
{
	u32 b = 0;
	if (ovf && d > sh.hiwm)
		b |= GXS_OVF;
	if (d < sh.lowm)
		b |= GXS_UNF;
	if (b & ~ld(&sh.status))
	{
		status_set(b, true);
		cp_irq_update();
	}
}

//the consumer could make progress now : the cp reads while rptr != wptr , dist plays no part (measured)
//a stalled command waits for wptr to move past what was fetched
static bool can_run()
{
	if (!(sh.cr & CP_CR_RD_EN) || !sh.size)
		return false;
	u32 s = ld(&sh.status);
	if (s & GXS_BP)
		return false;
	//pointers outside the ring : gx_drain won't read (warns)
	u32 x = ld(&sh.xrd), w = ld_sc(&sh.wptr);
	if (!in_ring(x) || !in_ring(w) || x == w)
		return false;
	return !(s & GXS_STALL) || ld(&sh.rptr) != w;
}

//the consumer has work or is in a drain
static bool gx_active()
{
	return ld_sc(&sh.busy) || (!ld(&sh.park) && can_run());
}

static void wake_cpu()
{
	plat_mutex_lock(gx_mtx);
	plat_cond_broadcast(cpu_cv);
	plat_mutex_unlock(gx_mtx);
}

//fetched bytes off dist , rptr / xrd out
static void publish()
{
	if (!pend && !xmoved)
		return;
	//dist first : w/ the pointers at wptr (can_run) the cpu doesn't wait at the hi watermark , a dist from before the fetch
	//would go over it then
	const u32 d0 = pend ? add_sc(&sh.dist, 0 - pend) : 0;
	st(&sh.xrd, rd);
	xmoved = 0;
	if (pend)
	{
		st(&sh.rptr, fp);
		bool wrap = (d0 & FIFO_ADDR) < pend;
		u32 d = d0 - pend;
		pend = 0;
		wm_update(d & FIFO_ADDR, wrap);
	}
	//idle waits are woken by the consumer loop , once
	if (!NO_SLEEP && !gx_inline && ld_sc(&sh.cpu_waiting) == CPUW_ROOM)
		wake_cpu();
}

//forward distance from a to b in the ring (both in it)
static INLINE u32 ring_dist(u32 a, u32 b)
{
	return b >= a ? b - a : b + sh.size - a;
}

//the fetch pointer to t (ahead of it in the ring) , the bytes on the way off dist at the next publish
static void fetch_to(u32 t)
{
	pend += ring_dist(fp, t);
	fp = t;
}

static void bp_hit()
{
	status_set(GXS_BP, true);
	cp_irq_update();
}

//forward distance from the execute pointer to a in the ring , ~0 if a is outside
static u32 ring_to(u32 a)
{
	if (!in_ring(a))
		return ~0u;
	return ring_dist(rd, a);
}

//bytes at [rd+off , rd+off+n) , in place or through the bounce buffer
static u8 bounce[GX_BOUNCE + 16];//(xf_piece_raw reads a bit past it)
bool gx_src_get(gx_src* s, u32 off, u32 n, gx_stream* out)
{
	if (off + n > s->avail)
		return false;
	u32 a = s->pos + off;
	if (a >= s->top)
		a -= s->top - s->base;
	if (a + n <= s->top)
	{
		out->init_ram(a, n);
		return true;
	}
	//across the ring end : [a , top) then [base , ..) , laid out like ram
	u32 n0 = s->top - a;
	u32 n1 = n - n0;
	verify(n <= GX_BOUNCE);
#if HOST_BIG_ENDIAN
	memcpy(bounce, gptr(a, n0), n0);
	memcpy(bounce + n0, gptr(s->base, n1), n1);
#else
	memcpy(bounce + n - n0, gptr(a, n0), n0);
	memcpy(bounce, gptr(s->base, n1), n1);
#endif
	out->init_host(bounce, n);
	return true;
}

u32 gx_src_contig(gx_src* s, u32 off)
{
	u32 a = s->pos + off;
	if (a >= s->top)
		a -= s->top - s->base;
	u32 c = s->top - a;
	u32 left = s->avail - off;
	return c < left ? c : left;
}

//runs commands until there's nothing it can do , park/stop , or the breakpoint
//same code threaded and inline , true if anything ran
static bool gx_drain_run()
{
	if (!sh.size || !(sh.cr & CP_CR_RD_EN))
		return false;
	rd = ld(&sh.xrd);
	fp = ld(&sh.rptr);
	if (!in_ring(rd) || !in_ring(fp))
	{
		if (!warn_rptr)
			printf("gx: cp read pointer 0x%08X outside the fifo [0x%08X , 0x%08X) , not reading\n", fp, sh.base, sh.base + sh.size);
		warn_rptr = true;
		return false;
	}
	bool any = false;
	//the status bits read here are this side's own while it runs (the cpu clears them w/ the consumer parked) . the
	//config is constant too , so per command only park / stop , wptr and a waiting cpu are looked at , w/ plain loads :
	//each is acted on a bit later at worst , what follows them is ordered by the lock (park , stop , the wake up) or the
	//fence below (wptr : the bytes before it)
	u32 s0 = ld(&sh.status);
	bool stall = (s0 & GXS_STALL) != 0;
	if (s0 & GXS_BP)
		return false;
	const u32 base = sh.base, size = sh.size, top = base + size;
	const u32 bp = (sh.cr & CP_CR_BP_EN) ? sh.bp : ~0u;
	u32 w = ld_sc(&sh.wptr);
	gx_src src;
	src.base = base;
	src.top = top;
	src.dl = false;
	src.nt = gx_note_any();
	src.lap = gx_nt.rlap;
	GXR(gxr_ring(base, size, rd));
	for (;;)
	{
		if (__atomic_load_n(&sh.park, __ATOMIC_RELAXED) || __atomic_load_n(&sh.stop, __ATOMIC_RELAXED))
			break;
		//up to the write pointer , w/ nothing new a stalled command stays stalled
		u32 w1 = __atomic_load_n(&sh.wptr, __ATOMIC_RELAXED);
		if (w1 != w)
		{
			w = ld(&sh.wptr);
			src.nt = gx_note_any();
		}
		u32 avail = ring_to(w);
		if (avail == ~0u || !avail || (stall && fp == w))
		{
			if (!avail)
				GXR(gxr_idle());
			break;
		}

		src.pos = rd;
		src.avail = avail;
		src.lim = avail;
		u32 tobp = ~0u;
		if (bp != ~0u)
		{
			tobp = ring_to(bp);
			if (tobp == 0)
			{
				publish();
				bp_hit();
				break;
			}
			if (tobp < src.lim)
				src.lim = tobp;
		}

		GXR(gxr_pre(rd, draw_flag));
		u32 n = gx_cp_exec(&src);
		bool dp = gx_cp_draw_pending();
		GXR(gxr_exec(n, w, dp));
		if (dp != draw_flag)
		{
			draw_flag = dp;
			status_set(GXS_DRAW, dp);
		}
		if (!n)
		{
			//out of bytes mid command : fetched up to wptr , sleep until it moves
			fetch_to(w);
			//out before the stall is : w/ xrd new and rptr still a lap old the cpu fills the ring up to that rptr , it would
			//look like a consumer that waits for more there and unread commands would be written over
			publish();
			if (!stall)
				status_set(GXS_STALL, true);
			stall = true;
			break;
		}
		any = true;
		if (stall)
			status_set(GXS_STALL, false);
		stall = false;
		u32 a = ring_dist(rd, fp);
		rd += n;
		if (rd >= top)
		{
			rd -= size;
			gx_note_lap();
			src.lap = gx_nt.rlap;
		}
		xmoved += n;
#if NGC_GX_REC
		if (__builtin_expect(gxr_xfb, 0) && !dp)
			gxr_frame(rd, base, size);
#endif
		//the line w/ the last byte executed is fetched
		if (n > a)
		{
			u32 l = (rd + 31) & ~31u;
			fetch_to(l >= top ? base : l);
		}
		//a command that started before the breakpoint and ran over it
		if (tobp != ~0u && n >= tobp)
		{
			publish();
			bp_hit();
			break;
		}
		if (xmoved >= PUBLISH_BYTES || (!gx_inline && __atomic_load_n(&sh.cpu_waiting, __ATOMIC_RELAXED) == CPUW_ROOM))
			publish();
	}
	publish();
	return any;
}

//inline the raises are deferred like the gx thread's : the cpu sees them at the next interrupt check
//(sync'd there , ext_irq_pending) in both modes , not right after the burst
static bool gx_drain()
{
	if (!gx_inline)
		return gx_drain_run();
	inl_sent = 0;
	bool o = pi_irq_defer(true);
	bool any = gx_drain_run();
	pi_irq_defer(o);
	return any;
}

//threaded handoffs spin (pause/yield) up to spin_us before the condvar , every 256 turns the clock is read
//and the core offered to another thread (the other side , if it shares this core w/ the spinner)
#define SPIN_WHILE(cond) \
	do \
	{ \
		if (!spin_us || !(cond)) \
			break; \
		u64 t0_ = plat_time_us(); \
		for (u32 i_ = 1; (cond); i_++) \
		{ \
			plat_cpu_relax(); \
			if (!(i_ & 255)) \
			{ \
				if (plat_time_us() - t0_ >= spin_us) \
					break; \
				plat_thread_yield(); \
			} \
		} \
	} while (0)

//the vertex kernels are made while a thread waits (xk.h) : there is one to make , looked at every XW_LOOK turns (some 10 us on the a9) ;
//the maker stops as soon as still() is false , and after XW_STOPS looks at it (about 100 us) : the loop's other jobs
#define XW_LOOK 256
#define XW_STOPS 128
template<typename C>
struct xw_wait
{
	const C* still;
	u32 n;
	static bool on(void* p)
	{
		xw_wait* const w = (xw_wait*)p;
		return --w->n && (*w->still)();
	}
};
//false : nothing was made . (one cpu : who is waited for needs it , a field's share has to do)
template<typename C>
static INLINE bool wait_make(const C& still)
{
	if (!xk_work() || !spin_us)
		return false;
	xw_wait<C> w = { &still, XW_STOPS };
	return xk_idle(xw_wait<C>::on, &w);
}

//NO_SLEEP : until cond is false , the core offered now and then (every time w/ one cpu : spin_us 0) ; then : done there
template<typename C, typename T>
static INLINE void wait_while(const C& cond, const T& then)
{
	for (u32 i = 1; cond(); i++)
	{
		plat_cpu_relax();
		while (!(i & (XW_LOOK - 1)) && wait_make(cond) && cond())
		{
			plat_thread_yield();
			then();
		}
		if (!spin_us || !(i & 4095))
		{
			plat_thread_yield();
			then();
		}
	}
}
#define WAIT_WHILE(cond, then) wait_while([&] { return (cond); }, [&] { then; })

//the cpu thread , w/ the lock : till cpu_cv , w/ --audio-stretch for 5 ms , the sound goes on . the caller looks again
#define CPU_SLEEP() \
	do \
	{ \
		if (audio_pump_at == ~0ull) \
			plat_cond_wait(cpu_cv, gx_mtx); \
		else if (!plat_cond_wait_ms(cpu_cv, gx_mtx, 5)) \
			audio_wait(); \
	} while (0)

//gx thread
static u32 gx_thread(void* param)
{
	plat_thread_pin(PIN_GX);
	pi_irq_thread_async();
	plat_mutex_lock(gx_mtx);
	for (;;)
	{
		st_sc(&sh.busy, 0);
		gx_act_set(&gx_act.idle, 1);
		if (!NO_SLEEP && ld(&sh.cpu_waiting))
			plat_cond_broadcast(cpu_cv);
		//nothing to do : spins unlocked (the cpu can sync/park) w/o announcing sleep , so the producer
		//doesn't ring , until dist moves or an unpark (atomics only , the config is read under the lock) .
		//both are read before can_run looks : a burst or a park/unpark in between ends the spin at once
		u32 d = ld_sc(&sh.wptr);
		u32 k = ld_sc(&sh.kick);
		if (NO_SLEEP)
		{
			if (!ld(&sh.stop) && (ld(&sh.park) || !can_run()))
			{
				plat_mutex_unlock(gx_mtx);
				WAIT_WHILE(ld(&sh.wptr) == d && ld(&sh.kick) == k && !ld(&sh.park) && !ld(&sh.stop), );
				plat_mutex_lock(gx_mtx);
				if (!ld(&sh.stop))
					continue;
			}
		}
		else if (spin_us && !ld(&sh.stop) && (ld(&sh.park) || !can_run()))
		{
			plat_mutex_unlock(gx_mtx);
			SPIN_WHILE(ld(&sh.wptr) == d && ld(&sh.kick) == k && !ld(&sh.park) && !ld(&sh.stop));
			plat_mutex_lock(gx_mtx);
		}
		//doorbell : sleeping is announced before the last look at wptr , the producer looks at
		//sleeping after moving wptr (both seq_cst) , so one of them sees the other
		while (!NO_SLEEP)
		{
			if (ld(&sh.stop))
				break;
			if (!ld(&sh.park) && can_run())
				break;
			st_sc(&sh.sleeping, 1);
			if (!ld(&sh.park) && can_run())
			{
				st(&sh.sleeping, 0);
				break;
			}
			plat_cond_wait(gx_cv, gx_mtx);
			st(&sh.sleeping, 0);
		}
		if (ld(&sh.stop))
			break;
		st_sc(&sh.busy, 1);
		gx_act_set(&gx_act.idle, 0);
		plat_mutex_unlock(gx_mtx);
		gx_drain();
		plat_mutex_lock(gx_mtx);
	}
	st_sc(&sh.busy, 0);
	plat_cond_broadcast(cpu_cv);
	plat_mutex_unlock(gx_mtx);
	return 0;
}

void gx_start()
{
	quiet = false;
	gx_act_start();
	if (gx_running || gx_inline)
		return;
	st(&sh.stop, 0);
	spin_us = gc_cfg.gx_spin >= 0 ? (u32)gc_cfg.gx_spin : (plat_cpu_count() > 1 ? SPIN_US : 0);
	gx_thr = plat_thread_create(gx_thread, 0);
	if (!gx_thr)
	{
		printf("gx: no consumer thread , running inline\n");
		gx_inline = true;
		return;
	}
	gx_running = true;
}

void gx_stop()
{
	gp_settle();
	quiet = false;
	gx_act_stop();
	if (!gx_running)
		return;
	plat_mutex_lock(gx_mtx);
	st(&sh.stop, 1);
	plat_cond_signal(gx_cv);
	plat_mutex_unlock(gx_mtx);
	plat_thread_join(gx_thr);
	gx_thr = 0;
	gx_running = false;
#if NGC_AOT_RUN
	an_busy();
#endif
	st(&sh.stop, 0);
}

//cpu side

//room for a burst : it must not reach where the consumer executes (a burst that brings wptr onto rptr makes the
//whole ring look empty to the hw cp , measured) . outside the ring : nothing to protect
static bool ring_room()
{
	u32 w = ld_sc(&sh.wptr), x = ld_sc(&sh.xrd);
	if (!in_ring(w) || !in_ring(x))
		return true;
	return ring_dist(x, w) + GP_BURST < sh.size;
}

//the hw has no back pressure (a full ring is overwritten , measured) , but its gp drains while the cpu works : the
//wait here stands for that time , only while the consumer can make progress
void gx_fifo_reserve()
{
	if (!(sh.cr & CP_CR_LINK) || !sh.size)
		return;
	for (;;)
	{
		if (ring_room())
			return;
		//nothing will free room : the hw would overwrite unread commands too
		if (!(sh.cr & CP_CR_RD_EN) || (ld(&sh.status) & GXS_BP) || sh.size < RING_MIN_BLOCK || !can_run() || (!gx_inline && !gx_running))
			break;
		if (gx_inline)
		{
			if (!gx_drain())
				break;
			continue;
		}
		if (NO_SLEEP)
		{
			//(cpu_waiting : it publishes after every command)
			st_sc(&sh.cpu_waiting, CPUW_ROOM);
			gx_act_set(&gx_act.cpu, ACTC_ROOM);
			WAIT_WHILE(!ring_room() && can_run(), audio_wait());
			gx_act_set(&gx_act.cpu, 0);
			st(&sh.cpu_waiting, 0);
			continue;
		}
		gx_act_set(&gx_act.cpu, ACTC_ROOM);
		SPIN_WHILE(!ring_room() && can_run());
		plat_mutex_lock(gx_mtx);
		st_sc(&sh.cpu_waiting, CPUW_ROOM);
		if (!ring_room() && can_run())
			CPU_SLEEP();
		st(&sh.cpu_waiting, 0);
		gx_act_set(&gx_act.cpu, 0);
		plat_mutex_unlock(gx_mtx);
	}
	//(it may have got there between the two looks)
	if (ring_room())
		return;
	if (!warn_ovf)
		printf("gx: cp fifo overflow , the gather pipe overwrites unread commands (dist 0x%X , size 0x%X)\n", dist_rd(), sh.size);
	warn_ovf = true;
}

static void idle_wait();

//relaxed : a producer at the hi watermark goes on once there are HI_ROOM bytes below it (or half of it) , not when the
//consumer has caught up : it has work left , the two run side by side
#define HI_ROOM 2048
static void hi_wait()
{
	u32 room = sh.hiwm / 2 < HI_ROOM ? sh.hiwm / 2 : HI_ROOM, lim = sh.hiwm - room;
#define HI_OVER() (dist_rd() + GP_BURST > lim && gx_active())
	if (NO_SLEEP)
	{
		gx_act_set(&gx_act.cpu, ACTC_ROOM);
		WAIT_WHILE(HI_OVER(), audio_wait());
		gx_act_set(&gx_act.cpu, 0);
		return;
	}
	gx_act_set(&gx_act.cpu, ACTC_ROOM);
	SPIN_WHILE(HI_OVER());
	gx_act_set(&gx_act.cpu, 0);
	if (HI_OVER())
	{
		idle_wait();
		plat_mutex_unlock(gx_mtx);
	}
#undef HI_OVER
}

//after wptr moved : a sleeping consumer is woken
static void ring_bell()
{
	if (NO_SLEEP || !ld_sc(&sh.sleeping))
		return;
	plat_mutex_lock(gx_mtx);
	plat_cond_signal(gx_cv);
	plat_mutex_unlock(gx_mtx);
}

void gx_fifo_written()
{
	quiet = false;
	if (!(sh.cr & CP_CR_LINK))
		return;
	if (!sh.size)
	{
		if (!warn_ring)
			printf("gx: linked burst w/o a usable cp fifo (base 0x%08X end 0x%08X)\n", sh.base, sh.end);
		warn_ring = true;
		return;
	}
	//threaded : a burst that would go over hi waits for the consumer first , so ovf sees what inline mode sees (dist
	//after the drain at the last burst + 32) , not how far behind the gx thread is
	if ((gx_inline || gx_running) && ((ld(&sh.dist) + GP_BURST) & FIFO_ADDR) > sh.hiwm && can_run())
	{
		if (gx_inline)
			gx_drain();
		else if (gc_cfg.gx_relaxed)
			hi_wait();
		else
		{
			idle_wait();
			plat_mutex_unlock(gx_mtx);
		}
	}
	//only the burst at end wraps (end inclusive) , dist + 32 whatever it was (FIFO_ADDR wide , wraps , measured)
	u32 w = sh.wptr;
	if (w == sh.end)
		gx_nt.lap += 1u << NT_LAP;
	w = w == sh.end ? sh.base : (w + GP_BURST) & FIFO_ADDR;
	//dist first : the consumer takes off what it fetches as soon as wptr moved , dist would go below 0 for a moment (a wrap :
	//it looks like an overflow)
	u32 d = add_sc(&sh.dist, GP_BURST) + GP_BURST;
	st_sc(&sh.wptr, w);
	wm_update(d & FIFO_ADDR);
	if (gx_inline)
	{
		inl_sent += GP_BURST;
		if (inl_sent >= INL_BATCH)
			gx_drain();
		return;
	}
	ring_bell();
}

//relaxed , threaded . the producer side is the cpu thread's alone (wptr , the config , the arming) , the consumer only
//makes room : xrd moves away from wptr , dist goes down . so what holds here holds until the n bursts are in , they need
//no other look . xrd is read w/ acquire : the bytes before it are free to be written over
u32 gx_fifo_credit(u32 max)
{
	if (!gx_running || !gc_cfg.gx_relaxed)
		return 0;
	if (!(sh.cr & CP_CR_LINK))
		return max;
	if (!sh.size)
		return 0;
	u32 w = __atomic_load_n(&sh.wptr, __ATOMIC_RELAXED), x = ld(&sh.xrd), d = dist_rd();
	if (!in_ring(w) || !in_ring(x) || w > sh.end || d > sh.hiwm)
		return 0;
	//the burst at end wraps , ring_room and the hi watermark's wait hold for each of the n (gx_fifo_written)
	u32 n = max, e = (sh.end - w) / GP_BURST, r = (sh.size - 1 - ring_dist(x, w)) / GP_BURST, h = (sh.hiwm - d) / GP_BURST;
	if (e < n)
		n = e;
	if (r < n)
		n = r;
	if (h < n)
		n = h;
	return n;
}

//n bursts at once (gp_publish ; the jit's s_gpb does the same) , all of them within gx_fifo_credit's n . dist first : the
//consumer takes off what it fetches as soon as wptr moved , it would go below 0 for a moment (and look like an overflow)
//no lost wake up : as for one burst , wptr moves (seq_cst) before the look at sleeping , the consumer says it sleeps before
//its last look at wptr
void gx_fifo_written_n(u32 n)
{
	quiet = false;
	if (!(sh.cr & CP_CR_LINK))
		return;
	u32 d = add_sc(&sh.dist, n * GP_BURST) + n * GP_BURST;
	st_sc(&sh.wptr, __atomic_load_n(&sh.wptr, __ATOMIC_RELAXED) + n * GP_BURST);
	wm_update(d & FIFO_ADDR);
	ring_bell();
}

//rd idle : rptr == wptr (not dist == 0 , measured , dist is a plain register) ; cmd idle : not inside a command (a draw
//waiting for vertices , a command fetched but not all there) , read enabled or not
//async : nor while the consumer is at it or a fence is on its way (nothing waited for either , as the reads do else)
u16 gx_cp_sr()
{
	//(before the status : the consumer's last changes are there when it's idle)
	bool on = gx_async() && (gx_active() || !fq_empty());
	u32 s = ld(&sh.status);
	u16 sr = 0;
	if (s & GXS_OVF)
		sr |= CP_SR_OVF;
	if (s & GXS_UNF)
		sr |= CP_SR_UNF;
	if (s & GXS_BP)
		sr |= CP_SR_BP;
	if (ld(&sh.rptr) == ld(&sh.wptr))
		sr |= CP_SR_RD_IDLE;
	if (!on && !(s & (GXS_DRAW | GXS_STALL)))
		sr |= CP_SR_CMD_IDLE;
	return sr;
}

u32 gx_cp_rptr()
{
	return ld(&sh.rptr);
}
u32 gx_cp_wptr()
{
	return ld(&sh.wptr);
}
u32 gx_cp_dist()
{
	return dist_rd();
}

//threaded : waits until the consumer did all it can , the state the cpu then sees is the one inline mode
//has after its drain at every burst . spins unlocked first (the consumer takes the lock to go idle) ,
//returns w/ the lock held
static void idle_wait_run()
{
	while (NO_SLEEP)
	{
		WAIT_WHILE(gx_active(), audio_wait());
		plat_mutex_lock(gx_mtx);
		if (!gx_active())
			return;
		plat_mutex_unlock(gx_mtx);
	}
	SPIN_WHILE(gx_active());
	plat_mutex_lock(gx_mtx);
	while (gx_active())
	{
		st_sc(&sh.cpu_waiting, CPUW_IDLE);
		CPU_SLEEP();
	}
	st(&sh.cpu_waiting, 0);
}
static void idle_wait()
{
	gx_act_set(&gx_act.cpu, ACTC_SYNC);
	idle_wait_run();
	gx_act_set(&gx_act.cpu, 0);
}

//the lock is held from park to unpark , the consumer sleeps in between
//it runs what it can first (the change applies after everything already sent , as inline)
void gx_park()
{
	gp_settle();
	quiet = false;
	if (!gx_running)
	{
		if (gx_inline)
			gx_drain();
		return;
	}
	idle_wait();
	st(&sh.park, 1);
}

void gx_unpark()
{
	quiet = false;
	gx_note_pos();
	if (!gx_running)
	{
		if (gx_inline)
			gx_drain();
		return;
	}
	st(&sh.park, 0);
	//a consumer spinning since before the park didn't see it , nor the signal
	__atomic_add_fetch(&sh.kick, 1, __ATOMIC_SEQ_CST);
	plat_cond_signal(gx_cv);
	plat_mutex_unlock(gx_mtx);
}

void gx_cfg_changed(u32 ptr)
{
	quiet = false;
	cp_state* c = &gc_ctx()->cp;
	u32 bp_old = sh.bp;
	sh.base = c->fifo[CP_F_BASE] & FIFO_ADDR;
	sh.end = c->fifo[CP_F_END] & FIFO_ADDR;
	sh.size = 0;
	if (sh.end >= sh.base && sh.end + 32 <= RAM_SIZE)
		sh.size = sh.end + 32 - sh.base;
	sh.hiwm = c->fifo[CP_F_HIWM] & FIFO_ADDR;
	sh.lowm = c->fifo[CP_F_LOWM] & FIFO_ADDR;
	sh.bp = c->fifo[CP_F_BP] & FIFO_ADDR;
	sh.cr = c->cr;
	//pointer writes don't touch dist (measured) . a new rptr drops a command fetched but not all there
	if (ptr == CP_F_WPTR)
		st_sc(&sh.wptr, c->fifo[CP_F_WPTR] & FIFO_ADDR);
	else if (ptr == CP_F_RPTR)
	{
		u32 r = c->fifo[CP_F_RPTR] & FIFO_ADDR;
		st(&sh.rptr, r);
		st(&sh.xrd, r);
		status_set(GXS_STALL, false);
	}
	else if (ptr == CP_F_DIST)
		st(&sh.dist, c->fifo[CP_F_DIST] & FIFO_ADDR);
	warn_rptr = false;
	gx_note_reset();
	if (!(sh.cr & CP_CR_BP_EN) || sh.bp != bp_old)
		status_set(GXS_BP, false);
	wm_update(dist_rd());
	cp_irq_update();
}

void gx_cp_clear(u16 bits)
{
	quiet = false;
	u32 b = 0;
	if (bits & CP_SR_OVF)
		b |= GXS_OVF;
	if (bits & CP_SR_UNF)
		b |= GXS_UNF;
	if (b)
	{
		status_set(b, false);
		//a condition that still holds sets its bit again at once (measured)
		wm_update(dist_rd());
		cp_irq_update();
	}
}

//fast path : nothing to run (checked first) and not in a drain (checked after : a drain that
//was on when the first test passed is still marked busy , or done w/ all its effects)
//the draw dones done by then go to the pe (its finish latency starts here)
void gx_poll(bool look)
{
	gp_settle();
	if (gx_async())
	{
		fq_take(look);
		//(an fps target's queue)
		pe_sync();
		return;
	}
	if (!quiet)
	{
		if (gx_inline)
			gx_drain();
		else if (gx_running && (can_run() || ld_sc(&sh.busy)))
		{
			idle_wait();
			plat_mutex_unlock(gx_mtx);
		}
		quiet = gx_running || gx_inline;
	}
	pe_sync();
}

void gx_field()
{
	if (xk_work())
		xk_field();
}

void gx_poll_irq()
{
	if (gc_cfg.gx_relaxed && gx_running)
	{
#if NGC_AOT_RUN
		//(first : who comes from now on takes it back)
		an_idle();
#endif
		//what was sent so far starts now at the latest
		gp_settle();
		if (gc_cfg.gx_wait)
			gx_poll();
		else
		{
			fq_take(false);
			pe_sync();
		}
#if NGC_AOT_RUN
		if (!fq_empty() || fq_miss || pe_gate_on || fpga_irq_flags.load(std::memory_order_relaxed))
			an_busy();
#endif
	}
	else
		gx_poll();
}

//the time stands still in here : the guest would go to the next event while the fpga draws , and lose fields . the gx
//thread's own waits (its watchdog) end by themselves , a fence's is watched here
bool gx_idle_wait()
{
	//(prefer audio : the time goes on , trec_look waits and sees the interrupt)
	if (!gx_async() || trec_on)
		return false;
	gp_settle();
	//the dsp's interrupt ends it too , when the guest can take one
	const bool ee = (gc_ctx()->msr & MSR_EE) != 0;
	const u32 lines = 1u << FPGA_IRQ_GX | (ee ? 1u << FPGA_IRQ_DSP : 0);
	u64 t0 = 0;
	bool r = true, look = false;
	for (u32 i = 1;; i++)
	{
		fq_take(look);
		look = false;
		//(or since the guest last looked)
		u32 a = ld(&fq.acts);
		if (a != fq_idle)
		{
			fq_idle = a;
			break;
		}
		if ((ee && (pi_irq_active() || fpga_irq_pending(FPGA_IRQ_DSP))) || !*cpu->cpu_running)
			break;
		bool act = gx_active();
		u32 v;
		if (!act && gx_be->fence_rest(&v))
			fq_push(GXF_NONE, 0, v, true);
		else if (!act && fq_empty())
		{
			r = false;
			break;
		}
		if (!t0)
			t0 = plat_time_us();
		if (act)
		{
			plat_cpu_relax();
			//(a turn is longer here . it goes on for what ends it above , too)
			const bool made = !(i & 63) && wait_make([&] { return gx_active() && !fpga_irq_pending(FPGA_IRQ_GX) && !(ee && (pi_irq_active() || fpga_irq_pending(FPGA_IRQ_DSP))); });
			if (made || !spin_us || !(i & 255))
			{
				plat_thread_yield();
				audio_wait();
			}
		}
		else
		{
			if (!fpga_irq_wait(lines, fq_irq_first() ? 1000000 : 50000))
			{
				look = true;
				gx_be->fence_watch();
			}
			audio_wait();
		}
	}
	if (t0)
	{
		gx_fst.waits++;
		gx_fst.us += plat_time_us() - t0;
	}
	return r;
}

//+ the queued triangles to the backend : the efb has everything sent so far
//(threaded : under the lock w/ the consumer idle , it can't start before the unlock)
//the triangles that are left in the batch
static void sync_tris()
{
	const u32 n = gx_stats.tris;
	(void)n;
	gx_tri_flush();
	if (gx_stats.tris != n)
		GXR(gxr_sync());
}

void gx_sync()
{
	if (gx_inline || !gx_running)
	{
		gx_poll();
		sync_tris();
		return;
	}
	gp_settle();
	idle_wait();
	sync_tris();
	plat_mutex_unlock(gx_mtx);
	fq_take(false);
	pe_sync();
}

void gx_fifo_abort()
{
	quiet = false;
	gx_park();
	fq_flush();
	gx_cp_abort();
	draw_flag = false;
	//what was fetched of a command is dropped , rptr / dist stay
	st(&sh.xrd, ld(&sh.rptr));
	gx_note_reset();
	status_set(GXS_DRAW | GXS_STALL, false);
	gx_unpark();
}

//aperture : x << 2 | y << 12 , bit 22 the z buffer , be lanes for 8/16 bit accesses
//a z word reads 0x3F800000 | z >> 1 unless PE_AR_ZRAW (measured on a wii , 32 bit reads)
u32 gx_efb_read(u32 addr, u32 sz)
{
	gx_sync();
	if (gx_prf)
		gx_prf_efb(false);
	bool z = (addr >> 22) & 1;
	GXR(gxr_efb(((addr >> 2) & 0x3FF) | ((addr >> 12) & 0x3FF) << 10 | (u32)z << 20));
	u32 v = gx_be->peek((addr >> 2) & 0x3FF, (addr >> 12) & 0x3FF, z);
	if (z && !(gc_ctx()->pe.cfg[4] & PE_AR_ZRAW))
		v = 0x3F800000 | (v & 0xFFFFFF) >> 1;
	if (sz == 4)
		return v;
	if (sz == 2)
		return (u16)(v >> ((addr & 2) ? 0 : 16));
	return (u8)(v >> ((3 - (addr & 3)) * 8));
}

void gx_efb_write(u32 addr, u32 v, u32 sz)
{
	gx_sync();
	if (gx_prf)
		gx_prf_efb(true);
	u32 x = (addr >> 2) & 0x3FF, y = (addr >> 12) & 0x3FF;
	bool z = (addr >> 22) & 1;
	GXR(gxr_efb(x | y << 10 | (u32)z << 20));
	if (sz != 4)
	{
		u32 o = gx_be->peek(x, y, z);
		u32 sh8 = sz == 2 ? ((addr & 2) ? 0 : 16) : (3 - (addr & 3)) * 8;
		u32 m = (sz == 2 ? 0xFFFFu : 0xFFu) << sh8;
		v = (o & ~m) | ((v << sh8) & m);
	}
	gx_be->poke(x, y, z, v);
}

//block hooks
bool gx_init()
{
	gx_mtx = plat_mutex_create();
	gx_cv = plat_cond_create();
	cpu_cv = plat_cond_create();
	fq_mx = plat_mutex_create();
	if (!gx_mtx || !gx_cv || !cpu_cv || !fq_mx)
		return false;
	const char* b = gc_cfg.gx_backend;
	if (!b || strcmp(b, "sw") == 0)
		gx_be = &gx_be_sw;
	else if (strcmp(b, "null") == 0)
		gx_be = &gx_be_null;
	else if (strcmp(b, "nodraw") == 0)
		gx_be = &gx_be_nodraw;
	else if (strcmp(b, "clipper") == 0)
		gx_be = &gx_be_clipper;
#ifdef NGC_GX_WEBGPU
	else if (strcmp(b, "webgpu") == 0)
		gx_be = &gx_be_webgpu;
	else if (strcmp(b, "sw+webgpu") == 0)
		gx_be = &gx_be_cmp;
#else
	else if (strcmp(b, "webgpu") == 0 || strcmp(b, "sw+webgpu") == 0)
	{
		printf("gx: backend '%s' : not built (cmake -DNGC_GX_WEBGPU=ON)\n", b);
		return false;
	}
#endif
	else
	{
		printf("gx: unknown backend '%s' (sw , null , clipper , webgpu , sw+webgpu)\n", b);
		return false;
	}
	gx_be_failed = false;
	if (!gx_be->init())
		return false;
	if (!gx_cp_init())
	{
		printf("gx: the transform unit didn't start\n");
		return false;
	}
	//the profiler's hooks run in stream order on one thread , its texture sampler is the trace's / golden's slot , its
	//pixel / texture / bin counts come from the sw renderer
	if (gc_cfg.gx_profile && (!gc_cfg.gx_inline || gc_cfg.gx_trace || gc_cfg.gx_golden || gx_be != &gx_be_sw))
		printf("gx: --gx-profile needs --gx-inline , the sw backend and no --gx-trace / --gx-golden , not profiling\n");
	else if (gc_cfg.gx_profile)
		gx_prf_open(gc_cfg.gx_profile, gc_cfg.gx_profile_from, gc_cfg.gx_profile_to);
	return true;
}

//the consumer is stopped (gc_reset)
void gx_reset()
{
	quiet = false;
	memset(&sh, 0, sizeof(sh));
	rd = fp = 0;
	pend = xmoved = 0;
	gx_note_reset();
	inl_sent = 0;
	draw_flag = false;
	warn_ring = warn_ovf = warn_rptr = false;
	gx_inline = gc_cfg.gx_inline;
	gx_cp_reset();
	gx_be->reset();
	//(the fences go on counting)
	memset(&fq, 0, sizeof(fq));
	fq_at = 0;
	fq_idle = 0;
	fq_miss = 0;
	gx_fst = {};
	if (gx_async())
		fq.seen = gx_be->fence_done();
}

void gx_term()
{
	gx_stop();
	gx_prf_close();
#if NGC_GX_REC
	gxr_close();
#endif
#if NGC_GX_COUNT
	gxc_close();
#endif
	gx_cp_term();
	if (gx_be)
		gx_be->term();
	if (cpu_cv)
		plat_cond_destroy(cpu_cv);
	if (gx_cv)
		plat_cond_destroy(gx_cv);
	if (gx_mtx)
		plat_mutex_destroy(gx_mtx);
	if (fq_mx)
		plat_mutex_destroy(fq_mx);
	fq_mx = 0;
	cpu_cv = gx_cv = 0;
	gx_mtx = 0;
}

#if NGC_GX_REC
//---- a recording again (meas/gx_rec.h) : this side's loop w/o the other one . the loads and stores as w/ the thread
void gx_rp_open()
{
	gx_inline = false;
	pi_irq_thread_async();
}

void gx_rp_ring(u32 base, u32 size, u32 at)
{
	sh.base = base;
	sh.end = base + size - 32;
	sh.size = size;
	sh.hiwm = FIFO_ADDR;
	sh.lowm = 0;
	sh.bp = ~0u;
	sh.cr = CP_CR_RD_EN | CP_CR_LINK;
	st(&sh.dist, 0);
	st(&sh.rptr, at);
	st(&sh.xrd, at);
	st_sc(&sh.wptr, at);
	gx_note_reset();
	draw_flag = gx_cp_draw_pending();
	st(&sh.status, draw_flag ? GXS_DRAW : 0);
}

void gx_rp_run(u32 w)
{
	add_sc(&sh.dist, ring_dist(sh.wptr, w));
	st_sc(&sh.wptr, w);
	gx_drain_run();
}

void gx_rp_fences()
{
	if (fq_empty())
		return;
	plat_mutex_lock(fq_mx);
	fq_pop(gx_be->fence_done());
	plat_mutex_unlock(fq_mx);
}
#endif
