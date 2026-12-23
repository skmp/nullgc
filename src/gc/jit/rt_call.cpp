//rt : the call records (rt.h) , host independent : the record an evcall / interp site gets , which C side it calls ,
//and that C side (rt_c_ev , rt_c_evt , rt_c_call , the per op copies kRtEv) . owner : rt module
//
//the C side takes a host register per operand (rt_word : u64 on x86-64 , u32 on A32 , the values are zero extended
//to their types either way) and the record index ; time / pc per the record , the eval or the interpreter handler ,
//the result masked to the node's type . rt_c_ev : pure , rt_c_evt : timed (loads , stores) , rt_c_call : may leave
//the block (exception : refunded , ctx.pc = npc ; smc : the rest of the guest block ran on the interpreter) , the
//site then goes on at stub_cont
#include "rt.h"
#include "irint.h"
#include "gc/gc_context.h"
#include "gc/mem/gmem.h"
#include "gc/mem/gpipe.h"
#include "gc/mmio.h"
#include "gc/gekko/cpu_ops.h"

#if NGC_JIT_HOST

extern bool int_stop_on_self_branch;
extern bool int_exact_events;

//---- records ----
static rt_rec* rec_new(rt_bld& b, u32 gi, u32 rem)
{
	if (rt.nrec >= RT_MAXREC)
	{
		b.bad = 1;
		return 0;
	}
	rt_rec& r = rt.rec[rt.nrec];
	memset(&r, 0, sizeof(r));
	const nfn& f = *b.f;
	r.blk = b.blk;
	r.gi = (u16)gi;
	r.rem = (u16)rem;
	if (gi < f.ng)
	{
		r.gpc = f.g[gi].gpc;
		r.word = f.g[gi].word;
		r.gop = f.g[gi].gop;
		r.ofs = f.g[gi].ofs;
	}
	return &r;
}

rt_rec* rt_rec_ev(rt_bld& b, u32 op, u32 aux, u32 ty, u32 gi, u32 rem)
{
	const op_info& o = kOps[op];
	rt_rec* r = o.eval ? rec_new(b, gi, rem) : 0;
	if (!r)
	{
		b.bad = 1;
		return 0;
	}
	r->ev = o.eval;
	r->aux = aux;
	//as irint : the operands masked to the op's types , the missing ones 0 , the result to the node's type
	r->rm = ty_mask(ty, ~0ull);
	for (u32 j = 0; j < 3; j++)
		r->am[j] = j < o.na ? ty_mask(o.at[j] == T_ANY ? ty : o.at[j], ~0ull) : 0;
	bool g = gi < b.f->ng;
	if ((o.fl & (OF_TIME | OF_MEMR | OF_MEMW | OF_CALL)) && g)
		r->fl |= RR_TIME;
	if (o.fl & OF_TRAP)
		r->fl |= RR_TRAP;
	if ((o.fl & OF_MEMW) && (o.fl & OF_SYNC) && o.nr == 0 && g)
	{
		//the smc check needs the context canonical after the op : sync ops w/o results (dcbz) . a plain store
		//isn't a sync site (its dirty slots may be in host registers , P2 has no smaps there) , see rt.h
		u32 n = op == OP_dcbz ? 32 : 0;
		r->fl |= RR_MEMW | (n ? RR_EA : 0);
		r->ea_n = (u8)n;
	}
	return r;
}

rt_rec* rt_rec_interp(rt_bld& b, u32 gi, u32 rem)
{
	rt_rec* r = gi < b.f->ng ? rec_new(b, gi, rem) : 0;
	if (!r)
	{
		b.bad = 1;
		return 0;
	}
	r->fl = RR_INTERP | RR_TIME | RR_TRAP;
	if (gisa::ud(r->gop, r->word).def.xs & gisa::XS_MEM)
		r->fl |= RR_MEMW;
	return r;
}

//per op copies of rt_c_ev / rt_c_evt calling the eval directly (an indirect call shared by every op predicts badly)
struct rt_evfns
{
	rt_word (*ev)(rt_word, rt_word, rt_word, u32);
	rt_word (*evt)(rt_word, rt_word, rt_word, u32);
};
extern const rt_evfns kRtEv[OP_COUNT - OP_M_FIRST];

u32 rt_call_kind(const rt_rec& r)
{
	if (r.fl & (RR_TRAP | RR_MEMW | RR_INTERP))
		return 2;
	return (r.fl & RR_TIME) ? 1 : 0;
}

const void* rt_call_fn(u32 op, u32 k)
{
	static const void* const fn[3] = { (const void*)rt_c_ev, (const void*)rt_c_evt, (const void*)rt_c_call };
	if (k < 2 && op >= OP_M_FIRST && op < OP_COUNT && kRtEv[op - OP_M_FIRST].ev && !rt.generic)
		return k ? (const void*)kRtEv[op - OP_M_FIRST].evt : (const void*)kRtEv[op - OP_M_FIRST].ev;
	return fn[k];
}

//---- the C side ----
//a store into the running block's later guest words (the rest of its guest block , as compiled)
static bool smc_hit(const rt_rec& r, u64 a0)
{
	const jblock& b = rt.blk[r.blk];
	u32 from = r.gi + 1u, to = r.gi + (u32)r.rem;
	if (from >= to || to > b.ng)
		return false;
	if (r.fl & RR_EA)
	{
		u32 n = r.ea_n;
		u32 ea = (u32)a0 & (n == 32 ? ~31u : ~0u);
		u32 pa = mem_ram_pa(ea, n);
		u32 lo = (u32)(rt.wd[b.w0 + from] >> 32), hi = (u32)(rt.wd[b.w0 + to - 1] >> 32) + 4;
		if (pa == 0xFFFFFFFF || pa + n <= lo || pa >= hi)
			return false;
	}
	return !rt_words_same(b, from, to);
}

//the rest of the guest block after insn r (it ran) by the interpreter , its loop body (irint_interp_blk)
static void smc_rest(const rt_rec& r)
{
	gc_context* c = gc_ctx();
	rt_st.smc++;
	rt_retire(r.blk);
	u32 ek = EK_FIXED;
	c->pc = r.gpc + 4;
	c->scyc += 1;
	c->ileft = (u8)(int_exact_events ? 0 : GISA_BLK_CAP - (r.ofs + 1));
	while (c->ileft)
	{
		u32 op = g_fetch32(c->pc);
		if (op == 0x48000000)
		{
			if (int_stop_on_self_branch)
			{
				ek = EK_STOPB;
				break;
			}
			c->npc = c->pc;
			c->scyc += 1;
			break;
		}
		c->npc = c->pc + 4;
		cpu_op_table[gisa::decode(op)](op);
		c->pc = c->npc;
		c->scyc += 1;
		c->ileft--;
	}
	c->npc = c->pc;
	rt_set_end(c->scyc);
	rt.pend = ek;
}

//the block end is now `end` (rt_set_end , inline for the hot calls)
static INLINE void set_end(gc_context* c, u64 end)
{
	s64 d = (s64)(c->snext - end);
	if (d > 0x3FFFFFFF)
		d = 0x3FFFFFFF;
	else if (d < -0x3FFFFFFF)
		d = -0x3FFFFFFF;
	c->dc = (s32)d;
	rt.dcref = end + (u64)d;
}

//(the evals take arrays : no stack protector on these , they are hot and leaf-ish)
#if defined(__has_attribute)
#if __has_attribute(no_stack_protector)
#define RT_NOSP __attribute__((no_stack_protector))
#endif
#endif
#ifndef RT_NOSP
#define RT_NOSP
#endif

RT_NOSP rt_word rt_c_ev(rt_word a0, rt_word a1, rt_word a2, u32 idx)
{
	const rt_rec& r = rt.rec[idx];
	u64 a[3] = { a0 & r.am[0], a1 & r.am[1], a2 & r.am[2] };
	u64 v[2] = { 0, 0 };
	r.ev(v, a, r.aux);
	return (rt_word)(v[0] & r.rm);
}

RT_NOSP rt_word rt_c_evt(rt_word a0, rt_word a1, rt_word a2, u32 idx)
{
	const rt_rec& r = rt.rec[idx];
	gc_context* c = gc_ctx();
	c->scyc = rt.dcref - (u64)(s64)c->dc - r.rem;
	c->pc = r.gpc;
	c->npc = r.gpc + 4;
	u64 a[3] = { a0 & r.am[0], a1 & r.am[1], a2 & r.am[2] };
	u64 v[2] = { 0, 0 };
	r.ev(v, a, r.aux);
	set_end(c, c->scyc + r.rem);
	return (rt_word)(v[0] & r.rm);
}

template<ev_fn* E>
RT_NOSP static rt_word ev_t(rt_word a0, rt_word a1, rt_word a2, u32 idx)
{
	const rt_rec& r = rt.rec[idx];
	u64 a[3] = { a0 & r.am[0], a1 & r.am[1], a2 & r.am[2] };
	u64 v[2] = { 0, 0 };
	E(v, a, r.aux);
	return (rt_word)(v[0] & r.rm);
}
template<ev_fn* E>
RT_NOSP static rt_word evt_t(rt_word a0, rt_word a1, rt_word a2, u32 idx)
{
	const rt_rec& r = rt.rec[idx];
	gc_context* c = gc_ctx();
	c->scyc = rt.dcref - (u64)(s64)c->dc - r.rem;
	c->pc = r.gpc;
	c->npc = r.gpc + 4;
	u64 a[3] = { a0 & r.am[0], a1 & r.am[1], a2 & r.am[2] };
	u64 v[2] = { 0, 0 };
	E(v, a, r.aux);
	set_end(c, c->scyc + r.rem);
	return (rt_word)(v[0] & r.rm);
}
//ev_none : none (as kOps , nir.cpp)
template<ev_fn* E>
struct rt_evp
{
	static constexpr rt_evfns fns = { ev_t<E>, evt_t<E> };
};
template<>
struct rt_evp<ev_none>
{
	static constexpr rt_evfns fns = { nullptr, nullptr };
};

//ram loads / stores : only mmio sees time , pc , npc (and the block end) , ram goes straight to guest memory (0xC
//through evt_t w/ two views , gmem_fast)
//(as ReadMem* / WriteMem* , cpu stores don't mark code dirty) , the rest through evt_t . K : the access
enum
{
	MK_LD,
	MK_LDS,//sign extended 16
	MK_LDBR,
	MK_ST,
	MK_STBR
};
template<ev_fn* E, u32 N, u32 K>
RT_NOSP static rt_word evm_t(rt_word a0, rt_word a1, rt_word a2, u32 idx)
{
	u32 pa = mem_fast_pa((u32)a0, N);
	if (pa == 0xFFFFFFFF)
	{
		//the gather pipe w/o a burst : only an append , no time in it
		if (K == MK_ST && gp_hit((u32)a0) && gc_ctx()->gp_fill + N < gc_ctx()->gp_lim && !mmio_trace)
		{
			if (N == 4)
				gp_append<u32>((u32)a1);
			else if (N == 2)
				gp_append<u16>((u16)a1);
			else
				gp_append<u8>((u8)a1);
			return 0;
		}
		return evt_t<E>(a0, a1, a2, idx);
	}
	if (K == MK_LD || K == MK_LDS || K == MK_LDBR)
	{
		u32 v = N == 4 ? g_r32(pa) : (u32)(N == 2 ? g_r16(pa) : g_r8(pa));
		if (K == MK_LDS)
			v = (u32)(s32)(s16)v;
		if (K == MK_LDBR)
			v = N == 2 ? (u32)__builtin_bswap16((u16)v) : __builtin_bswap32(v);
		return v;
	}
	u32 v = (u32)a1;
	if (K == MK_STBR)
		v = N == 2 ? (u32)__builtin_bswap16((u16)v) : __builtin_bswap32(v);
	if (N == 1)
		g_w8(pa, (u8)v);
	else if (N == 2)
		g_w16(pa, (u16)v);
	else
		g_w32(pa, v);
	return 0;
}
#define RT_EVM(e, n, k) \
	template <> \
	struct rt_evp<e> \
	{ \
		static constexpr rt_evfns fns = { ev_t<e>, evm_t<e, n, k> }; \
	};
RT_EVM(ev_ld8, 1, MK_LD)
RT_EVM(ev_ld16, 2, MK_LD)
RT_EVM(ev_ld16s, 2, MK_LDS)
RT_EVM(ev_ld32, 4, MK_LD)
RT_EVM(ev_ld16br, 2, MK_LDBR)
RT_EVM(ev_ld32br, 4, MK_LDBR)
RT_EVM(ev_st8, 1, MK_ST)
RT_EVM(ev_st16, 2, MK_ST)
RT_EVM(ev_st32, 4, MK_ST)
RT_EVM(ev_st16br, 2, MK_STBR)
RT_EVM(ev_st32br, 4, MK_STBR)
#undef RT_EVM
const rt_evfns kRtEv[OP_COUNT - OP_M_FIRST] = {
#define OP(n, l, s, f, e) rt_evp<e>::fns,
#include "nir_ops.inc"
#undef OP
};

RT_NOSP rt_ret rt_c_call(rt_word a0, rt_word a1, rt_word a2, u32 idx)
{
	const rt_rec& r = rt.rec[idx];
	gc_context* c = gc_ctx();
	rt_word ov = 0;
	rt_st.calls++;
	if (r.fl & RR_TIME)
	{
		//sched_cyc = the insn's cycle (end - rem) , pc / npc its own
		c->scyc = rt.dcref - (u64)(s64)c->dc - r.rem;
		c->pc = r.gpc;
		c->npc = r.gpc + 4;
	}
	if (r.fl & RR_TRAP)
		c->exc_taken = 0;
	if (r.fl & RR_INTERP)
		cpu_op_table[r.gop](r.word);
	else
	{
		u64 a[3] = { a0 & r.am[0], a1 & r.am[1], a2 & r.am[2] };
		u64 v[2] = { 0, 0 };
		r.ev(v, a, r.aux);
		ov = (rt_word)(v[0] & r.rm);
	}
	if ((r.fl & RR_TRAP) && c->exc_taken)
	{
		//the insn ran (its cycle) , the rest of the block is refunded , on at the handler
		if (r.fl & RR_TIME)
			c->scyc += 1;
		else
			c->scyc = rt.dcref - (u64)(s64)c->dc - r.rem + 1;
		c->pc = c->npc;
		rt_set_end(c->scyc);
		rt.pend = EK_EXC;
		return rt_ret_mk(ov, 1);
	}
	if (r.fl & RR_TIME)
	{
		//a helper may have moved time : the block end follows
		u64 at = c->scyc;
		set_end(c, at + r.rem);
		if ((r.fl & RR_MEMW) && smc_hit(r, a0))
		{
			c->scyc = at;
			smc_rest(r);
			return rt_ret_mk(ov, 1);
		}
	}
	return rt_ret_mk(ov, 0);
}

//---- fp ----
rt_rec* rt_rec_evall(rt_bld& b, u32 op, u32 aux, u32 gi, const u8* ha, const u8* hr, bool fpx)
{
	const op_info& o = kOps[op];
	rt_rec* r = o.eval ? rec_new(b, gi, 0) : 0;
	if (!r)
	{
		b.bad = 1;
		return 0;
	}
	r->ev = o.eval;
	r->aux = aux;
	r->fl = RR_EVALL | (fpx ? RR_FPX : 0);
	r->xop = (u16)op;
	for (u32 j = 0; j < 3; j++)
		r->xa[j] = j < o.na ? ha[j] : HR_NONE;
	for (u32 j = 0; j < 2; j++)
		r->xr[j] = j < o.nr ? hr[j] : HR_NONE;
	return r;
}


#endif
