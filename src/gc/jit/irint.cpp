//irint : the M-IR interpreter (see irint.h)
#include "irint.h"
#include "passes.h"
#include "cpu_irint.h"
#include "gc/gc_context.h"
#include "gc/gx/gx_note.h"
#include "gc/cpu_if.h"
#include "gc/mem/gmem.h"
#include "gc/mem/gpipe.h"
#undef spr
#undef lr
#undef ctr
#include "gc/gekko/cpu_ops.h"
#include "gc/gekko/mtag.h"

//the interpreter's switches (gekko_int.cpp)
extern bool int_stop_on_self_branch;
extern bool int_exact_events;

irint_rstats irint_rst;

struct irx
{
	u64 v[NIR_MAXN][2];
	u64 syn[S_SYN_END - S_SYN0];//synthetic names , the region frame
	u32 sp, lr;//r1 and lr at entry
};

irx* irx_new()
{
	irx* x = (irx*)malloc(sizeof(irx));
	verify(x != 0);
	memset(x, 0, sizeof(irx));
	return x;
}

void irx_free(irx* x)
{
	free(x);
}

u64 irint_val(irx& x, u32 id, u32 res)
{
	return x.v[id][res & 1];
}

u64 ty_mask(u32 ty, u64 v)
{
	switch (ty)
	{
	case T_I1:
		return v & 1;
	case T_I8:
		return v & 0xFF;
	case T_I16:
		return v & 0xFFFF;
	case T_I32:
	case T_F32:
		return v & 0xFFFFFFFF;
	case T_CR4:
		return v & 0xF;
	}
	return v;
}

static u64 sload(irx& x, u32 s)
{
	if (s >= S_SYN0)
		return x.syn[s - S_SYN0];
	return slot_ld(s);
}

u64 irint_opnd(irx& x, const nfn& f, opnd o, u32 ty)
{
	u64 v = 0;
	switch (okind(o))
	{
	case K_VAL:
		v = x.v[val_id(o)][val_res(o)];
		break;
	case K_IMM:
		v = (u64)(s64)imm_val(o);
		break;
	case K_POOL:
		v = f.pool[pool_idx(o)];
		break;
	case K_SLOT:
		v = sload(x, slot_of(o));
		break;
	case K_BLK:
		v = blk_id(o);
		break;
	case K_EXT:
		v = opay(o) & 0xFFFF;
		break;
	case K_HREG:
		//h level only , the validator keeps it out
		verify(false);
		break;
	}
	return ty_mask(ty, v);
}

//---- time ----
//the charged guest block : its end (the cycle after its last insn) and length
struct itime
{
	u64 end;
	u32 len;
};

static void set_dc(gc_context* c, u64 end)
{
	u64 n = c->snext;
	if (n >= end)
		c->dc = (s32)(n - end > 0x7FFFFFFF ? 0x7FFFFFFF : n - end);
	else
		c->dc = -(s32)(end - n > 0x7FFFFFFF ? 0x7FFFFFFF : end - n);
}

//insns of the guest block starting at ginsn g0 (ofs counts up from 0 in each)
static u32 g_len(const nfn& f, u32 g0)
{
	if (g0 >= f.ng)
		return 0;
	u32 n = 1;
	while (g0 + n < f.ng && f.g[g0 + n].ofs == f.g[g0].ofs + n)
		n++;
	return n;
}

//the insn of node id : sched_cyc = its cycle (end - rem) , pc / npc
static INLINE bool at_insn(gc_context* c, const nfn& f, u32 id, const itime& t)
{
	u32 gi = f.gidx[id];
	if (gi == NIR_NOGI)
		return false;
	const ginsn& g = f.g[gi];
	c->scyc = t.end - t.len + g.ofs;
	c->pc = g.gpc;
	c->npc = g.gpc + 4;
	return true;
}

//after it ran : the block end follows a helper's time
static INLINE void after_insn(gc_context* c, const nfn& f, u32 id, itime& t)
{
	const ginsn& g = f.g[f.gidx[id]];
	t.end = c->scyc + t.len - g.ofs;
	c->scyc = t.end;
	set_dc(c, t.end);
}

//leaving (exit , branch , exception) after node id's insn : the insns after it are refunded
static INLINE void refund(gc_context* c, const nfn& f, u32 id, const itime& t)
{
	u32 gi = f.gidx[id];
	if (gi == NIR_NOGI)
		return;
	c->scyc = t.end - t.len + f.g[gi].ofs + 1;
}

static u32 pred_ix(const nfn& f, u32 b, u32 p)
{
	const irb& k = f.b[b];
	for (u32 i = 0; i < k.npred; i++)
		if (f.pred[k.pred_ofs + i] == p)
			return i;
	verify(false);
	return 0;
}

//---- entry guard failed : the guest block at ctx.pc by the interpreter (gekko_int.cpp's loop body) ----
u32 irint_interp_blk()
{
	gc_context* c = gc_ctx();
	c->ileft = int_exact_events ? 1 : GISA_BLK_CAP;
	for (;;)
	{
		u32 op = g_fetch32(c->pc);
		if (op == 0x48000000)
		{
			if (int_stop_on_self_branch)
				return EK_STOPB;
			c->npc = c->pc;
			c->scyc += 1;
			break;
		}
		c->npc = c->pc + 4;
		cpu_op_table[gisa::decode(op)](op);
		c->pc = c->npc;
		c->scyc += 1;
		if (--c->ileft == 0)
			break;
	}
	return EK_PRECOND;
}

static u32 guard_failed(const nfn& f)
{
	irint_rst.guard_fails++;
	if (ctrack_guard_failed(f.pc0))
		irint_cache_drop();
	return irint_interp_blk();
}

#if NGC_AOT
u32 (*irint_call)(u32 target, u32 var);
bool irint_paired;
//what goes over calls in registers , by slot (nir_conv) . args : the callee's to take , res : its caller's
static struct
{
	bool args, res;
	sset s;
	u64 v[S_GUEST_END];
} pl;
static void pl_ctx()
{
	for (u32 s = 0; s < S_GUEST_END; s++)
		if (ss_has(pl.s, s))
			slot_st(s, pl.v[s]);
	pl.s = ss_none();
}
void irint_args_ctx()
{
	if (pl.args)
		pl_ctx();
	pl.args = false;
}
static u32 call_interp(u32 target)
{
	irint_args_ctx();
	gc_context* c = gc_ctx();
	const u32 lr = (u32)slot_ld(S_LR) & ~3u, sp = (u32)slot_ld(s_gpr(1));
	c->pc = c->npc = target;
	do
	{
		u32 k = irint_interp_blk();
		if (k != EK_PRECOND)
			return k;
	}
	while (c->pc != lr || (u32)slot_ld(s_gpr(1)) != sp);
	return EK_RET;
}
#endif

#if NGC_AOT
//what a guest save would have left in the frame
static void hs_st(const irx& x, const nfn& f, u32 s, u64 v)
{
	for (u32 k = 0; k < f.fr.nh; k++)
	{
		const u32 pa = (x.sp + (u32)f.fr.hs[k].at) & 0x01FFFFFF;
		if (f.fr.hs[k].slot != s)
			continue;
		if (s >= S_PS1 && s < S_PS1 + 32)
		{
			u64 a[3] = { v, 0, 0 }, r[2] = { 0, 0 };
			ev_fcvt_ds(r, a, 0);
			g_w32(pa, (u32)r[0]);
		}
		else if (slot_inf(s).ty == T_F64)
			g_w64(pa, v);
		else
			g_w32(pa, (u32)v);
	}
}
//a sync site's value map into the context (the values at the site , whether it leaves or not) , the compares last : they read
//so there . a host pointer is the address in the window
static void vm_store(irx& x, const nfn& f, u32 l)
{
	for (u32 cmp = 0; cmp < 2; cmp++)
		for (u32 j = 0; j < list_len(f, l); j++)
		{
			const u64 e = f.pool[l + 1 + j];
			const u32 s = vm_slot(e), k = vm_kind(e);
			const opnd b = vm_words(k) == 2 ? (opnd)f.pool[l + 1 + ++j] : 0;
			if ((k >= VMK_CMPS) != cmp)
				continue;
			const u32 ty = k == VMK_VAL ? slot_inf(s).ty : k == VMK_F32 ? (u32)T_F32
			                                                            : (u32)T_I32;
			u64 r[2] = { 0, 0 }, a[3] = { irint_opnd(x, f, (opnd)e, ty), irint_opnd(x, f, b, T_I32), 0 };
			if (k == VMK_RET)
				a[0] = x.lr;
			if (s >= S_MEM)
			{
				if (k == VMK_F32)
				{
					ev_fcvt_sd(r, a, 0);
					a[0] = r[0];
				}
				hs_st(x, f, s - S_MEM, a[0]);
				continue;
			}
			switch (k)
			{
			case VMK_VAL:
			case VMK_RET:
				slot_st(s, a[0]);
				break;
			case VMK_WORD:
				memcpy(mem_base + slot_inf(s).ofs, &a[0], 4);
				break;
			case VMK_F32:
				ev_fcvt_sd(r, a, 0);
				slot_st(s, r[0]);
				break;
			case VMK_HPTR:
			case VMK_ADD:
				slot_st(s, (u32)(a[0] + a[1]));
				break;
			case VMK_CMPS:
			case VMK_CMPU:
				a[2] = slot_ld(S_SO);
				k == VMK_CMPS ? ev_cmp4s(r, a, 0) : ev_cmp4u(r, a, 0);
				slot_st(s, r[0]);
				break;
			}
		}
}
#endif

#if NGC_AOT
//what the map listed isn't in the context any more
bool irint_vm_junk;
void (*irint_gblk)();
//an argument nobody wrote so far : what the context had (was) , it may be right there and no map says so . own : the ones no
//call has changed (the same value once more isn't there)
static void vm_junk(const irx& x, const nfn& f, u32 l, const u64* was, u32 own)
{
	for (u32 j = 0; j < list_len(f, l); j++)
	{
		const u64 e = f.pool[l + 1 + j];
		j += vm_words(vm_kind(e)) - 1;
		if (vm_slot(e) >= S_MEM)
			hs_st(x, f, vm_slot(e) - S_MEM, 0x40DEADBEEF000001ull);
		if (vm_slot(e) >= S_GUEST_END)
			continue;
		u64 v = 0x40DEADBEEF000001ull;
		for (u32 k = 0; k < f.fr.cv.ni; k++)
			v = (own >> k & 1) && f.fr.cv.in[k].slot == vm_slot(e) && slot_ld(vm_slot(e)) == was[k] ? was[k] : v;
		slot_st(vm_slot(e), v);
	}
}
#endif

u32 irint_run(irx& x, const nfn& f)
{
	gc_context* c = gc_ctx();
	u32 b = 0, pb = NIR_NOBLK;
	itime t = { c->scyc, 0 };
	bool first = true;
#if NGC_AOT
	const bool regs = pl.args;
	x.sp = (u32)(regs && ss_has(pl.s, s_gpr(1)) ? pl.v[s_gpr(1)] : slot_ld(s_gpr(1)));
	x.lr = (u32)(regs && ss_has(pl.s, S_LR) ? pl.v[S_LR] : slot_ld(S_LR));
	bool args = regs, put = false;
	pl.args = pl.res = false;
	u64 was[CV_IN];
	u32 own = ~0u;
	for (u32 k = 0; k < f.fr.cv.ni; k++)
		was[k] = slot_ld(f.fr.cv.in[k].slot);
#endif
	for (;;)
	{
		const irb& k = f.b[b];
		u32 i = k.seq_beg, e = i + k.seq_len;
		//phis read their edge's values all at once , then write
		if (i < e && f.n[f.seq[i]].op == OP_phi)
		{
			verify(pb != NIR_NOBLK);
			u32 pi = pred_ix(f, b, pb);
			static u64 tv[NIR_MAXN];
			u32 np = 0;
			for (u32 j = i; j < e && f.n[f.seq[j]].op == OP_phi; j++)
			{
				const irn& n = f.n[f.seq[j]];
				tv[np++] = irint_opnd(x, f, list_at(f, pool_idx(n.a[0]), pi), n.ty);
			}
			for (u32 j = 0; j < np; j++)
				x.v[f.seq[i + j]][0] = tv[j];
			i += np;
		}
		u32 nb = NIR_NOBLK;
		for (; i < e; i++)
		{
			u32 id = f.seq[i];
			const irn& n = f.n[id];
#if NGC_AOT
			if (f.vmap && f.vmap[id] != NIR_NOSMAP)
				vm_store(x, f, f.vmap[id]);
			if (irint_gblk && n.op == OP_gblk)
				irint_gblk();
#endif
			switch (n.op)
			{
			case OP_nop:
			case OP_phi:
				break;
#if NGC_AOT
			case OP_gchg://P_gchk's : no test
#endif
			case OP_gblk: {
				//a guest block head : the event test (not where the region was entered) , then the charge
				if (!first && n.op == OP_gblk && c->scyc >= c->snext)
				{
					c->pc = c->npc = f.aux[id];
					gx_note_end(c->gp_fill);
					return EK_EVENT;
				}
				first = false;
				u32 gi = f.gidx[id];
				t.len = gi == NIR_NOGI ? 0 : g_len(f, gi);
				t.end = c->scyc + t.len;
				c->scyc = t.end;
				set_dc(c, t.end);
				break;
			}
			case OP_ld_slot:
				x.v[id][0] = ty_mask(n.ty, sload(x, slot_of(n.a[0])));
				break;
			case OP_st_slot: {
				u32 s = slot_of(n.a[0]);
				u64 v = irint_opnd(x, f, n.a[1], n.ty);
				if (s >= S_SYN0)
					x.syn[s - S_SYN0] = v;
				else
					slot_st(s, v);
				break;
			}
			case OP_interp: {
				u32 gi = f.gidx[id];
				verify(gi != NIR_NOGI);
				at_insn(c, f, id, t);
				c->exc_taken = 0;
				cpu_op_table[f.g[gi].gop](f.aux[id]);
				if (c->exc_taken)
				{
					c->scyc += 1;
					c->pc = c->npc;
					return EK_EXC;
				}
				after_insn(c, f, id, t);
				break;
			}
			case OP_br:
				refund(c, f, id, t);
				nb = blk_id(n.a[0]);
				break;
			case OP_cbr:
				refund(c, f, id, t);
				nb = irint_opnd(x, f, n.a[0], T_I1) ? blk_id(n.a[1]) : blk_id(n.a[2]);
				break;
			case OP_exit: {
				refund(c, f, id, t);
				c->pc = c->npc = f.aux[id];
				u32 ek = (u32)imm_val(n.a[0]);
				return ek == EK_PRECOND ? guard_failed(f) : ek;
			}
			case OP_exit_npc:
				refund(c, f, id, t);
				c->pc = c->npc;
				return (u32)imm_val(n.a[0]);
			case OP_exit_ind:
				refund(c, f, id, t);
				c->pc = c->npc = (u32)irint_opnd(x, f, n.a[0], T_I32);
				return (u32)imm_val(n.a[1]);
#if NGC_AOT
			case OP_lt_st: {
				//(as f64s : nobody here reads the context but by its slots)
				const u64 p = irint_opnd(x, f, n.a[1], n.ty), a = n.ty == T_V2F32 ? p >> 32 : p, b = n.a[2] ? irint_opnd(x, f, n.a[2], n.ty) : p;
				for (u32 k = 0; k < 2; k++)
				{
					const u64 w = (u32)(k ? b : a);
					u64 v;
					ev_fflds(&v, &w, 0);
					slot_st(slot_of(n.a[0]) + 32 * k, v);
				}
				break;
			}
			case OP_lt_mark:
			case OP_lt_look:
			case OP_lt_all:
				break;
			case OP_cv_put:
				if (!put)
					pl.s = ss_none();
				pl.res = args = false;
				if (n.a[1])
				{
					ss_add(pl.s, slot_of(n.a[0]));
					pl.v[slot_of(n.a[0])] = irint_opnd(x, f, n.a[1], n.ty);
				}
				put = true;
				break;
			case OP_cv_get:
				x.v[id][0] = ty_mask(n.ty, args || pl.res ? pl.v[slot_of(n.a[0])] : sload(x, slot_of(n.a[0])));
				//(a result : the context hasn't got it)
				if (irint_vm_junk && f.gidx[id] != NIR_NOGI)
				{
					slot_st(slot_of(n.a[0]), 0x40DEADBEEF000001ull);
					for (u32 k = 0; k < f.fr.cv.ni; k++)
						own &= f.fr.cv.in[k].slot == slot_of(n.a[0]) ? ~(1u << k) : ~0u;
				}
				break;
			case OP_call:
			case OP_call_ind: {
				if (!put)
					pl.s = ss_none();
				pl.args = put || (i + 1 < e && f.n[f.seq[i + 1]].op == OP_cv_get);
				pl.res = put = args = false;
				u32 to = n.op == OP_call ? f.aux[id] : (u32)irint_opnd(x, f, n.a[0], T_I32), gi = f.gidx[id];
				refund(c, f, id, t);
				//(a bl's return is the next insn , a tail call's the lr)
				const bool bl = gi != NIR_NOGI && (f.g[gi].word & 1);
				const u32 back = bl ? f.g[gi].gpc + 4 : (u32)slot_ld(S_LR) & ~3u;
				irint_paired = false;
				if (f.eff)
				{
					const ir_eff& ef = f.eff[opay(n.a[n.op == OP_call_ind]) & 0xFFFF];
					for (u32 q = 0; q < f.fr.cv.ni; q++)
						own &= (ef.fl & EF_UNK) || ss_has(ef.out, f.fr.cv.in[q].slot) ? ~(1u << q) : ~0u;
				}
				u32 k = irint_call ? irint_call(to, n.op == OP_call && f.eff ? f.eff[opay(n.a[0]) & 0xFFFF].var : 0) : call_interp(to);
				if (k != EK_RET)
					return k;
				//somewhere else , or in another mode : the code after the call isn't for it
				const bool away = !irint_paired && c->pc != back;
				if (irint_paired && bl)
					c->pc = c->npc = back;
				if (away || ((c->mtag ^ f.mtag) & ((f.mtag & MT_QID) ? ~0u : ~(u32)MT_QID)))
				{
					if (pl.res)
						pl_ctx();
					pl.res = false;
					return away ? EK_IND : EK_CSC;
				}
				//what is left of the guest block is charged again
				t.end = c->scyc + (gi == NIR_NOGI ? 0 : t.len - f.g[gi].ofs - 1);
				c->scyc = t.end;
				set_dc(c, t.end);
				break;
			}
			case OP_ret:
				refund(c, f, id, t);
				c->pc = c->npc = n.a[0] ? (u32)irint_opnd(x, f, n.a[0], T_I32) : (u32)slot_ld(S_LR) & ~3u;
				irint_paired = !n.a[0];
				//(whoever called has the convention too , or looks in the context)
				pl.res = put && regs;
				if (put && !regs)
					pl_ctx();
				return EK_RET;
			case OP_chk_npc:
				if (c->npc == f.aux[id] && !((c->mtag ^ f.mtag) & ((f.mtag & MT_QID) ? ~0u : ~(u32)MT_QID)))
					break;
				refund(c, f, id, t);
				c->pc = c->npc;
				return (u32)imm_val(n.a[0]);
#endif
			default: {
				const op_info& o = kOps[n.op];
				if (!o.eval)
				{
					printf("irint: %s has no eval\n", o.name);
					verify(false);
				}
				bool tm = (o.fl & (OF_TIME | OF_MEMR | OF_MEMW | OF_CALL)) && at_insn(c, f, id, t);
				u64 a[3] = { 0, 0, 0 };
				for (u32 j = 0; j < o.na; j++)
					a[j] = irint_opnd(x, f, n.a[j], o.at[j] == T_ANY ? n.ty : o.at[j]);
				u64 r[2] = { 0, 0 };
				if (o.fl & OF_TRAP)
					c->exc_taken = 0;
#if NGC_AOT
				//(the pipe's position in a value , vm_store has set gp_fill to it)
				const u32 an = f.vmap && f.vmap[id] != NIR_NOSMAP ? aot_acc_n(n.op) : 0, ea = (u32)a[0] - 4 * (an == 8);
				const bool slow = an && mem_ram_pa(ea, an) == 0xFFFFFFFF, pw = !o.nr && gp_hit(ea);
				if (slow)
					gp_hold_in(pw);
#endif
				o.eval(r, a, f.aux[id]);
#if NGC_AOT
				if (slow)
					gp_hold_out(pw);
#endif
				x.v[id][0] = ty_mask(res_ty(n, 0), r[0]);
				x.v[id][1] = ty_mask(res_ty(n, 1), r[1]);
				if ((o.fl & OF_TRAP) && c->exc_taken)
				{
					if (tm)
						c->scyc += 1;
					else
						refund(c, f, id, t);
					c->pc = c->npc;
					return EK_EXC;
				}
				if (tm)
					after_insn(c, f, id, t);
				break;
			}
			}
			if (nb != NIR_NOBLK)
				break;
#if NGC_AOT
			if (irint_vm_junk && f.vmap && f.vmap[id] != NIR_NOSMAP)
				vm_junk(x, f, f.vmap[id], was, own);
#endif
		}
		//a block w/o a terminator is a validator error
		verify(nb != NIR_NOBLK);
		pb = b;
		b = nb;
	}
}
