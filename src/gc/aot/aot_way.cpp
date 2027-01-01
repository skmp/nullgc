//a linked module (an_mod) that runs here , w/o a file (tests) , and which of its ways in may be taken w/ msr[fp] off
#include "aot.h"
#include "aot_nat.h"
#include "aot_opt.h"
#include <algorithm>
#include "gc/gc_config.h"
#include "gc/gc_context.h"
#include "gc/gekko/gekko_int.h"
#include "gc/gekko/mtag.h"
#include "gc/jit/a32.h"
#include "gc/jit/a32_enc.h"
#include "gc/jit/a32_regs.h"
#include "gc/jit/idle.h"
#include "gc/jit/irint.h"
#include "gc/jit/passes.h"
#include "gc/jit/rt.h"
#include "gc/mem/gmem.h"
#include "gc/mmio.h"

static const an_mod* M;//(aot_start has it)
static u32 made_;
static aot_mod K;

//what has no float in it nor in anything it calls by address nor goes on at : all but those that have one , and who gets to them .
//(by a pointer : aot_run.cpp has that go to the dispatcher)
void an_nofp(an_mod& m)
{
	struct key
	{
		u32 pc, fn;
		bool operator<(const key& b) const
		{
			return pc < b.pc;
		}
	};
	avec<key> bd = { 0, 0, 0 }, in = { 0, 0, 0 };
	avec<u8> r = { 0, 0, 0 };
	for (u32 i = 0, p = 0; i < m.fn.n; i++)
	{
		const an_fn& f = m.fn[i];
		//(both by at)
		const bool side = p < m.part.n && m.part[p].at == f.at;
		av_add(r) = !f.fp && (side || f.pc != AOT_NONE);
		if (f.pc != AOT_NONE)
			av_add(bd) = key{ f.pc, i };
		if (side || (f.pc != AOT_NONE && !f.var && !f.part))
			av_add(in) = key{ side ? m.part[p].pc : f.pc, i };
		p += side;
	}
	for (u32 i = 0; i < m.res.n; i++)
		if (!m.res[i].out)
			av_add(in) = key{ m.res[i].gpc, m.res[i].fn };
	std::sort(bd.p, bd.p + bd.n);
	std::sort(in.p, in.p + in.n);
	//(all who have that pc)
	const auto all = [&](const avec<key>& l, u32 pc) {
		const auto q = std::equal_range((const key*)l.p, (const key*)l.p + l.n, key{ pc, 0 });
		bool ok = true;
		for (const key* x = q.first; x != q.second; x++)
			ok &= r[x->fn] != 0;
		return ok;
	};
	for (bool more = true; more;)
	{
		more = false;
		for (u32 i = 0, k = 0; i < m.rel.n; i++)
		{
			const an_rel& x = m.rel[i];
			while (k + 1 < m.fn.n && m.fn[k + 1].at <= x.at)
				k++;
			if (!r[k] || (x.kind != ANR_BODY && x.kind != ANR_ENT) || all(x.kind == ANR_BODY ? bd : in, x.to))
				continue;
			r[k] = 0;
			more = true;
		}
	}
	for (u32 i = 0; i < m.ent.n; i++)
		m.ent[i].fl |= all(in, m.ent[i].gpc) ? (u8)AFE_NOFP : (u8)0;
	av_free(bd);
	av_free(in);
	av_free(r);
}

//whom only known callers call is made for those : what they pass may be built in , what they don't read is anything behind it . its ways
//in are good for them alone , those of code it shares too . (its calls are made w/o a way in)
void an_known(an_mod& m, const aot_prog& p)
{
	const u32 as = p.cfg->assume;
	m.as = as & AA_CODE_COMPLETE ? AFI_CODE | (as & AA_OBSERVED ? (u32)AFI_OBS : 0u) : 0u;
	if (!m.as)
		return;
	avec<u32> in = { 0, 0, 0 };
	for (u32 i = 0; i < aot_nbase(p); i++)
		for (u32 b = 0; b < p.fn[i].nb && (p.fn[i].fl & AFN_CALLERS); b++)
			for (u32 k = 0; k < p.blk[p.fn[i].b0 + b].ng; k++)
				av_add(in) = p.blk[p.fn[i].b0 + b].pc + 4 * k;
	std::sort(in.p, in.p + in.n);
	for (u32 i = 0; i < m.ent.n; i++)
	{
		an_ent& e = m.ent[i];
		const u32 k = e.fl & AFE_STD ? aot_fn_at(p, e.gpc) : AOT_NONE;
		if (e.fl & AFE_STD ? k == AOT_NONE || (p.fn[k].fl & AFN_CALLERS) : std::binary_search(in.p, in.p + in.n, e.gpc))
			e.fl |= AFE_KNOWN;
	}
	av_free(in);
}

//---- by aot_run ----
void an_gone(const an_mod& m)
{
	if (M != &m)
		return;
	M = 0;
	made_ = 0;
	aot_stop();
	an_unpack(&K);
	//(the tests say what there is)
	const u8 fm = rt_fm_on;
	rt_term();
	rt_fm_on = fm;
}
const an_ent* an_entry(const an_mod& m, u32 pc)
{
	const an_ent *b = m.ent.p, *e = b + m.ent.n, *x = std::lower_bound(b, e, pc, [](const an_ent& k, u32 v) { return k.gpc < v; });
	return x != e && x->gpc == pc ? x : 0;
}
bool an_start(an_mod& m, char* err, u32 cap)
{
	if (M)
		an_gone(*M);
	const u8 fm = rt_fm_on;
	const bool rt_ = rt_init();
	rt_fm_on = fm;
	if (!rt_)
	{
		snprintf(err, cap, "no runtime");
		return false;
	}
	M = &m;
	made_ = m.made;
	if (!m.linked)
		snprintf(err, cap, "it isn't linked");
	else if (an_pack(m, &K, err, cap) && aot_start(&K, err, cap))
		return true;
	an_gone(m);
	return false;
}
bool an_run(an_mod& m)
{
	if (M != &m || made_ != m.made)
	{
		char err[256];
		if (!an_start(m, err, sizeof(err)))
		{
			printf("aot: %s\n", err);
			verify(false);
		}
	}
	((af_info*)K.info)->room = m.room;
	cpu_in_exc = false;
	aot_arm(false);
	u32 why;
	return aot_run(&why) != 0;
}
