//vertex kernels , nir -> code (xk.h) :
//  tie : a copy of what a tied result would take from others , core registers in the generator's order
//  fill : the scheduler's input , registers of 8 bytes , what is tied is one value . no order fits : some values go to the stack (or are
//  read or made again) and once more
//  plan : the final list : the rows in their order , where a pointer moves
//  replay : that list on registers that know what is in them , against the nir as it came in
//  code
#include "xk.h"
#include "xk_poll.h"
#include "gc/jit/a32_vec.h"
#include "gc/jit/a32_enc.h"
#include <stdarg.h>

//the scheduler's classes are the rows'
static_assert((u32)QC_FP == XVQ_FP && (u32)QC_MLA == XVQ_MLA && (u32)QC_INT == XVQ_INT && (u32)QC_SH == XVQ_SH && (u32)QC_MULL == XVQ_MULL && (u32)QC_TRN == XVQ_TRN && (u32)QC_DUP == XVQ_DUP && (u32)QC_LD == XVQ_LD && (u32)QC_ST == XVQ_ST && (u32)QC_ARM == XVQ_ARM, "");

#define XB_N 2048//nodes , the copies' and spills' too
#define XB_NO 0xFFFF
#define XB_REGS 0x5FFFu//r0-r12 lr
#define XB_ROUNDS 12//orders tried , w/ more on the stack each time
//what a core register has besides a value (2 * node + result)
enum : u32
{
	XT_K = 0x20000,
	XT_N,
	XT_STEP,
	XT_NONE
};
//one of the final list : n nodes from in.op[]'s place i of sq on , or a move of rn by ofs
struct xb_rec
{
	u16 i;
	u8 n;//0 : a move
	xv_at m;
};
struct xb_mem
{
	u16 i, root;//its place in the order it came in , XB_NO : any address
	s32 lo, hi;
	bool st, known;
};
struct xk_bw
{
	qs_in in;
	qs_out out;
	nfn* f;
	const char* why;
	u32 n0, ns, ns0;
	u16 sq[XB_N], sq0[XB_N];//the order now , as it came in
	irn on[XB_N];//as it came in
	u32 oaux[XB_N];
	u16 org[XB_N];//a node made again : of which one
	u16 a[XB_N * 2], b[XB_N * 2], c[XB_N * 2], d[XB_N * 2];//by value
	u16 web[XB_N * 2];
	u16 opi[QS_OPS];//a scheduler's op : its first node's place in sq
	u8 opn[QS_OPS];
	u16 lst[NIR_JIT_MAXPOOL];//a list's group , its new list
	s32 pr[XB_N + 1];
	//core registers
	u32 used, held;//ever , for the whole loop
	u8 kreg, nreg, sreg;//XW_NONE : none (n : on the stack)
	s32 step;//sreg's
	u32 nslot;
	xb_rec rec[XB_N * 2];
	u32 nrec;
	u16 nx[XB_N];//the next op w/ the same pointer
	u32 dt[32], st[XV_SLOTS][2], ct[16];
	s32 cd[16];
	u8 seen[XB_N];
	xb_mem mem[XB_N];
	u32 nmem;
};
static u32 bw_size()
{
	return ((u32)sizeof(xk_bw) + 15) / 16 * 16;
}
const u32 xk_bw_size = bw_size() + qs_work_size;

void xk_die(const nfn* f, const char* fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	printf("vertex kernel : ");
	vprintf(fmt, ap);
	printf("\n");
	va_end(ap);
	if (f)
		nir_dump(*f, stdout);
	fflush(stdout);
	die("a vertex kernel is wrong");
	abort();
}

static inline u32 vi(opnd o)
{
	return val_id(o) * 2 + val_res(o);
}
static inline u32 vty(const nfn& f, u32 v)
{
	return res_ty(f.n[v >> 1], v & 1);
}
//fn(operand) for each value a row reads , the ones in its list too
template<typename T>
static inline void uses(const nfn& f, const irn& n, T fn)
{
	for (u32 k = 0; k < 3; k++)
		if (okind(n.a[k]) == K_VAL)
			fn(n.a[k]);
		else if (n.op == OP_a32_vstl && okind(n.a[k]) == K_POOL)
			for (u32 l = pool_idx(n.a[k]), i = 0; i < list_len(f, l); i++)
				fn(list_at(f, l, i));
}
//the operand result r is tied to , 0 : none (or nothing is there)
static inline opnd tied(const irn& n, u32 r, u32* k = 0)
{
	const hcon& c = hopi(n.op).r[r];
	if (c.k != HK_TIED)
		return 0;
	if (k)
		*k = c.reg;
	return n.a[c.reg];
}
//how many nodes at place i are one insn (a vldm , an ldm)
static u32 grp(const xk_bw* w, u32 i)
{
	const nfn& f = *w->f;
	const u32 id = w->sq[i], op = f.n[id].op, x = xvm_x(f.aux[id]);
	u32 n = 1;
	if (x && (op == OP_a32_vldc || op == OP_a32_xld))
		while (i + n < w->ns && f.n[w->sq[i + n]].op == op && xvm_x(f.aux[w->sq[i + n]]) == x)
			n++;
	return n;
}
//a memory row's pointer , 0 : none , or the constants (XT_K) , the stack
static opnd ptr_of(const irn& n)
{
	switch (n.op)
	{
	case OP_a32_vld1:
	case OP_a32_vlda:
	case OP_a32_xld:
	case OP_a32_xldb:
	case OP_a32_xldh:
	case OP_a32_xpld:
		return n.a[0];
	case OP_a32_vldh:
	case OP_a32_vldl:
	case OP_a32_vst1:
	case OP_a32_vstl:
	case OP_a32_xst:
		return n.a[1];
	}
	return 0;
}
static bool is_k(u32 op)
{
	return op == OP_a32_vldc || op == OP_a32_xldc;
}
static bool is_st(u32 op)
{
	return op == OP_a32_vst1 || op == OP_a32_vstl || op == OP_a32_xst;
}
static u16 node(xk_bw* w, u32 op, u32 ty, opnd a0, u32 aux, u32 org)
{
	nfn& f = *w->f;
	if (f.nn >= XB_N || w->ns + 1 >= XB_N)
	{
		w->why = "too many rows";
		return 0;
	}
	const u16 id = nir_node(f, (u16)op, (u8)ty, a0, 0, 0, aux, NIR_NOGI);
	if (f.oflow)
		xk_die(&f, "the arena is full");
	w->org[id] = (u16)org;
	return id;
}
static void insert(xk_bw* w, u32 at, u16 id)
{
	memmove(&w->sq[at + 1], &w->sq[at], (w->ns - at) * 2);
	w->sq[at] = id;
	w->ns++;
}

//---- ties and lists
//w->c : a value's list (its first pool index + 1)
static void lists(xk_bw* w)
{
	const nfn& f = *w->f;
	xk_fill(w->c, 0, f.nn * 4);
	for (u32 i = 0; i < w->ns; i++)
	{
		if (!(i & 7))
			xk_poll();
		const irn& n = f.n[w->sq[i]];
		if (n.op != OP_a32_vstl)
			continue;
		const u32 l = pool_idx(n.a[0]);
		if (w->c[vi(list_at(f, l, 0))])
			continue;
		for (u32 k = 0; k < list_len(f, l); k++)
			w->c[vi(list_at(f, l, k))] = (u16)(l + 1);
	}
}
static bool tie(xk_bw* w)
{
	nfn& f = *w->f;
	u16 *lu = w->a, *wg = w->b;//a value's last use , the group its register is in already
	xk_fill(lu, 0, f.nn * 4);
	xk_fill(wg, 0, f.nn * 4);
	xk_fill(w->lst, 0, f.npool * 2);
	for (u32 i = 0; i < w->ns; i++)
	{
		if (!(i & 7))
			xk_poll();
		uses(f, f.n[w->sq[i]], [&](opnd o) { lu[vi(o)] = (u16)i; });
	}
	lists(w);
	const u32 no = w->ns, np = f.npool;
	u16* q = w->nx;//(the new order)
	u32 m = 0, x = 0;
	for (u32 i = 0; i < no;)
	{
		xk_poll();
		const u32 g = grp(w, i), op = f.n[w->sq[i]].op;
		if (m + g + 6 > XB_N)
		{
			w->why = "too many rows";
			return false;
		}
		//each vldm , ldm a number of its own , alone : none
		if (op == OP_a32_vldc || op == OP_a32_xld)
		{
			x += g > 1;
			for (u32 j = 0; j < g; j++)
			{
				const u32 id = w->sq[i + j];
				f.aux[id] = XVM(xvm_ofs(f.aux[id]), g > 1 ? x : 0);
				if (g > 1)
					wg[id * 2] = (u16)(np + x);
			}
		}
		const u16 id = w->sq[i];
		opnd done = 0;
		for (u32 r = 0; r < kOps[op].nr; r++)
		{
			u32 k = 0;
			opnd a = tied(f.n[id], r, &k);
			const u32 v = id * 2 + r, L = w->c[v];
			u32 h = a ? wg[vi(a)] : 0;
			if (a && (lu[vi(a)] > i || (r && !((a ^ done) & (0xFFFF | OV_RES1))) || (h && L && h != L)))
			{
				const u16 t = node(w, OP_a32_vmov, vty(f, vi(a)), a, 0, XB_NO);
				if (w->why)
					return false;
				q[m++] = t;
				f.n[id].a[k] = mk_val(t, 0);
				h = 0;
			}
			else
				done = a;
			if (g == 1 && (L || h))
				wg[v] = (u16)(L ? L : h);
		}
		if (op == OP_a32_vstl)
		{
			//what is in a vldm's register isn't in a list's
			const u32 l = pool_idx(f.n[id].a[0]), c = w->c[vi(list_at(f, l, 0))] - 1, ln = list_len(f, l);
			if (!w->lst[c])
			{
				opnd y[XV_LIST];
				bool ch = false;
				for (u32 k = 0; k < ln; k++)
				{
					y[k] = list_at(f, l, k);
					if (wg[vi(y[k])] == c + 1)
						continue;
					const u16 t = node(w, OP_a32_vmov, vty(f, vi(y[k])), y[k], 0, XB_NO);
					if (w->why)
						return false;
					q[m++] = t;
					y[k] = mk_val(t, 0);
					ch = true;
				}
				w->lst[c] = ch ? nir_list(f, y, ln) : (u16)c;
				if (f.oflow)
					xk_die(&f, "the arena is full");
				//(0 is "not yet")
				w->lst[c]++;
			}
			f.n[id].a[0] = mk_pool(w->lst[c] - 1u);
		}
		for (u32 j = 0; j < g; j++)
			q[m++] = w->sq[i + j];
		i += g;
	}
	xk_copy(w->sq, q, m * 2);
	w->ns = m;
	return true;
}

//---- core registers , by the order the rows came in : the scheduler keeps to it for each register . the one free for longest first
static bool core(xk_bw* w, bool nstk)
{
	nfn& f = *w->f;
	u16* lu = w->a;
	u8 q[16];
	u32 nq = 0, free_ = XB_REGS;
	xk_fill(lu, 0, f.nn * 4);
	bool k = false;
	for (u32 i = 0; i < w->ns; i++)
	{
		if (!(i & 7))
			xk_poll();
		uses(f, f.n[w->sq[i]], [&](opnd o) { lu[vi(o)] = (u16)i; });
		k |= is_k(f.n[w->sq[i]].op);
	}
	w->used = w->held = 0;
	const auto take = [&](u32 r) {
		free_ &= ~(1u << r);
		w->used |= 1u << r;
		w->held |= 1u << r;
		return (u8)r;
	};
	w->kreg = k ? take(2) : (u8)XW_NONE;
	w->nreg = nstk ? (u8)XW_NONE : take(1);
	//(r3 is what the others are read from : the last one that is)
	static const u8 pool[13] = { 3, 12, 14, 4, 5, 6, 7, 8, 9, 10, 11, 1, 2 };
	for (u32 i = 0; i < w->ns; i++)
	{
		if (!(i & 63))
			xk_poll();
		const u32 id = w->sq[i];
		if (f.n[id].op != OP_a32_xarg)
			continue;
		u32 r = 16;
		if (xvm_x(f.aux[id]) == XK_AS && free_ & 1)
			r = 0;
		for (u32 j = xvm_x(f.aux[id]) == XK_AS; j < 13 && r == 16; j++)
			if (free_ >> pool[j] & 1)
				r = pool[j];
		if (r == 16)
			return false;
		f.hreg[id][0] = mk_hr(A32C_G, take(r));
	}
	for (u32 j = 0; j < 16; j++)
		if (free_ >> j & 1)
			q[nq++] = (u8)j;
	for (u32 i = 0; i < w->ns;)
	{
		if (!(i & 3))
			xk_poll();
		const u32 g = grp(w, i), id = w->sq[i], op = f.n[id].op;
		if (op == OP_a32_xarg)
		{
			i++;
			continue;
		}
		uses(f, f.n[id], [&](opnd o) {
			const u32 v = vi(o), h = f.hreg[v >> 1][v & 1];
			if (xv_size(vty(f, v)) || lu[v] >= i + g || w->held >> hr_reg(h) & 1)
				return;
			for (u32 j = 0; j < nq; j++)
				if (q[j] == hr_reg(h))
					return;
			q[nq++] = (u8)hr_reg(h);
		});
		if (f.n[id].ty != T_NONE && !xv_size(f.n[id].ty))
		{
			if (nq < g)
				return false;
			u32 l = 0;
			for (u32 j = 0; j < g; j++)
				l |= 1u << q[j];
			nq -= g;
			memmove(q, q + g, nq);
			w->used |= l;
			for (u32 j = 0; j < g; j++, l &= l - 1)
			{
				const u32 y = w->sq[i + j];
				f.hreg[y][0] = mk_hr(A32C_G, __builtin_ctz(l));
				if (!lu[y * 2])
					q[nq++] = (u8)__builtin_ctz(l);
			}
		}
		i += g;
	}
	return true;
}

//---- memory : what may be the same bytes . the kernel's arguments that are written are nothing else's memory (xk_gen.h) , what comes
//out of a register the kernel made is only read
static void memory(xk_bw* w, const irn* n_, const u32* aux, const u16* sq, u32 ns)
{
	const nfn& f = *w->f;
	u16* rt = w->d;//a pointer's argument + 1 , 0x100 : somewhere from there
	w->nmem = 0;
	for (u32 i = 0; i < ns; i++)
	{
		if (!(i & 7))
			xk_poll();
		const u32 id = sq[i];
		const irn& n = n_[id];
		rt[id * 2] = n.op == OP_a32_xarg ? (u16)(xvm_x(aux[id]) + 1) : (n.op == OP_a32_xadd || n.op == OP_a32_xmla) && rt[vi(n.a[0])] ? (u16)(rt[vi(n.a[0])] | 0x100)
		                                                                                                                              : 0;
		const opnd p = ptr_of(n);
		if (!p || n.op == OP_a32_xpld)
			continue;
		const u16 one = (u16)id;
		const u32 r = rt[vi(p)];
		xb_mem& m = w->mem[w->nmem++];
		m.i = (u16)i;
		m.st = is_st(n.op);
		m.known = !(r & 0x100);
		m.root = (u16)(r & 0xFF);
		m.lo = xvm_ofs(aux[id]);
		m.hi = m.lo + (s32)xv_bytes(f, &one, 1);
	}
}
static bool clash(const xb_mem& a, const xb_mem& b)
{
	if (!a.st && !b.st)
		return false;
	//a store through what isn't one of the written arguments : anywhere
	if ((a.st && a.root <= XK_AS + 1) || (b.st && b.root <= XK_AS + 1))
		return true;
	return a.root == b.root && (!a.known || !b.known || (a.lo < b.hi && b.lo < a.hi));
}

//---- the scheduler's input
static bool fill(xk_bw* w)
{
	nfn& f = *w->f;
	qs_in& in = w->in;
	in.nv = in.ng = in.no = 0;
	xk_fill(w->web, 0xFF, f.nn * 4);
	lists(w);
	u8* gof = (u8*)w->b;//a web's group + 1
	xk_fill(gof, 0, QS_VALS);
	for (u32 i = 0; i < w->ns; i++)
	{
		if (!(i & 7))
			xk_poll();
		const u32 id = w->sq[i];
		const irn& n = f.n[id];
		for (u32 k = 0; k < 3; k++)
			if (okind(n.a[k]) == K_VAL && val_sel(n.a[k]) >= XS_LANE && n.op != OP_a32_vdup)
				in.low[w->web[vi(n.a[k])]] = 1;
		if (!xv_size(n.ty) || n.op == OP_a32_vstl)
			continue;
		for (u32 r = 0; r < kOps[n.op].nr; r++)
		{
			const opnd a = tied(n, r);
			if (!a && in.nv == QS_VALS)
			{
				w->why = "too many values";
				return false;
			}
			if (!a)
			{
				in.sz[in.nv] = (u8)(xv_size(n.ty) / 8);
				in.low[in.nv] = 0;
			}
			w->web[id * 2 + r] = a ? w->web[vi(a)] : (u16)in.nv++;
		}
	}
	const auto group = [&](u32 n, bool list, auto at) {
		if (in.ng == QS_GRPS)
			return w->why = "too many lists", false;
		in.gn[in.ng] = (u8)n;
		in.gl[in.ng] = list;
		for (u32 k = 0; k < n; k++)
		{
			const u32 v = at(k);
			if (gof[v])
				xk_die(&f, "a register in two lists");
			in.g[in.ng][k] = (u16)v;
			gof[v] = (u8)(in.ng + 1);
		}
		in.ng++;
		return true;
	};
	for (u32 i = 0; i < w->ns; i++)
	{
		if (!(i & 7))
			xk_poll();
		const irn& n = f.n[w->sq[i]];
		if (n.op != OP_a32_vstl || list_len(f, pool_idx(n.a[0])) == 1)
			continue;
		const u32 l = pool_idx(n.a[0]), v = w->web[vi(list_at(f, l, 0))];
		if (!gof[v])
		{
			if (!group(list_len(f, l), true, [&](u32 k) { return w->web[vi(list_at(f, l, k))]; }))
				return false;
			continue;
		}
		const u32 g = gof[v] - 1u;
		for (u32 k = 0; k < list_len(f, l); k++)
			if (in.gn[g] != list_len(f, l) || in.g[g][k] != w->web[vi(list_at(f, l, k))])
				xk_die(&f, "a register in two lists");
	}
	const u32 R = in.nv, S = R + 16, M = S + XV_SLOTS;//core registers , slots , memory
	static_assert(16 + XV_SLOTS + 1 <= QS_ARM, "");
	//(one number for all that may be the same bytes : it's rare)
	memory(w, f.n, f.aux, w->sq, w->ns);
	u8* cl = (u8*)w->nx;
	xk_fill(cl, 0, w->ns);
	for (u32 i = 0; i < w->nmem; i++)
		for (u32 j = i + 1; j < w->nmem; j++)
		{
			if (!((j - i - 1) & 63))
				xk_poll();
			if (clash(w->mem[i], w->mem[j]))
				cl[w->mem[i].i] = cl[w->mem[j].i] = 1;
		}
	for (u32 i = 0; i < w->ns;)
	{
		xk_poll();
		const u32 g = grp(w, i), id = w->sq[i];
		const irn& n = f.n[id];
		if (n.op == OP_a32_xarg)
		{
			i++;
			continue;
		}
		if (in.no == QS_OPS)
		{
			w->why = "too many rows";
			return false;
		}
		qs_op& p = in.op[in.no];
		w->opi[in.no] = (u16)i;
		w->opn[in.no++] = (u8)g;
		u32 e[3][24], ne[3] = {};//written , read , tied
		const auto put = [&](u32 k, u32 v) {
			for (u32 j = 0; j < ne[k]; j++)
				if (e[k][j] == v)
					return;
			if (ne[k] < 24)
				e[k][ne[k]++] = v;
		};
		const bool vec = xv_size(n.ty) && n.op != OP_a32_vstl;
		u32 z = xv_size(n.ty), nd = 0;
		for (u32 j = 0; j < g; j++)
		{
			const u32 y = w->sq[i + j];
			nd += xv_size(f.n[y].ty) / 8;
			for (u32 r = 0; r < kOps[n.op].nr; r++)
				if (vec)
					put(tied(n, r) ? 2 : 0, w->web[y * 2 + r]);
				else if (n.op != OP_a32_vstl && n.ty != T_NONE)
					put(0, R + hr_reg(f.hreg[y][0]));
		}
		if (vec && g > 1 && !group(g, false, [&](u32 k) { return w->web[w->sq[i + k] * 2]; }))
			return false;
		uses(f, n, [&](opnd o) {
			const u32 v = vi(o), x = xv_size(vty(f, v)) ? w->web[v] : R + hr_reg(f.hreg[v >> 1][v & 1]);
			for (u32 j = 0; j < ne[2]; j++)
				if (e[2][j] == x)
					return;
			put(1, x);
		});
		if (n.op == OP_a32_vspl)
			put(0, S + f.aux[id]);
		if (n.op == OP_a32_vfil)
			put(1, S + f.aux[id]);
		if (cl[i])
			put(is_st(n.op) ? 2 : 1, M);
		//(a register that is read and written : an ldr of its own pointer)
		for (u32 j = 0; j < ne[0]; j++)
			for (u32 k = 0; k < ne[1]; k++)
				if (e[0][j] == e[1][k])
				{
					put(2, e[0][j]);
					e[0][j--] = e[0][--ne[0]];
					e[1][k] = e[1][--ne[1]];
					break;
				}
		if (ne[0] + ne[1] + ne[2] > 12)
			xk_die(&f, "%%%u : %u registers in one row", id, ne[0] + ne[1] + ne[2]);
		p.nw = (u8)ne[0];
		p.nr = (u8)ne[1];
		p.nrw = (u8)ne[2];
		u32 v = 0;
		for (u32 k = 0; k < 3; k++)
			for (u32 j = 0; j < ne[k]; j++)
				p.v[v++] = (u16)e[k][j];
		//its times
		const xv_row& x = xvi(n.op);
		if (n.op == OP_a32_vst1 || n.op == OP_a32_vspl)
			z = xv_bytes(f, &w->sq[i], 1);
		p.c = x.cls;
		p.iss = (u8)((z == 16 ? x.iq : x.id) * QS_U);
		p.lat = QS_U;
		p.st = 0;
		switch (n.op)
		{
		case OP_a32_vldc:
			p.iss = (u8)(nd * QS_U);
			break;
		case OP_a32_vstl: {
			static const u8 st[4] = { 20, 30, 44, 59 };//the store buffer's
			const u32 l = list_len(f, pool_idx(n.a[0]));
			p.iss = (u8)(l * QS_U);
			p.st = st[l - 1];
			break;
		}
		case OP_a32_vst1:
		case OP_a32_vspl:
			p.st = z == 16 ? 50 : 30;
			break;
		//core : beside the neon
		case OP_a32_xld:
			p.iss = (u8)(g > 1 ? (g + 1) / 2 * QS_U : 0);
			p.lat = 30;
			break;
		case OP_a32_xldb:
		case OP_a32_xldh:
		case OP_a32_xldc:
			p.lat = 30;
			p.iss = 0;
			break;
		case OP_a32_xmla:
			p.lat = 40;
			p.iss = 0;
			break;
		case OP_a32_xst:
		case OP_a32_xrev:
		case OP_a32_xand:
		case OP_a32_xadd:
		case OP_a32_xpld:
			p.iss = 0;
		}
		i += g;
	}
	return true;
}

//---- too many registers : one value out of them where it isn't touched for long , in the order the rows are in . a constant is read or
//made again , another goes to the stack . to : what is over it counts . false : none helps
static u32 peak(xk_bw* w)
{
	const nfn& f = *w->f;
	const qs_in& in = w->in;
	u16 *fi = w->a, *la = w->b;
	xk_fill(fi, 0xFF, in.nv * 2);
	for (u32 i = 0; i < w->ns; i++)
	{
		if (!(i & 1))
			xk_poll();
		const irn& n = f.n[w->sq[i]];
		const auto t = [&](u32 v) {
			if (v == XB_NO)
				return;
			if (fi[v] == XB_NO)
				fi[v] = (u16)i;
			la[v] = (u16)i;
		};
		uses(f, n, [&](opnd o) { t(w->web[vi(o)]); });
		if (n.op != OP_a32_vstl)
			for (u32 r = 0; r < kOps[n.op].nr; r++)
				t(w->web[w->sq[i] * 2 + r]);
	}
	xk_fill(w->pr, 0, (w->ns + 1) * 4);
	for (u32 v = 0; v < in.nv; v++)
	{
		if (!(v & 63))
			xk_poll();
		if (fi[v] != XB_NO)
			w->pr[fi[v]] += in.sz[v], w->pr[la[v] + 1] -= in.sz[v];
	}
	s32 p = 0, m = 0;
	for (u32 i = 0; i < w->ns; i++)
	{
		if (!(i & 127))
			xk_poll();
		w->pr[i] = p += w->pr[i];
		if (p > m)
			m = p;
	}
	return (u32)m;
}
static bool spill(xk_bw* w, s32 to)
{
	nfn& f = *w->f;
	s32* S = w->pr;//sums of what is over
	s32 s = 0;
	for (u32 i = 0; i <= w->ns; i++)
	{
		if (!(i & 127))
			xk_poll();
		const s32 p = i < w->ns ? S[i] - to : 0;
		S[i] = s;
		s += p > 0 ? p : 0;
	}
	lists(w);
	u16 *lt = w->a, *df = w->b, *fl = w->d;//a value's last touch , where it's made , its list's first store
	xk_fill(fl, 0xFF, f.nn * 4);
	for (u32 i = w->ns; i--;)
	{
		if (!(i & 7))
			xk_poll();
		if (f.n[w->sq[i]].op == OP_a32_vstl)
			uses(f, f.n[w->sq[i]], [&](opnd o) { if (xv_size(vty(f, vi(o)))) fl[vi(o)] = (u16)i; });
	}
	s32 best = 0;
	u32 bv = 0, bi = 0, bk = 0;
	for (u32 i = 0; i < w->ns; i++)
	{
		if (!(i & 3))
			xk_poll();
		const u32 id = w->sq[i];
		uses(f, f.n[id], [&](opnd o) {
			const u32 v = vi(o), d = v >> 1;
			if (!xv_size(vty(f, v)) || (fl[v] != XB_NO && fl[v] < i))
				return;
			const u32 a = lt[v], op = f.n[d].op;
			lt[v] = (u16)i;
			const bool again = op == OP_a32_vimm || op == OP_a32_vldc || op == OP_a32_vfil;
			//(alone and not used yet : its place is the scheduler's anyway)
			if (i <= a + 1 || (again && a == df[v] && !(op == OP_a32_vldc && xvm_x(f.aux[d]))) || (!again && w->nslot == XV_SLOTS))
				return;
			const s32 g = (S[i] - S[a + 1]) * (s32)(xv_size(vty(f, v)) / 8) * (again ? 3 : 2);
			if (g > best)
				best = g, bv = v, bi = i, bk = again;
		});
		for (u32 r = 0; r < kOps[f.n[id].op].nr; r++)
			lt[id * 2 + r] = df[id * 2 + r] = (u16)i;
	}
	if (!best)
		return false;
	const u32 d = bv >> 1, ty = vty(f, bv);
	u16 y;
	if (bk)
		y = node(w, f.n[d].op, ty, 0, f.n[d].op == OP_a32_vldc ? XVM(xvm_ofs(f.aux[d]), 0) : f.aux[d], w->org[d] == XB_NO ? d : w->org[d]);
	else
		y = node(w, OP_a32_vfil, ty, 0, w->nslot, XB_NO);
	if (w->why)
		return false;
	//the uses from there on
	const u32 c = w->c[bv];
	u16 nl = 0;
	for (u32 i = bi; i < w->ns; i++)
	{
		if (!(i & 7))
			xk_poll();
		irn& n = f.n[w->sq[i]];
		for (u32 k = 0; k < 3; k++)
			if (okind(n.a[k]) == K_VAL && vi(n.a[k]) == bv)
				n.a[k] = mk_sel(mk_val(y, 0), val_sel(n.a[k]));
		if (n.op != OP_a32_vstl || !c || w->c[vi(list_at(f, pool_idx(n.a[0]), 0))] != c)
			continue;
		if (!nl)
		{
			opnd l[XV_LIST];
			const u32 p = pool_idx(n.a[0]), ln = list_len(f, p);
			for (u32 k = 0; k < ln; k++)
				l[k] = vi(list_at(f, p, k)) == bv ? mk_val(y, 0) : list_at(f, p, k);
			nl = nir_list(f, l, ln);
			if (f.oflow)
				xk_die(&f, "the arena is full");
		}
		n.a[0] = mk_pool(nl);
	}
	insert(w, bi, y);
	if (!bk)
	{
		const u16 t = node(w, OP_a32_vspl, T_NONE, mk_val(d, bv & 1), w->nslot, XB_NO);
		if (w->why)
			return false;
		w->nslot++;
		u32 at = df[bv];
		at += grp(w, at);
		xk_poll();
		insert(w, at, t);
	}
	return true;
}

//---- the final list
static const u8 kAl[XK_AINS + 1] = { 2, 2, 4, 4, 3 };//the arguments' alignment
//what a pointer has to be at before op i's (ofs) , ~0 : i isn't one that says so
static bool exact(const xk_bw* w, u32 i, u32 n)
{
	return !xv_ofs_ok(*w->f, w->sq[i], n, 4);
}
//a core register's value or XT_K : does the loop need it as it was , moved on by *s
static bool goes_on(const xk_bw* w, u32 v, s32* s)
{
	*s = 0;
	if (v == XT_K)
		return true;
	if (w->f->n[v >> 1].op != OP_a32_xarg)
		return false;
	*s = xvm_ofs(w->f->aux[v >> 1]);
	return true;
}
//h : how often each distance comes that a register could be the step of
struct xb_hist
{
	s32 d[16];
	u32 c[16], n;
};
static void move(xk_bw* w, u32 r, s32 v)
{
	if (v)
		w->rec[w->nrec++] = { 0, 0, { (u8)r, XW_NONE, 0, v } };
}
static void plan(xk_bw* w, xb_hist* h)
{
	nfn& f = *w->f;
	const u32 KV = f.nn * 2;
	u16* last = w->a;
	s32* disp = w->cd;
	//what the next one w/ the same pointer is
	xk_fill(last, 0xFF, (KV < XB_N * 2 ? KV : XB_N * 2 - 1) * 2);
	u16 lk = XB_NO;
	for (u32 i = w->ns; i--;)
	{
		if (!(i & 7))
			xk_poll();
		const irn& n = f.n[w->sq[i]];
		const opnd p = ptr_of(n);
		u16* l = is_k(n.op) ? &lk : p ? &last[vi(p)]
		                              : 0;
		if (!l)
			continue;
		w->nx[i] = *l;
		*l = (u16)i;
	}
	memset(disp, 0, sizeof(w->cd));
	w->nrec = 0;
	for (u32 i = 0; i < w->ns;)
	{
		xk_poll();
		const u32 id = w->sq[i], g = grp(w, i);
		const irn& n = f.n[id];
		if (n.op == OP_a32_xarg)
		{
			i++;
			continue;
		}
		xv_at m = { 0, XW_NONE, 0, 0 };
		const opnd p = ptr_of(n);
		const u32 v = is_k(n.op) ? (u32)XT_K : p ? vi(p)
		                                         : (u32)XT_NONE;
		if (n.op == OP_a32_vspl || n.op == OP_a32_vfil)
		{
			m.rn = A_SP;
			m.ofs = (s32)f.aux[id] * 16;
		}
		else if (v != XT_NONE)
		{
			const u32 r = v == XT_K ? w->kreg : hr_reg(f.hreg[v >> 1][v & 1]);
			const s32 o = xvm_ofs(f.aux[id]);
			m.rn = (u8)r;
			if (!exact(w, i, g) && xv_ofs_ok(f, id, g, o - disp[r]))
				m.ofs = o - disp[r];
			else
			{
				move(w, r, o - disp[r]);
				disp[r] = o;
			}
			if (v == XT_K)
				m.al = 3;
			else if (f.n[v >> 1].op == OP_a32_xarg && xvm_x(f.aux[v >> 1]) <= XK_AINS)
			{
				m.al = kAl[xvm_x(f.aux[v >> 1])];
				if (o && __builtin_ctz(o) < m.al)
					m.al = (u8)__builtin_ctz(o);
			}
			if (exact(w, i, g))
			{
				//where it's wanted next
				u32 j = w->nx[i + g - 1];
				while (j != XB_NO && !exact(w, j, grp(w, j)))
				{
					xk_poll();
					j = w->nx[j];
				}
				s32 t = 0;
				bool go = j != XB_NO;
				if (go)
					t = xvm_ofs(f.aux[w->sq[j]]);
				else
					go = goes_on(w, v, &t);
				t -= o;
				const bool arm = n.op == OP_a32_vldc || n.op == OP_a32_xld;
				if (go && t == (s32)xv_bytes(f, &w->sq[i], g))
				{
					m.wb = XW_SIZE;
					disp[r] += t;
				}
				else if (go && t && !arm)
				{
					if (w->sreg != XW_NONE && t == w->step)
					{
						m.wb = w->sreg;
						disp[r] += t;
					}
					u32 k = 0;
					while (h && k < h->n && h->d[k] != t)
						k++;
					if (h && k < 16)
					{
						if (k == h->n)
							h->d[k] = t, h->c[h->n++] = 0;
						h->c[k]++;
					}
				}
			}
		}
		w->rec[w->nrec++] = { (u16)i, (u8)g, m };
		//a pointer that is made from one is as far off as that is
		if (n.op != OP_a32_vstl && n.ty != T_NONE && !xv_size(n.ty))
		{
			const s32 x = n.op == OP_a32_xadd || n.op == OP_a32_xmla ? disp[hr_reg(f.hreg[val_id(n.a[0])][0])] : 0;
			for (u32 j = 0; j < g; j++)
				disp[hr_reg(f.hreg[w->sq[i + j]][0])] = x;
		}
		i += g;
	}
	//the next round
	for (u32 i = 0; i < w->ns; i++)
	{
		if (!(i & 63))
			xk_poll();
		if (f.n[w->sq[i]].op == OP_a32_xarg)
		{
			const u32 r = hr_reg(f.hreg[w->sq[i]][0]);
			move(w, r, xvm_ofs(f.aux[w->sq[i]]) - disp[r]);
		}
	}
	if (w->kreg != XW_NONE)
		move(w, w->kreg, -disp[w->kreg]);
}

//---- the check : the list as a machine does it , registers have (value , half) , pointers how far they are off too
static u32 dtok(u32 v, u32 half)
{
	return v * 2 + half + 1;
}
static u32 dnum(const nfn& f, opnd o)
{
	const u32 h = f.hreg[val_id(o)][val_res(o)];
	if (h == HR_NONE || (hr_cls(h) != A32C_Q && hr_cls(h) != A32C_D))
		xk_die(&f, "%%%u has no register", val_id(o));
	return hr_cls(h) == A32C_Q ? hr_reg(h) * 2 : hr_reg(h);
}
static void replay(xk_bw* w)
{
	nfn& f = *w->f;
	memset(w->dt, 0, sizeof(w->dt));
	memset(w->st, 0, sizeof(w->st));
	memset(w->cd, 0, sizeof(w->cd));
	xk_fill(w->seen, 0, w->n0);
	for (u32 r = 0; r < 16; r++)
		w->ct[r] = XT_NONE;
	const auto init = [&](u32 r, u32 t) {
		if (r == XW_NONE)
			return;
		if (w->ct[r] != XT_NONE || !(XB_REGS >> r & 1))
			xk_die(&f, "r%u is two things", r);
		w->ct[r] = t;
	};
	init(w->kreg, XT_K);
	init(w->nreg, XT_N);
	init(w->sreg, XT_STEP);
	for (u32 i = 0; i < w->ns; i++)
	{
		if (!(i & 63))
			xk_poll();
		if (f.n[w->sq[i]].op == OP_a32_xarg)
		{
			init(hr_reg(f.hreg[w->sq[i]][0]), w->sq[i] * 2u);
			w->seen[w->sq[i]] = 1;
		}
	}
	u16* at = w->a;//where an original node is done
	for (u32 q = 0; q < w->nrec; q++)
	{
		xk_poll();
		const xb_rec& c = w->rec[q];
		if (!c.n)
		{
			w->cd[c.m.rn] += c.m.ofs;
			continue;
		}
		u32 y = w->sq[c.i];
		const irn& n = f.n[y];
		//a value of the original's , where the insn reads it
		const auto rd = [&](opnd now, opnd was, u32 k) {
			if (val_sel(now) != val_sel(was) || okind(now) != K_VAL || okind(was) != K_VAL)
				xk_die(&f, "%%%u operand %u isn't what it was", y, k);
			const u32 v = vi(was), z = xv_size(res_ty(w->on[v >> 1], v & 1)), s = val_sel(was);
			if (!z)
			{
				const u32 h = f.hreg[val_id(now)][val_res(now)], r = hr_reg(h);
				if (h == HR_NONE || hr_cls(h) != A32C_G || w->ct[r] != v || (res_ty(w->on[v >> 1], v & 1) != T_PTR && w->cd[r]))
					xk_die(&f, "%%%u reads r%u , it hasn't %%%u any more", y, r, v >> 1);
				return;
			}
			const u32 b = dnum(f, now);
			u32 lo = 0, hi = z / 8;
			if (s == XS_LO || s == XS_HI)
				lo = s == XS_HI, hi = lo + 1;
			for (u32 j = lo; j < hi; j++)
				if (b + j > 31 || w->dt[b + j] != dtok(v, j))
					xk_die(&f, "%%%u reads d%u , it hasn't %%%u any more", y, b + j, v >> 1);
		};
		const auto wrd = [&](opnd o, u32 v, u32 z) {
			for (u32 j = 0, b = dnum(f, o); j < z / 8; j++)
				w->dt[b + j] = dtok(v, j);
		};
		if (y >= w->n0)
		{
			const u32 z = xv_size(n.ty);
			const opnd res = mk_val(y, 0);
			if (n.op == OP_a32_vmov)
				for (u32 j = 0, a = dnum(f, n.a[0]), b = dnum(f, res); j < z / 8; j++)
					w->dt[b + j] = w->dt[a + j];
			else if (n.op == OP_a32_vspl)
				for (u32 j = 0, a = dnum(f, n.a[0]); j < 2; j++)
					w->st[c.m.ofs / 16][j] = j < xv_bytes(f, &w->sq[c.i], 1) / 8 ? w->dt[a + j] : 0;
			else if (n.op == OP_a32_vfil)
				for (u32 j = 0, b = dnum(f, res); j < z / 8; j++)
					w->dt[b + j] = w->st[c.m.ofs / 16][j];
			else
			{
				const u32 o = w->org[y];
				if (o >= w->n0 || w->on[o].op != n.op || w->on[o].ty != n.ty || (n.op == OP_a32_vldc ? xvm_ofs(w->oaux[o]) != w->cd[c.m.rn] + c.m.ofs || w->ct[c.m.rn] != XT_K : n.op != OP_a32_vimm || w->oaux[o] != f.aux[y]))
					xk_die(&f, "%%%u isn't %%%u again", y, o);
				wrd(res, o * 2, z);
			}
			if ((n.op == OP_a32_vspl || n.op == OP_a32_vfil) && (c.m.rn != A_SP || c.m.ofs & 15 || (u32)c.m.ofs / 16 >= w->nslot))
				xk_die(&f, "%%%u : no such place on the stack", y);
			continue;
		}
		s32 o = 0;
		for (u32 j = 0; j < c.n; j++)
		{
			xk_poll();
			y = w->sq[c.i + j];
			if (y >= w->n0 || w->seen[y]++)
				xk_die(&f, "%%%u is there twice", y);
			at[y] = (u16)q;
			const irn &m = f.n[y], &e = w->on[y];
			if (m.op != e.op || m.ty != e.ty || (is_k(m.op) || m.op == OP_a32_xld ? xvm_ofs(f.aux[y]) != xvm_ofs(w->oaux[y]) : f.aux[y] != w->oaux[y]))
				xk_die(&f, "%%%u isn't what it was", y);
			for (u32 k = 0; k < 3; k++)
				if (okind(e.a[k]) == K_VAL)
					rd(m.a[k], e.a[k], k);
				else if (okind(e.a[k]) == K_POOL)
				{
					const u32 a = pool_idx(m.a[k]), b = pool_idx(e.a[k]);
					if (okind(m.a[k]) != K_POOL || list_len(f, a) != list_len(f, b))
						xk_die(&f, "%%%u : another list", y);
					for (u32 l = 0; l < list_len(f, b); l++)
						rd(list_at(f, a, l), list_at(f, b, l), k);
				}
				else if (m.a[k] != e.a[k])
					xk_die(&f, "%%%u operand %u isn't what it was", y, k);
			//its address
			const opnd p = ptr_of(e);
			if (p || is_k(e.op))
			{
				if (w->ct[c.m.rn] != (p ? vi(p) : (u32)XT_K) || w->cd[c.m.rn] + c.m.ofs + o != xvm_ofs(w->oaux[y]))
					xk_die(&f, "%%%u : another address (r%u %+d , it wants %+d)", y, c.m.rn, w->cd[c.m.rn] + c.m.ofs + o, xvm_ofs(w->oaux[y]));
				o += c.n > 1 ? is_k(e.op) ? (s32)xv_size(e.ty) : 4 : 0;
			}
			else if (c.m.wb != XW_NONE)
				xk_die(&f, "%%%u moves a pointer it hasn't", y);
		}
		if (c.m.wb == XW_SIZE)
			w->cd[c.m.rn] += (s32)xv_bytes(f, &w->sq[c.i], c.n);
		else if (c.m.wb != XW_NONE)
		{
			if (w->ct[c.m.wb] != XT_STEP)
				xk_die(&f, "r%u isn't the step", c.m.wb);
			w->cd[c.m.rn] += w->step;
		}
		//what it leaves
		if (n.op == OP_a32_vstl || n.ty == T_NONE)
			continue;
		s32 x = 0;
		if (n.op == OP_a32_xadd || n.op == OP_a32_xmla)
			x = w->cd[hr_reg(f.hreg[val_id(n.a[0])][0])];
		for (u32 j = 0; j < c.n; j++)
		{
			y = w->sq[c.i + j];
			for (u32 r = 0; r < kOps[n.op].nr; r++)
				if (xv_size(n.ty))
					wrd(mk_val(y, r), y * 2 + r, xv_size(f.n[y].ty));
				else
				{
					const u32 g = hr_reg(f.hreg[y][0]);
					if (w->held >> g & 1)
						xk_die(&f, "%%%u takes r%u , it's needed", y, g);
					w->ct[g] = y * 2;
					w->cd[g] = x;
				}
		}
	}
	//all of them once , memory in order
	for (u32 i = 0; i < w->ns0; i++)
	{
		if (!(i & 63))
			xk_poll();
		if (!w->seen[w->sq0[i]])
			xk_die(&f, "%%%u isn't there", w->sq0[i]);
	}
	memory(w, w->on, w->oaux, w->sq0, w->ns0);
	for (u32 i = 0; i < w->nmem; i++)
		for (u32 j = i + 1; j < w->nmem; j++)
		{
			if (!((j - i - 1) & 63))
				xk_poll();
			if (at[w->sq0[w->mem[i].i]] > at[w->sq0[w->mem[j].i]] && clash(w->mem[i], w->mem[j]))
				xk_die(&f, "%%%u is behind %%%u , they may be the same bytes", w->sq0[w->mem[i].i], w->sq0[w->mem[j].i]);
		}
	//the next round
	const auto end = [&](u32 r, u32 t, s32 s) {
		if (r != XW_NONE && (w->ct[r] != t || w->cd[r] != s))
			xk_die(&f, "r%u isn't what the next round wants", r);
	};
	end(w->kreg, XT_K, 0);
	end(w->nreg, XT_N, 0);
	end(w->sreg, XT_STEP, 0);
	for (u32 i = 0; i < w->ns0; i++)
	{
		if (!(i & 63))
			xk_poll();
		if (w->on[w->sq0[i]].op == OP_a32_xarg)
			end(hr_reg(f.hreg[w->sq0[i]][0]), w->sq0[i] * 2, xvm_ofs(w->oaux[w->sq0[i]]));
	}
}

u32 xk_fault;
static void fault(xk_bw* w)
{
	u32 x = xk_fault * 2654435761u | 1;
	const auto rn = [&](u32 n) {
		x ^= x << 13;
		x ^= x >> 17;
		x ^= x << 5;
		return (u32)((u64)x * n >> 32);
	};
	nfn& f = *w->f;
	const u32 q = rn(w->nrec - 1);
	xb_rec& r = w->rec[q];
	switch (xk_fault % 8)
	{
	case 0:
	case 1: {
		const u32 o = q + 1 + rn(w->nrec - q - 1 < 12 ? w->nrec - q - 1 : 12);
		const xb_rec t = w->rec[o];
		w->rec[o] = r;
		r = t;
		break;
	}
	case 2:
	case 3: {
		const u32 y = w->sq[rn(w->ns)], h = f.hreg[y][0];
		if (h != HR_NONE)
			f.hreg[y][0] = mk_hr(hr_cls(h), rn(hr_cls(h) == A32C_G ? 13 : hr_cls(h) == A32C_Q ? 16
			                                                                                  : 32));
		break;
	}
	case 4:
		r.m.ofs += 4;
		break;
	case 5:
		r.m.wb = r.m.wb == XW_SIZE ? XW_NONE : XW_SIZE;
		break;
	case 6:
		memmove(&r, &r + 1, (w->nrec - q - 1) * sizeof(r));
		w->nrec--;
		break;
	case 7:
		for (u32 i = q; i < w->nrec; i++)
			if (!w->rec[i].n)
			{
				w->rec[i].m.rn = (u8)rn(13);
				break;
			}
	}
}

//---- bytes
static void code(xk_bw* w, cbuf& c, xk_bres* r)
{
	nfn& f = *w->f;
	u32 gl = w->used & 0x0FF0, d0 = 16, d1 = 7, ng = 1;
	for (u32 q = 0; q < w->nrec; q++)
	{
		if (!(q & 3))
			xk_poll();
		for (u32 j = 0; j < w->rec[q].n; j++)
		{
			const u32 y = w->sq[w->rec[q].i + j];
			for (u32 k = 0; k < 2; k++)
			{
				const u32 h = f.hreg[y][k];
				if (h == HR_NONE || hr_cls(h) == A32C_G)
					continue;
				const u32 z = hr_cls(h) == A32C_Q, a = z ? hr_reg(h) * 2 : hr_reg(h);
				for (u32 d = a; d <= a + z; d++)
					if (d >= 8 && d < 16)
					{
						if (d < d0)
							d0 = d;
						if (d > d1)
							d1 = d;
					}
			}
		}
	}
	//sp stays 8 aligned
	for (u32 g = gl; g; g &= g - 1)
		ng++;
	if (ng & 1)
		gl |= gl == 0xFF0 ? 8 : ~gl & 0xFF0 & -(~gl & 0xFF0);
	const u32 fr = w->nslot * 16 + (w->nreg == XW_NONE ? 8 : 0), ns = w->nslot * 16;
	//(the encoder is slow : some 1500 insns for one)
	xk_poll();
	bool ok = a_push(c, gl | 1u << A_LR);
	xk_poll();
	if (d1 >= d0)
		ok &= a_vpush(c, d0, d1 - d0 + 1);
	xk_poll();
	if (fr)
		ok &= a_sub(c, A_SP, A_SP, a_imm(fr));
	if (w->nreg == XW_NONE)
		ok &= a_str(c, 1, A_SP, (s32)ns);
	//s and what it's twice in , the others are r3's words
	for (u32 p = 0; p < 3; p++)
		for (u32 i = 0; i < w->ns; i++)
		{
			if (!(i & 63))
				xk_poll();
			const u32 y = w->sq[i];
			if (f.n[y].op != OP_a32_xarg)
				continue;
			const u32 a = xvm_x(f.aux[y]), g = hr_reg(f.hreg[y][0]);
			if (a > XK_AINS)
				xk_die(&f, "%%%u : no such argument", y);
			xk_poll();
			if (a == XK_AS ? p == 2 && g : p == (g == 3))
				ok &= a == XK_AS ? a_mov(c, g, a_reg(0)) : a_ldr(c, g, 3, (s32)(a - XK_AO) * 4);
		}
	if (w->sreg != XW_NONE)
		a_movk(c, w->sreg, (u32)w->step);
	while (c.len & 15 && !c.oflow)
	{
		xk_poll();
		a_nop(c);
	}
	const u64 top = cb_pc(c);
	const u32 l0 = c.len;
	for (u32 q = 0; q < w->nrec && ok; q++)
	{
		xk_poll();
		const xb_rec& x = w->rec[q];
		if (x.n ? !xv_emit(c, f, &w->sq[x.i], x.n, x.m) : xv_move(c, x.m.rn, x.m.rn, x.m.ofs) == ~0u)
			xk_die(&f, x.n ? "%%%u : no insn for it" : "%%%u : r%u can't move by %d", x.n ? w->sq[x.i] : 0, x.m.rn, x.m.ofs);
	}
	u32 t = w->nreg;
	if (t == XW_NONE)
	{
		//(one that is saved)
		const u32 m = ~w->held & XB_REGS & (w->used | 0x500F);
		if (!m)
			xk_die(&f, "no register for the count");
		t = __builtin_ctz(m);
		ok &= a_ldr(c, t, A_SP, (s32)ns);
	}
	xk_poll();
	ok &= a_subs(c, t, t, a_imm(4));
	if (w->nreg == XW_NONE)
		ok &= a_str(c, t, A_SP, (s32)ns);
	xk_poll();
	ok &= a_b(c, top, AC_GT);
	xk_poll();
	r->ins = (c.len - l0) / 4;
	if (fr)
		ok &= a_add(c, A_SP, A_SP, a_imm(fr));
	xk_poll();
	if (d1 >= d0)
		ok &= a_vpop(c, d0, d1 - d0 + 1);
	xk_poll();
	ok &= a_pop(c, gl | 1u << A_PC);
	if (c.oflow || !ok)
		xk_die(&f, "%s", c.oflow && c.len > c.cap ? "no room for its code" : "no insn for its frame");
}

bool xk_back(nfn& f, const qs_par* p, cbuf& c, xk_bres* r, xk_bw* w)
{
	char e[256];
	if (!nir_validate(f, e, sizeof(e)))
		xk_die(&f, "%s", e);
	*r = {};
	const auto no = [&](const char* s) {
		r->why = s;
		return false;
	};
	if (f.nn > XB_N / 2)
		return no("too many rows");
	w->f = &f;
	w->why = 0;
	w->n0 = f.nn;
	w->ns = w->ns0 = f.nseq;
	w->nslot = 0;
	xk_copy(w->sq, f.seq, f.nseq * 2);
	xk_copy(w->sq0, f.seq, f.nseq * 2);
	xk_copy(w->on, f.n, f.nn * sizeof(irn));
	xk_copy(w->oaux, f.aux, f.nn * 4);
	xk_fill(w->org, 0xFF, sizeof(w->org));
	for (u32 i = 0; i < f.nseq; i++)
	{
		if (!(i & 63))
			xk_poll();
		if (f.n[f.seq[i]].op == OP_a32_vspl || f.n[f.seq[i]].op == OP_a32_vfil)
			xk_die(&f, "%%%u : the stack is the back end's", f.seq[i]);
	}
	if (!tie(w))
		return no(w->why);
	if (!core(w, false) && !core(w, true))
		return no("no core registers");
	qs_work* qw = (qs_work*)((u8*)w + bw_size());
	s32 to = 32;
	if (p->to[0])
	{
		//a full register file leaves an order no room : some on the stack are fewer cycles than none
		if (!fill(w))
			return no(w->why);
		for (to = p->to[0]; (s32)peak(w) > to && spill(w, to); r->spills++)
			if (!fill(w))
				return no(w->why);
		if (w->why)
			return no(w->why);
	}
	for (u32 k = 0;; k++)
	{
		if (!fill(w))
			return no(w->why);
		if (qs_run(&w->in, p, &w->out, qw))
			break;
		if (k == XB_ROUNDS)
			return no("no registers");
		//less in them , by 2 each time
		s32 h = (s32)peak(w);
		to = h < to ? h - 2 : to - 2;
		if (to < 8)
			return no("no registers");
		bool any = false;
		while (h > to && spill(w, to))
		{
			any = true;
			r->spills++;
			//(the webs are other ones)
			if (!fill(w))
				return no(w->why);
			h = (s32)peak(w);
		}
		if (w->why)
			return no(w->why);
		if (!any)
			return no("no registers");
	}
	for (u32 i = 0; i < w->ns; i++)
	{
		const u32 id = w->sq[i];
		if (!(i & 7))
			xk_poll();
		r->copies += id >= w->n0 && f.n[id].op == OP_a32_vmov;
		if (!xv_size(f.n[id].ty))
			continue;
		for (u32 q = 0; q < 2 && q < kOps[f.n[id].op].nr && f.n[id].op != OP_a32_vstl; q++)
		{
			const u32 v = w->web[id * 2 + q], d = w->out.reg[v];
			f.hreg[id][q] = d > 31 ? (u8)HR_NONE : w->in.sz[v] == 2 ? mk_hr(A32C_Q, d / 2)
			                                                        : mk_hr(A32C_D, d);
		}
	}
	//its order
	nb_begin(f);
	nb_at(f, 0);
	for (u32 i = 0; i < w->ns; i++)
	{
		if (!(i & 63))
			xk_poll();
		if (f.n[w->sq[i]].op == OP_a32_xarg)
			nb_keep(f, w->sq[i]);
	}
	for (u32 i = 0; i < w->in.no; i++)
	{
		if (!(i & 7))
			xk_poll();
		for (u32 j = 0; j < w->opn[w->out.ord[i]]; j++)
			nb_keep(f, w->sq[w->opi[w->out.ord[i]] + j]);
	}
	nb_end(f);
	if (f.nseq != w->ns)
		xk_die(&f, "%u rows of %u in its order", f.nseq, w->ns);
	xk_copy(w->sq, f.seq, f.nseq * 2);
	f.props |= P_RA;
	if (!nir_validate(f, e, sizeof(e)))
		xk_die(&f, "%s", e);
	//a register left , a distance that comes often : its step
	xb_hist h;
	h.n = 0;
	w->sreg = XW_NONE;
	w->step = 0;
	plan(w, &h);
	u32 b = 1;
	for (u32 i = 0; i < h.n; i++)
		if (h.c[i] > b)
			b = h.c[i], w->step = h.d[i];
	const u32 fr = XB_REGS & ~w->used;
	//(w/ the count on the stack the end of a round wants one too)
	if (b > 1 && fr && (w->nreg != XW_NONE || w->used & ~w->held))
	{
		w->sreg = (u8)__builtin_ctz(fr & 0x500F ? fr & 0x500F : fr);
		w->used |= 1u << w->sreg;
		w->held |= 1u << w->sreg;
		plan(w, 0);
	}
	if (xk_fault)
		fault(w);
	replay(w);
	code(w, c, r);
	r->cyc = w->out.cyc;
	return true;
}
