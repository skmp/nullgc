//what peep , frame and charge have made of the rows the allocator left (aot_a32_valid.h) : the same rows in the same order , with the
//same operands , registers and maps , but for what is said here . their charges aren't looked at , av_check counts the clock itself
#include "aot_a32_valid.h"
#include "aot_opt.h"
#include "gc/jit/a32_regs.h"
#include <stdarg.h>

static struct
{
	const nfn *w, *f;
	char* err;
	u32 cap, b;
	bool bad;
} S;
static bool no(const char* fmt, ...) NGC_PRINTF(1, 2);
static bool no(const char* fmt, ...)
{
	if (!S.bad && S.cap)
	{
		const u32 n = (u32)snprintf(S.err, S.cap, "rows: b%u: ", S.b);
		va_list a;
		va_start(a, fmt);
		vsnprintf(S.err + n, S.cap - n, fmt, a);
		va_end(a);
	}
	S.bad = true;
	return false;
}

//---- registers ----
struct rset
{
	u64 u[HB_MAX];
};
static bool meet(const rset& a, const rset& b)
{
	u64 x = 0;
	for (u32 k = 0; k < HB_MAX; k++)
		x |= a.u[k] & b.u[k];
	return x != 0;
}
static void put(rset& s, u32 h)
{
	if (h != HR_NONE)
		s.u[hr_bank(kA32, h)] |= hr_units(kA32, h);
}
static void put_sm(rset& s, u32 h)
{
	if (!sm_sp(h))
		put(s, h);
}
static void wants(const nfn& f, u32 id, rset& s)
{
	const irn& n = f.n[id];
	for (u32 k = 0; k < kOps[n.op].na; k++)
		if (okind(n.a[k]) == K_VAL)
			put(s, f.hreg[val_id(n.a[k])][val_res(n.a[k])]);
	for (u32 j = 0, l = f.smap[id]; l != NIR_NOSMAP && j < f.pool[l]; j += sm_words(sm_kind(f.pool[l + 1 + j])))
	{
		const u32 k = sm_kind(f.pool[l + 1 + j]), x = sm_loc(f.pool[l + 1 + j]);
		if (k == SMK_REG)
			put(s, x);
		else if (k == SMK_WORD || k == SMK_F32 || k == SMK_ADD)
			put_sm(s, x & 0xFF);
		else if (k == SMK_HPTR || k == SMK_CMPS || k == SMK_CMPU)
		{
			put_sm(s, x & 0xFF);
			put_sm(s, x >> 8);
		}
	}
}
static void gives(const nfn& f, u32 id, rset& s)
{
	const irn& n = f.n[id];
	//(says that a register has it)
	if (n.op == OP_h_pinrd)
		return;
	for (u32 k = 0; k < HB_MAX; k++)
		s.u[k] |= hop_clob(kA32, n.op, k);
	for (u32 r = 0; r < 2; r++)
		put(s, f.hreg[id][r]);
	if (n.op == OP_h_pinwr || n.op == OP_h_cvput)
		put(s, n.op == OP_h_cvput ? cv_hr(f.aux[id]) : f.aux[id]);
	if (n.op == OP_a32_sw)
		put(s, mk_hr(A32C_G, f.aux[id]));
}
//.. somebody wants behind block t's head
static rset in_[NIR_MAXB];
static void alive()
{
	const nfn& f = *S.f;
	memset(in_, 0, f.nb * sizeof(in_[0]));
	for (bool any = true; any;)
	{
		any = false;
		for (u32 k = f.nrpo; k-- > 0;)
		{
			const u32 b = f.rpo[k];
			rset s = { { 0 } };
			for (u32 q = 0; q < 2; q++)
				for (u32 x = 0; x < HB_MAX && f.b[b].succ[q] != NIR_NOBLK; x++)
					s.u[x] |= in_[f.b[b].succ[q]].u[x];
			for (u32 i = blk_lim(f, b); i-- > blk_beg(f, b);)
			{
				rset g = { { 0 } };
				gives(f, f.seq[i], g);
				for (u32 x = 0; x < HB_MAX; x++)
					s.u[x] &= ~g.u[x];
				wants(f, f.seq[i], s);
			}
			for (u32 x = 0; x < HB_MAX; x++)
				any |= (s.u[x] & ~in_[b].u[x]) != 0;
			in_[b] = s;
		}
	}
}

//---- a row ----
static bool args(u32 id, u32 from)
{
	const irn &n = S.f->n[id], &o = S.w->n[id];
	bool ok = true;
	for (u32 k = from; k < sizeof(n.a) / sizeof(n.a[0]); k++)
		ok &= okind(n.a[k]) == K_VAL && okind(o.a[k]) == K_VAL ? (n.a[k] | OV_KILL) == (o.a[k] | OV_KILL) : n.a[k] == o.a[k];
	return ok || no("%%%u %s: other operands", id, op_name(n.op));
}
static bool map(u32 id)
{
	const u32 p = S.f->smap[id], q = S.w->smap[id];
	const bool ok = (p == NIR_NOSMAP) == (q == NIR_NOSMAP) && (p == NIR_NOSMAP || (S.f->pool[p] == S.w->pool[q] && !memcmp(S.f->pool + p + 1, S.w->pool + q + 1, (size_t)S.f->pool[p] * 8)));
	return ok || no("%%%u %s: another map", id, op_name(S.f->n[id].op));
}
static bool same(u32 id, u32 op, u32 from = 0)
{
	const nfn &f = *S.f, &w = *S.w;
	if (f.n[id].op != op)
		return no("%%%u %s: it was %s", id, op_name(f.n[id].op), op_name(w.n[id].op));
	if (f.aux[id] != w.aux[id] && op != OP_a32_fret)
		return no("%%%u %s: another aux", id, op_name(op));
	if (memcmp(f.hreg[id], w.hreg[id], sizeof(f.hreg[id])))
		return no("%%%u %s: other registers", id, op_name(op));
	if (f.gidx[id] != w.gidx[id] || ((f.n[id].fl ^ w.n[id].fl) & ~NF_FUSED) || f.n[id].ty != w.n[id].ty)
		return no("%%%u %s: another insn's", id, op_name(op));
	return args(id, from);
}
static bool loops(u32 b)
{
	const nfn& f = *S.f;
	static u8 on[NIR_MAXB];
	static u16 st[NIR_MAXB];
	u32 n = 0;
	memset(on, 0, f.nb);
	for (u32 x = b;; x = st[--n])
	{
		for (u32 q = 0; q < 2; q++)
			if (const u32 t = f.b[x].succ[q]; t != NIR_NOBLK && !on[t])
			{
				on[t] = 1;
				st[n++] = (u16)t;
			}
		if (!n)
			return on[b];
	}
}
//the time isn't looked at : nobody is called , one head , entered once
static bool once(u32 b)
{
	const nfn& w = *S.w;
	u32 n = 0;
	for (u32 k = 0; k < w.nrpo; k++)
		for (u32 i = blk_beg(w, w.rpo[k]); i < blk_lim(w, w.rpo[k]); i++)
		{
			const u32 op = w.n[w.seq[i]].op;
			n += op == OP_h_gblk ? 1 : op == OP_h_call || op == OP_h_call_ind ? 2
			                                                                  : 0;
		}
	return n == 1 && !loops(b);
}

//---- a tail call ----
//row i of before was a call , e the return behind it . j .. : what is there now . rows between them can go ahead of the call if the
//callee has nothing to do with them , the others go
static u16 by[HB_MAX][64];//who has written it since the call's place + 1
static bool in_place(const rset& s, u32 id, const char* what)
{
	for (u32 k = 0; k < HB_MAX; k++)
		for (u64 m = s.u[k]; m; m &= m - 1)
			if (by[k][__builtin_ctzll(m)] != id)
				return no("a tail call: %s isn't in its register", what);
	return true;
}
static void writes(u32 id)
{
	rset g = { { 0 } };
	gives(*S.f, id, g);
	for (u32 k = 0; k < HB_MAX; k++)
		for (u64 m = g.u[k]; m; m &= m - 1)
			by[k][__builtin_ctzll(m)] = (u16)(id + 1);
}
static bool callees(const ir_eff& x, u32 s, bool rd)//rd : it reads it too
{
	return (x.fl & EF_UNK) || (rd && ss_has(x.in, s)) || ss_has(x.out, s) || ss_has(x.chg, s);
}
static bool tail_is(u32 i, u32 e, u32 j, u32 je)
{
	const nfn &f = *S.f, &w = *S.w;
	const u32 c = w.seq[i], b0 = blk_beg(w, S.b), last = f.seq[je - 1];
	const irn &cn = w.n[c], &t = f.n[last];
	const bool ind = cn.op == OP_h_call_ind;
	if (e < i || w.n[w.seq[e]].op != OP_h_ret || (cn.op != OP_h_call && !ind) || t.op != (ind ? OP_a32_taili : OP_a32_tail))
		return no("%%%u: a tail call of what was none", last);
	const ir_eff &x = w.eff[opay(cn.a[ind]) & 0xFFFF], &r = w.eff[opay(w.n[w.seq[e]].a[1]) & 0xFFFF], &y = f.eff[opay(t.a[ind]) & 0xFFFF];
	const u32 gi = w.gidx[c];
	if ((x.fl & EF_NORET) || (gi < w.ng && (w.g[gi].word & 1)))
		return no("%%%u: a tail call that comes back", last);
	//(what it needs : its own , what the callers want and it doesn't write)
	ir_eff z = x;
	sset q = r.fl & EF_UNK ? ss_all() : r.in;
	ss_andn(q, x.out);
	ss_or(z.in, q);
	z.fl |= r.fl & EF_UNK;
	if (memcmp(&z.in, &y.in, sizeof(z.in)) || memcmp(&z.out, &y.out, sizeof(z.out)) || memcmp(&z.chg, &y.chg, sizeof(z.chg)) || z.fl != y.fl || z.var != y.var || z.mrd != y.mrd || z.mwr != y.mwr)
		return no("%%%u: a tail call's effects aren't the call's and the return's", last);
	if (gi != f.gidx[last] || (!ind && w.aux[c] != f.aux[last]))
		return no("%%%u: a tail call to somewhere else", last);
	//results : the callee's are the function's
	u32 ng = 0, np = 0;
	for (u32 k = i + 1; k < e; k++)
	{
		const u32 id = w.seq[k];
		const irn& n = w.n[id];
		ng += n.op == OP_h_cvget;
		if (n.op != OP_h_cvput)
			continue;
		np++;
		const u32 g = okind(n.a[1]) == K_VAL ? val_id(n.a[1]) : 0;
		u32 at = i + 1;
		while (at < k && w.seq[at] != g)
			at++;
		if (at == k || w.n[g].op != OP_h_cvget || w.aux[g] != w.aux[id] || w.n[g].a[0] != n.a[0])
			return no("%%%u: a tail call's result isn't what the function returns", id);
	}
	if (ng != np)
		return no("%%%u: a tail call w/ %u results of %u", last, np, ng);
	memset(by, 0, sizeof(by));
	u32 wf = 0, tv = 0, sv = 0, k = i + 1;
	static u8 on[NIR_MAXN];
	for (u32 m = i; m < e; m++)
		on[w.seq[m]] = 0;
	for (; j + 1 < je; j++)
	{
		const u32 id = f.seq[j];
		const irn& n = f.n[id];
		if (id >= w.nn)
		{
			//the callee's address , out of the way
			rset s = { { 0 } };
			wants(f, id, s);
			if (n.op == OP_h_fill ? !sv || n.a[0] != f.n[sv].a[0] : (tv | sv) || !ind || (n.a[n.op == OP_h_spill] | OV_KILL) != (cn.a[0] | OV_KILL) || !in_place(s, 0, "the callee's address"))
				return no("%%%u %s: nobody has asked for it", id, op_name(n.op));
			if (n.op == OP_h_spill && (u32)imm_val(n.a[0]) >= w.nspill)
				sv = id;
			else if (n.op == OP_h_copy || n.op == OP_h_fill)
				tv = id;
			else
				return no("%%%u %s: nobody has asked for it", id, op_name(n.op));
			writes(id);
			continue;
		}
		while (k < e && w.seq[k] != id)
			k++;
		if (k++ >= e)
			return no("%%%u %s: it wasn't there", id, op_name(n.op));
		if (!same(id, w.n[id].op) || !map(id))
			return false;
		const u32 fl = kOps[n.op].fl;
		if ((fl & (OF_CALL | OF_TIME | OF_SYNC | OF_EXIT | OF_TERM | OF_MEMR | OF_MEMW | OF_TRAP)) || n.op == OP_h_cvget || n.op == OP_h_cvput || n.op == OP_h_spill || n.op == OP_h_pinwr)
			return no("%%%u %s: ahead of a call", id, op_name(n.op));
		for (u32 a = 0; a < kOps[n.op].na; a++)
		{
			if (okind(n.a[a]) == K_SLOT)
			{
				const u32 s = slot_of(n.a[a]);
				//(some rows are both lanes' , or of more than one register)
				const u32 ns = n.op == OP_a32_ltmk ? f.aux[id] & 15 : 1, both = n.op == OP_a32_ltmk || n.op == OP_a32_ltst || n.op == OP_a32_ltlk;
				const bool wr = both || (fl & OF_SLOTW);
				//(a look : the values stay , what is read is right after it too . only who writes both lanes can make f32s of them again)
				if (n.op == OP_a32_ltlk && !(x.fl & EF_UNK) && !(ss_has(x.chg, s) && ss_has(x.chg, s + 32)))
					continue;
				for (u32 v = 0; v < ns; v++)
					if (s < S_SYN0 ? callees(x, s + v, wr) || (both && callees(x, s + v + 32, wr)) : (fl & OF_SLOTW) != 0)
						return no("%%%u %s: ahead of a call that has to do w/ it", id, op_name(n.op));
				continue;
			}
			if (okind(n.a[a]) != K_VAL)
				continue;
			const u32 v = val_id(n.a[a]);
			bool mid = false;
			for (u32 m = i + 1; m < e && !mid && w.n[v].op != OP_h_pinrd; m++)
				mid = w.seq[m] == v;
			rset s = { { 0 } };
			put(s, f.hreg[v][val_res(n.a[a])]);
			if ((mid && !on[v]) || !in_place(s, mid ? v + 1 : 0, op_name(n.op)))
				return no("%%%u %s: ahead of what it needs", id, op_name(n.op));
		}
		if (hopi(n.op).hf & HF_RF)
		{
			u32 p = k - 1;
			while (p > b0 && !(hopi(w.n[w.seq[p - 1]].op).hf & HF_WF))
				p--;
			if (p == b0 || w.seq[p - 1] != wf)
				return no("%%%u %s: ahead of its flags", id, op_name(n.op));
		}
		wf = hopi(n.op).hf & HF_WF ? id : wf;
		on[id] = 1;
		writes(id);
	}
	//what isn't there any more
	for (u32 m = i + 1; m < e; m++)
	{
		const u32 id = w.seq[m];
		const irn& n = w.n[id];
		if (on[id] || n.op == OP_h_cvget || n.op == OP_h_cvput || n.op == OP_h_pinwr)
			continue;
		const u32 s = n.op == OP_a32_ltlk ? slot_of(n.a[0]) : 0;
		if (n.op == OP_a32_ltlk ? !(x.fl & EF_UNK) && !(ss_has(x.chg, s) && ss_has(x.chg, s + 32)) : (kOps[n.op].fl & (OF_CALL | OF_SIDE | OF_TIME | OF_SYNC | OF_EXIT | OF_TERM | OF_MEMW | OF_SLOTW | OF_TRAP)) != 0)
			return no("%%%u %s: gone w/ a tail call", id, op_name(n.op));
	}
	//arguments , where it goes
	for (u32 m = i; m-- > b0 && !(kOps[w.n[w.seq[m]].op].fl & OF_CALL);)
		if (w.n[w.seq[m]].op == OP_h_cvput)
		{
			rset s = { { 0 } };
			put(s, cv_hr(w.aux[w.seq[m]]));
			if (!in_place(s, 0, "an argument"))
				return false;
		}
	if (!ind)
		return true;
	rset s = { { 0 } };
	wants(f, last, s);
	if (tv ? okind(t.a[0]) != K_VAL || val_id(t.a[0]) != tv : (t.a[0] | OV_KILL) != (cn.a[0] | OV_KILL))
		return no("%%%u: a tail call to another address", last);
	return in_place(s, tv ? tv + 1 : 0, "the callee's address");
}

//---- a table ----
//the compare of a case : the value's row , what it is compared with , 0 : no case
static u32 case_of(u32 b, u32* k)
{
	const nfn& w = *S.w;
	const u32 e = blk_lim(w, b);
	if (w.b[b].seq_len < 3)
		return 0;
	const irn &j = w.n[w.seq[e - 1]], &c = w.n[w.seq[e - 2]];
	if (!(w.b[b].fl & BF_SW) || j.op != OP_a32_bcc || imm_val(j.a[0]) != 0 || c.op != OP_a32_cmp || okind(c.a[0]) != K_VAL)
		return 0;
	if (okind(c.a[1]) == K_VAL && w.n[val_id(c.a[1])].op != OP_h_const)
		return 0;
	*k = okind(c.a[1]) == K_VAL ? w.aux[val_id(c.a[1])] : (u32)imm_val(c.a[1]);
	return e - 2;
}
//the guest register's value a case compares : the slot it is of
static u32 case_v(u32 cmp)
{
	const nfn& w = *S.w;
	u32 v = val_id(w.n[w.seq[cmp]].a[0]);
	//(its low bits are nobody's)
	for (u32 n = 0; w.n[v].op == OP_a32_bic && okind(w.n[v].a[0]) == K_VAL && n < 4; n++)
		v = val_id(w.n[v].a[0]);
	return v;
}
static bool table_is(u32 b)
{
	const nfn &f = *S.f, &w = *S.w;
	const u32 e = blk_lim(w, b), fe = blk_lim(f, b), id = f.seq[fe - 1];
	const irn &t = f.n[id], &j = w.n[w.seq[e - 1]];
	u32 k = 0, i = blk_beg(w, b);
	const u32 c = case_of(b, &k);
	if (!c || k != w.b[b].tpc || k != f.b[b].tpc)
		return no("%%%u: a table's case w/o a compare", id);
	const u32 gi = w.gidx[w.seq[e - 1]];
	if (f.gidx[id] != gi)
		return no("%%%u: another insn's table", id);
	const bool one = t.op == OP_a32_swc;
	if (!one)
	{
		//the first : its index , nothing else can come (aot_find)
		bool all = false;
		for (u32 q = 0; aot_cur.p && q < aot_cur.p->jt.n && gi < w.ng; q++)
			all |= aot_cur.p->jt[q].pc == w.g[gi].gpc && aot_cur.p->jt[q].all;
		if (!all)
			return no("%%%u: a table that may be left out", id);
		if ((t.a[0] | OV_KILL) != (w.n[w.seq[c]].a[0] | OV_KILL))
			return no("%%%u: a table w/ another index", id);
		rset s = { { 0 } };
		wants(f, id, s);
		rset g = { { 0 } };
		put(g, mk_hr(A32C_G, f.aux[id]));
		if (meet(s, g))
			return no("%%%u: its table's register is the index's", id);
	}
	else if (blk_beg(f, b) + 1 != fe)
		return no("%%%u: more than a case", id);
	if (t.a[one ? 0 : 1] != j.a[1])
		return no("%%%u: a case goes to another block", id);
	//the rows that are left , the others' registers are nobody's in the cases
	u32 y = blk_beg(f, b);
	while (f.n[f.seq[y]].op == OP_a32_stk || f.n[f.seq[y]].op == OP_a32_prol)
		y++;
	for (; i < c; i++)
	{
		const u32 x = w.seq[i];
		if (!one && y + 1 < fe && f.seq[y] == x)
		{
			if (!same(x, w.n[x].op) || !map(x))
				return false;
			y++;
			continue;
		}
		if (kOps[w.n[x].op].fl & (OF_CALL | OF_SIDE | OF_TIME | OF_SYNC | OF_EXIT | OF_TERM | OF_MEMR | OF_MEMW | OF_SLOTW | OF_TRAP))
			return no("%%%u %s: gone w/ a table", x, op_name(w.n[x].op));
		rset s = { { 0 } }, l = { { 0 } };
		gives(w, x, s);
		if (!one)
			wants(f, id, l);
		for (u32 q = 0; q < 2; q++)
			for (u32 z = 0; z < HB_MAX && f.b[b].succ[q] != NIR_NOBLK; z++)
				l.u[z] |= in_[f.b[b].succ[q]].u[z];
		if (meet(s, l))
			return no("%%%u %s: gone w/ a table , somebody wants it", x, op_name(w.n[x].op));
	}
	if (y + 1 != fe)
		return no("%%%u %s: it wasn't there", f.seq[y], op_name(f.n[f.seq[y]].op));
	const u32 nx = w.b[b].succ[1];
	const opnd g = t.a[one ? 1 : 2];
	if (!g)
		return true;
	u32 k1 = 0;
	const u32 c1 = nx != NIR_NOBLK ? case_of(nx, &k1) : 0;
	if (!c1 || okind(g) != K_BLK || blk_id(g) != nx || w.b[nx].npred != 1)
		return no("%%%u: the case behind it isn't the next compare", id);
	//(loaded again in each of them , or not)
	const u32 v = case_v(c), v1 = case_v(c1);
	const irn &p = w.n[v], &q = w.n[v1];
	if (v != v1 && !(p.op == q.op && (p.op == OP_h_ldctx || p.op == OP_h_pinrd) && p.a[0] == q.a[0]))
		return no("%%%u: the next case is of another value", id);
	return true;
}

static bool block(u32 b)
{
	const nfn &f = *S.f, &w = *S.w;
	S.b = b;
	u32 i = blk_beg(w, b), j = blk_beg(f, b);
	const u32 e = blk_lim(w, b), fe = blk_lim(f, b);
	if (e == i || fe == j)
		return no("nothing in it");
	const u32 lop = f.n[f.seq[fe - 1]].op;
	if (lop == OP_a32_sw || lop == OP_a32_swc)
		return table_is(b);
	for (; j < fe; j++)
	{
		const u32 id = f.seq[j], op = f.n[id].op;
		if (id >= w.nn)
		{
			//(av_check says what they do , where they can't be)
			if (op == OP_a32_prol || op == OP_a32_stk || (op == OP_a32_fchg && i + 1 == e && w.n[w.seq[i]].op == OP_h_ret))
				continue;
			return i < e && tail_is(i, e - 1, j, fe);
		}
		if (i >= e || w.seq[i] != id)
			return i < e && (w.n[w.seq[i]].op == OP_h_call || w.n[w.seq[i]].op == OP_h_call_ind) ? tail_is(i, e - 1, j, fe) : no("%%%u %s: it isn't in its place", id, op_name(op));
		const u32 o = w.n[id].op;
		i++;
		if (op == OP_a32_gchg && o == OP_h_gblk)
		{
			if (!once(b))
				return no("%%%u: a head that has to look at the time", id);
			if (!same(id, op, 1))
				return false;
			continue;
		}
		if (f.fr.on && (o == OP_h_gblk || o == OP_h_gchg))
		{
			if (!same(id, o == OP_h_gblk ? OP_a32_gblk : OP_a32_gchg, 1) || (o == OP_h_gblk && !map(id)))
				return false;
			continue;
		}
		const u32 want = !f.fr.on ? o : o == OP_h_call       ? (u32)OP_a32_call
		                                : o == OP_h_call_ind ? (u32)OP_a32_calli
		                                  : o == OP_h_ret    ? (u32)OP_a32_fret
		                                                     : o;
		if (!same(id, want) || !map(id))
			return false;
	}
	if (i != e)
		return no("%%%u %s: it is gone", w.seq[i], op_name(w.n[w.seq[i]].op));
	return true;
}
bool av_rows(const nfn& was, const nfn& f, char* err, u32 errcap)
{
	const av_clock clock;
	S = { &was, &f, err, errcap, 0, false };
	if (f.nb != was.nb || f.fr.cv.ni != was.fr.cv.ni || f.fr.cv.no != was.fr.cv.no || memcmp(f.fr.cv.in, was.fr.cv.in, sizeof(f.fr.cv.in)) || memcmp(f.fr.cv.out, was.fr.cv.out, sizeof(f.fr.cv.out)))
		return no("other blocks , or another convention");
	alive();
	for (u32 k = 0; k < f.nrpo; k++)
		if (!block(f.rpo[k]))
			return no("other rows");
	if (av_tap.rows)
		av_tap.rows(was, f);
	return true;
}
