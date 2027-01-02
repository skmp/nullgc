//lifter core : drives the module lifters over the G blocks , the interp fallback , block ends
#include "lift.h"
#include "ssa.h"
#include <new>

#if NGC_AOT
const lift_env* lift_fenv;
#endif

lift_tab lift_table;
static bool lift_ready;

void lift_init()
{
	if (lift_ready)
		return;
	memset(&lift_table, 0, sizeof(lift_table));
	lift_int_reg(lift_table);
	lift_brls_reg(lift_table);
	//---- fp ----
	lift_fp_reg(lift_table);
	lift_ready = true;
}

opnd l_emit(lctx& L, u16 op, u8 ty, opnd a0, opnd a1, opnd a2, u32 aux)
{
	const op_info& o = kOps[op];
	if (o.fl & OF_TERM)
		ssa_term(L, op);
	u16 id = nb_add(L.f, op, ty, a0, a1, a2, aux, L.gi);
	return o.nr ? mk_val(id, 0) : 0;
}

opnd l_k32(lctx& L, u32 v)
{
	if (imm_fits((s32)v))
		return mk_imm((s32)v);
	return l_emit(L, OP_const, T_I32, 0, 0, 0, v);
}

opnd l_k64(lctx& L, u8 ty, u64 v)
{
	if (v >> 32)
		return l_emit(L, OP_const, ty, mk_pool(nir_pool(L.f, v)), 0, 0, 0);
	return l_emit(L, OP_const, ty, 0, 0, 0, (u32)v);
}

opnd l_rd(lctx& L, u32 s)
{
	return ssa_rd(L, s);
}

void l_wr(lctx& L, u32 s, opnd v)
{
	ssa_wr(L, s, v);
}

void l_sync(lctx& L)
{
	ssa_sync(L);
}

void l_forget(lctx& L)
{
	ssa_forget(L);
}

//---- fp ----
void l_flush(lctx& L, u32 s)
{
	ssa_flush_slot(L, s);
}

u16 l_newblk(lctx& L, u8 fl)
{
	u16 b = nir_blk(L.f, 0);
	L.f.b[b].fl = fl;
	if (b < NIR_MAXB)
		L.gsucc[b][0] = L.gsucc[b][1] = NIR_NOBLK;
	return b;
}

u16 l_cur(lctx& L)
{
	return nb_cur(L.f);
}

u16 l_tail(lctx& L, u16 b)
{
	return nb_tail(L.f, b);
}

bool l_ended(lctx& L, u16 b)
{
	u16 t = nb_tail(L.f, b);
	return t != NIR_NOBLK && (kOps[L.f.n[t].op].fl & OF_TERM);
}

void l_at(lctx& L, u16 b)
{
	if (b == nb_cur(L.f))
		return;
	ssa_enter(L, b);
	nb_at(L.f, b);
}

void l_br(lctx& L, u16 b)
{
	l_emit(L, OP_br, T_NONE, mk_blk(b));
}

void l_cbr(lctx& L, opnd c, u16 t, u16 f)
{
	l_emit(L, OP_cbr, T_NONE, c, mk_blk(t), mk_blk(f));
}

void l_exit(lctx& L, u32 pc, u32 kind)
{
	l_emit(L, OP_exit, T_NONE, mk_imm(kind), 0, 0, pc);
}

void l_exit_npc(lctx& L, u32 kind)
{
	l_emit(L, OP_exit_npc, T_NONE, mk_imm(kind));
}

void l_exit_ind(lctx& L, opnd v, u32 kind)
{
	l_emit(L, OP_exit_ind, T_NONE, v, mk_imm(kind));
}

void l_interp(lctx& L)
{
	ssa_sync(L);
	l_emit(L, OP_interp, T_NONE, 0, 0, 0, L.op);
	ssa_forget(L);
	L.interp_last = true;
}

//G -> M . the M block of a G block keeps its id , gblk at its head (the event check when entered in the region) ,
//then the insns
static void lift_run(nfn& f, const jit_profile& p)
{
	lift_init();
	//lctx is big (gsucc) , not on the stack ; the compile is single threaded
	alignas(lctx) static u8 mem[sizeof(lctx)];
	lctx& L = *new (mem) lctx(f, p);
	u16 ngb = f.nb;
	for (u32 b = 0; b < ngb; b++)
	{
		L.gsucc[b][0] = f.b[b].succ[0];
		L.gsucc[b][1] = f.b[b].succ[1];
	}
	L.ss = nir_scratch(f);
	L.ssa_props = 0;
	nb_begin(f);
	ssa_begin(L);
	for (u32 b = 0; b < ngb && !f.oflow; b++)
	{
		const irb& x = f.b[b];
		u32 sb = x.seq_beg, sn = x.seq_len;
		L.gb = b;
		L.gi = x.ng ? x.g0 : NIR_NOGI;
		ssa_enter(L, b);
		nb_at(f, b);
#if NGC_AOT
		//a jump table's case , of the bctr at g0
		if (x.fl & BF_SW)
		{
			L.gi = x.g0;
			opnd c = l_emit(L, OP_brtgt, T_I32, l_rd(L, S_CTR));
			c = l_emit(L, OP_cmpeq, T_I1, c, l_k32(L, x.tpc));
			const u16 t = L.gsucc[b][0], n = L.gsucc[b][1];
			const u16 e = n != NIR_NOBLK ? n : l_newblk(L, BF_EXIT);
			l_cbr(L, c, t, e);
			if (n == NIR_NOBLK)
			{
				l_at(L, e);
				l_exit_ind(L, l_emit(L, OP_brtgt, T_I32, l_rd(L, S_CTR)), EK_IND);
			}
			continue;
		}
#endif
		l_emit(L, OP_gblk, T_NONE, 0, 0, 0, x.gpc);
		for (u32 i = 0; i < sn && !f.oflow; i++)
		{
			u16 id = f.seq[sb + i];
			L.nid = id;
			L.gi = f.gidx[id];
			L.op = f.aux[id];
			L.gop = f.n[id].op;
			L.gpc = f.g[L.gi].gpc;
			L.last = i == sn - 1;
			L.interp_last = false;
#if NGC_AOT
			//(a nop : no way around keeps r0 for it)
			if ((x.fl & BF_FN) && L.op == 0x60000000)
				continue;
			if ((x.fl & BF_FN) && lift_fenv && lift_fenv->save && lift_fenv->save(lift_fenv->u, L))
				continue;
#endif
			lift_fn* lf = p.interp_only ? 0 : lift_table.f[L.gop];
			if (!lf || !lf(L))
				l_interp(L);
			//a lifter may end the block only at its last insn (the region is unusable , the compile falls back)
			if (!L.last && l_ended(L, l_cur(L)))
			{
				printf("lift: %s at 0x%08X ended its block before the last insn\n", gisa::desc(L.gop).name, L.gpc);
				f.oflow = 1;
				break;
			}
		}
		//open block : interp'd last insn -> wherever it went (ctx.npc) , else the fall through
		u16 cb = l_cur(L);
		if (!l_ended(L, cb))
		{
			if (x.fl & BF_STOPB)
				l_exit(L, x.fpc, EK_STOPB);
#if NGC_AOT
			else if ((x.fl & BF_FN) && L.interp_last && gisa::ends_block(L.gop, L.op) && L.gsucc[b][1] != NIR_NOBLK && x.fpc)
			{
				l_sync(L);
				l_emit(L, OP_chk_npc, T_NONE, mk_imm(EK_FIXED), 0, 0, x.fpc);
				l_br(L, L.gsucc[b][1]);
			}
#endif
			else if (L.interp_last && gisa::ends_block(L.gop, L.op))
				l_exit_npc(L, (x.fl & BF_IDLE) ? (u32)EK_IDLE : (u32)EK_FIXED);
			else if (L.gsucc[b][1] != NIR_NOBLK && x.fpc)
				l_br(L, L.gsucc[b][1]);
			else
				l_exit(L, x.ng ? f.g[x.g0 + x.ng - 1].gpc + 4 : x.gpc, EK_FIXED);
		}
	}
	ssa_end(L);
	nb_end(f);
	f.props = (f.props & ~(P_SSA | P_SLOTMODE)) | L.ssa_props | (p.slotmode ? (u32)P_SLOTMODE : 0u);
}

const jit_pass P_lift = { "lift", lift_run, P_GIR, P_MIR, P_GIR | P_DEADF | P_CFG | P_USES };
