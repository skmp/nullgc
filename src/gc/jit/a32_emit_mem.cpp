//A32 emit , memory rows and their cold tails (a32_emit.h) . owner : sel module
//fastmem rows (ops_a32_mem.def) : bic ip , ea , #gmem_ea_mask ; [sub ip , r11 , ip] ; the access , a fastmem site
//record for it (rt_a32_fmsite : a fault there runs the M op's evcall record and resumes after it)
#include "a32_emit.h"
#include "rt.h"
#include "gc/gc_context.h"
#include "gc/mem/gmem.h"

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

bool a32_emit_mem(ectx& E, u32 id)
{
	nfn& f = *E.f;
	const irn& n = f.n[id];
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
