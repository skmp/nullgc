//the stages' passes in their order , their rows' hooks (aot_opt.h)
#include "aot_opt.h"
#include "aot_hsave.h"

bool aot_opt_m(nfn& f, char* err, u32 errcap)
{
	static const struct
	{
		const jit_pass* p;
		u64 no;//out w/ all of these
	} all[] = { { &P_idiom, ANP_IDIOM }, { &P_lanes, ANP_LANES }, { &P_dce, ANP_LANES }, { &P_pipe, ANP_PIPE }, { &P_share, ANP_SHARE | ANP_HPTRS | ANP_PAIRS }, { &P_unswitch, ANP_UNSWITCH }, { &P_note, ANP_NOTE } };
	const jit_pass* ps[sizeof(all) / sizeof(all[0]) + 1];
	u32 n = 0;
	for (u32 i = 0; i < sizeof(all) / sizeof(all[0]); i++)
		if (~aot_cur.nopass & all[i].no)
			ps[n++] = all[i].p;
	if (aot_cur.hs)
		ps[n++] = &P_hsave;
	const jit_profile m = { "aot_opt", AOT_MAXI, NIR_MAXB, true, true, false, false, 2, ps, (u8)n, true, true };
	return pm_run(f, m, err, errcap);
}

void a32_sel_aot_reg(sel_reg_fn* reg)
{
	a32_sel_pipe_reg(reg);
	a32_sel_share_reg(reg);
	a32_sel_hle_reg(reg);
	a32_sel_late_reg(reg);
	a32_sel_inline_reg(reg);
	a32_sel_access_reg(reg);
	a32_sel_note_reg(reg);
}
bool a32_emit_aot(ectx& E, u32 id)
{
	return a32_emit_frame(E, id) || a32_emit_pipe(E, id) || a32_emit_share(E, id) || a32_emit_hle(E, id) || a32_emit_late(E, id) || a32_emit_inline(E, id) || a32_emit_access(E, id) || a32_emit_note(E, id);
}
void a32_emit_aot_tail(ectx& E, u32 i)
{
	static void (*const by[])(ectx& E, u32 i) = { a32_emit_frame_tail, a32_emit_pipe_tail, a32_emit_share_tail, a32_emit_hle_tail, a32_emit_late_tail, a32_emit_access_tail };
	by[(E.cold[i].kind - ECK_AOT) / 16](E, i);
}

static bool rm_k(const nfn& f, opnd o)
{
	const u32 k = okind(o);
	return k == K_IMM || k == K_POOL || (k == K_VAL && (f.n[val_id(o)].op == OP_const || f.n[val_id(o)].op == OP_h_const));
}
u32 aot_remake(const nfn& f, u32 id)
{
	const irn& n = f.n[id];
	switch (n.op)
	{
	case OP_const:
	case OP_h_const:
		return n.ty == T_F64 || (f.aux[id] >> 16 && ~f.aux[id] >> 16) ? 2 : 1;
	case OP_add:
	case OP_a32_add:
	case OP_a32_sub:
	case OP_a32_lsl:
		return 1;
	case OP_a32_hptr:
		return rm_k(f, n.a[0]) ? 2 : RM_NO;
	}
	return RM_NO;
}
