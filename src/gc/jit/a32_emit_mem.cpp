//A32 emit , memory rows and their cold tails (a32_emit.h) . owner : sel module
//fastmem rows (ops_a32_mem.def) : bic ip , ea , #gmem_ea_mask ; [sub ip , r11 , ip] ; the access , a fastmem site
//record for it (rt_a32_fmsite : a fault there runs the M op's evcall record and resumes after it)
#include "a32_emit.h"
#include "rt.h"
#include "gc/gc_context.h"
#include "gc/mem/gmem.h"
#include "gc/mem/gpipe.h"

struct fmrow
{
	u16 op, mop;
	u8 n, ld, sx;
};
static const fmrow kFm[] = {
	{ OP_a32_fld8, OP_ld8, 1, 1, 0 },
	{ OP_a32_fld16, OP_ld16, 2, 1, 0 },
	{ OP_a32_fld16s, OP_ld16s, 2, 1, 1 },
	{ OP_a32_fld32, OP_ld32, 4, 1, 0 },
	{ OP_a32_fst8, OP_st8, 1, 0, 0 },
	{ OP_a32_fst16, OP_st16, 2, 0, 0 },
	{ OP_a32_fst32, OP_st32, 4, 0, 0 },
};

//gst* / gpw* : n bytes , the M op of the tail
static bool gp_row(u32 op, u32* n, u32* mop, bool* st)
{
	switch (op)
	{
	case OP_a32_gst8:
		*n = 1, *mop = OP_st8, *st = true;
		return true;
	case OP_a32_gst16:
		*n = 2, *mop = OP_st16, *st = true;
		return true;
	case OP_a32_gst32:
		*n = 4, *mop = OP_st32, *st = true;
		return true;
	case OP_a32_gpw8:
		*n = 1, *mop = OP_gp_w8, *st = false;
		return true;
	case OP_a32_gpw16:
		*n = 2, *mop = OP_gp_w16, *st = false;
		return true;
	case OP_a32_gpw32:
		*n = 4, *mop = OP_gp_w32, *st = false;
		return true;
	}
	return false;
}
static void e_gp(ectx& E, u32 id, u32 sz, bool st)
{
	nfn& f = *E.f;
	const irn& n = f.n[id];
	cbuf& c = *E.c;
	if (okind(n.a[0]) != K_VAL || (st && okind(n.a[1]) != K_VAL))
	{
		e_fail(E, "an imm operand", id);
		return;
	}
	u32 ci = 0;
	if (st && (ci = e_cold(E, ECK_GP, id)) >= ECOLD_MAX)
		return;
	u32 cb = e_cold(E, ECK_GPB, id);
	if (cb >= ECOLD_MAX)
		return;
	u32 v = hreg_of(f, n.a[st ? 1 : 0]);
	const s32 fill = CTX_OFS(gp_fill);
	if (st)
	{
		a_eor(c, A32_IP, hreg_of(f, n.a[0]), a_imm(0xCC000000));
		a_cmp(c, A32_IP, a_imm(0x8000));
		e_cold_br(E, ci, AC_NE);
	}
	a_ldr(c, A32_IP, A32_BASE, fill);
	//gp_ptr (le) : gp_buf + GP_BUF_SIZE - n - fill , the part past strh's reach first
	s32 o = CTX_OFS(gp_buf) + GP_BUF_SIZE - (s32)sz;
	s32 lo = o >= 0 ? (o & 0xFF) : -(-o & 0xFF), hi = o - lo;
	a_sub(c, A32_IP, A32_BASE, a_reg(A32_IP));
	if (hi > 0)
		a_add(c, A32_IP, A32_IP, a_imm((u32)hi));
	else if (hi < 0)
		a_sub(c, A32_IP, A32_IP, a_imm((u32)-hi));
	if (sz == 4)
		a_str(c, v, A32_IP, lo);
	else if (sz == 2)
		a_strh(c, v, A32_IP, lo);
	else
		a_strb(c, v, A32_IP, lo);
	a_ldr(c, A32_IP, A32_BASE, fill);
	a_add(c, A32_IP, A32_IP, a_imm(sz));
	a_str(c, A32_IP, A32_BASE, fill);
	a_cmp(c, A32_IP, a_imm(GP_BURST));
	e_cold_br(E, cb, AC_CS);
	E.cold[cb].back = c.len;
	if (st)
		E.cold[ci].back = c.len;
}
void a32_emit_mem_tail(ectx& E, u32 i)
{
	const nfn& f = *E.f;
	cbuf& c = *E.c;
	u32 id = E.cold[i].id, n, mop;
	bool st;
	if (!gp_row(f.n[id].op, &n, &mop, &st))
	{
		e_fail(E, "a cold tail of no module", id);
		return;
	}
	if (E.tmode)
		a_udf(c, 0xA5F);
	else if (E.cold[i].kind == ECK_GPB)
		rt_a32_gpburst(*E.b, mop, f.aux[id], f.gidx[id], jit_rem_at(f, id));
	else
	{
		u8 ha[3] = { (u8)hreg_of(f, f.n[id].a[0]), HR_NONE, HR_NONE }, hr[2] = { HR_NONE, HR_NONE };
		if (st)
			ha[1] = (u8)hreg_of(f, f.n[id].a[1]);
		rt_a32_evall(*E.b, mop, f.aux[id], f.gidx[id], ha, hr, false, true, jit_rem_at(f, id));
	}
	if (!a_b(c, c.at + E.cold[i].back))
		e_fail(E, "a cold tail out of reach", id);
}

bool a32_emit_mem(ectx& E, u32 id)
{
	nfn& f = *E.f;
	const irn& n = f.n[id];
	u32 gn, gm;
	bool gs;
	if (gp_row(n.op, &gn, &gm, &gs))
	{
		e_gp(E, id, gn, gs);
		return true;
	}
	const fmrow* r = 0;
	for (u32 i = 0; i < sizeof(kFm) / sizeof(kFm[0]); i++)
		if (kFm[i].op == n.op)
			r = &kFm[i];
	if (!r)
		return false;
	cbuf& c = *E.c;
	if (okind(n.a[0]) != K_VAL || (!r->ld && okind(n.a[1]) != K_VAL))
	{
		e_fail(E, "an imm operand", id);
		return true;
	}
	u32 ea = hreg_of(f, n.a[0]), v = r->ld ? dreg(f, id) : hreg_of(f, n.a[1]);
	if (ea == A32_IP || v == A32_IP)
	{
		e_fail(E, "an operand in ip", id);
		return true;
	}
	a_bic(c, A32_IP, ea, a_imm(E.tmode ? 0x80000000 : gmem_ea_mask()));
	if (r->n != 4)
		a_sub(c, A32_IP, A32_BASE, a_reg(A32_IP));
	if (!E.tmode)
		rt_a32_fmsite(*E.b, r->mop, f.aux[id], r->ld ? (u32)n.ty : (u32)T_NONE, f.gidx[id], jit_rem_at(f, id), ea, v, r->n, r->ld);
	s32 o = 4 - r->n;
	if (r->n == 4)
	{
		if (r->ld)
			a_ldr(c, v, A32_BASE, a_ixn(A32_IP));
		else
			a_str(c, v, A32_BASE, a_ixn(A32_IP));
	}
	else if (r->n == 2)
	{
		if (!r->ld)
			a_strh(c, v, A32_IP, o);
		else if (r->sx)
			a_ldrsh(c, v, A32_IP, o);
		else
			a_ldrh(c, v, A32_IP, o);
	}
	else if (r->ld)
		a_ldrb(c, v, A32_IP, o);
	else
		a_strb(c, v, A32_IP, o);
	return true;
}
