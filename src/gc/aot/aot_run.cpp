//native code runs (docs/dynarec/AOT-FILE.md 2 , 4 , 6 , 7) : its place in the tcb , the way in , the way out through the frames , what it
//meets that isn't ram
#include "aot_run.h"
#include "aot_file.h"
#include "aot_patch.h"
#include "aot_regs.h"
#include <algorithm>
#include <atomic>
#include <stdarg.h>
#include <time.h>
#include <unistd.h>
#include <vector>
#include <sys/mman.h>
#include "gc/gc_context.h"
#include "gc/gekko/bits.h"
#include "gc/gekko/gekko_int.h"
#include "gc/gekko/gisa.h"
#include "gc/gekko/mtag.h"
#include "gc/gekko/timer.h"
#include "gc/gc_config.h"
#include "gc/gx/gx_note.h"
#include "gc/jit/a32_regs.h"
#include "gc/jit/idle.h"
#include "gc/jit/irint.h"
#include "gc/jit/region.h"
#include "gc/jit/rt.h"
#include "gc/mem/gmem.h"
#include "gc/mem/l2cache.h"
#include "gc/mem/mem.h"

//(mem/gpipe.h has sprs as macros)
void gp_burst();
void gp_hold_in(bool pipe);
void gp_hold_out(bool pipe);
static bool gp_is(u32 ea)//gp_hit
{
	return (ea & 0x0FFFF000) == 0x0C008000 && ((ea >> 28) == 0xC || (ea >> 28) == 0);
}

extern std::atomic<bool> b_cpu_run;
extern u64 int_max_cycles;

an_stat an_st;
aot_counts aot_n;
u8 aot_act;
bool an_on = true;

//code ranges , hot and cold ones
struct a_rng
{
	u32 lo, hi, fn;
};
struct a_way
{
	u32 pc, at;//(pc 1 : empty) at : of the image
	u32 to;//where that is , AF_NONE : a piece nobody has gone to yet
	u16 fl;//AFE_* , AWF_SHUT
};
#define AWF_SHUT 0x100//AFE_KNOWN , and other code runs : no way in any more
//an access that met something else than ram : its instruction in the image is a branch to stub number (its index here) since then
struct a_met
{
	u32 at, w;//.. , what it was
	u32 ea, last;//where it went first , the last time by C
	u64 n;//by C , the fault too
	u64 ram;//of n
	u64 on[2];//by the stub alone : to the pipe , to ram (what its words had when C came by)
	bool many;//others than ea
	aot_flt_at s;
	ap_acc a;
};
static std::vector<aot_pword> none;//loads for a pld that are a mov now
#define A_SB 256
u32 aot_met_max = 1023;//the stubs' room is AP_HEAD + that many AP_SLOT
static struct
{
	aot_mod m;
	u8* p;//the image in the tcb
	u32 n, bytes;//.. , the room it has there
	aot_pcs pcs;//the cold area's pieces
	a_rng* rng;
	u32 nrng;
	u32 *sat, *sfn;//the first site at or behind each A_SB bytes of the image , each one's function
	a_way* way;
	u32 wmask;
	u32* txt;//m.text by lo
	u32 txmax;//the longest
	u32* tab;//calls by pointer , AFR_TAB
	u64 tabn;
	void* tabm;
	u32 lim, limw;//calli's test of the range , its word . far : it finds nothing
	bool far;
	u32* on[2];//ANT_GO's : where the way in at a word is , of those w/o a float
	u32 onlo, onn;//.. , the bytes of guest code
	u64 onb;
	bool err;//stopped
	u8 open;//other code than the program's : 1 there is some , 2 the ways in know
	u32 opc;//.. the first
	bool ran;
	u32 skip;
	u64 skipc;
	u32 left;//AOL_*
	u32 from;//.. at , or where it was entered , when it came back
	u32 in;
	bool fside;//.. by a side block
	a_met* met;
	u32* cnt;//2 words each , the stubs count in them
	u32 nmet;
	u32 sb;//the stubs , from p
} A;

//---- --aot-count ---- each way round the dispatcher : left where , to where , who went on
enum : u32
{
	ACN_STD,//a function's standard entry
	ACN_JOIN,//a place in the hot code
	ACN_SIDE,//.. in a side block
	ACN_JIT//.. + AOJ_*
};
#define ACN_HASH 65536
struct a_cnt
{
	u32 from, to;
	u8 kind, next;//AOL_* , AOL_COUNT : not the aot's code came there ; ACN_*
	bool side;//from a side block
	u64 n;
};
static struct
{
	a_cnt* t;//ACN_HASH , 0 : nobody counts
	u32 used;
	u64 more;//no room
	a_cnt cur;//a way that isn't over
	bool on;//.. there is one
} N;
static void cnt_next(u32 next)
{
	if (!N.on)
		return;
	N.on = false;
	a_cnt& c = N.cur;
	c.next = (u8)next;
	u32 i = ((c.from >> 2) * 0x9E3779B1u ^ (c.to >> 2) * 0x85EBCA6Bu ^ (c.kind << 4 | c.next)) & (ACN_HASH - 1);
	for (;; i = (i + 1) & (ACN_HASH - 1))
	{
		a_cnt& x = N.t[i];
		if (!x.n)
		{
			if (N.used == ACN_HASH / 2)
			{
				N.more++;
				return;
			}
			N.used++;
			x = c;
		}
		else if (x.from != c.from || x.to != c.to || x.kind != c.kind || x.next != c.next || x.side != c.side)
			continue;
		x.n++;
		return;
	}
}

//---- the clock ----
void an_busy()
{
	__atomic_thread_fence(__ATOMIC_SEQ_CST);
	__atomic_store_n(&gc_ctx()->AN_QUIET, 0, __ATOMIC_RELAXED);
}
void an_idle()
{
	__atomic_store_n(&gc_ctx()->AN_QUIET, 1, __ATOMIC_RELAXED);
	__atomic_thread_fence(__ATOMIC_SEQ_CST);
}
void an_note(u32 pos, u32 passes, u32 pass, u32 rest)
{
	gx_note_loop((u32)(uintptr_t)mem_base - pos, passes, pass, rest);
}
void an_want()
{
	if (!mem_base)
		return;
	__atomic_thread_fence(__ATOMIC_SEQ_CST);
	__atomic_store_n(&gc_ctx()->AN_WANT, 1, __ATOMIC_RELAXED);
}
//what cpu_events and the loop do at a slice's end besides the interrupts , off what ANT_TIME may do alone : --time-rec audio looks at the
//clock at each one , --gx-wait waits for the gx thread , the sound's next look , the end of --max-cycles . w/o the relaxed gx sync slices
//are shorter
static void own_slices()
{
	const u64 look = trec_on || gc_cfg.gx_wait || !gc_cfg.gx_relaxed ? 0 : std::min(audio_pump_at, int_max_cycles ? int_max_cycles : ~(u64)0);
	//(this may be done twice before the events are looked at again : what isn't earlier is no event , for all that is known)
	gc_ctx()->AN_SEVENT = sched_free < look;
	sched_free = std::min(sched_free, look);
}
static u64 near_cyc, near_tick;//a whole tick , not long ago
s32 aot_clk_out(s32 rem)
{
	gc_context* c = gc_ctx();
	const u64 end = c->scyc + (s64)rem;
	const s64 d = (s64)(c->snext - end);
	const s32 dc = d > 0x3FFFFFFF ? 0x3FFFFFFF : d < -0x3FFFFFFF ? -0x3FFFFFFF
	                                                             : (s32)d;
	aot_dcref = end + (s64)dc;
	//(the code's clock is before scyc + 2^30 or so , the words hold for 2^32 cycles)
	if ((c->scyc - near_cyc) >> 31)
	{
		near_tick = tb_div12(c->scyc);
		near_cyc = near_tick * TB_DIV;
	}
	const u64 tb = near_tick + c->tb_ofs;
	c->AN_TCYC = (u32)(aot_dcref - near_cyc);
	c->AN_TDEC = c->dec_base + (u32)(c->dec_tick - near_tick);
	(&c->AN_TTB)[0] = (u32)tb;
	(&c->AN_TTB)[1] = (u32)(tb >> 32);
	return dc;
}
//what cpu_events does , but for the interrupt : that one is taken when the frames are gone
static bool on_time()
{
	if (trec_on)
		trec_look();
	sched_run_due();
	if (sched_now() >= audio_pump_at)
		audio_pump();
	return cpu_irq_due() || gmem_dirty_pending() || !b_cpu_run || (int_max_cycles && gc_ctx()->scyc >= int_max_cycles);
}
bool (*an_time)() = on_time;

//---- the maps ----
static u32 w_kind(u32 e)
{
	return e & 15;
}
static u32 w_slot(u32 e)
{
	return e >> 4 & 0xFFF;
}
static u32 w_loc(u32 e)
{
	return e >> 16;
}
static bool ss2_has(const u64* x, u32 s)
{
	return x[s >> 6] >> (s & 63) & 1;
}
static void ss2_add(u64* x, u32 s)
{
	x[s >> 6] |= 1ull << (s & 63);
}
static u64 reg_of(const an_regs& R, u32 h)
{
	u64 v = 0;
	const u32 r = hr_reg(h);
	switch (hr_cls(h))
	{
	case A32C_G:
		return R.r[r];
	case A32C_S:
		memcpy(&v, (const u8*)R.d + 4 * r, 4);
		return v;
	}
	return R.d[r];
}
//a guest slot's word in the frame (S_PS1 .. : a float)
static u64 hs_ld(u32 pa, u32 s)
{
	pa &= 0x01FFFFFF;
	if (slot_inf(s).ty != T_F64)
		return g_r32(pa);
	if (s < S_PS1)
		return g_r64(pa);
	const u64 a[3] = { g_r32(pa), 0, 0 };
	u64 r[2] = { 0, 0 };
	ev_fcvt_sd(r, a, 0);
	return r[0];
}
//(memory lies backwards . nothing else is looked at : a register of the hardware could mind)
const u8* an_stk(u32 a)
{
	static u32 w[2 * AN_STK / 4 + 2];
	for (u32 k = 0; k < sizeof(w) / 4; k++)
	{
		const u32 ea = a + AN_STK + 4 - 4 * k;
		w[k] = mem_fast_pa(ea, 4) != 0xFFFFFFFF || ea - L2C_BASE < L2C_SIZE ? ReadMem32(ea) : 0;
	}
	return (const u8*)&w[AN_STK / 4 + 1];
}
static void hs_st(u32 pa, u32 s, u64 v)
{
	pa &= 0x01FFFFFF;
	if (slot_inf(s).ty != T_F64)
		return g_w32(pa, (u32)v);
	if (s < S_PS1)
		return g_w64(pa, v);
	const u64 a[3] = { v, 0, 0 };
	u64 r[2] = { 0, 0 };
	ev_fcvt_ds(r, a, 0);
	g_w32(pa, (u32)r[0]);
}
//r1 in the first frame : what the context has , unless a map said it
static u32 first_r1(an_out* w)
{
	w->r1 = w->on ? w->r1 : (u32)slot_ld(S_GPR + 1);
	w->on = true;
	return w->r1;
}
//those that wait for slots s : told , to the guest's stack
static void saves(an_out* w, const u64* s)
{
	u32 n = 0;
	for (u32 i = 0; i < w->n; i++)
		if (const an_hole x = w->hole[i]; ss2_has(s, x.slot))
		{
			hs_st(first_r1(w) + (u32)x.at, x.slot, x.v);
			an_st.saves++;
		}
		else
			w->hole[n++] = x;
	w->n = n;
}
static void hole(an_out* w, s32 at, u32 slot, u64 v)
{
	if (w->n == w->cap)
	{
		w->cap = w->cap ? 2 * w->cap : 256;
		w->hole = (an_hole*)realloc((void*)w->hole, w->cap * sizeof(an_hole));
		verify(w->hole != 0);
	}
	w->hole[w->n++] = an_hole{ at, (u8)slot, v };
}
void an_store(const u32* e, const an_regs& R, const u8* sp, const af_fn& f, u32 ret, an_out* w, const af_hst* h, const af_hs* hs)
{
	struct ent
	{
		u8 slot, kind;
		u64 v;
	};
	static ent t[256];
	static u64 mem[S_GUEST_END];
	u64 ms[2] = { 0, 0 }, lent[2] = { 0, 0 };
	const u32 n = e ? e[0] & 0xFF : 0;
	const auto bit = [](const u32* m, u32 k) {
		return m[k >> 5] >> (k & 31) & 1;
	};
	//(its saves that are the caller's still : told as the context had them , that one may know better)
	for (u32 k = 0; h && k < f.nhs; k++)
		if (!bit(h->own, k))
			ss2_add(lent, hs[k].slot);
	const u8* const spl = sp + 8 * f.spl;
	//(or a spill slot)
	const auto val = [&](u32 r) {
		u64 v = 0;
		if (sm_sp(r))
			memcpy(&v, spl + 8 * sm_spn(r), 8);
		else
			v = reg_of(R, r);
		return v;
	};
	const auto put = [&](const ent& x) {
		an_st.slots++;
		if (w)
		{
			if (x.slot == S_GPR + 1 && !w->on)
			{
				w->on = true;
				w->r1 = (u32)x.v - (u32)w->sp;
			}
			for (u32 i = 0; i < w->n; i++)
				if (w->hole[i].slot == x.slot)
					w->hole[i].v = x.v;
			if (ss2_has(w->own, x.slot))
				return;
			//(what a callee was passed and didn't change both of them tell)
			//(a word's spill slot has anything in its other half)
			an_st.twice += ss2_has(w->w, x.slot) && slot_ld(x.slot) != (slot_inf(x.slot).ty == T_F64 ? x.v : (u32)x.v);
			if (!ss2_has(lent, x.slot))
				ss2_add(w->w, x.slot);
		}
		if (x.kind == AFM_WORD)
		{
			const u32 v = (u32)x.v;
			memcpy(mem_base + slot_inf(x.slot).ofs, &v, 4);
		}
		else
			slot_st(x.slot, x.v);
	};
	//read all of them
	u32 k = 0;
	for (u32 i = 1; i <= n; i += af_words(w_kind(e[i])))
	{
		const u32 s = w_slot(e[i]), r = w_loc(e[i]) & 0xFF, x = w_loc(e[i]) >> 8, w1 = af_words(w_kind(e[i])) > 1 ? e[i + 1] : 0;
		//(the pipe's : an_c)
		if (s == S_GP)
			continue;
		ent& o = t[k];
		o.slot = (u8)s;
		o.kind = (u8)w_kind(e[i]);
		o.v = 0;
		switch (o.kind)
		{
		case AFM_REG:
		case AFM_WORD:
			o.v = val(r);
			break;
		case AFM_SPILL:
			memcpy(&o.v, spl + 8 * w_loc(e[i]), 8);
			break;
		case AFM_F32: {
			u32 fl = 1;
			if (x)
				memcpy(&fl, sp + 8 * f.pfl + 4 * (x - 1), 4);
			if (!fl)
				continue;
			const u64 v = (u32)val(r);
			ev_fflds(&o.v, &v, 0);
			break;
		}
		case AFM_HPTR:
			o.v = (x == HR_NONE ? w1 : (u32)val(x)) - (u32)val(r);
			break;
		case AFM_K:
			//(a cr field's is the word the context has , as a32_emit_map stores it)
			o.kind = slot_inf(s).ty == T_CR4 ? (u8)AFM_WORD : o.kind;
			o.v = w1;
			break;
		case AFM_KD:
			o.v = w1 | (u64)e[i + 2] << 32;
			break;
		case AFM_ADD:
			o.v = (u32)val(r) + w1;
			break;
		case AFM_CTX: {
			//(a frame below has it saved : the word is there)
			const u32 c = w_loc(e[i]);
			u32 z = w ? w->n : 0;
			while (z && w->hole[z - 1].slot != c)
				z--;
			o.v = z ? w->hole[z - 1].v : slot_ld(c);
			break;
		}
		case AFM_RET:
			o.v = ret;
			break;
		case AFM_CMPS:
		case AFM_CMPU:
			//(a constant : either of the two)
			o.v = (r == HR_NONE ? w1 : (u32)val(r)) | (u64)(x != HR_NONE ? (u32)val(x) : r == HR_NONE ? 0
			                                                                                          : w1)
			      << 32;
			break;
		case AFM_CMP:
			o.v = (u64)i;
			break;
		default:
			continue;
		}
		if (s >= S_MEM)
		{
			mem[s - S_MEM] = o.v;
			ss2_add(ms, s - S_MEM);
			continue;
		}
		k++;
	}
	const auto last = [](u32 q) {
		return q == AFM_CMP || q == AFM_CMPS || q == AFM_CMPU;
	};
	for (u32 q = 0; q < k; q++)
		if (!last(t[q].kind))
			put(t[q]);
	//the compares : of what the slots hold now
	for (u32 q = 0; q < k; q++)
	{
		if (!last(t[q].kind))
			continue;
		u32 a = (u32)t[q].v, b = (u32)(t[q].v >> 32), so = 2;
		bool uns = t[q].kind == AFM_CMPU;
		if (t[q].kind == AFM_CMP)
		{
			const u32 loc = w_loc(e[a]);
			b = e[a + 1];
			b = loc >> 9 & 1 ? b : (u32)slot_ld(b);
			a = (u32)slot_ld(loc & 0xFF);
			uns = loc >> 8 & 1;
			so = loc >> 10 & 3;
		}
		t[q].v = ((uns ? a < b : (s32)a < (s32)b) ? 8 : a == b ? 2
		                                                       : 4) |
		         (so == 2 ? slot_ld(S_SO) & 1 : so);
		put(t[q]);
	}
	if (!w || !h)
		return;
	//its own saves : what it found there , the frames above may know better
	w->sp += h->sp;
	u64 now[2] = { 0, 0 };
	for (u32 q = 0; q < f.nhs; q++)
		if (bit(h->own, q))
			ss2_add(now, hs[q].slot);
	w->own[0] |= now[0];
	w->own[1] |= now[1];
	//(those below wait for this frame's value , and that has been told)
	saves(w, now);
	for (u32 q = 0; q < f.nhs; q++)
	{
		const u32 s = hs[q].slot;
		if (!bit(h->open, q))
			continue;
		//(done as they are in there : the context's was stored)
		if (!ss2_has(ms, s))
			mem[s] = hs_ld(first_r1(w) + (u32)(w->sp + hs[q].at), s);
		hole(w, w->sp + hs[q].at, s, mem[s]);
	}
	an_st.deep = std::max(an_st.deep, (u64)w->n);
}

//---- its records ----
static u32 site_at(const af_site* s)
{
	return (s->a & 0xFFFFFF) << 2;
}
static u32 site_kind(const af_site* s)
{
	return s->a >> 24 & 15;
}
static u32 site_fr(const af_site* s)
{
	return s->a >> 28;
}
static u32 site_gpc(const af_site* s)
{
	return 0x80000000 + ((s->b & 0xFFFFFF) << 2);
}
static const u32* site_map(const af_site* s)
{
	const u32 i = s->c & 0xFFFFF;
	return i ? &A.m.maps[i - 1] : 0;
}
static const af_cyc& site_cyc(const af_site* s)
{
	return A.m.cyc[s->c >> 20];
}
static u32 fn_at(u32 at)
{
	const a_rng* const r = std::upper_bound(A.rng, A.rng + A.nrng, at, [](u32 v, const a_rng& x) { return v < x.lo; });
	return r != A.rng && at < r[-1].hi ? r[-1].fn : AF_NONE;
}
//return address q off A.p , of the image : its bl is in the same piece , what is behind that may not be
static u32 back_of(u32 q)
{
	const u32 a = aot_pcs_was(A.pcs, q - 4);
	return a == AF_NONE ? AF_NONE : a + 4;
}
static const af_site* find(u32 q)
{
	const af_site *s = A.m.site, *e = s;
	const u32 a = back_of(q);
	if (a < A.n)
	{
		s += A.sat[a / A_SB];
		e += A.sat[a / A_SB + 1];
	}
	while (s != e && site_at(s) != a)
		s++;
	if (s == e)
	{
		printf("aot: no record at image + %X (in memory + %X)\n", a, q);
		verify(false);
	}
	return s;
}
static const af_fn& fn_of(const af_site* s)
{
	const u32 k = A.sfn[s - A.m.site];
	verify(k != AF_NONE);
	return A.m.fn[k];
}
static u32 bytes_of(const af_fn& f)
{
	return 8 * f.slots + 8 * f.nd + 4 * (u32)__builtin_popcount(f.g);
}
//the gather pipe's position is held over s : the bytes so far
static bool at_gp(const af_site* s, const an_regs& R, const u8* sp, u32* fill)
{
	const u32* const e = site_map(s);
	for (u32 i = 1; e && i <= (e[0] & 0xFF); i += af_words(w_kind(e[i])))
	{
		if (w_slot(e[i]) != S_GP)
			continue;
		const u32 k = w_kind(e[i]), h = w_loc(e[i]) & 0xFF;
		const bool sp_ = k == AFM_SPILL || sm_sp(h);
		//(lr on top of the frame : it has the site there)
		const u32 up = site_fr(s) & 2 ? 8 : 0;
		u32 v = sp_ ? 0u : (u32)reg_of(R, h);
		if (!sp_ && up && h == mk_hr(A32C_G, A_LR))
			memcpy(&v, sp, 4);
		if (sp_)
			memcpy(&v, sp + up + 8 * fn_of(s).spl + 8 * (k == AFM_SPILL ? w_loc(e[i]) : sm_spn(h)), 4);
		*fill = R.r[A32_BASE] - v + (k == AFM_ADD ? e[i + 1] : 0);
		return true;
	}
	return false;
}

//---- the way out ----
//the frames from site s on (its bl came from there , sp as it was behind it) : each one's map , then the registers it had saved
//told : who goes on is only told its lr , where the call behind s goes back to
static u32 unwind(const af_site* s, an_regs* R, u8* sp, bool told = false)
{
	const u32 base = (u32)(uintptr_t)A.p, home = base + A.m.info->back;
	static an_out w;
	w.n = 0;
	w.w[0] = w.w[1] = w.own[0] = w.own[1] = 0;
	w.on = false;
	w.sp = 0;
	an_st.exits++;
	gx_note_end(gc_ctx()->gp_fill);
	//(who has left it to a side block , or to a frame of its own : where he goes back to)
	u32 lr = fn_of(s).pc == AF_NONE || (fn_of(s).fl & AFF_SIDE) ? AF_NONE : site_gpc(s);
	for (;;)
	{
		const af_fn& f = fn_of(s);
		const u32 fr = site_fr(s);
		if (fr & 2)
		{
			memcpy(&R->r[A_LR], sp, 4);
			sp += 8;
		}
		const u8* const p = sp;
		u32 g[16];
		if (fr & 1)
		{
			sp += bytes_of(f);
			memcpy(g, sp - 4 * __builtin_popcount(f.g), 4 * (u32)__builtin_popcount(f.g));
		}
		u32 ret = R->r[A_LR];
		if ((fr & 1) && (f.g >> A_LR & 1))
			ret = g[__builtin_popcount(f.g) - 1];
		const af_site* const up = ret == home ? 0 : find(ret - base);
		//(stubs between conventions : who is behind them , a frame of theirs is r11 and the lr . two in a row : a tail call)
		u32 back;
		const af_site* x = up;
		const u8* q = sp;
		while (x && fn_of(x).pc == AF_NONE)
		{
			u32 r;
			memcpy(&r, q + 4, 4);
			q += 8;
			x = r == home ? 0 : find(r - base);
		}
		if (x)
			back = site_gpc(x);
		else
			memcpy(&back, q, 4);
		lr = lr == AF_NONE ? back : lr;
		const u32* const e = site_map(s);
		an_store(e, *R, p, f, back, &w, e && e[0] >> 8 ? &A.m.hst[(e[0] >> 8) - 1] : 0, A.m.hs + f.hs0);
		an_st.frames++;
		if (fr & 1)
		{
			memcpy(&R->d[f.d0], p + 8 * f.slots, 8 * f.nd);
			for (u32 r = 0, k = 0; r < 16; r++)
				if (f.g >> r & 1)
					R->r[r] = g[k++];
		}
		R->r[A_LR] = ret;
		if (!up)
		{
			//(told its lr , and no frame says one : who told it was the dispatcher . before a tail call one may have stored others)
			if (told)
				slot_st(S_LR, lr);
			else if ((f.fl & AFF_TOLD) && !ss2_has(w.w, S_LR) && !ss2_has(w.own, S_LR))
				slot_st(S_LR, back);
			const u64 all[2] = { ~0ull, ~0ull };
			saves(&w, all);
			return (u32)(uintptr_t)(sp + 8);
		}
		s = up;
	}
}
static void go_on(u32 pc)
{
	gc_ctx()->pc = gc_ctx()->npc = pc & ~3u;
}
static a_way* way_of(u32 pc);
static void halt();
//(what ANT_TIME looks at , a : behind the bl)
static u32 why(u32 a)
{
	const gc_context* c = gc_ctx();
	//(0 : each slice is C's , --gx-wait and the like)
	if (sched_free && sched_free <= c->scyc)
		return ANLW_EVENT;
	u32 w;
	memcpy(&w, A.p + a - 4, 4);
	if (a + 4 + (u32)((s32)(w << 8) >> 6) == A.m.info->leave)
		return ANLW_IDLE;
	if (c->AN_WANT)
		return ANLW_WANT;
	if (c->snext != sched_slice || ((c->msr & MSR_EE) && (c->AN_QUIET != 1 || (c->pi.intsr & c->pi.intmr))))
		return ANLW_IRQ;
	return c->gp_lim != GP_BURST ? ANLW_PIPE : ANLW_REST;
}
u32 an_c(an_regs* R)
{
	gc_context* c = gc_ctx();
	const af_info& I = *A.m.info;
	u8* const sp = (u8*)(R + 1);
	const u32 a = R->r[A_LR] - (u32)(uintptr_t)A.p;
	const s32 dc = (s32)R->r[A32_DC];
	//a function the dispatcher entered is back , r12 where to ; or it jumped to something that isn't here
	if (a == I.back + AN_BACK_RET || a == I.back + AN_BACK_GO || a == I.back)
	{
		A.from = A.in;
		A.fside = false;
		an_late();
		c->scyc = aot_dcref - (u64)(s64)dc;
		//(a blr : a function that keeps its lr to itself (AFN_HLR) left a callee's in the context . a tail call of something that isn't
		//here : its lr is what the function was given , if ip says that it's told it)
		if (a == I.back + AN_BACK_RET)
			c->spr_lr = R->r[A32_IP];
		else if (a == I.back && (R->r[A32_IP] & 1))
			memcpy(&c->spr_lr, sp, 4);
		go_on(R->r[A32_IP]);
		A.left = a == I.back ? AOL_CALL : a == I.back + AN_BACK_RET ? AOL_RET
		                                                            : AOL_PTR;
		an_st.nocode += a == I.back;
		return (u32)(uintptr_t)(sp + 8);
	}
	const af_site* const s = find(a);
	const u32 kind = site_kind(s), gpc = site_gpc(s);
	const af_cyc& y = site_cyc(s);
	A.from = kind == AFS_IND || kind == AFS_NPC ? fn_of(s).pc : gpc;
	A.fside = fn_of(s).fl & AFF_SIDE;
	//(the clock is the context's)
	if (kind == AFS_INTERP)
	{
		an_late();
		c->exc_taken = 0;
		go_on(c->npc);
		A.left = AOL_EXC;
		return unwind(s, R, sp);
	}
	c->scyc = aot_dcref - (u64)(s64)(dc + y.n) - (u64)(s64)y.rem;
	const u32 npc = c->npc;
	c->pc = gpc;
	c->npc = gpc + 4;
	if (kind != AFS_GPB)
		an_late();
	switch (kind)
	{
	case AFS_CALL: {
		//(by calli : a pointer)
		u32 w;
		memcpy(&w, A.p + a - 4, 4);
		A.left = a + 4 + (u32)((s32)(w << 8) >> 6) == I.calli ? AOL_PTR : AOL_CALL;
		go_on(R->r[A32_IP]);
		an_st.nocode++;
		return unwind(s, R, sp, R->r[A32_IP] & 1);
	}
	case AFS_EXIT:
		go_on(gpc);
		//(a32_stk's : in front of its frame)
		A.left = !(site_fr(s) & 1) && (u32)(uintptr_t)sp <= c->AN_SP_LIM ? AOL_ROOM : AOL_EXIT;
		return unwind(s, R, sp);
	case AFS_NPC:
		go_on(npc);
		A.left = AOL_EXC;
		return unwind(s, R, sp);
	case AFS_IND:
		if (site_fr(s) & 2)
			memcpy(&R->r[A_LR], sp, 4);
		go_on((u32)reg_of(*R, s->b >> 24));
		A.left = AOL_PTR;
		return unwind(s, R, sp);
	case AFS_BACK:
		if (R->r[A32_IP] != gpc)
		{
			go_on(R->r[A32_IP]);
			A.left = AOL_RET;
			return unwind(s, R, sp);
		}
		[[fallthrough]];
	case AFS_TIME:
		//(there was time , less than it charged)
		if (dc + y.n > 0)
			return 0;
		an_st.time++;
		an_st.why[why(a)]++;
		c->npc = c->pc;
		{
			//(the pipe's position is good behind it too , as over a slow access)
			u32 fill;
			const bool gp = at_gp(s, *R, sp, &fill);
			if (gp)
			{
				c->gp_fill = fill;
				gp_hold_in(false);
			}
			//(an idle loop goes on in the jit , that skips it)
			const a_way* const x = kind == AFS_TIME ? way_of(gpc) : 0;
			//(taken back first : who comes from now on says it again)
			__atomic_store_n(&c->AN_WANT, 0, __ATOMIC_RELAXED);
			__atomic_thread_fence(__ATOMIC_SEQ_CST);
			if (an_time() || (x && (x->fl & AFE_IDLE)))
			{
				A.left = AOL_TIME;
				return unwind(s, R, sp);
			}
			if (gp)
				gp_hold_out(false);
		}
		own_slices();
		R->r[A32_DC] = (u32)aot_clk_out((s32)y.rem + y.n);
		return 0;
	case AFS_GPB:
		gp_burst();
		R->r[A32_DC] = (u32)aot_clk_out(y.rem);
		return 0;
	}
	verify(false);
	return 0;
}

//---- the way in ----
static u32 wh(u32 pc)
{
	return (pc >> 2) * 0x9E3779B1u >> 7 & A.wmask;
}
static a_way* way_of(u32 pc)
{
	for (u32 i = wh(pc); A.way[i].pc != 1; i = (i + 1) & A.wmask)
		if (A.way[i].pc == pc)
			return &A.way[i];
	return 0;
}
//2 : all of it , 1 : what has no float in it , 0 : another mode
static u32 mode_ok(u32 mtag)
{
	const u32 d = (mtag ^ A.m.info->mtag) & ~MT_QID;
	if (!d || (gc_cfg.aot_fp_on && d == MT_FP))
		return 2;
	return d & ~(MT_FP | MT_FPX0 | MT_PSE | MT_LSQE) ? 0 : 1;
}
static bool fits(const a_way* x, u32 mtag)
{
	if (x->fl & AWF_SHUT)
		return false;
	const u32 k = mode_ok(mtag);
	return k == 2 || (k && (x->fl & AFE_NOFP));
}
bool aot_place(u32 pc, u32 mtag)
{
	if (aot_act == 1)
		return pc == A.m.info->entry;
	const a_way* const x = way_of(pc);
	return x && !(x->fl & AFE_IDLE) && fits(x, mtag);
}
bool aot_takes(u32 pc)
{
	return aot_act == 1 || (!cpu_in_exc && !(pc == A.skip && gc_ctx()->scyc == A.skipc));
}
//ANT_GO finds it
static void on_word(const a_way& x)
{
	for (u32 k = 0; k < (x.fl & AFE_NOFP ? 2u : 1u); k++)
		A.on[k][(x.pc - A.onlo) / 4] = (x.fl & (AFE_IDLE | AWF_SHUT)) || x.to == AF_NONE ? 0 : (u32)(uintptr_t)A.p + x.to;
}
#if NGC_JIT_A32
static u64 now_ns()
{
	timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (u64)t.tv_sec * 1000000000 + (u64)t.tv_nsec;
}
//somebody goes there for the first time
static bool bring(a_way* x)
{
	const u64 t0 = now_ns();
	const u32 k = aot_piece(&A.m, x->at), n0 = A.pcs.n, e0 = A.pcs.end;
	char err[256];
	if (!aot_pcs_get(A.pcs, k, err, sizeof(err)))
	{
		printf("aot: %s\naot: --aot-side-room KB makes it bigger , %u kb hold all\n", err, (aot_pcs_all(&A.m) + 1023) >> 10);
		halt();
		return false;
	}
	x->to = A.pcs.to[k];
	on_word(*x);
	aot_n.pcs += A.pcs.n - n0;
	aot_n.pbytes += A.pcs.end - e0;
	const u64 t = now_ns() - t0;
	aot_n.pfirst++;
	aot_n.pns += t;
	aot_n.pmax = std::max(aot_n.pmax, t);
	for (u32 i = n0; i < A.pcs.n; i++)
	{
		const u32 q = A.pcs.ord[i], lo = A.pcs.to[q];
		rt_perfmap_line(A.p + lo, (i + 1 < A.pcs.n ? A.pcs.to[A.pcs.ord[i + 1]] : A.pcs.end) - lo, "aots", x->pc);
		if (gc_cfg.aot_check && !aot_pcs_check(A.pcs, q, err, sizeof(err)))
		{
			printf("aot: %s\n", err);
			halt();
			return false;
		}
	}
	return true;
}
//calls by pointer go to who is there , or (msr[fp] is off) to the dispatcher , it knows who may
static void pointers(bool far)
{
	if (far == A.far || !A.lim)
		return;
	A.far = far;
	u8* const p = A.p + A.lim;
	const u32 w = far ? A.limw & ~0xFFFu : A.limw;
	memcpy(p, &w, 4);
	__builtin___clear_cache((char*)p, (char*)p + 4);
}
static void cnt_left(u32 kind, u32 from, bool side, u32 to)
{
	N.cur = { from, to, (u8)kind, 0, side, 0 };
	N.on = true;
}
static void cnt_in(const a_way* x)
{
	if (!N.on)
		cnt_left(AOL_COUNT, A.in, false, A.in);
	const u32 k = fn_at(x->at);
	cnt_next(x->fl & AFE_STD ? ACN_STD : k != AF_NONE && (A.m.fn[k].fl & AFF_SIDE) ? ACN_SIDE
	                                                                               : ACN_JOIN);
}
static void enter(u32 at)
{
	gc_context* c = gc_ctx();
	static an_regs R;
	R.r[A32_BASE] = (u32)(uintptr_t)mem_base;
	R.r[A_LR] = (u32)(uintptr_t)A.p + A.m.info->back;
	R.r[A_SP] = c->spr_lr & ~3u;
	own_slices();
	R.r[A32_DC] = (u32)aot_clk_out(0);
	c->AN_SP_LIM = (u32)(uintptr_t)__builtin_frame_address(0) - A.m.info->room;
	typedef void enter_fn(an_regs * r, const void* code);
	((enter_fn*)(uintptr_t)(A.p + A.m.info->enter))(&R, A.p + at);
}
#endif
//---- other code ---- a module from the disc , or what the program writes itself . code_complete doesn't hold once it runs : it may call any
//function w/ anything and read whatever that leaves . so the ways into those that are made for the callers there were (AFE_KNOWN) are
//closed , for everybody : who comes by the dispatcher may have it all from there . the code's own calls of them are as they were
static void shut()
{
	A.open = 2;
	for (u32 i = 0; i <= A.wmask; i++)
	{
		a_way& x = A.way[i];
		if (x.pc == 1 || !(x.fl & AFE_KNOWN))
			continue;
		x.fl |= AWF_SHUT;
		on_word(x);
		if (const u32 k = (x.pc - A.m.info->text_lo) / 4; (x.fl & AFE_STD) && k < A.m.info->text_n)
			A.tab[k] = (u32)(uintptr_t)A.p + A.m.info->miss;
		aot_n.oshut++;
	}
	//(the jit's blocks end in front of them)
	rt_flush();
	aot_n.ocyc = gc_ctx()->scyc;
	ngc_log("aot : code at %08X isn't the program's : %llu ways into functions whose callers were all known are the jit's from here on", A.opc, (unsigned long long)aot_n.oshut);
}
void aot_other(u32 pc, u32 w)
{
	const af_info& I = *A.m.info;
	const u32 pa = pc & 0x01FFFFFF;
	//(the exceptions' vectors , the last at 1700 : the program copies its own there , they only lead into it . what is above them is no copy)
	if (!I.as || A.err || ((pc >> 28 & 3) == 0 && (pa < 0x1800 || pa - (I.text_lo & 0x01FFFFFF) < 4 * I.text_n)))
		return;
	if (!A.open)
	{
		A.open = 1;
		A.opc = pc;
	}
	const u32 g = gisa::decode(w), n = gisa::spr_num(w) - 912, d = gisa::ud(g, w).def.gprs;
	const bool q = g == gisa::GOP_mtspr && n < 8;
	if (I.as & AFI_OBS)
		printf("aot: code at %08X isn't the program's , and the file's config has as_observed : there is no other code then\n", pc);
	else if (q || (d & (1u << 2 | 1u << 13)))
		printf("aot: code at %08X isn't the program's and writes %s%u : for the file only the program does\n", pc, q ? "gqr" : "r", q ? n : d & 4 ? 2
		                                                                                                                                          : 13);
	else
		return;
	printf("aot: 'noassume code_complete' in the config makes a file for programs that load code\n");
	halt();
}
u32 aot_run(u32* why)
{
	gc_context* c = gc_ctx();
	if (A.open == 1 && aot_act == 2)
		shut();
	if (aot_act != 2 && (!aot_act || c->pc != A.m.info->entry || !aot_arm(true)))
		return 0;
	a_way* const x = way_of(c->pc);
	if (!x || (x->fl & AFE_IDLE) || !aot_takes(c->pc) || !fits(x, c->mtag))
		return 0;
#if NGC_JIT_A32
	if (x->to == AF_NONE && !bring(x))
		return 0;
	const u32 pc = c->pc, m = c->mtag;
	const u64 y = c->scyc;
	const bool all = mode_ok(m) == 2;
	pointers(!all);
	aot_n.in[!(x->fl & AFE_STD)]++;
	aot_n.nofp += !all;
	aot_n.fpon += all && ((m ^ A.m.info->mtag) & MT_FP);
	const an_go go = { m, A.onlo, N.t || !an_on ? 0 : A.onn, (u32)(uintptr_t)A.on[!all] };
	memcpy(&c->AN_GO, &go, sizeof(go));
	A.ran = true;
	A.in = pc;
	if (N.t)
		cnt_in(x);
	enter(x->to);
	if (N.t)
		cnt_left(A.left, A.from, A.fside, c->pc);
	aot_n.out[A.left]++;
	aot_n.cyc += c->scyc - y;
	static const u8 aow[AOL_COUNT] = { AOW_MISS, AOW_PC, AOW_PC, AOW_PC, AOW_TIME, AOW_EXC, AOW_ROOM };
	*why = aow[A.left];
	//nothing done : somebody else has to
	if (c->pc == pc && c->scyc == y)
	{
		A.skip = pc;
		A.skipc = y;
		aot_n.again += A.left != AOL_TIME;
	}
	return 1;
#else
	return 0;
#endif
}

//---- the others ----
static u32 jit_kind()
{
	if (cpu_in_exc)
		return AOJ_HANDLER;
	if (aot_act == 2)
		if (const u32 k = mode_ok(gc_ctx()->mtag); k != 2)
			return k && !(gc_ctx()->mtag & MT_FP) ? AOJ_FP : AOJ_MODE;
	return AOJ_REST;
}
u32 aot_jit_kind()
{
	const u32 k = jit_kind();
	cnt_next(ACN_JIT + k);
	return k;
}
void aot_jit_ran(u32 kind, u64 cyc)
{
	aot_n.jn[kind]++;
	aot_n.jc[kind] += cyc;
}
void aot_back(u32 pc)
{
	if (aot_act != 2 || cpu_in_exc || way_of(pc))
		return;
	//(each rfi of an os comes by , there are thousands of texts)
	const u32 pa = pc & 0x01FFFFFF, *e = A.txt + A.m.ntext;
	const u32* i = std::upper_bound((const u32*)A.txt, e, pa, [](u32 v, u32 k) { return v < (A.m.text[k].lo & 0x01FFFFFF); });
	bool in = false;
	while (!in && i-- != A.txt && pa - (A.m.text[*i].lo & 0x01FFFFFF) < A.txmax)
		in = pc - A.m.text[*i].lo < A.m.text[*i].bytes;
	aot_n.noplace += in;
}

//---- its program ----
//crc32 , a guest word more (its high byte first)
u32 aot_crc_w(u32 crc, u32 w)
{
	static const u32 t[16] = { 0, 0x1DB71064, 0x3B6E20C8, 0x26D930AC, 0x76DC4190, 0x6B6B51F4, 0x4DB26158, 0x5005713C, 0xEDB88320, 0xF00F9344, 0xD6D6A3E8, 0xCB61B38C, 0x9B64C2B0, 0x86D3D2D4, 0xA00AE278, 0xBDBDF21C };
	crc = ~crc ^ __builtin_bswap32(w);
	for (u32 i = 0; i < 8; i++)
		crc = t[crc & 15] ^ (crc >> 4);
	return ~crc;
}
u32 aot_text_crc(u32 lo, u32 bytes)
{
	u32 crc = 0;
	for (u32 i = 0; i < bytes; i += 4)
		crc = aot_crc_w(crc, g_r32((lo + i) & 0x01FFFFFF));
	return crc;
}
//the end of the run , said once
static void halt()
{
	A.err = true;
	aot_act = 0;
	b_cpu_run = false;
	sched_break();
	fflush(stdout);
}
static bool same(const af_text& t)
{
	return (t.lo & 0x01FFFFFF) + t.bytes <= RAM_SIZE && aot_text_crc(t.lo, t.bytes) == t.crc;
}
bool aot_arm(bool look)
{
	A.skip = 1;
	gmem_fast_ctx();
	if (aot_act == 2)
		return true;
	for (u32 i = 0; i < A.m.ntext && look; i++)
		if (const af_text& t = A.m.text[i]; !same(t))
		{
			printf("aot: the program in ram isn't the file's : function %08X , its code at %08X (%u bytes)\n", A.m.fn[t.fn].pc, t.lo, t.bytes);
			halt();
			return false;
		}
	//(its instructions are there now . 'b .' too)
	for (u32 i = 0; i <= A.wmask; i++)
		if (A.way[i].pc != 1)
			A.way[i].fl = (u16)((A.way[i].fl & ~(AFE_IDLE | AWF_SHUT)) | (g_fetch32(A.way[i].pc) == 0x48000000 || (jit_idle_skip != IDLE_OFF && rgn_idle_len(A.way[i].pc)) ? AFE_IDLE : 0));
	for (u32 i = 0; i <= A.wmask; i++)
		if (A.way[i].pc != 1)
			on_word(A.way[i]);
	if (A.open == 2)
		aot_file_tab(&A.m, (u32)(uintptr_t)A.p, A.tab);
	A.open = 0;
	//the jit's blocks so far go through its places
	rt_flush();
	aot_act = 2;
	if (look)
	{
		aot_mark();
		ngc_log("aot : on at %08X", A.m.info->entry);
	}
	return true;
}
void aot_mark()
{
	for (u32 i = 0; i < A.m.ntext && aot_act == 2; i++)
		gmem_code_mark(A.m.text[i].lo & 0x01FFFFFF, A.m.text[i].bytes);
}
void aot_code_changed(u32 pa, u32 len, const char* who)
{
	if (aot_act != 2 || !len)
		return;
	const u32 lo = pa > A.txmax ? pa - A.txmax : 0;
	const auto at = [](u32 i) {
		return A.m.text[i].lo & 0x01FFFFFF;
	};
	for (const u32 *i = std::lower_bound(A.txt, A.txt + A.m.ntext, lo, [&](u32 k, u32 v) { return at(k) < v; }); i != A.txt + A.m.ntext && at(*i) < pa + len; i++)
		if (const af_text& t = A.m.text[*i]; at(*i) + t.bytes > pa && !same(t))
		{
			printf("aot: %s at %08X changes the code of function %08X (%08X , %u bytes) , pc %08X\n", who, 0x80000000 + pa, A.m.fn[t.fn].pc, t.lo, t.bytes, gc_ctx()->pc);
			halt();
			return;
		}
}
void aot_disarm()
{
	aot_act = aot_act ? 1 : 0;
}
bool aot_armed()
{
	return aot_act == 2;
}
const u8* aot_image()
{
	return A.p;
}
u32 aot_image_at(uintptr_t pc)
{
	return A.p && pc - (uintptr_t)A.p < A.bytes ? aot_pcs_was(A.pcs, (u32)(pc - (uintptr_t)A.p)) : AF_NONE;
}
const aot_pcs* aot_pieces()
{
	return &A.pcs;
}

//---- load ----
template<typename T>
static T* room(u32 n)
{
	T* p = (T*)calloc(n + 1, sizeof(T));
	verify(p != 0);
	return p;
}
static void drop()
{
	free(A.rng);
	free(A.sat);
	free(A.sfn);
	free(A.way);
	free(A.txt);
	aot_pcs_free(A.pcs);
	free(A.met);
	free(A.cnt);
	free(N.t);
	memset((void*)&N, 0, sizeof(N));
	if (A.tabm)
		munmap(A.tabm, A.tabn);
	if (A.on[0])
		munmap(A.on[0], A.onb);
	memset((void*)&A, 0, sizeof(A));
	none.clear();
}
static u32 get(u32 at)
{
	u32 w;
	memcpy(&w, A.p + at, 4);
	return w;
}
bool aot_start(const aot_mod* m, char* err, u32 cap)
{
	aot_stop();
	const af_info& I = *m->info;
	if (!rt_ready())
	{
		snprintf(err, cap, "no translated code here");
		return false;
	}
	if (NGC_JIT_A32 && gmem_ea_mask() != 0x80000000u)
	{
		snprintf(err, cap, "its code needs the 2 gb window (%u mb)", gmem_window_size() >> 20);
		return false;
	}
	//its code and the veneers | the pieces (all of them have room if they fit into what they may take) | the stubs
	const u32 n = I.image, from = aot_file_room(m), stubs = AP_HEAD + aot_met_max * AP_SLOT, most = rt_reserve_max();
	//(--aot-side-room : no more than that . else what the jit can spare , it isn't worth starting w/ next to nothing)
	const u32 spare = std::max(most > from + stubs + 64 ? most - from - stubs - 64 : 0, AOT_SIDE_MIN);
	const u32 hi = from + std::min(aot_pcs_all(m), gc_cfg.aot_side_room ? gc_cfg.aot_side_room : spare);
	const u32 sb = (hi + 63) & ~63u, all = sb + stubs;
	if (!rt_reserve(all))
	{
		snprintf(err, cap, "%u kb of code , the jit has to keep %u of %u", all >> 10, RT_AOT_LEFT >> 10, (RT_TCB_SIZE - rt.stub_end) >> 10);
		return false;
	}
	memset((void*)&A, 0, sizeof(A));
	none.clear();
	memset(&aot_n, 0, sizeof(aot_n));
	if (gc_cfg.aot_count)
		N.t = room<a_cnt>(ACN_HASH);
	A.m = *m;
	A.p = rt.tcb + rt.aot_lo;
	A.n = n;
	A.bytes = all;
	A.sb = sb;
	A.met = room<a_met>(aot_met_max);
	A.cnt = room<u32>(2 * aot_met_max);
	if (I.text_n)
	{
		//at a multiple of 1 mb (AFR_TAB)
		const u64 al = 1 << 20;
		A.tabn = (u64)I.text_n * 4 + al;
		A.tabm = mmap(0, A.tabn, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		if (A.tabm == MAP_FAILED)
		{
			A.tabm = 0;
			aot_stop();
			snprintf(err, cap, "no memory for the table of pointers");
			return false;
		}
		A.tab = (u32*)(((uintptr_t)A.tabm + al - 1) & ~(uintptr_t)(al - 1));
	}
	if (!aot_file_place(m, A.p, (u32)(uintptr_t)A.p, (u32)(uintptr_t)A.tab, 0, err, cap))
	{
		aot_stop();
		return false;
	}
	aot_pcs_init(A.pcs, m, A.p, (u32)(uintptr_t)A.p, (u32)(uintptr_t)A.tab, 0, hi);
	if (I.text_n)
	{
		aot_file_tab(m, (u32)(uintptr_t)A.p, A.tab);
		//calli : cmp ip , #lim
		for (u32 at = I.calli; at < I.calli + 32 && !A.lim; at += 4)
			if (const u32 w = get(at); w >> 12 == 0xE35C0)
				A.lim = at, A.limw = w;
		if (!A.lim)
		{
			aot_stop();
			snprintf(err, cap, "calli has no test of its range");
			return false;
		}
	}
	if (gc_cfg.aot_check)
	{
		if (!aot_file_check(m, A.p, (u32)(uintptr_t)A.p, (u32)(uintptr_t)A.tab, 0, I.text_n ? A.tab : 0, err, cap))
		{
			aot_stop();
			return false;
		}
		printf("aot: checked in memory : %u bytes at %p , %u relocations in all , %u words of the table\n", I.cold, A.p, m->nrel, I.text_n);
	}
	A.rng = room<a_rng>(2 * m->nfn);
	for (u32 i = 0; i < m->nfn; i++)
	{
		const af_fn& f = m->fn[i];
		if (f.len)
			A.rng[A.nrng++] = { f.at, f.at + f.len, i };
		if (f.clen)
			A.rng[A.nrng++] = { f.cat, f.cat + f.clen, i };
		//(a side block's : bring)
		if (f.at >= I.cold)
			continue;
		if (f.len)
			rt_perfmap_line(A.p + f.at, f.len, "aot", f.pc);
		if (f.clen)
			rt_perfmap_line(A.p + f.cat, f.clen, "aotc", f.pc);
	}
	std::sort(A.rng, A.rng + A.nrng, [](const a_rng& a, const a_rng& b) { return a.lo < b.lo; });
	A.sat = room<u32>(n / A_SB + 2);
	A.sfn = room<u32>(m->nsite);
	for (u32 i = 0, b = 0, r = 0; i <= m->nsite; i++)
	{
		const u32 at = i < m->nsite ? site_at(&m->site[i]) : ~0u;
		while (b < n / A_SB + 2 && b * A_SB <= at)
			A.sat[b++] = i;
		if (i == m->nsite)
			break;
		//(a site is the return address : its bl is in the function)
		while (r < A.nrng && A.rng[r].hi <= at - 4)
			r++;
		A.sfn[i] = r < A.nrng && at - 4 >= A.rng[r].lo ? A.rng[r].fn : AF_NONE;
	}
	A.wmask = 63;
	while (A.wmask < 2 * m->nent)
		A.wmask = 2 * A.wmask + 1;
	A.way = room<a_way>(A.wmask);
	for (u32 i = 0; i <= A.wmask; i++)
		A.way[i].pc = 1;
	for (u32 i = 0; i < m->nent; i++)
	{
		u32 k = wh(m->ent[i].gpc);
		while (A.way[k].pc != 1)
			k = (k + 1) & A.wmask;
		const u32 at = (m->ent[i].a & 0xFFFFFF) << 2;
		A.way[k] = { m->ent[i].gpc, at, at < I.cold ? at : AF_NONE, (u8)(m->ent[i].a >> 24) };
	}
	if (m->nent)
	{
		u32 hi = 0;
		A.onlo = ~0u;
		for (u32 i = 0; i < m->nent; i++)
		{
			A.onlo = std::min(A.onlo, m->ent[i].gpc);
			hi = std::max(hi, m->ent[i].gpc + 4);
		}
		A.onn = hi - A.onlo;
		A.onb = 2ull * A.onn;
		void* const p = mmap(0, A.onb, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		if (p == MAP_FAILED)
		{
			aot_stop();
			snprintf(err, cap, "no memory for the table of ways in");
			return false;
		}
		A.on[0] = (u32*)p;
		A.on[1] = A.on[0] + A.onn / 4;
	}
	A.txt = room<u32>(m->ntext);
	for (u32 i = 0; i < m->ntext; i++)
	{
		A.txt[i] = i;
		A.txmax = std::max(A.txmax, m->text[i].bytes);
	}
	std::sort(A.txt, A.txt + m->ntext, [&](u32 a, u32 b) { return (m->text[a].lo & 0x01FFFFFF) < (m->text[b].lo & 0x01FFFFFF); });
	__builtin___clear_cache((char*)A.p, (char*)A.p + from);
	rt_tcb_trap(rt.aot_lo + sb, rt.aot_lo + all);
#if NGC_JIT_A32
	cbuf c;
	cb_init(c, A.p + sb, AP_HEAD, (uintptr_t)A.p + sb);
	ap_common(c, (u32)(uintptr_t)aot_c_met);
	verify(!c.oflow);
	rt_perfmap_line(A.p + sb, all - sb, "aotp", 0);
#endif
	__builtin___clear_cache((char*)A.p + sb, (char*)A.p + all);
	aot_act = 1;
	return true;
}
void aot_stop()
{
	aot_act = 0;
	if (!A.p)
		return;
	drop();
	rt_reserve(0);
}

//---- faults ----
const aot_flt_at* aot_fault_at(uintptr_t pc)
{
	static aot_flt_at r;
	const u32 at = aot_image_at(pc), k = at < A.n ? fn_at(at) : AF_NONE;
	if (k == AF_NONE || !A.m.nflt)
		return 0;
	u32 ofs[2];
	memcpy(ofs, A.m.flt + 4 * k, 8);
	const u8 *p = A.m.flt + ofs[0], *const e = A.m.flt + ofs[1];
	aot_fltr x = { A.m.fn[k].at, A.m.fn[k].pc, 0, 0, 0, {}, false };
	while (p < e && aot_flt_next(p, e, x) && x.at <= at)
	{
		if (x.at != at)
			continue;
		r = { x.gpc, x.rem, x.pos, x.go, (x.ord[0] | x.ord[1] | x.ord[2] | x.ord[3]) != 0, {}, x.said };
		for (u32 i = 0; i < 8; i++)
			r.w[i] = x.ord[i / 2] >> (i & 1) * 4 & 15;
		return &r;
	}
	return 0;
}
static uintptr_t flt_pc;
uintptr_t aot_on_fault(uintptr_t pc, uintptr_t addr)
{
	if (!A.p || pc - (uintptr_t)A.p >= A.bytes)
		return 0;
	if (!aot_fault_at(pc))
	{
		char t[160];
		const u32 at = aot_image_at(pc), k = at < A.n ? fn_at(at) : AF_NONE;
		const int n = snprintf(t, sizeof(t), "aot: a fault nobody has written down : image + %X , function %08X , host address %llX\n", at, k == AF_NONE ? 0 : A.m.fn[k].pc, (unsigned long long)addr);
		if (write(1, t, (size_t)n) != n)
			_exit(4);
		_exit(3);
	}
	flt_pc = pc;
	return (uintptr_t)A.p + A.m.info->fault;
}
//the guest address of n bytes at host address h : the window dropped its top bits , only one segment has anything there but ram
//(rt_fault.cpp hp_ea)
static u32 ea_of(u32 h, u32 n)
{
	const u32 m = gmem_ea_mask(), w = ((u32)(uintptr_t)mem_base + 4 - h - n) & ~m;
	return w & (m == 0x80000000u ? 0x40000000u : 0x20000000u) ? w | m : w;
}
//no way on
[[noreturn]] static void no_way(const char* f, ...)
{
	char t[256];
	va_list v;
	va_start(v, f);
	vsnprintf(t, sizeof(t), f, v);
	va_end(v);
	if (aot_wrong_fn)
		aot_wrong_fn(t);
	printf("%s", t);
	fflush(stdout);
	_exit(3);
}
//access a of record s w/ the registers in frame , its guest address
static u32 access(u8* frame, const ap_acc& a, const aot_flt_at& s)
{
	an_regs& R = *(an_regs*)frame;
	gc_context* c = gc_ctx();
	//(as it was in front of what the stub took , a word for where to go on on top of it)
	R.r[A_SP] = (u32)(uintptr_t)(frame + sizeof(an_regs) + 8);
	const u32 o = a.x ? R.r[a.rm] << a.sh : a.imm, at = a.up ? R.r[a.rn] + o : R.r[a.rn] - o;
	const s32 dc = (s32)R.r[A32_DC];
	c->scyc = aot_dcref - (u64)(s64)dc - (u64)(s64)s.rem;
	c->pc = s.gpc;
	c->npc = s.gpc + 4;
	c->exc_taken = 0;
	const u32 ea = ea_of(at + a.n * (a.k - 1), a.n);
	if (s.said)
		aot_said_ram(ea, s.said);
	bool pipe = false;
	for (u32 i = 0; i < a.k && !a.ld; i++)
		pipe |= gp_is(ea + a.n * i);
	//the pipe as the guest has it
	u32 st = 0;
	if (s.pos != 0xFF)
	{
		c->gp_fill = R.r[A32_BASE] - R.r[s.pos] + s.go;
		gp_hold_in(pipe);
	}
	else if (s.go)
		st = gp_mid_in(c, s.go, pipe);
	//word by word , in the guest's order : the highest host address is its first
	for (u32 i = 0; i < a.k; i++)
	{
		const u32 q = s.ord ? s.w[i & 7] : i, h = a.k - 1 - q;
		u8* const v = a.fp ? (u8*)R.d + 4 * (a.r + h) : (u8*)&R.r[a.r + h];
		u64 x[3] = { ea + a.n * q, 0, 0 }, r[2] = { 0, 0 };
		if (a.ld)
		{
			(a.n == 1 ? ev_ld8 : a.n == 2 ? ev_ld16
			                              : ev_ld32)(r, x, 0);
			const u32 y = !a.sx ? (u32)r[0] : a.n == 1 ? (u32)(s32)(s8)r[0]
			                                           : (u32)(s32)(s16)r[0];
			memcpy(v, &y, 4);
			if (a.dup)
				memcpy(v + 4, &y, 4);
		}
		else
		{
			u32 y;
			memcpy(&y, v, 4);
			x[1] = a.n == 1 ? (u8)y : a.n == 2 ? (u16)y
			                                   : y;
			(a.n == 1 ? ev_st8 : a.n == 2 ? ev_st16
			                              : ev_st32)(r, x, 0);
		}
	}
	if (s.pos != 0xFF)
		gp_hold_out(pipe);
	else if (st)
		gp_mid_out(c, st, s.go, pipe);
	if (c->exc_taken)
		no_way("aot: an exception out of an access at %08X (%08X)\n", s.gpc, ea);
	R.r[A32_DC] = (u32)aot_clk_out(s.rem);
	return ea;
}
static void went(a_met& x, u32 ea)
{
	if (mem_ram_pa(ea, x.a.n) != 0xFFFFFFFF)
		x.ram++;
	else
	{
		const bool any = x.n != x.ram;
		x.many |= any && x.ea != ea;
		x.ea = any ? x.ea : ea;
	}
	x.last = ea;
	x.n++;
}
//what its stub counted since C was there last
static void met_count(u32 i)
{
	u32* const w = A.cnt + 2 * i;
	for (u32 k = 0; k < 2; k++)
	{
		A.met[i].on[k] += w[k];
		w[k] = 0;
	}
}
//from the fault stub : the access , and its instruction is a branch from now on (never one that has to be ram : access() didn't come
//back)
uintptr_t aot_c_fault(u8* frame)
{
	const u32 at = (u32)(flt_pc - (uintptr_t)A.p), w = get(at);
	const ap_acc a = ap_decode(w);
	//(a number only a pld wants : none from now on)
	if (const aot_flt_at* s = aot_fault_at(flt_pc); s->said == AFL_AHEAD)
	{
		verify(a.ok && a.ld && !a.fp && a.k == 1 && a.r == A32_IP);
		((an_regs*)frame)->r[a.r] = 0;
#if NGC_JIT_A32
		const u32 m = aot_ahead_0(w);
		memcpy(A.p + at, &m, 4);
		__builtin___clear_cache((char*)A.p + at, (char*)A.p + at + 4);
		none.push_back({ at, w, 0 });
#endif
		aot_n.faults++;
		return flt_pc + 4;
	}
	a_met& x = A.met[A.nmet];
	memset((void*)&x, 0, sizeof(x));
	x.s = *aot_fault_at(flt_pc);
	x.at = at;
	x.w = w;
	x.a = a;
	if (!a.ok)
		no_way("aot: a fault by %08X at image + %X , guest pc %08X : no such access\n", w, aot_image_at(flt_pc), x.s.gpc);
	aot_n.faults++;
	const u32 ea = access(frame, a, x.s);
	went(x, ea);
#if NGC_JIT_A32
	if (A.nmet == aot_met_max)
		no_way("aot: %u accesses that aren't ram have a stub each , there is no room for one more : access %08X mixed\n", A.nmet, x.s.gpc);
	const u32 o = A.sb + AP_HEAD + A.nmet * AP_SLOT;
	const uintptr_t p = (uintptr_t)A.p;
	const ap_site s = { w, (u32)(p + at + 4), (u32)(p + A.sb), x.s.pos == 0xFF && !x.s.go, !a.ld && gp_is(ea), N.t != 0, ap_dead(A.p + at + 4, A.p + (at < A.m.info->cold ? A.m.info->cold : A.pcs.end), A.p + A.sb), (u32)(uintptr_t)(A.cnt + 2 * A.nmet) };
	cbuf c;
	cb_init(c, A.p + o, AP_SLOT, p + o);
	if (!ap_stub(c, a, s))
		no_way("aot: no stub for %08X at image + %X , guest pc %08X\n", w, aot_image_at(flt_pc), x.s.gpc);
	__builtin___clear_cache((char*)A.p + o, (char*)A.p + o + AP_SLOT);
	cb_init(c, A.p + at, 4, p + at);
	verify(a_b(c, p + o));
	__builtin___clear_cache((char*)A.p + at, (char*)A.p + at + 4);
	A.nmet++;
#endif
	return flt_pc + 4;
}
//from a stub (ret : in there)
void aot_c_met(u8* frame, uintptr_t ret)
{
	const u32 i = (u32)(ret - (uintptr_t)A.p - A.sb - AP_HEAD) / AP_SLOT;
	a_met& x = A.met[i];
	verify(i < A.nmet);
	met_count(i);
	aot_n.met++;
	went(x, access(frame, x.a, x.s));
}

//---- what it counted ----
static const char* const kLeft[AOL_COUNT + 1] = { "call", "pointer", "return", "exit", "time", "exception", "room", "jit" };
static const char* const kNext[ACN_JIT + AOJ_COUNT] = { "function", "place", "side", "handler", "fp_off", "mode", "no_way", "interp" };
//one guest instruction may be there more than once (copies of a function) : together , the most first . the stubs' numbers are gone then
static void met_sort()
{
	const auto all = [](const a_met& a) {
		return a.n + a.on[0] + a.on[1];
	};
	for (u32 i = 0; i < A.nmet; i++)
	{
		met_count(i);
		a_met& a = A.met[i];
		for (u32 j = 0; j < i && a.n; j++)
			if (a_met& b = A.met[j]; b.n && b.s.gpc == a.s.gpc)
			{
				const bool ha = a.n != a.ram, hb = b.n != b.ram;
				b.many |= a.many || (ha && hb && a.ea != b.ea);
				b.ea = hb ? b.ea : a.ea;
				b.last = a.last;
				b.ram += a.ram;
				b.n += a.n;
				b.on[0] += a.on[0];
				b.on[1] += a.on[1];
				a.n = a.on[0] = a.on[1] = 0;
			}
	}
	std::sort(A.met, A.met + A.nmet, [&](const a_met& a, const a_met& b) { return all(a) != all(b) ? all(a) > all(b) : a.s.gpc < b.s.gpc; });
}
//--aot-check , once more behind the run : the image but for the words that are branches now , and those are
static bool met_check()
{
#if NGC_JIT_A32
	pointers(false);
#endif
	std::vector<aot_pword> w;
	for (u32 i = 0; i < A.nmet; i++)
		w.push_back({ A.met[i].at, A.met[i].w, (u32)(uintptr_t)A.p + A.sb + AP_HEAD + i * AP_SLOT });
	w.insert(w.end(), none.begin(), none.end());
	std::sort(w.begin(), w.end(), [](const aot_pword& a, const aot_pword& b) { return a.at < b.at; });
	//(by offset : what was there from the start , then the pieces as they lie)
	const aot_pword *p = w.data(), *const e = p + w.size();
	const auto upto = [&](u32 to) {
		const aot_pword* const q = p;
		while (p < e && p->at < to)
			p++;
		return (u32)(p - q);
	};
	char err[256];
	const u32 k = upto(A.pcs.lo);
	//(the ways in that were closed : the table has the way out for those , the file their code)
	const af_info& I = *A.m.info;
	const u32 at = (u32)(uintptr_t)A.p;
	std::vector<u32> tab(A.tab, A.tab + I.text_n);
	for (u32 i = 0; i <= A.wmask; i++)
	{
		const a_way& x = A.way[i];
		const u32 n = (x.pc - I.text_lo) / 4;
		if (x.pc == 1 || (x.fl & (AWF_SHUT | AFE_STD | AFE_NOCALL)) != (AWF_SHUT | AFE_STD) || n >= I.text_n)
			continue;
		if (tab[n] != at + I.miss)
		{
			printf("aot: in memory : the table has %08X for %08X , a way in that is closed\n", tab[n], x.pc);
			return false;
		}
		tab[n] = at + x.at;
	}
	bool ok = aot_file_check(&A.m, A.p, at, (u32)(uintptr_t)A.tab, 0, I.text_n ? tab.data() : 0, err, sizeof(err), p - k, k);
	for (u32 i = 0; i < A.pcs.n && ok; i++)
	{
		const u32 q = upto(i + 1 < A.pcs.n ? A.pcs.to[A.pcs.ord[i + 1]] : ~0u);
		ok = aot_pcs_check(A.pcs, A.pcs.ord[i], err, sizeof(err), p - q, q);
	}
	if (!ok)
	{
		printf("aot: %s\n", err);
		return false;
	}
	printf("aot: checked in memory after the run : %u words are branches to stubs now , %u of them in pieces , the others the file's\n", A.nmet, (u32)std::count_if(A.met, A.met + A.nmet, [](const a_met& a) { return a.at >= A.pcs.lo; }));
	if (!none.empty())
		printf("aot: .. and %zu loads of a number further on are 0 now\n", none.size());
	return true;
}
//FILE : x KIND FROM SIDE TO NEXT N , a way round the dispatcher ; access .. , a config's lines for what wasn't ram
static bool cnt_out()
{
	FILE* const f = fopen(gc_cfg.aot_count, "w");
	if (!f)
	{
		printf("aot: --aot-count : %s can't be written\n", gc_cfg.aot_count);
		return false;
	}
	std::sort(N.t, N.t + ACN_HASH, [](const a_cnt& a, const a_cnt& b) { return a.n != b.n ? a.n > b.n : a.from != b.from ? a.from < b.from
		                                                                                                                 : a.to < b.to; });
	u64 k[AOL_COUNT + 1][ACN_JIT + AOJ_COUNT] = {}, all = 0;
	for (u32 i = 0; i < N.used; i++)
	{
		const a_cnt& x = N.t[i];
		fprintf(f, "x %s %08X %c %08X %s %llu\n", kLeft[x.kind], x.from, x.side ? 's' : 'h', x.to, kNext[x.next], (unsigned long long)x.n);
		k[x.kind][x.next] += x.n;
		all += x.n;
	}
	printf("aot: %llu ways round the dispatcher , from , to :", (unsigned long long)all);
	for (u32 j = 0; j < ACN_JIT + AOJ_COUNT; j++)
		printf(" %9s", kNext[j]);
	printf("\n");
	for (u32 i = 0; i <= AOL_COUNT; i++)
	{
		printf("aot: %52s", kLeft[i]);
		for (u32 j = 0; j < ACN_JIT + AOJ_COUNT; j++)
			printf(" %9llu", (unsigned long long)k[i][j]);
		printf("\n");
	}
	if (N.more)
		printf("aot: %llu more at more places than are counted\n", (unsigned long long)N.more);
	for (u32 i = 0; i < A.nmet && A.met[i].n; i++)
	{
		const a_met& a = A.met[i];
		char t[32], l[96];
		if (a.ram)
			snprintf(l, sizeof(l), "access %08X mixed", a.s.gpc);
		else if (a.many)
			snprintf(l, sizeof(l), "access %08X mmio", a.s.gpc);
		else
			snprintf(l, sizeof(l), "access %08X mmio %s", a.s.gpc, aot_reg_name(a.ea, t, sizeof(t)));
		fprintf(f, "%s\t# %s , %llu times", l, a.a.ld ? "load" : "store", (unsigned long long)a.n);
		if (a.ram)
			fprintf(f, " , ram %llu since the first of %08X%s", (unsigned long long)a.ram, a.ea, a.many ? " .." : "");
		else if (a.many)
			fprintf(f, " , %08X ..", a.ea);
		fprintf(f, "\n");
	}
	fclose(f);
	return true;
}
bool aot_say()
{
	if (!A.p)
		return true;
	const auto n = [](u64 v) {
		return (unsigned long long)v;
	};
	if (!A.ran)
	{
		printf("aot: the program never came to %08X , nothing of the file ran\n", A.m.info->entry);
		return false;
	}
	u64 all = aot_n.cyc;
	for (u32 i = 0; i < AOJ_COUNT; i++)
		all += aot_n.jc[i];
	const auto pc = [&](u64 v) {
		return all ? 100.0 * (f64)v / (f64)all : 0.0;
	};
	printf("aot: jit->aot : standard %llu , place %llu\n", n(aot_n.in[0]), n(aot_n.in[1]));
	printf("aot: aot->jit : call %llu , pointer %llu , return %llu , exit %llu , time %llu , exception %llu , room %llu\n", n(aot_n.out[AOL_CALL]), n(aot_n.out[AOL_PTR]), n(aot_n.out[AOL_RET]), n(aot_n.out[AOL_EXIT]), n(aot_n.out[AOL_TIME]), n(aot_n.out[AOL_EXC]), n(aot_n.out[AOL_ROOM]));
	printf("aot: guest cycles in the aot %llu (%.2f %%) , the jit %llu (%.2f %%)\n", n(aot_n.cyc), pc(aot_n.cyc), n(all - aot_n.cyc), pc(all - aot_n.cyc));
	static const char* const jn[AOJ_COUNT] = { "interrupt handlers", "msr[fp] off", "another mode", "no way in", "the interpreter" };
	for (u32 i = 0; i < AOJ_COUNT; i++)
		if (aot_n.jn[i])
			printf("aot:   %s : %llu times , %llu cycles (%.2f %%)\n", jn[i], n(aot_n.jn[i]), n(aot_n.jc[i]), pc(aot_n.jc[i]));
	printf("aot: loaded at the start %u bytes of %u ; %llu side entries on their first use : %llu pieces of %u , %llu bytes (%u of %u kb used) , %.1f us each , %.1f the most , %.2f ms\n", A.m.info->cold, A.m.info->image, n(aot_n.pfirst), n(aot_n.pcs), A.m.nwait, n(aot_n.pbytes), (A.pcs.end - A.pcs.lo + 1023) >> 10, (A.pcs.hi - A.pcs.lo + 1023) >> 10, aot_n.pfirst ? (f64)aot_n.pns / 1000 / (f64)aot_n.pfirst : 0.0, (f64)aot_n.pmax / 1000, (f64)aot_n.pns / 1e6);
	const u64* const w = an_st.why;
	printf("aot: slices : %u by the stub alone , events and slices by C %llu : an event %llu , idle loops %llu , a stop or code written to %llu , interrupts %llu , the pipe %llu , else %llu\n", gc_ctx()->AN_SLICES, n(an_st.time), n(w[ANLW_EVENT]), n(w[ANLW_IDLE]), n(w[ANLW_WANT]), n(w[ANLW_IRQ]), n(w[ANLW_PIPE]), n(w[ANLW_REST]));
	if (aot_n.oshut)
		printf("aot: code that isn't the program's since cycle %llu , the first at %08X : %llu ways into functions whose callers were all known are the jit's since then\n", n(aot_n.ocyc), A.opc, n(aot_n.oshut));
	if (aot_n.nofp)
		printf("aot: entered w/ msr[fp] off , w/o a float in it : %llu\n", n(aot_n.nofp));
	if (gc_cfg.aot_fp_on)
		printf("aot: --aot-fp-on : %llu times in code w/ floats while msr[fp] was off . not what the console does , for measuring only\n", n(aot_n.fpon));
	if (aot_n.again || aot_n.noplace)
		printf("aot: left where it was entered %llu , back from an interrupt to no place %llu\n", n(aot_n.again), n(aot_n.noplace));
	if (gc_cfg.aot_check && !A.err && !met_check())
		return false;
	if (A.nmet)
	{
		const u32 k = A.nmet;
		met_sort();
		u64 on[2] = { 0, 0 };
		for (u32 i = 0; i < k; i++)
			for (u32 q = 0; q < 2; q++)
				on[q] += A.met[i].on[q];
		printf("aot: %u accesses met something else than ram and have a stub now (room for %u) : by a fault %llu , by C %llu , straight to the pipe %llu , to ram %llu\n", k, aot_met_max, n(aot_n.faults), n(aot_n.met), n(on[0]), n(on[1]));
		for (u32 i = 0; i < k && i < 16 && A.met[i].n; i++)
			printf("aot:   %08X : %llu , by C %llu , %08X the last\n", A.met[i].s.gpc, n(A.met[i].n + A.met[i].on[0] + A.met[i].on[1]), n(A.met[i].n), A.met[i].last);
	}
	if (N.t && !cnt_out())
		return false;
	return !A.err;
}
