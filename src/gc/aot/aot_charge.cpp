//fewer charges (docs/dynarec/AOT-STAGES.md stage 1) : a guest block's cycles may be charged by another one on the way there . what
//leaves in between has its distance from the charge (an_site.rem) , so the clock is the same everywhere it is looked at .
//between two places where it has to be right (a head that looks at the time , a call , a return) one row charges for all ; over
//blocks each group of edges that meet gets one distance , the one that leaves the fewest rows by the blocks' frequency
#include "aot_opt.h"
#include "aot_nat.h"
#include "gc/jit/passes.h"
#include "gc/jit/pins.h"

static bool is_chg(u32 op)
{
	return op == OP_a32_gblk || op == OP_a32_gchg || op == OP_a32_fchg;
}
//the clock has to be right before it
static bool wall(const irn& n)
{
	return n.op == OP_a32_gblk || n.op == OP_a32_call || n.op == OP_a32_calli || n.op == OP_a32_tail || n.op == OP_a32_taili || n.op == OP_h_chk_npc || n.op == OP_a32_stk;
}
bool an_bias(const nfn& f, s32* at, char* err, u32 errcap)
{
	static s32 in[NIR_MAXB];
	static u8 on[NIR_MAXB];
	memset(on, 0, f.nb);
	in[0] = 0;
	on[0] = 1;
	for (u32 k = 0; k < f.nrpo; k++)
	{
		const u32 b = f.rpo[k];
		s32 x = in[b];
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
		{
			const u32 id = f.seq[i];
			const irn& n = f.n[id];
			at[id] = x;
			if (is_chg(n.op) && imm_val(n.a[0]) < 0)
			{
				snprintf(err, errcap, "charge: %%%u %s: less than nothing", id, op_name(n.op));
				return false;
			}
			if (wall(n) && x)
			{
				snprintf(err, errcap, "charge: %%%u %s: %d cycles off", id, op_name(n.op), x);
				return false;
			}
			if (is_chg(n.op))
				x += imm_val(n.a[0]) - (n.op != OP_a32_fchg ? (s32)jit_blen(f, f.gidx[id]) : 0);
			if (n.op == OP_a32_fchg && x)
			{
				snprintf(err, errcap, "charge: %%%u %s: %d cycles off", id, op_name(n.op), x);
				return false;
			}
		}
		for (u32 s = 0; s < 2; s++)
		{
			const u32 t = f.b[b].succ[s];
			if (t == NIR_NOBLK)
				continue;
			if (on[t] && in[t] != x)
			{
				snprintf(err, errcap, "charge: b%u -> b%u: %d cycles off , %d another way", b, t, x, in[t]);
				return false;
			}
			on[t] = 1;
			in[t] = x;
		}
	}
	return true;
}

enum : u8
{
	CE_ON,//goes on to other blocks
	CE_FREE,//leaves by a record
	CE_RET
};
struct cblk
{
	s32 hs, ts;//charged up to the first wall (or the end) ; behind the last one
	u16 hr, tr;//the row that does , NIR_NOBLK none
	bool open;//no wall : hs is all
	bool look;//tr is a head that looks at the time : it has its subs anyway
	u8 end;
	u16 ci, co;//the groups of the edges in and out
};
static cblk B[NIR_MAXB];
static s32 beta[NIR_MAXB * 2];
static u16 up[NIR_MAXB * 2];
static u32 w[NIR_MAXB];
static u32 root(u32 x)
{
	while (up[x] != x)
		x = up[x] = up[up[x]];
	return x;
}
#define NOWAY ~0ull
static u64 row(s32 c, u32 r, u32 wt)
{
	return c < 0 || (c && r == NIR_NOBLK) || c > 0x7000 ? NOWAY : c ? (u64)wt
	                                                                : 0u;
}
static u64 cost(u32 b)
{
	const cblk& x = B[b];
	const s32 i = beta[x.ci], o = x.end == CE_ON ? beta[x.co] : 0;
	if (x.open)
		return x.end == CE_FREE ? 0 : x.end == CE_RET ? (x.hs < i ? NOWAY : 0)
		                                              : row(x.hs + o - i, x.hr, w[b]);
	const u64 h = row(x.hs - i, x.hr, w[b]);
	const u64 t = x.end != CE_ON ? 0 : row(x.ts + o, x.tr, x.look ? 0u : w[b]);
	return h == NOWAY || t == NOWAY ? NOWAY : h + t;
}
static void charge_run(nfn& f, const jit_profile&)
{
	if (!(f.props & P_CFG))
		cfg_build(f);
	pins_weights(f, w);
	for (u32 i = 0; i < 2 * f.nb; i++)
	{
		up[i] = (u16)i;
		beta[i] = 0;
	}
	for (u32 k = 0; k < f.nrpo; k++)
	{
		const u32 b = f.rpo[k];
		cblk& x = B[b];
		x = { 0, 0, NIR_NOBLK, NIR_NOBLK, true, false, CE_ON, 0, 0 };
		s32 s = 0;
		u32 r = NIR_NOBLK;
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
		{
			const u32 id = f.seq[i];
			irn& n = f.n[id];
			if (wall(n))
			{
				if (x.open)
				{
					x.hs = s;
					x.hr = (u16)r;
				}
				else if (r != NIR_NOBLK)
					f.n[r].a[0] = mk_imm(s);
				x.open = false;
				s = 0;
				r = NIR_NOBLK;
			}
			if (!is_chg(n.op))
				continue;
			s += imm_val(n.a[0]);
			n.a[0] = mk_imm(0);
			//(the last one of a return takes it all : it is there anyway)
			r = r == NIR_NOBLK || n.op == OP_a32_fchg ? id : r;
		}
		const u32 op = f.n[f.seq[blk_lim(f, b) - 1]].op;
		x.end = op == OP_a32_fret ? (u8)CE_RET : f.b[b].succ[0] == NIR_NOBLK ? (u8)CE_FREE
		                                                                     : (u8)CE_ON;
		(x.open ? x.hs : x.ts) = s;
		(x.open ? x.hr : x.tr) = (u16)r;
		x.look = !x.open && r != NIR_NOBLK && f.n[r].op == OP_a32_gblk;
		for (u32 q = 0; q < 2; q++)
			if (f.b[b].succ[q] != NIR_NOBLK)
				up[root(b)] = (u16)root(f.nb + f.b[b].succ[q]);
	}
	//the blocks at each group , by a list
	static u16 hd[NIR_MAXB * 2], nx[NIR_MAXB * 2];
	for (u32 i = 0; i < 2 * f.nb; i++)
		hd[i] = NIR_NOBLK;
	for (u32 k = 0; k < f.nrpo; k++)
	{
		const u32 b = f.rpo[k];
		B[b].co = (u16)root(b);
		B[b].ci = (u16)root(f.nb + b);
		const u32 e[2] = { b, f.nb + b };
		for (u32 q = 0; q < 2; q++)
		{
			nx[e[q]] = hd[root(e[q])];
			hd[root(e[q])] = (u16)e[q];
		}
	}
	const u32 ent = B[0].ci;
	bool any = true;
	for (u32 go = 0; go < 6 && any; go++)
	{
		any = false;
		for (u32 k = f.nrpo; k-- > 0;)
			for (u32 q = 0; q < 2; q++)
			{
				const u32 b = f.rpo[k], g = q ? B[b].ci : B[b].co;
				if (g == ent || (!q && B[b].end != CE_ON))
					continue;
				//what this block would like
				const cblk& x = B[b];
				const s32 want = q ? (x.open && x.end == CE_ON ? x.hs + beta[x.co] : x.hs) : x.open ? beta[x.ci] - x.hs
				                                                                                    : -x.ts;
				const s32 was = beta[g];
				if (want == was || want > 0x7000 || want < -0x7000)
					continue;
				u64 c[2] = { 0, 0 };
				for (u32 t = 0; t < 2; t++)
				{
					beta[g] = t ? want : was;
					for (u32 e = hd[g]; e != NIR_NOBLK && c[t] != NOWAY; e = nx[e])
					{
						const u32 y = e >= f.nb ? e - f.nb : e;
						//(once , if both its sides are here)
						const u64 v = e < f.nb && B[y].ci == g ? 0 : cost(y);
						c[t] = v == NOWAY ? NOWAY : c[t] + v;
					}
				}
				beta[g] = c[1] < c[0] ? want : was;
				any |= c[1] < c[0];
			}
	}
	for (u32 k = 0; k < f.nrpo; k++)
	{
		const cblk& x = B[f.rpo[k]];
		const s32 i = beta[x.ci], o = x.end == CE_ON ? beta[x.co] : 0;
		const s32 h = x.open ? (x.end == CE_FREE ? 0 : x.hs + o - i) : x.hs - i, t = x.end == CE_FREE ? 0 : x.ts + o;
		if (x.hr != NIR_NOBLK)
			f.n[x.hr].a[0] = mk_imm(h);
		if (!x.open && x.tr != NIR_NOBLK)
			f.n[x.tr].a[0] = mk_imm(t);
	}
}
const jit_pass P_charge = { "charge", charge_run, P_HIR | P_RA, 0, 0 };
