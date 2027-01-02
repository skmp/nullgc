//P_note (M , ssa , behind P_unswitch) : a loop that copies vertices by a list of their numbers notes the numbers for the gx thread
//(gc/gx/gx_note.h) . what such a loop is , by what it does :
//  inner , no call , one way in and one way around , left at one place by a count , each time around as many bytes into the pipe ,
//  its position in a value over the head (P_pipe) , no other store
//  a number of 16 bits or less out of ram at an address that isn't the same each time . what comes of it , of what is from outside
//  of the loop and of ram at addresses made of those is the same whenever the number is . the bytes that aren't are the note's rest
//nt_open in front of the loop , nt_put behind the number's load , nt_end where it is left . where C comes in or guest code may run
//the running side ends it (gx_note_end) : the word the numbers go by is 0 then , as for whoever comes into the loop from
//elsewhere , and nt_put stores nothing
#include "aot_share.h"
#include "aot_nat.h"
#include "gc/gc_context.h"
#include "gc/gx/gx_note.h"
#include "gc/jit/a32_enc.h"
#include "gc/jit/passes.h"
#include "gc/jit/ssa.h"

u32 nt_n[NTW_COUNT];
void (*nt_say)(const nfn& f, u32 h, u32 why, u32 pass, u32 rest);

//---- what a value is made of ----
#define NV_NUM 1//of the number
#define NV_REST 2//of something else that changes
#define NV_ELEM 4//read at an address made of the number
static u8 cls[NIR_MAXN];
struct nt_loop
{
	u32 h, pre, x;//x : the block it is left from
	u32 num;//the number's load
	u32 pass, rest, sure;//bytes , a bit for each 4 that aren't by the number , so many that are
	opnd pos;//the pipe's position on the way in
	//the count : v + step each time , a test of v + k against b
	u32 v, k;
	bool up;
	opnd b;
	s32 more;//times behind the one where v + k is b
};
static opnd on_way(const nfn& f, u32 id, u32 h, u32 from)
{
	const u32 l = pool_idx(f.n[id].a[0]);
	for (u32 i = 0; i < f.b[h].npred; i++)
		if (f.pred[f.b[h].pred_ofs + i] == from)
			return list_at(f, l, i);
	return 0;
}
static u32 cls_of(const nfn& f, opnd o, u32 h)
{
	return okind(o) != K_VAL || !sh_in(sh.blk[val_id(o)], h) ? 0 : cls[val_id(o)];
}
static u32 put_n(u32 op)
{
	return op == OP_gp_put8 ? 1 : op == OP_gp_put16   ? 2
	                              : op == OP_gp_put32 ? 4
	                                                  : 0;
}
static bool is_num(u32 op)
{
	return op == OP_ld8 || op == OP_ld16 || op == OP_ld16s;
}
//what may be in such a loop besides values , loads and the pipe
static bool still(u32 op)
{
	return op == OP_gblk || op == OP_gchg || op == OP_gcyc || op == OP_st_slot || op == OP_ld_slot || op == OP_rmk || op == OP_ahead || op == OP_pld || op == OP_br || op == OP_cbr || op == OP_phi || (op >= OP_gp_put8 && op <= OP_gp_chk);
}
//the bytes of a pass if its number is node num (NIR_NOBLK : their count alone)
static u32 bytes(const nfn& f, nt_loop& l, u32 num)
{
	static u32 at[NIR_MAXB];//written when a block is entered , + 1
	static u32 mv[NIR_MAXB];//.. , what the position moved by , + 1
	u8 by[NT_PASS];
	memset(by, 0, sizeof(by));
	memset(at, 0, f.nb * sizeof(at[0]));
	memset(mv, 0, f.nb * sizeof(mv[0]));
	at[l.h] = mv[l.h] = 1;
	bool any = false;//a branch by something else
	for (u32 r = f.rpoi[l.h]; r < f.nrpo; r++)
	{
		const u32 b = f.rpo[r];
		if (!sh_in(b, l.h))
			continue;
		u32 w = at[b] - 1, m = mv[b] - 1;
		const bool own = any && !cfg_dom(f, b, sh.back[l.h]);
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
		{
			const u32 id = f.seq[i], op = f.n[id].op;
			const irn& n = f.n[id];
			u32 c = 0;
			if (op == OP_phi)
			{
				for (u32 k = 0; k < list_len(f, pool_idx(n.a[0])) && b != l.h; k++)
					c |= cls_of(f, list_at(f, pool_idx(n.a[0]), k), l.h);
				c |= b == l.h || any ? NV_REST : 0;
			}
			else
				for (u32 k = 0; k < kOps[op].na; k++)
					c |= cls_of(f, n.a[k], l.h);
			if (aot_acc_n(op) && (c & NV_NUM))
				c = (c & ~NV_NUM) | NV_ELEM;
			if (id == num)
				c = NV_NUM;
			if (op == OP_ld_slot)
				c = NV_REST;
			cls[id] = (u8)c;
			if (const u32 z = put_n(op))
			{
				c = cls_of(f, n.a[1], l.h) | (own ? NV_REST : 0);
				const u32 o = m + (u32)imm_val(n.a[2]);
				if (o + z > NT_PASS)
					return 0;
				for (u32 k = 0; k < z; k++)
					by[o + k] |= (u8)c;
				w += z;
			}
			if (op == OP_gp_adv || op == OP_gp_chk)
				m += (u32)imm_val(n.a[1]);
			if (op == OP_cbr && b != l.x)
				any |= (cls_of(f, n.a[0], l.h) & NV_REST) != 0;
		}
		for (u32 k = 0; k < 2; k++)
		{
			const u32 t = f.b[b].succ[k];
			if (!sh_in(t, l.h))
				continue;
			//(the head : all of them are written and the position is there)
			if (t == l.h ? m != w : (at[t] && (at[t] != w + 1 || mv[t] != m + 1)))
				return 0;
			if (t == l.h)
			{
				l.pass = w;
				continue;
			}
			at[t] = w + 1;
			mv[t] = m + 1;
		}
	}
	//the test is behind the last of them
	if (!l.pass || at[l.x] == 0)
		return 0;
	u32 w = at[l.x] - 1, sure = 0;
	for (u32 i = blk_beg(f, l.x); i < blk_lim(f, l.x); i++)
		w += put_n(f.n[f.seq[i]].op);
	if (w != l.pass)
		return 0;
	l.rest = 0;
	for (u32 o = 0; o < l.pass; o += 4)
	{
		u32 c = 0;
		for (u32 k = o; k < o + 4 && k < l.pass; k++)
			c |= by[k];
		//(what is made of the number itself isn't a copy)
		if (c & (NV_REST | NV_NUM))
			l.rest |= 1u << o / 4;
		else if (c & NV_ELEM)
			sure += 4;
	}
	return sure;
}

//---- how often ----
enum
{
	RL_EQ,
	RL_LT,
	RL_GT
};
//c (or its opposite) is a ? b , rel RL_* , not : it isn't
static bool test(const nfn& f, opnd c, opnd* a, opnd* b, u32* rel, bool* no, bool* sg)
{
	for (u32 d = 0; d < 4; d++)
	{
		c = sh_r(c);
		if (okind(c) != K_VAL || val_res(c))
			return false;
		const irn& n = f.n[val_id(c)];
		if (n.op == OP_not)
		{
			*no = !*no;
			c = n.a[0];
			continue;
		}
		const irn* m = &n;
		*rel = RL_EQ;
		if (n.op == OP_crbit)
		{
			const u32 i = (u32)imm_val(n.a[1]) & 3;
			if (okind(n.a[0]) != K_VAL || i > 2)
				return false;
			m = &f.n[val_id(n.a[0])];
			if (m->op != OP_cmp4s && m->op != OP_cmp4u)
				return false;
			*rel = i == 0 ? RL_LT : i == 1 ? RL_GT
			                               : RL_EQ;
			*sg = m->op == OP_cmp4s;
		}
		else if (n.op != OP_cmpeq)
			return false;
		*a = m->a[0];
		*b = m->a[1];
		return true;
	}
	return false;
}
static bool count(const nfn& f, nt_loop& l)
{
	const irn& t = f.n[sh_term(f, l.x)];
	opnd a, b;
	u32 rel, step, k;
	bool no = false, sg = true;
	if (t.op != OP_cbr || !test(f, t.a[0], &a, &b, &rel, &no, &sg))
		return false;
	//(what it says while the loop goes on)
	no ^= !sh_in(blk_id(t.a[1]), l.h);
	if (sh_out(f, a, l.h))
	{
		const opnd q = a;
		a = b;
		b = q;
		rel = rel == RL_EQ ? RL_EQ : rel ^ RL_LT ^ RL_GT;
	}
	if (!sh_out(f, b, l.h) || sh_out(f, a, l.h))
		return false;
	const opnd v = sh_root(f, a, &k);
	if (okind(v) != K_VAL || val_res(v) || f.n[val_id(v)].op != OP_phi || sh.blk[val_id(v)] != l.h || !sh_ind(f, v, l.h, &step) || (step != 1 && step != ~0u))
		return false;
	l.v = val_id(v);
	l.k = k;
	l.up = step == 1;
	l.b = b;
	l.more = 1;
	//!= b , or b not come to yet
	if (rel == RL_EQ)
		return no;
	if (!no)
		return rel == (l.up ? RL_LT : RL_GT);
	//up to b and once more : not where there is nothing behind b
	u32 c;
	l.more = 2;
	return sg && rel == (l.up ? RL_GT : RL_LT) && sh_k(f, b, &c) && c + 0x80000000 - 1 < 0xFFFFFFFE;
}

//---- a loop ----
static u32 look(const nfn& f, u32 h, nt_loop& l)
{
	l = {};
	l.h = h;
	l.pre = sh.pre[h];
	l.x = NIR_NOBLK;
	bool put = false, ld = false, one = true, st = false, odd = false;
	for (u32 r = f.rpoi[h]; r < f.nrpo; r++)
	{
		const u32 b = f.rpo[r];
		if (!sh_in(b, h))
			continue;
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
		{
			const u32 op = f.n[f.seq[i]].op;
			put |= put_n(op) || op == OP_gp_w8 || op == OP_gp_w16 || op == OP_gp_w32;
			const bool in = aot_acc_n(op) && kOps[op].nr;
			ld |= is_num(op);
			st |= (kOps[op].fl & OF_MEMW) != 0;
			odd |= !in && !(kOps[op].fl & OF_PURE) && !still(op);
		}
		for (u32 k = 0; k < 2; k++)
			if (const u32 t = f.b[b].succ[k]; t != NIR_NOBLK && !sh_in(t, h))
			{
				one &= l.x == NIR_NOBLK;
				l.x = b;
			}
		if (sh.lh[b] != h)
			return NTW_NOT;
	}
	if (!put)
		return NTW_NOT;
	if (!ld)
		return NTW_NONUM;
	if (sh.call[h])
		return NTW_CALL;
	if (l.pre == SH_NOL || sh.back[h] == SH_NOL)
		return NTW_WAYS;
	if (st)
		return NTW_STORE;
	if (odd)
		return NTW_OP;
	if (!one || l.x == NIR_NOBLK || !cfg_dom(f, l.x, sh.back[h]))
		return NTW_WAYS;
	for (u32 i = blk_beg(f, h); i < blk_lim(f, h) && f.n[f.seq[i]].op == OP_phi; i++)
		if (f.aux[f.seq[i]] == (SSA_PHI_HOME | S_GP))
			l.pos = on_way(f, f.seq[i], h, l.pre);
	if (okind(l.pos) != K_VAL)
		return NTW_POS;
	if (!count(f, l))
		return NTW_COUNT_;
	nt_loop best = l;
	bool same = false;
	for (u32 r = f.rpoi[h]; r < f.nrpo; r++)
		for (u32 b = f.rpo[r], i = blk_beg(f, b); sh_in(b, h) && i < blk_lim(f, b); i++)
			if (const u32 id = f.seq[i]; is_num(f.n[id].op) && cfg_dom(f, b, sh.back[h]))
			{
				nt_loop t = l;
				bytes(f, t, NIR_NOBLK);
				same |= t.pass != 0;
				//(not one that is the same each time , nor the element's own)
				if (!(cls_of(f, f.n[id].a[0], h) & NV_REST))
					continue;
				t.pass = 0;
				t.sure = bytes(f, t, id);
				t.num = id;
				if (t.sure > best.sure)
					best = t;
			}
	if (!same)
		return NTW_BYTES;
	if (best.sure < 8 || best.pass & 3)
		return NTW_NONUM;
	l = best;
	u32 v0, b;
	if (sh_k(f, on_way(f, l.v, h, l.pre), &v0) && sh_k(f, l.b, &b))
		if (const u32 n = (l.up ? b - v0 - l.k : v0 + l.k - b) + (u32)l.more; n < NT_MIN || n > NT_MAX)
			return NTW_SHORT;
	return NTW_OK;
}
//the ways into loops h[0 .. n) that are one of two a test takes get a block
static void fronts(nfn& f, const u16* h, u32 n)
{
	static u16 opred[NIR_MAXPRED], ofs[NIR_MAXB], cnt[NIR_MAXB], from[NIR_MAXB];
	const u32 nb = f.nb;
	memcpy(opred, f.pred, f.npred * sizeof(u16));
	for (u32 b = 0; b < nb; b++)
	{
		ofs[b] = f.b[b].pred_ofs;
		cnt[b] = f.b[b].npred;
		from[b] = (u16)b;
	}
	nb_begin(f);
	for (u32 b = 0; b < nb; b++)
	{
		nb_at(f, (u16)b);
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
			nb_keep(f, f.seq[i]);
	}
	for (u32 i = 0; i < n && !f.oflow; i++)
	{
		const u32 p = sh.pre[h[i]];
		irn& t = f.n[f.seq[blk_lim(f, p) - 1]];
		const u32 at = nir_blk(f, 0);
		if (f.oflow)
			break;
		from[at] = (u16)p;
		for (u32 j = 1; j < 3; j++)
			if (blk_id(t.a[j]) == h[i])
				t.a[j] = mk_blk(at);
		nb_at(f, (u16)at);
		nb_add(f, OP_br, T_NONE, mk_blk(h[i]), 0, 0, 0, NIR_NOGI);
	}
	nb_end(f);
	if (f.oflow)
		return;
	nir_succ_from_terms(f);
	cfg_build(f);
	for (u32 b = 0; b < nb && !f.oflow; b++)
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b) && f.n[f.seq[i]].op == OP_phi; i++)
		{
			static opnd v[NIR_MAXPRED];
			irn& q = f.n[f.seq[i]];
			const u32 l = pool_idx(q.a[0]), np = f.b[b].npred;
			for (u32 j = 0; j < np; j++)
				for (u32 k = 0; k < cnt[b]; k++)
					if (opred[ofs[b] + k] == from[f.pred[f.b[b].pred_ofs + j]])
						v[j] = list_at(f, l, k);
			q.a[0] = mk_pool(nir_list(f, v, np));
		}
}
static void put_in(nfn& f, const nt_loop& l)
{
	const u32 at = sh_term(f, l.pre);
	const opnd v = on_way(f, l.v, l.h, l.pre);
	u32 b;
	opnd n;
	if (!l.up && sh_k(f, l.b, &b))
		n = sh_sum(f, v, l.k - b + (u32)l.more, at);
	else
	{
		const opnd a = sh_sum(f, v, l.k, at);
		n = mk_val(sh_node(f, OP_sub, T_I32, l.up ? l.b : a, l.up ? a : l.b, 0, at), 0);
		n = sh_sum(f, n, (u32)l.more, at);
	}
	const opnd w = sh_kop(f, l.rest);
	const u32 id = sh_node(f, OP_nt_open, T_NONE, l.pos, n, l.pass, at);
	if (f.oflow)
		return;
	f.n[id].a[2] = w;
	u32 i = blk_beg(f, sh.blk[l.num]);
	while (f.seq[i] != l.num)
		i++;
	sh_node(f, OP_nt_put, T_NONE, mk_val(l.num, 0), 0, 0, f.seq[i + 1]);
	const u32 out = f.b[l.x].succ[sh_in(f.b[l.x].succ[0], l.h)];
	sh_node(f, OP_nt_end, T_NONE, 0, 0, 0, sh_body(f, out));
}
static void note_run(nfn& f, const jit_profile&)
{
	if (!aot_cur.p || f.oflow)
		return;
	static u16 hs[NIR_MAXB], two[NIR_MAXB];
	u32 n = 0, n2 = 0;
	nt_loop l;
	const aot_cfn* const c = aot_cur.fn < aot_cur.p->fn.n ? aot_config_fn(*aot_cur.p->cfg, aot_cur.p->fn[aot_cur.fn].pc) : 0;
	const bool off = c && (c->fl & ACF_NONOTE);
	sh_look(f);
	for (u32 r = 0; r < f.nrpo; r++)
	{
		const u32 h = f.rpo[r];
		if (sh.lh[h] != h)
			continue;
		u32 why = look(f, h, l);
		why = off && why == NTW_OK ? (u32)NTW_OFF : why;
		aot_cur.nonote += why == NTW_OFF;
		nt_n[why]++;
		if (nt_say && why != NTW_NOT)
			nt_say(f, h, why, l.pass, l.rest);
		if (why != NTW_OK)
			continue;
		hs[n++] = (u16)h;
		if (f.b[l.pre].succ[1] != NIR_NOBLK)
			two[n2++] = (u16)h;
	}
	if (!n)
		return;
	if (n2)
	{
		fronts(f, two, n2);
		if (f.oflow)
			return;
		sh_look(f);
	}
	for (u32 i = 0; i < n && !f.oflow; i++)
	{
		verify(look(f, hs[i], l) == NTW_OK && f.b[l.pre].succ[1] == NIR_NOBLK);
		put_in(f, l);
	}
	sh_apply(f);
}
const jit_pass P_note = { "note", note_run, P_MIR | P_SSA, 0, P_USES | P_CFG };

//---- the validator ---- (M and H , beside the pipe's : aot_pipe_valid) between an nt_open and an nt_end : one nt_put for as many bytes
//as it said , in the note before anybody is told of the pass's last one , no call , no way out of the function
bool nv_row(u32 op)
{
	return (op >= OP_nt_open && op <= OP_nt_end) || (op >= OP_a32_ntopen && op <= OP_a32_ntend);
}
const char* nv_step(const nfn& f, u32 id, nv_at& a, u32 w)
{
	const u32 op = f.n[id].op, was = h_was(op);
	if (op == OP_nt_open || op == OP_a32_ntopen)
	{
		u32 rest;
		if (a.on)
			return "one is open";
		a = { 1, 0, 0, f.aux[id] };
		return !sh_k(f, f.n[id].a[2], &rest) || a.pass < 4 || a.pass > NT_PASS || (a.pass & 3) || (rest >> (a.pass / 4 - 1) >> 1) ? "no such pass" : 0;
	}
	if (op == OP_nt_end || op == OP_a32_ntend)
	{
		a = {};
		return 0;
	}
	const bool put = op == OP_nt_put || op == OP_a32_ntput;
	if (!a.on)
		return put ? "none is open" : 0;
	const bool full = a.w == a.pass;
	if (w || put)
	{
		if (a.on == 2)
			return "not on every way";
		if (full && !a.put)
			return "a pass w/o its number";
		if (full)
			a.w = a.put = 0;
		if (put)
			return a.put++ ? "two numbers for a pass" : 0;
		a.w += w;
		return a.w > a.pass ? "over the end of a pass" : 0;
	}
	if ((op >= OP_gp_chk && op <= OP_gp_close) || (op >= OP_a32_gpchk && op <= OP_a32_gpend) || was == OP_gblk || was == OP_h_gblk || op == OP_a32_gblk)
		return full && !a.put ? "it may be seen , its number isn't there" : 0;
	if (kOps[was].fl & OF_CALL)
		return "a call";
	return (kOps[was].fl & OF_TERM) && (kOps[was].fl & OF_EXIT) ? "a way out" : 0;
}
//where ways meet
const char* nv_out(nv_at& a)
{
	if (a.on != 1 || a.w != a.pass)
		return 0;
	if (!a.put)
		return "a pass w/o its number";
	a.w = a.put = 0;
	return 0;
}
const char* nv_meet(nv_at& x, const nv_at& c, bool first, bool* chg)
{
	if (!first && (x.on == 2 || (x.on == c.on && x.w == c.w && x.put == c.put && x.pass == c.pass)))
		return 0;
	if (!first && x.on == 1 && c.on == 1)
		return "not as on the other ways";
	x = first ? c : nv_at{ 2, 0, 0, 0 };
	*chg = true;
	return 0;
}

//---- rows ---- (irint : as the code does , the note is a real one)
void ev_nt_open(u64* r, const u64* a, u32 aux)
{
	gx_note_loop((u32)a[0], (u32)a[1], aux, (u32)a[2]);
}
void ev_nt_put(u64* r, const u64* a, u32 aux)
{
	gx_note_put((u16)a[0]);
}
void ev_nt_end(u64* r, const u64* a, u32 aux)
{
	gc_ctx()->NT_CTX = 0;
}
static bool sel_nt(sctx& S, u32 id, const irn& n)
{
	static_assert(OP_a32_ntend - OP_a32_ntopen == OP_nt_end - OP_nt_open, "a row each , in order");
	const opnd a = n.op == OP_nt_end ? 0 : s_reg(S, n.a[0], T_I32), b = n.op == OP_nt_open ? s_reg(S, n.a[1], T_I32) : 0;
	s_add(S, (u16)(n.op - OP_nt_open + OP_a32_ntopen), T_NONE, a, b, n.a[2], S.f->aux[id]);
	return true;
}
void a32_sel_note_reg(sel_reg_fn* reg)
{
	for (u32 op = OP_nt_open; op <= OP_nt_end; op++)
		reg(op, sel_nt);
}
bool a32_emit_note(ectx& E, u32 id)
{
	const nfn& f = *E.f;
	const irn& n = f.n[id];
	cbuf& c = *E.c;
	if (n.op < OP_a32_ntopen || n.op > OP_a32_ntend)
		return false;
	//(the jit's runtime has none of it)
	if (!E.nat && !E.tmode)
		return true;
	const s32 at = a32_cofs(CTX_OFS(NT_CTX));
	if (n.op == OP_a32_ntopen)
	{
		u32 rest;
		verify(sh_k(f, n.a[2], &rest));
		if (E.nat)
			an_c_note(E, id, hreg_of(f, n.a[0]), hreg_of(f, n.a[1]), f.aux[id], rest);
		return true;
	}
	if (n.op == OP_a32_ntput)
	{
		a_ldr(c, A32_IP, A32_BASE, at);
		a_cmp(c, A32_IP, a_imm(0));
		a_strh_post(c, hreg_of(f, n.a[0]), A32_IP, 2, AC_NE);
		a_str(c, A32_IP, A32_BASE, at, AC_NE);
		return true;
	}
	a_mov(c, A32_IP, a_imm(0));
	a_str(c, A32_IP, A32_BASE, at);
	return true;
}
