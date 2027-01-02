#pragma once
//a guest program by the interpreter , insn by insn : at every call , and behind it , junk in each register that the analyser's
//summaries (gc/aot/aot_sum.cpp) say nobody reads . what comes out has to be the same as w/o it
#include "gc/gc_context.h"
#include "gc/mem/gmem.h"
#include "gc/gekko/cpu_ops.h"
#include "gc/gekko/gisa.h"
#include "gc/jit/nir.h"
#include "gc/aot/aot.h"
#include "gc/aot/aot_hle.h"
#include "jit_fuzz.h"
#include <vector>

struct jstep
{
	struct fr
	{
		u32 f, ret;//aot_prog.fn , where it comes back to
		bool mute;//a function done here : its own insns are nobody's
	};
	const aot_prog* p;
	std::vector<fr> st;
	u64 calls, fills, kept, va, bits;//.. slots that got junk , of them : that a callee only keeps , a varargs function's , cr bits alone
	bool on;//(off : only followed)

	static u32 cr_of(const sset& s)
	{
		u32 r = 0;
		for (u32 k = 0; k < 8; k++)
			r |= ss_has(s, S_CR + k) ? 0xF0000000u >> (4 * k) : 0;
		return r;
	}
	//.. but in keep , cr : by its bits
	void fill(const sset& keep, u32 cr)
	{
		if (!on)
			return;
		for (u32 s = 0; s < S_CR; s++)
			if (s != s_gpr(1) && !ss_has(keep, s))
			{
				const f64 v = (f64)((s32)(fz_rnd() & 0xFFFF) - 0x8000) / 16;
				u64 x = fz_rnd();
				if (s >= S_PS0)
					memcpy(&x, &v, 8);
				slot_st(s, x);
				fills++;
			}
		for (u32 k = 0; k < 8; k++)
			if (const u32 m = ~(cr >> (28 - 4 * k)) & 15)
			{
				slot_st(S_CR + k, (slot_ld(S_CR + k) & ~(u64)m) | (fz_rnd() & m));
				fills++;
				bits += m != 15;
			}
		for (u32 s : { (u32)S_CA, (u32)S_OV, (u32)S_SO, (u32)S_CTR, (u32)S_LR })
			if (!ss_has(keep, s))
				slot_st(s, s < S_LR ? fz_rnd() & 1 : fz_rnd() & ~3u), fills++;
	}
	void start(const aot_prog& q, u32 f)
	{
		p = &q;
		st.clear();
		st.push_back({ f, ~0u, false });
	}
	//behind a return of f
	void back(const fr& x)
	{
		const aot_sum& m = p->fn[x.f].sum;
		if (!x.mute && m.ok)
			fill(m.live_out, cr_of(m.live_out));
	}
	//one insn at ctx.pc
	void step()
	{
		gc_context* c = gc_ctx();
		const u32 pc = c->pc, op = g_fetch32(pc), g = gisa::decode(op);
		c->npc = pc + 4;
		cpu_op_table[g](op);
		c->pc = c->npc;
		if (st.empty() || c->pc == pc + 4)
			return;
		const fr me = st.back();
		const aot_fn& f = p->fn[me.f];
		const aot_site* s = 0;
		for (u32 k = 0; k < f.ns && !s; k++)
			s = p->site[f.s0 + k].pc == pc ? &p->site[f.s0 + k] : 0;
		if (s)
		{
			fr n = { aot_fn_at(*p, c->pc), me.ret, me.mute || s->hle == AHS_ON };
			for (u32 k = 0; k < s->nt; k++)
				if (const u32 t = p->tgt[s->t0 + k]; p->fn[t].pc == c->pc)
					n.f = t;
			if (s->kind == LE_TAIL || s->kind == LE_ITAIL)
				st.pop_back();
			else
				n.ret = pc + 4;
			calls++;
			if (n.f == AOT_NONE)
				return st.push_back({ 0, n.ret, true });
			st.push_back(n);
			aot_seff e;
			const aot_fn& t = p->fn[n.f];
			if (n.mute || !t.sum.ok || !aot_site_eff(*p, *s, &e))
				return;
			//who reads it : the function , who was called for what it keeps , who is behind it if it doesn't write it
			sset keep = e.in, go = t.sum.live_out;
			const sset ca = aot_site_carry(*p, *s);
			ss_or(keep, ca);
			ss_andn(go, e.def);
			u32 cr = e.crb | cr_of(ca) | cr_of(go);
			ss_or(keep, go);
			for (u32 r = 0; r < S_CR && on; r++)
			{
				kept += ss_has(e.carry, r) && !ss_has(keep, r);
				va += s->nofp && ss_has(t.fa.va, r) && !ss_has(keep, r);
			}
			fill(keep, cr);
		}
		else if (g == gisa::GOP_bclrx && c->pc == me.ret)
		{
			st.pop_back();
			back(me);
		}
	}
};
