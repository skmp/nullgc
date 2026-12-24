//fps target , pe_gate.h
#include "pe_gate.h"
#include "pe.h"
#include "gc/cpu_if.h"
#include "gc/gc_config.h"
#include "gc/gc_context.h"
#include "gc/sched.h"
#include "platform/plat.h"

#define PEG_N 256
//an interrupt behind one that isn't acked yet waits for the ack (its handler reads PE_TOKEN : a queue let go at once would show
//it the last token of many) , looked at every PEG_LOOK cycles , PEG_ACK at most
#define PEG_LOOK 2048
#define PEG_ACK 486000//1 ms

struct peg_ent
{
	u32 seq;
	u16 tok;
	u8 act;
};
//under mx ; w and r are read w/o it , to see that there's nothing to do
static struct
{
	u32 w, r;
	peg_ent e[PEG_N];
	u32 seq;//of the last one held
	bool timed, held;//the oldest entry : due is set , it is a held one
	u64 due;
	u64 from;//the frame's start , 0 : none yet
	u64 ev, ev_at;
} g;
static plat_mutex* mx;
static u32 xfb_n;
static u64 hold;//cycles , below the vblanks it is for

bool pe_gate_on;
u32 pe_gate_frames;

void pe_gate_xfb()
{
	__atomic_add_fetch(&xfb_n, 1, __ATOMIC_RELEASE);
}

u32 pe_gate_seq()
{
	return __atomic_load_n(&xfb_n, __ATOMIC_ACQUIRE);
}

static void deliver(const peg_ent& e)
{
	if (e.act == PEG_FINISH)
		pe_do_finish();
	else if (e.act == PEG_TOKEN)
		pe_do_token(e.tok);
	else
		pe_do_token_int();
}

void pe_gate_put(u32 act, u16 tok, u32 seq)
{
	plat_mutex_lock(mx);
	//full : a guest w/ that many tokens a frame , all of it goes now (the cpu may be waiting for this thread)
	if (g.w - g.r == PEG_N)
	{
		for (; g.r != g.w; __atomic_store_n(&g.r, g.r + 1, __ATOMIC_RELEASE))
		{
			g.seq = g.e[g.r % PEG_N].seq;
			deliver(g.e[g.r % PEG_N]);
		}
		g.timed = false;
	}
	g.e[g.w % PEG_N] = { seq, tok, (u8)act };
	__atomic_store_n(&g.w, g.w + 1, __ATOMIC_RELEASE);
	plat_mutex_unlock(mx);
}

//the guest hasn't acked the last one of this kind , and gets interrupts for it
static bool unacked(u32 act)
{
	u16 m = act == PEG_FINISH ? PE_ISR_FINISH | PE_ISR_FINISH_EN : act == PEG_TOKEN_INT ? PE_ISR_TOKEN | PE_ISR_TOKEN_EN
	                                                                                    : 0;
	return m && (__atomic_load_n(&gc_ctx()->pe.isr, __ATOMIC_ACQUIRE) & m) == m;
}

static void gate_ev(u32 param, u32 late)
{
	g.ev = 0;
	pe_gate_run();
}

void pe_gate_run()
{
	if (__atomic_load_n(&g.w, __ATOMIC_ACQUIRE) == __atomic_load_n(&g.r, __ATOMIC_ACQUIRE))
		return;
	u64 now = sched_now(), at = 0;
	plat_mutex_lock(mx);
	while (g.r != g.w)
	{
		const peg_ent& e = g.e[g.r % PEG_N];
		if (!g.timed)
		{
			//(a finish has its latency , pe.h)
			g.due = now + (e.act == PEG_FINISH ? gc_cfg.pe_finish_delay : 0);
			g.held = e.act != PEG_TOKEN && e.seq != g.seq;
			if (g.held)
			{
				g.seq = e.seq;
				if (g.from && g.due < g.from + hold)
					g.due = g.from + hold;
			}
			g.timed = true;
		}
		if (g.due > now)
		{
			at = g.due;
			break;
		}
		if (unacked(e.act) && now < g.due + PEG_ACK)
		{
			at = now + PEG_LOOK;
			break;
		}
		deliver(e);
		if (g.held)
		{
			g.from = gc_ctx()->vi.field_at;
			pe_gate_frames++;
		}
		g.timed = false;
		__atomic_store_n(&g.r, g.r + 1, __ATOMIC_RELEASE);
	}
	plat_mutex_unlock(mx);
	if (at && !(sched_pending(g.ev) && g.ev_at <= at))
	{
		sched_cancel(g.ev);
		g.ev = sched_add(at, gate_ev, 0);
		g.ev_at = at;
	}
}

void pe_gate_reset(bool all)
{
	if (!mx)
		mx = plat_mutex_create();
	sched_cancel(g.ev);
	g.ev = 0;
	g.w = g.r = 0;
	g.timed = false;
	if (!all)
		return;
	g.from = 0;
	pe_gate_frames = 0;
	g.seq = pe_gate_seq();
	u32 t = gc_cfg.fps_target;
	pe_gate_on = t != 0;
	//1/66 , 1/55 , 1/33 , 1/28 s
	if (t)
		hold = GEKKO_CLOCK / (t == 25 ? 28 : t + t / 10);
}
