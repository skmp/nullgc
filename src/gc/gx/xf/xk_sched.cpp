#include "xk_sched.h"
#include "xk_poll.h"
#include <string.h>
//consumer's row , producer's column : fp mla int shift mull trn dup load store
static const u8 qs_lat[9][9] = {
	{ 40, 40, 80, 80, 80, 60, 70, 10, 60 }, { 90, 90, 120, 120, 120, 100, 110, 10, 100 }, { 70, 70, 20, 30, 30, 40, 30, 10, 40 }, { 70, 70, 30, 40, 40, 40, 40, 10, 45 }, { 70, 70, 50, 60, 60, 60, 60, 10, 60 }, { 20, 30, 20, 30, 30, 20, 30, 10, 40 }, { 10, 20, 10, 20, 20, 30, 20, 10, 30 }, { 20, 30, 20, 30, 30, 20, 30, 10, 40 }, { 0 }
};
//16 * ln(64 / (x + .5))
static const u8 lg[64] = { 78, 60, 52, 46, 43, 39, 37, 34, 32, 31, 29, 28, 26, 25, 24, 23, 22, 21, 20, 19, 18, 18, 17, 16, 15, 15, 14, 14, 13, 12, 12, 11, 11, 10, 10, 9, 9, 9, 8, 8, 7, 7, 7, 6, 6, 5, 5, 5, 4, 4, 4, 3, 3, 3, 3, 2, 2, 2, 1, 1, 1, 1, 0, 0 };
#define QS_T0 10//how much worse a move may be at first , tenths
struct qs_st
{
	s32 c, sp;
	u32 ml;
};
struct qs_work
{
	const qs_in* in;
	u32 no, nv, nd, rnd;
	u16 p0[QS_OPS + 1], pr[QS_DEPS];//who has to be before , how long before
	u8 pl[QS_DEPS];
	u16 s0[QS_OPS + 1], su[QS_DEPS];
	u8 sl[QS_DEPS];
	u8 gof[QS_VALS], gat[QS_VALS];//a value's group + 1 , its place there (d registers)
	u16 gd[QS_GRPS];
	u8 glow[QS_GRPS];
	u16 nu[QS_VALS];//ops that have it
	s32 best;
	s32 cp[QS_OPS], cb[QS_OPS];//to the end , from the start
	//a list
	s32 t[QS_OPS], rt[QS_OPS];
	u16 np[QS_OPS], rdy[QS_OPS];
	u16 left[QS_VALS];
	u8 live[QS_VALS];
	s32 nz[QS_OPS];
	//an order
	u16 o[QS_OPS], bo[QS_OPS], pos[QS_OPS];
	qs_st at[QS_OPS + 1];
	//moves
	u16 u0[QS_VALS + 1], us[QS_OPS * 12];//a value's ops
	u16 fi[QS_VALS], la[QS_VALS];//the first and the last one
	s16 up[QS_OPS], dr[QS_OPS], dw[QS_OPS], ul[QS_OPS], dl[QS_OPS];//registers that start at an op , end as read by it , behind it ; the low ones
	s16 lv[QS_OPS + 1], ll[QS_OPS + 1];//live in front of a place
	s32 told[QS_OPS];
	qs_st aold[QS_OPS + 1];
	u32 rm[QS_OPS + 1], rmo[QS_OPS + 1];//registers taken in front of a place
	u8 lw[QS_VALS], dif[QS_VALS], fx[QS_VALS];//lw : the last op writes it , fx : its register is fixed
	u16 fl[QS_GRPS * 8];
	u32 nfl;
	u16 rl[QS_VALS];
	u8 ro[QS_VALS];
	u32 nrl;
	u8 reg[QS_VALS], breg[QS_VALS];
};
const u32 qs_work_size = sizeof(qs_work);
static inline u32 rn(qs_work* w)
{
	u32 x = w->rnd;
	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	return w->rnd = x;
}
static inline u32 rnn(qs_work* w, u32 n)
{
	return (u32)((uint64_t)rn(w) * n >> 32);
}

static bool prep(qs_work* w)
{
	const qs_in* in = w->in;
	const u32 no = w->no = in->no, nv = w->nv = in->nv;
	static const u16 NO = 0xFFFF;
	u16 lw[QS_VALS + QS_ARM], rh[QS_VALS + QS_ARM], rx[QS_DEPS], ro[QS_DEPS];
	u32 nrx = 0, nd = 0;//last writer , readers since
	xk_fill(lw, 0xFF, sizeof(lw));
	xk_fill(rh, 0xFF, sizeof(rh));
	xk_fill(w->nu, 0, sizeof(w->nu));
	xk_fill(w->gof, 0, sizeof(w->gof));
	u16 ns[QS_OPS];
	xk_fill(ns, 0, sizeof(ns));
	for (u32 g = 0; g < in->ng; g++)
	{
		w->gd[g] = 0;
		w->glow[g] = 0;
		for (u32 i = 0; i < in->gn[g]; i++)
		{
			u32 x = in->g[g][i];
			w->gof[x] = (u8)(g + 1);
			w->gat[x] = (u8)w->gd[g];
			w->gd[g] += in->sz[x];
			w->glow[g] |= in->low[x];
		}
	}
	for (u32 i = 0; i < no; i++)
	{
		xk_poll();
		const qs_op& p = in->op[i];
		const u32 b = nd;
		w->p0[i] = (u16)nd;
		auto D = [&](u32 j, u32 l) {
			if (j == NO || j == i) return;
			for (u32 k = b; k < nd; k++)
				if (w->pr[k] == j)
				{
					if (w->pl[k] < l) w->pl[k] = (u8)l;
					return;
				}
			w->pr[nd] = (u16)j;
			w->pl[nd++] = (u8)l;
			ns[j]++;
		};
		if (nd + 64 > QS_DEPS || nrx + 16 > QS_DEPS) return false;
		const u32 n = p.nw + p.nr + p.nrw;
		for (u32 k = p.nw; k < n; k++)
		{
			const u32 x = p.v[k], j = lw[x];
			if (j == NO) continue;
			const qs_op& q = in->op[j];
			D(j, q.c == QC_ARM ? q.lat : x >= nv || p.c == QC_ARM ? QS_U
			                                                      : qs_lat[p.c][q.c]);
		}
		for (u32 k = 0; k < n; k++)
		{
			const u32 x = p.v[k];
			if (x < nv) w->nu[x]++;
			if (k >= p.nw && k < (u32)p.nw + p.nr)
			{
				ro[nrx] = (u16)i;
				rx[nrx] = rh[x];
				rh[x] = (u16)nrx++;
				continue;
			}
			for (u32 r = rh[x]; r != NO; r = rx[r])
			{
				if (nd + 2 > QS_DEPS) return false;
				if (!(nd & 7)) xk_poll();
				D(ro[r], 0);
			}
			D(lw[x], 0);
			lw[x] = (u16)i;
			rh[x] = NO;
		}
	}
	w->p0[no] = (u16)nd;
	w->nd = nd;
	u32 s = 0;
	for (u32 i = 0; i < no; i++)
	{
		if (!(i & 127)) xk_poll();
		w->s0[i] = (u16)s;
		s += ns[i];
		ns[i] = w->s0[i];
	}
	w->s0[no] = (u16)s;
	for (u32 i = 0; i < no; i++)
		for (u32 k = w->p0[i]; k < w->p0[i + 1]; k++)
		{
			if (!(k & 63)) xk_poll();
			u32 j = w->pr[k];
			w->su[ns[j]] = (u16)i;
			w->sl[ns[j]++] = w->pl[k];
		}
	for (u32 i = no; i--;)
	{
		if (!(i & 15)) xk_poll();
		s32 m = in->op[i].iss;
		for (u32 k = w->s0[i]; k < w->s0[i + 1]; k++)
		{
			s32 v = w->cp[w->su[k]] + (w->sl[k] > in->op[i].iss ? w->sl[k] : in->op[i].iss);
			if (v > m) m = v;
		}
		w->cp[i] = m;
	}
	for (u32 i = 0; i < no; i++)
	{
		if (!(i & 15)) xk_poll();
		s32 m = 0;
		for (u32 k = w->p0[i]; k < w->p0[i + 1]; k++)
		{
			const u32 j = w->pr[k];
			s32 v = w->cb[j] + (w->pl[k] > in->op[j].iss ? w->pl[k] : in->op[j].iss);
			if (v > m) m = v;
		}
		w->cb[i] = m;
	}
	return true;
}
//from place k on , w->at[k] is there . stops when it's over lim
static s32 cyc(qs_work* w, const u16* o, u32 k, s32 lim)
{
	const qs_in* in = w->in;
	qs_st s = w->at[k];
	for (; k < w->no; k++)
	{
		if (!(k & 15)) xk_poll();
		w->at[k] = s;
		if (s.c > lim) return s.c;
		const u32 i = o[k];
		const qs_op& p = in->op[i];
		s32 x = s.c;
		if (p.c < QC_ARM)
		{
			if (s.ml && p.c != QC_MLA) x += 4 * QS_U;
			s.ml = p.c == QC_MLA;
		}
		for (u32 d = w->p0[i], e = w->p0[i + 1]; d < e; d++)
		{
			s32 y = w->t[w->pr[d]] + w->pl[d];
			if (y > x) x = y;
		}
		if (p.st)
		{
			if (s.sp - 6 * QS_U > x) x = s.sp - 6 * QS_U;
			s.sp = (s.sp > x ? s.sp : x) + p.st;
		}
		w->t[i] = x;
		s.c = x + p.iss;
	}
	w->at[k] = s;
	return s.c;
}
#define QS_NO 0x7FFFFFF
struct qs_w
{
	s32 stall, cp, pr, src, mla, noise, lim, llow, win, bw;
};
//one list , the order to w->o . bw : from the end to the start
template<bool BW>
static s32 list(qs_work* w, const qs_w& q, s32 best)
{
	const qs_in* in = w->in;
	const u32 no = w->no, nv = w->nv;
	u32 nr = 0;
	const u16 *p0 = BW ? w->s0 : w->p0, *s0 = BW ? w->p0 : w->s0, *su = BW ? w->pr : w->su;
	const u8* sl = BW ? w->pl : w->sl;
	const s32* cp = BW ? w->cb : w->cp;
	xk_copy(w->left, w->nu, nv * 2);
	xk_fill(w->live, 0, nv);
	for (u32 i = 0; i < no; i++)
	{
		if (!(i & 31)) xk_poll();
		w->np[i] = p0[i + 1] - p0[i];
		w->rt[i] = 0;
		w->nz[i] = q.src * (s32)(BW ? no - 1 - i : i) - q.cp * cp[i] + (q.noise ? (s32)rnn(w, (u32)q.noise) : 0);
		if (!w->np[i]) w->rdy[nr++] = (u16)i;
	}
	s32 c = 0, sp = 0, pd = 0, pl = 0;
	u32 ml = 0, done0 = 0;
	for (u32 k = 0; k < no; k++)
	{
		s32 bs = 0x7FFFFFFF, bx = 0;
		u32 bi = 0;
		while (done0 < no && w->np[BW ? no - 1 - done0 : done0] == 0xFFFF)
			done0++;
		for (u32 r = 0; r < nr; r++)
		{
			if (!(r & 7)) xk_poll();
			const u32 i = w->rdy[r];
			const qs_op& p = in->op[i];
			//fw : x , the start . bw : the time from its start to the end
			const s32 x0 = BW ? c + p.iss : c;
			s32 x = x0;
			if (p.c < QC_ARM && (BW ? ml == 1 && p.c == QC_MLA : ml && p.c != QC_MLA)) x += 4 * QS_U;
			if (w->rt[i] > x) x = w->rt[i];
			if (p.st && sp - 6 * QS_U > x) x = sp - 6 * QS_U;
			s32 sc = w->nz[i] + (x - x0) * q.stall;
			if (sc - 40 * q.pr >= bs) continue;
			if (p.c == QC_MLA && (BW ? ml == 1 : !ml)) sc += q.mla;
			//registers it takes and gives back
			s32 up = 0, dn = 0, ul = 0, dl = 0;
			const u32 n = p.nw + p.nr + p.nrw;
			for (u32 j = 0; j < n; j++)
			{
				const u32 v = p.v[j];
				if (v >= nv) continue;
				if (!w->live[v])
				{
					up += in->sz[v];
					if (in->low[v]) ul += in->sz[v];
				}
				if (w->left[v] == 1)
				{
					dn += in->sz[v];
					if (in->low[v]) dl += in->sz[v];
				}
			}
			sc += (up - dn) * q.pr;
			if (up > dn && pd + up - dn > q.lim) sc += 1000000 + (pd + up - dn - q.lim) * 20000;
			if (ul > dl && pl + ul - dl > q.llow) sc += 1000000;
			if ((BW ? no - 1 - i : i) > done0 + q.win) sc += 500000;
			if (sc < bs) bs = sc, bx = x, bi = r;
		}
		const u32 i = w->rdy[bi];
		const qs_op& p = in->op[i];
		w->rdy[bi] = w->rdy[--nr];
		w->np[i] = 0xFFFF;
		w->o[BW ? no - 1 - k : k] = (u16)i;
		if (p.c < QC_ARM) ml = BW ? (p.c != QC_MLA) : p.c == QC_MLA;
		if (p.st) sp = (sp > bx ? sp : bx) + p.st;
		c = BW ? bx : bx + p.iss;
		if (c > best) return c;
		for (u32 j = 0, n = p.nw + p.nr + p.nrw; j < n; j++)
		{
			const u32 v = p.v[j];
			if (v >= nv) continue;
			const s32 z = in->sz[v], zl = in->low[v] ? z : 0;
			if (!w->live[v]) w->live[v] = 1, pd += z, pl += zl;
			if (!--w->left[v]) pd -= z, pl -= zl;
		}
		if (pd > 32) return QS_NO;//(no registers for these)
		for (u32 d = s0[i]; d < s0[i + 1]; d++)
		{
			const u32 j = su[d];
			const s32 y = bx + sl[d];
			if (y > w->rt[j]) w->rt[j] = y;
			if (!--w->np[j]) w->rdy[nr++] = (u16)j;
		}
	}
	return c;
}
//what touches v : is it tied or written there (its register is taken behind the op too)
static inline bool wr(const qs_op& p, u32 v)
{
	for (u32 j = 0, n = p.nw + p.nr + p.nrw; j < n; j++)
		if (p.v[j] == v && (j < p.nw || j >= (u32)p.nw + p.nr)) return true;
	return false;
}
static inline void ends(qs_work* w, u32 v, s32 s)
{
	const qs_in* in = w->in;
	const s16 z = (s16)(s * in->sz[v]);
	const u32 f = w->fi[v], l = w->la[v];
	w->up[f] += z;
	w->lw[v] = wr(in->op[l], v);
	(w->lw[v] ? w->dw : w->dr)[l] += z;
	if (in->low[v]) w->ul[f] += z, w->dl[l] += z;
}
static inline u32 bits(u32 z, u32 r)
{
	return (z == 2 ? 3u : 1u) << r;
}
//the lists have the same registers always , from the top , each its own as long as there are ; then the ones of a list that isn't there
//at the same time (in the order the ops came in)
static void fixed(qs_work* w)
{
	const qs_in* in = w->in;
	u16 a[QS_GRPS], b[QS_GRPS];
	u32 at[QS_GRPS] = {};
	memset(a, 0xFF, sizeof(a));
	memset(b, 0, sizeof(b));
	for (u32 i = 0; i < w->no; i++)
	{
		if (!(i & 15)) xk_poll();
		for (u32 j = 0, n = in->op[i].nw + in->op[i].nr + in->op[i].nrw; j < n; j++)
		{
			const u32 v = in->op[i].v[j], g = v < w->nv ? w->gof[v] : 0;
			if (!g) continue;
			if (a[g - 1] == 0xFFFF) a[g - 1] = (u16)i;
			b[g - 1] = (u16)i;
		}
	}
	xk_fill(w->fx, 0xFF, w->nv);
	w->nfl = 0;
	u32 t[2] = { 32, 16 };//(w/ a low one in it : from d15 on)
	for (u32 g = 0; g < in->ng; g++)
	{
		xk_poll();
		if (!in->gl[g]) continue;
		const u32 l = w->glow[g], z = in->sz[in->g[g][0]];
		u32& top = t[l];
		top &= ~(z - 1);
		if (top < (l ? 0u : 16u) + w->gd[g]) top = l ? 16 : 32;
		top -= w->gd[g];
		auto hit = [&](u32 r) {
			for (u32 h = 0; h < g; h++)
				if (in->gl[h] && a[h] <= b[g] && a[g] <= b[h] && r < at[h] + w->gd[h] && at[h] < r + w->gd[g]) return true;
			return false;
		};
		if (hit(top))
			for (s32 r = (s32)((l ? 16 : 32) - w->gd[g]) & ~(s32)(z - 1); r >= 0; r -= (s32)z)
				if (!hit((u32)r))
				{
					top = (u32)r;
					break;
				}
		at[g] = top;
		for (u32 i = 0; i < in->gn[g]; i++)
		{
			const u32 v = in->g[g][i];
			w->fx[v] = (u8)(top + w->gat[v]);
			w->fl[w->nfl++] = (u16)v;
		}
	}
}
//registers from place f on , past e until all is as it was . keep : the ones they had if they can . false : there is none for one of them
static bool regs(qs_work* w, u32 f, u32 e, bool keep, u32& end)
{
	const qs_in* in = w->in;
	const u32 no = w->no, nv = w->nv;
	const u16 *u = w->o, *pos = w->pos;
	u32 busy = w->rm[f], nd = 0, q = f;
	bool ok = true;
	w->nrl = 0;
	for (; q < no; q++)
	{
		if (q > e && !nd && busy == w->rm[q]) break;
		if (!(q & 3)) xk_poll();
		w->rmo[q] = w->rm[q];
		w->rm[q] = busy;
		const u32 i = u[q];
		const qs_op& p = in->op[i];
		const u32 n = p.nw + p.nr + p.nrw;
		for (u32 j = p.nw; j < n; j++)
		{
			const u32 v = p.v[j];
			if (v < nv && w->la[v] == i && !w->lw[v])
			{
				busy &= ~bits(in->sz[v], w->reg[v]);
				if (w->dif[v]) w->dif[v] = 0, nd--;
			}
		}
		if (w->up[i])
			for (u32 j = 0; j < n; j++)
			{
				const u32 v = p.v[j];
				if (v >= nv || w->fi[v] != i) continue;
				const u32 z = in->sz[v], g = w->gof[v];
				u32 r = w->fx[v];
				auto set = [&](u32 v, u32 r) { busy |= bits(in->sz[v], r); if (w->reg[v] != r) { w->rl[w->nrl] = (u16)v; w->ro[w->nrl++] = w->reg[v]; w->reg[v] = (u8)r; if (!w->dif[v]) w->dif[v] = 1, nd++; } };
				if (r != 0xFF)
				{
					if (busy & bits(z, r))
					{
						ok = false;
						break;
					}
					set(v, r);
					continue;
				}
				//free ones , w/o the ones that a fixed one takes before it ends
				auto av = [&](u32 v) { u32 m = busy; const u32 b = pos[w->la[v]] * 2 + w->lw[v]; for (u32 k = 0; k < w->nfl; k++) { const u32 y = w->fl[k], a = pos[w->fi[y]] * 2 + 1; if (a <= b && a > q * 2) m |= bits(2, w->fx[y]); } return ~m; };
				if (g)
				{
					if (w->gat[v]) continue;
					const u32 c = in->gn[g - 1];
					u32 m = ~0u;
					for (u32 k = 0; k < c; k++)
					{
						xk_poll();
						const u32 y = in->g[g - 1][k];
						u32 a = av(y) & (in->low[y] ? 0xFFFFu : ~0u);
						if (in->sz[y] == 2) a &= a >> 1 & 0x55555555;
						m &= a >> w->gat[y];
					}
					if (!m)
					{
						ok = false;
						break;
					}
					if (keep && w->reg[v] < 32 && m >> w->reg[v] & 1)
						r = w->reg[v];
					else if (!w->glow[g - 1])
						r = 31 - __builtin_clz(m);
					else
					{
						u32 h = m & ~(busy << 1 | 0) & ((busy & 0xFFFF) << 1 | 1);
						r = __builtin_ctz(h ? h : m);
					}
					for (u32 k = 0; k < c; k++)
						set(in->g[g - 1][k], r + w->gat[in->g[g - 1][k]]);
					continue;
				}
				u32 m = av(v);
				if (in->low[v]) m &= 0xFFFF;
				if (z == 2) m &= m >> 1 & 0x55555555;
				if (!m)
				{
					ok = false;
					break;
				}
				if (keep && w->reg[v] < 32 && m >> w->reg[v] & 1)
					r = w->reg[v];
				else if (z == 2)
					r = 31 - __builtin_clz(m);
				else
				{
					const u32 fr = ~busy, wh = fr & fr >> 1 & 0x55555555, h = m & ~(wh | wh << 1);
					r = in->low[v] ? __builtin_ctz(h ? h : m) : 31 - __builtin_clz(h ? h : m);
				}
				set(v, r);
			}
		if (!ok)
		{
			q++;
			break;
		}
		if (w->dw[i])
			for (u32 j = 0; j < n; j++)
			{
				const u32 v = p.v[j];
				if (v < nv && w->la[v] == i && w->lw[v])
				{
					busy &= ~bits(in->sz[v], w->reg[v]);
					if (w->dif[v]) w->dif[v] = 0, nd--;
				}
			}
	}
	xk_poll();
	for (u32 k = 0; k < w->nrl; k++)
	{
		if (!(k & 63)) xk_poll();
		w->dif[w->rl[k]] = 0;
	}
	end = q;
	if (!ok)
	{
		for (u32 k = w->nrl; k--;)
		{
			if (!(k & 63)) xk_poll();
			w->reg[w->rl[k]] = w->ro[k];
		}
		while (q-- > f)
		{
			if (!(q & 127)) xk_poll();
			w->rm[q] = w->rmo[q];
		}
	}
	return ok;
}
//values' ends for an order in w->o
static void ivals(qs_work* w)
{
	const qs_in* in = w->in;
	const u32 no = w->no, nv = w->nv;
	u16* u = w->o;
	for (u32 k = 0; k < no; k++)
	{
		if (!(k & 127)) xk_poll();
		w->pos[u[k]] = (u16)k;
	}
	{
		u32 s = 0;
		u16 at[QS_VALS];
		for (u32 v = 0; v < nv; v++)
		{
			if (!(v & 127)) xk_poll();
			w->u0[v] = at[v] = (u16)s;
			s += w->nu[v];
		}
		w->u0[nv] = (u16)s;
		for (u32 k = 0; k < no; k++)
		{
			if (!(k & 7)) xk_poll();
			const u32 i = u[k];
			const qs_op& p = in->op[i];
			for (u32 j = 0, m = p.nw + p.nr + p.nrw; j < m; j++)
			{
				const u32 v = p.v[j];
				if (v >= nv) continue;
				if (at[v] == w->u0[v]) w->fi[v] = (u16)i;
				w->la[v] = (u16)i;
				w->us[at[v]++] = (u16)i;
			}
		}
	}
	xk_fill(w->up, 0, no * 2);
	xk_fill(w->dr, 0, no * 2);
	xk_fill(w->dw, 0, no * 2);
	xk_fill(w->ul, 0, no * 2);
	xk_fill(w->dl, 0, no * 2);
	for (u32 v = 0; v < nv; v++)
	{
		if (!(v & 15)) xk_poll();
		if (w->nu[v]) ends(w, v, 1);
	}
}
static bool alloc(qs_work* w)
{
	u32 e;
	ivals(w);
	w->rm[0] = 0;
	xk_fill(w->reg, 0xFF, w->nv);
	xk_fill(w->dif, 0, w->nv);
	return regs(w, 0, w->no, false, e);
}
//moves of single ops , a bit worse is taken too , less and less . how many were taken
static u32 moves(qs_work* w, u32 n, s32 be, s32 T0)
{
	const qs_in* in = w->in;
	const u32 no = w->no, nv = w->nv;
	u16 *u = w->o, *pos = w->pos;
	xk_copy(u, w->bo, no * 2);
	for (u32 k = 0; k < no; k++)
	{
		if (!(k & 127)) xk_poll();
		pos[u[k]] = (u16)k;
	}
	memset(&w->at[0], 0, sizeof(qs_st));
	s32 cu = cyc(w, u, 0, QS_NO);
	alloc(w);
	w->lv[0] = w->ll[0] = 0;
	for (u32 k = 0; k < no; k++)
	{
		if (!(k & 63)) xk_poll();
		const u32 i = u[k];
		w->lv[k + 1] = w->lv[k] + w->up[i] - w->dr[i] - w->dw[i];
		w->ll[k + 1] = w->ll[k] + w->ul[i] - w->dl[i];
	}
	u32 nm = 0;
	const u32 step = n / 32 + 1;
	s32 T = T0;
	for (u32 r = 0; r < n; r++)
	{
		xk_poll();
		if (r % step == 0) T = T0 - (s32)((uint64_t)T0 * r / n);
		const u32 k = rnn(w, no);
		u32 lo = 0, hi = no - 1;
		for (u32 d = w->p0[u[k]]; d < w->p0[u[k] + 1]; d++)
			if (pos[w->pr[d]] + 1u > lo) lo = pos[w->pr[d]] + 1;
		for (u32 d = w->s0[u[k]]; d < w->s0[u[k] + 1]; d++)
			if (pos[w->su[d]] - 1u < hi) hi = pos[w->su[d]] - 1;
		if (lo == hi) continue;
		const u32 W = rn(w) & 3 ? 8 : 200;
		if (k > lo + W) lo = k - W;
		if (hi > k + W) hi = k + W;
		const u32 t = lo + rnn(w, hi - lo + 1);
		if (t == k) continue;
		const u32 x = u[k], f = k < t ? k : t, e = k < t ? t : k;
		const qs_op& p = in->op[x];
		auto mv = [&](u32 k, u32 t) {
			if (k < t)
				for (u32 i = k; i < t; i++)
					u[i] = u[i + 1], pos[u[i]] = (u16)i;
			else
				for (u32 i = k; i > t; i--)
					u[i] = u[i - 1], pos[u[i]] = (u16)i;
			u[t] = (u16)x;
			pos[x] = (u16)t;
		};
		if (e - f > 32) xk_poll();
		mv(k, t);
		if (e - f > 32) xk_poll();
		//the registers
		u16 of[12], ol[12];
		const u32 nx = p.nw + p.nr + p.nrw;
		u32 ch = 0;
		for (u32 j = 0; j < nx; j++)
		{
			const u32 v = p.v[j];
			if (v >= nv) continue;
			if (!(j & 3)) xk_poll();
			of[j] = w->fi[v];
			ol[j] = w->la[v];
			if (w->nu[v] == 1) continue;
			u32 a = w->us[w->u0[v]], b = a;
			for (u32 q = w->u0[v] + 1; q < w->u0[v + 1]; q++)
			{
				if (!((q - w->u0[v]) & 31)) xk_poll();
				const u32 y = w->us[q];
				if (pos[y] < pos[a]) a = y;
				if (pos[y] > pos[b]) b = y;
			}
			if (a != of[j] || b != ol[j])
			{
				ends(w, v, -1);
				w->fi[v] = (u16)a;
				w->la[v] = (u16)b;
				ends(w, v, 1);
				ch |= 1u << j;
			}
		}
		s32 l = w->lv[f], h = w->ll[f];
		bool ok = true;
		for (u32 q = f; q <= e; q++)
		{
			if (!(q & 63)) xk_poll();
			const u32 i = u[q];
			const s32 m = l - w->dr[i] + w->up[i];
			h += w->ul[i] - w->dl[i];
			if (m > 32 || h > 16)
			{
				ok = false;
				break;
			}
			l = m - w->dw[i];
		}
		if (e - f > 32) xk_poll();
		if (ok)
		{
			//the pipe , until all is as before but later
			const s32 lim = cu + T * lg[rn(w) & 63] / 16;
			qs_st s = w->at[f];
			u32 q = f, r0 = f, re;
			s32 dl = 0x7FFFFFFF, end = QS_NO;
			const u32 no_ = no;
			for (; q < no_; q++)
			{
				if (!(q & 7)) xk_poll();
				const u32 i = u[q];
				const qs_op& o = in->op[i];
				w->aold[q] = w->at[q];
				w->told[q] = w->t[i];
				w->at[q] = s;
				s32 y = s.c;
				if (y > lim)
				{
					q++;
					break;
				}
				if (o.c < QC_ARM)
				{
					if (s.ml && o.c != QC_MLA) y += 4 * QS_U;
					s.ml = o.c == QC_MLA;
				}
				for (u32 d = w->p0[i], z = w->p0[i + 1]; d < z; d++)
				{
					const s32 v = w->t[w->pr[d]] + w->pl[d];
					if (v > y) y = v;
				}
				if (o.st)
				{
					if (s.sp - 6 * QS_U > y) y = s.sp - 6 * QS_U;
					s.sp = (s.sp > y ? s.sp : y) + o.st;
				}
				const s32 dn = y - w->t[i];
				w->t[i] = y;
				s.c = y + o.iss;
				if (q <= e) continue;
				if (dn != dl)
					dl = dn, r0 = q;
				else if (y - w->t[u[r0]] >= 130)
				{
					const qs_st& z = w->at[q + 1];
					if (z.ml == s.ml && s.c - z.c == dl && (s.sp - z.sp == dl || (s.sp <= s.c && z.sp <= z.c)))
					{
						end = cu + dl;
						q++;
						break;
					}
				}
			}
			if (end == QS_NO && q == no) end = s.c;
			ok = end <= lim && regs(w, f, e, true, re);
			if (ok)
			{
				if (q < no)
				{
					const s32 d = end - cu;
					w->at[q] = s;
					if (d)
					{
						for (u32 i = q; i < no; i++)
						{
							if (!(i & 63)) xk_poll();
							w->t[u[i]] += d;
							if (i > q) w->at[i].c += d, w->at[i].sp += d;
						}
						w->at[no].c += d;
						w->at[no].sp += d;
					}
				}
				else
					w->at[no] = s;
				for (u32 q = f; q <= e; q++)
				{
					if (!(q & 63)) xk_poll();
					const u32 i = u[q];
					w->lv[q + 1] = w->lv[q] + w->up[i] - w->dr[i] - w->dw[i];
					w->ll[q + 1] = w->ll[q] + w->ul[i] - w->dl[i];
				}
				xk_poll();
				cu = end;
				nm++;
				if (cu < be) be = cu, xk_copy(w->bo, u, no * 2), xk_copy(w->breg, w->reg, nv);
				continue;
			}
			while (q-- > f)
			{
				if (!(q & 63)) xk_poll();
				w->t[u[q]] = w->told[q], w->at[q] = w->aold[q];
			}
		}
		xk_poll();
		mv(t, k);
		if (e - f > 32) xk_poll();
		for (u32 j = nx; j--;)
			if (ch >> j & 1)
			{
				const u32 v = p.v[j];
				ends(w, v, -1);
				w->fi[v] = of[j];
				w->la[v] = ol[j];
				ends(w, v, 1);
			}
	}
	w->best = be;
	return nm;
}
//weights that did well , tried first
static const qs_w qs_w0[] = {
	{ 13, 0, 148, 22, 148, 0, 24, 16, 80, 1 }, { 14, 0, 43, 16, 307, 0, 26, 12, 41, 0 }, { 15, 4, 33, 10, 96, 0, 31, 15, 47, 0 }, { 13, 2, 11, 18, -68, 0, 26, 13, 13, 1 }, { 12, 0, 118, 39, 32, 0, 22, 12, 121, 0 }, { 9, 0, 1, 5, 142, 0, 26, 14, 100, 0 }, { 13, 2, 11, 18, 0, 0, 28, 14, 30, 1 }, { 10, 0, 150, 40, 0, 0, 20, 12, 40, 1 }
};
#define QS_NW0 (sizeof(qs_w0) / sizeof(qs_w0[0]))
//when none of them fits : closer and closer to the order it came in , the last one is that
static const qs_w qs_w1[] = { { 4, 0, 100, 30, 0, 0, 26, 14, 24, 0 }, { 2, 0, 60, 60, 0, 0, 28, 14, 8, 0 }, { 0, 0, 0, 100, 0, 0, 32, 16, 0, 0 } };
#define QS_NW1 (sizeof(qs_w1) / sizeof(qs_w1[0]))
bool qs_run(const qs_in* in, const qs_par* p, qs_out* o, qs_work* w)
{
	w->in = in;
	w->rnd = p->seed * 2654435761u | 1;
	if (!prep(w)) return false;
	fixed(w);
	const u32 no = w->no;
	s32 be = QS_NO;
	o->fit = 0;
	o->first = 0;
	s32 lim = 30;
	qs_w bw = qs_w0[0];
	for (u32 r = 0; r < p->lists + (o->fit ? 0 : QS_NW1); r++)
	{
		xk_poll();
		bool lo = false;
		//weights around , half of the time around the best ones'
		qs_w q = r < p->lists ? qs_w0[r % QS_NW0] : qs_w1[r - p->lists];
		if (r >= QS_NW0 && r < p->lists)
		{
			if (o->fit && rnn(w, 4))
			{
				q = bw;
				if (!rnn(w, 3)) q.stall = 2 + rnn(w, 14);
				if (!rnn(w, 3)) q.cp = rnn(w, 9);
				if (!rnn(w, 3)) q.pr = rnn(w, 150);
				if (!rnn(w, 3)) q.src = rnn(w, 40);
				if (!rnn(w, 3)) q.mla = (s32)rnn(w, 500) - 100;
				if (!rnn(w, 3)) q.win = 10 + rnn(w, 200);
				q.noise = rnn(w, 200);
			}
			else if (!o->fit && rnn(w, 2))
			{
				q.lim = 24 - (s32)rnn(w, 8);
				q.pr = 40 + rnn(w, 150);
				q.src = 10 + rnn(w, 40);
				q.cp = 0;
				q.win = 10 + rnn(w, 120);
				q.bw = rnn(w, 2);
				q.noise = 30;
				lo = true;
			}
			else
				q = { (s32)(2 + rnn(w, 14)), (s32)rnn(w, 9), (s32)rnn(w, 150), (s32)rnn(w, 40), (s32)rnn(w, 500) - 100, (s32)rnn(w, 200), 0, 0, (s32)(10 + rnn(w, 200)), (s32)rnn(w, 2) };
			if (!lo) q.lim = lim + (s32)rnn(w, 5) - 2;
			if (q.lim > 32) q.lim = 32;
			q.llow = 11 + rnn(w, 6);
		}
		s32 c = q.bw ? list<true>(w, q, be + 100) : list<false>(w, q, be - 1);
		if (q.bw && c != QS_NO && c <= be + 100) memset(&w->at[0], 0, sizeof(qs_st)), c = cyc(w, w->o, 0, QS_NO);
		if (c >= be)
		{
			if (c == QS_NO && lim > 24) lim--;
			continue;
		}
		xk_poll();
		if (!alloc(w))
		{
			if (lim > 24) lim--;
			continue;
		}
		if (lim < 32) lim++;
		if (!o->fit++) o->first = c;
		be = c;
		bw = q;
		xk_copy(w->bo, w->o, no * 2);
		xk_copy(w->breg, w->reg, w->nv);
	}
	o->lists = be;
	if (!o->fit) return false;
	o->moves = p->moves ? moves(w, p->moves, be, QS_T0) : 0;
	if (p->moves) be = w->best;
	xk_copy(o->ord, w->bo, no * 2);
	xk_copy(o->reg, w->breg, w->nv);
	o->cyc = be;
	return true;
}
