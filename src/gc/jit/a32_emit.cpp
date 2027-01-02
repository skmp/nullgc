//A32 peephole , layout , emit (a32.h) . owner : sel module
//layout : block 0 , then traces (layout() : loops together , fall throughs next) , exit blocks (BF_EXIT : side exits) after them as
//the cold part . every insn is 4 bytes and b / b<cc> reach +-32 MB (the whole tcb) , so one pass : a forward branch
//is patched when its block is bound , a branch to the next block is dropped , b<cc> t , f w/ f next is one b<cc>
#include "gc/mem/gmem.h"
#include "a32.h"
#include "a32_enc.h"
#include "a32_emit.h"
#include "jit_prof.h"
#include "rt.h"
#include "gc/gc_context.h"
#if NGC_AOT
#include "gc/aot/aot_nat.h"
#include "gc/aot/aot_opt.h"
#endif

//the frame (rt.h) : spill slots in vldr / vstr reach of sp , synthetic names in ldr / str reach
static_assert(RT_SPILL_OFS + 8 * RT_NSPILL <= 1020, "spill slots past vldr's reach");
static_assert(RT_FRAME <= 4095, "synthetic names , pin flags past ldr's reach");

//the shift type of an imm shift row , 0xFF if op isn't one
static u32 sh_of(u32 op)
{
	switch (op)
	{
	case OP_a32_lsl:
		return AS_LSL;
	case OP_a32_lsr:
		return AS_LSR;
	case OP_a32_asr:
		return AS_ASR;
	case OP_a32_ror:
		return AS_ROR;
	}
	return 0xFF;
}
//dp rows : operand 1 a register (+ the shifter in aux) or an imm . the A32 opcode , its S bit , the alternative
//opcode for an imm that isn't a modimm (A.6 : alt 1 the negated imm , 2 the inverted one)
struct dprow
{
	u16 op;
	u8 dop, s, aop, alt;
};
static const dprow kDp[] = {
	{ OP_a32_add, AD_ADD, 0, AD_SUB, 1 },
	{ OP_a32_sub, AD_SUB, 0, AD_ADD, 1 },
	{ OP_a32_rsb, AD_RSB, 0, 0, 0 },
	{ OP_a32_and, AD_AND, 0, AD_BIC, 2 },
	{ OP_a32_bic, AD_BIC, 0, 0, 0 },
	{ OP_a32_orr, AD_ORR, 0, 0, 0 },
	{ OP_a32_eor, AD_EOR, 0, 0, 0 },
	{ OP_a32_adds, AD_ADD, 1, AD_SUB, 1 },
	{ OP_a32_subs, AD_SUB, 1, AD_ADD, 1 },
	{ OP_a32_rsbs, AD_RSB, 1, 0, 0 },
	{ OP_a32_adcs, AD_ADC, 1, AD_SBC, 2 },
	{ OP_a32_sbcs, AD_SBC, 1, AD_ADC, 2 },
	{ OP_a32_rscs, AD_RSC, 1, 0, 0 },
	{ OP_a32_cmp, AD_CMP, 1, AD_CMN, 1 },
	{ OP_a32_tst, AD_TST, 1, 0, 0 },
};
static const dprow* dp_of(u32 op)
{
	for (u32 i = 0; i < sizeof(kDp) / sizeof(kDp[0]); i++)
		if (kDp[i].op == op)
			return &kDp[i];
	return 0;
}

//---- peephole (after ra) ----
//a32_lsl / lsr / asr / ror t , b , #k right before a dp row whose register operand 1 is t , killed there , t not
//also its operand 0 , no shifter yet : the dp row reads b w/ the shifter (b's register still holds b : nothing runs
//in between , and t's register is b's only if b died at the shift) . marks the shift NF_FUSED , the emitter writes
//the pair as one insn (A.9 ; x64's lea pair bug , sec. 23.5 , is why the aliasing cases are checked)
static bool shift_pair(const nfn& f, u32 sid, u32 nid)
{
	const irn& s = f.n[sid];
	const irn& n = f.n[nid];
	if (sh_of(s.op) == 0xFF || okind(s.a[0]) != K_VAL || okind(s.a[1]) != K_IMM)
		return false;
	s32 k = imm_val(s.a[1]);
	if (k < 1 || k > 31 || f.hreg[sid][0] == HR_NONE)
		return false;
	if (!dp_of(n.op) || f.aux[nid] != 0)
		return false;
	opnd o1 = n.a[1], o0 = n.a[0];
	if (okind(o1) != K_VAL || val_id(o1) != sid || val_res(o1) || !(o1 & OV_KILL))
		return false;
	return !(okind(o0) == K_VAL && val_id(o0) == sid);
}
static void peep_run(nfn& f, const jit_profile& p)
{
	for (u32 b = 0; b < f.nb; b++)
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
			f.n[f.seq[i]].fl &= ~NF_FUSED;
	for (u32 b = 0; b < f.nb; b++)
		for (u32 i = blk_beg(f, b); i + 1 < blk_lim(f, b); i++)
		{
			u32 id = f.seq[i];
			if (shift_pair(f, id, f.seq[i + 1]))
			{
				f.n[id].fl |= NF_FUSED;
				a32_st.peep++;
				i++;
			}
		}
}
const jit_pass P_a32_peep = { "a32_peep", peep_run, P_HIR | P_RA, 0, 0 };

//---- emit ----
//ectx and the helpers : a32_emit.h
void e_fail(ectx& E, const char* what, u32 id)
{
	if (!E.bad)
		nir_fail(*E.f, "a32_emit: %s (%s)", what, op_name(E.f->n[id].op));
	E.bad = true;
}
void e_chk(ectx& E, bool ok, const char* what, u32 id)
{
	if (!ok)
		e_fail(E, what, id);
}

//a branch to block t (b<cc> , AC_AL : b)
void e_branch(ectx& E, u32 cc, u32 t)
{
	cbuf& c = *E.c;
	if (E.bound[t])
	{
		e_chk(E, a_b(c, c.at + E.boff[t], cc), "a branch out of reach", E.f->seq[blk_beg(*E.f, E.cur)]);
		return;
	}
	if (E.nfix >= EMAXFIX)
	{
		E.bad = true;
		return;
	}
	E.fix[E.nfix].at = a_b_fwd(c, cc);
	E.fix[E.nfix].blk = (u16)t;
	E.nfix++;
}

//---- step 0 : cold tails ----
u32 e_cold(ectx& E, u32 kind, u32 id)
{
	if (E.ncold >= ECOLD_MAX)
	{
		e_fail(E, "too many cold tails", id);
		return ECOLD_MAX;
	}
	u32 ci = E.ncold++;
	E.cold[ci].nat = 0;
	E.cold[ci].back = 0;
	E.cold[ci].kind = (u16)kind;
	E.cold[ci].id = (u16)id;
	return ci;
}
void e_cold_br(ectx& E, u32 ci, u32 cc)
{
	if (ci >= E.ncold || E.cold[ci].nat >= ECOLD_BR)
	{
		e_fail(E, "a cold tail's branches", ci < E.ncold ? E.cold[ci].id : 0);
		return;
	}
	E.cold[ci].at[E.cold[ci].nat++] = a_b_fwd(*E.c, cc);
}

//operand 1 of a dp row as a register (+ shifter) : the row's aux , or a fused shift's (the peephole) source
static a_op2 e_op2r(const nfn& f, u32 id, opnd o)
{
	const irn& d = f.n[val_id(o)];
	if ((d.fl & NF_FUSED) && sh_of(d.op) != 0xFF)
		return a_reg(hreg_of(f, d.a[0]), sh_of(d.op), (u32)imm_val(d.a[1]));
	u32 aux = f.aux[id];
	return a_reg(hreg_of(f, o), aux >> 5, aux & 31);
}
//a dp row : rd = a0 op a1 (cmp / tst : flags only)
static void e_dp(ectx& E, u32 id, const dprow& r)
{
	const nfn& f = *E.f;
	const irn& n = f.n[id];
	cbuf& c = *E.c;
	bool test = r.dop >= AD_TST && r.dop <= AD_CMN;
	if (okind(n.a[0]) != K_VAL)
	{
		e_fail(E, "an imm operand 0", id);
		return;
	}
	u32 rd = test ? 0 : dreg(f, id), rn = hreg_of(f, n.a[0]);
	if (!is_kop(n.a[1]))
	{
		e_chk(E, a_dp(c, r.dop, r.s, rd, rn, e_op2r(f, id, n.a[1])), "a bad operand", id);
		return;
	}
	u32 v = kv(f, n.a[1]);
	if (a32_modimm(v) >= 0)
		a_dp_i(c, r.dop, r.s, rd, rn, v);
	else if (r.alt == 1 && v && a32_modimm(0 - v) >= 0)
		a_dp_i(c, r.aop, r.s, rd, rn, 0 - v);
	else if (r.alt == 2 && a32_modimm(~v) >= 0)
		a_dp_i(c, r.aop, r.s, rd, rn, ~v);
	else
		e_fail(E, "an imm the row doesn't encode", id);
}
//a shift row : rd = a0 sh k (k 0..31) / a0 sh rs (s : movs)
static void e_shift(ectx& E, u32 id, u32 sh, u32 s)
{
	const nfn& f = *E.f;
	const irn& n = f.n[id];
	u32 rd = dreg(f, id), rm = hreg_of(f, n.a[0]);
	if (is_kop(n.a[1]))
	{
		u32 k = kv(f, n.a[1]);
		e_chk(E, k < 32 && a_dp(*E.c, AD_MOV, s, rd, 0, a_reg(rm, sh, k)), "a shift count past 31", id);
	}
	else
		a_dp(*E.c, AD_MOV, s, rd, 0, a_regr(rm, sh, hreg_of(f, n.a[1])));
}
//a register / spill slot / name load or store by class : g ldr / str (ldrb / strb for byte slots) , d vldr / vstr ,
//s the f32 forms . q none (false , the region fails) : ra never spills a v2f64 ("ra: a 16 byte value to spill" , the
//slots are 8 bytes) and no context slot is one ; P6's (paired singles native) w/ 16 byte slots
static bool e_ldst(cbuf& c, bool st, u32 cls, u32 r, u32 base, s32 ofs, bool byte)
{
#if NGC_AOT
	//past vldr's reach in a native frame , that is as big as it takes : by r12 (somebody may have it)
	if (ofs > 1020 && base == A_SP && cls != A32C_G)
	{
		a_str_pre(c, A32_IP, A_SP, -8);
		ofs += 8;
		a_add(c, A32_IP, A_SP, a_imm(ofs & ~1023));
		const bool ok = e_ldst(c, st, cls, r, A32_IP, ofs & 1023, byte);
		a_ldr_post(c, A32_IP, A_SP, 8);
		return ok;
	}
#endif
	switch (cls)
	{
	case A32C_G:
		if (byte)
			return st ? a_strb(c, r, base, ofs) : a_ldrb(c, r, base, ofs);
		return st ? a_str(c, r, base, ofs) : a_ldr(c, r, base, ofs);
	case A32C_D:
	case A32C_P:
		return st ? a_vstr(c, r, base, ofs) : a_vldr(c, r, base, ofs);
	case A32C_S:
		return st ? a_vstr_s(c, r, base, ofs) : a_vldr_s(c, r, base, ofs);
	}
	return false;
}
//a slot's place : the frame (synthetic names) or the context , and whether it is a byte
static void slot_at(ectx& E, u32 s, u32* base, s32* ofs, bool* byte)
{
	if (s >= S_SYN0)
	{
		*base = A_SP;
#if NGC_AOT
		*ofs = E.syn + 8 * (s32)(E.nm ? E.nm[s - S_SYN0] : s - S_SYN0);
#else
		*ofs = RT_SYN_OFS + 8 * (s32)(s - S_SYN0);
#endif
		*byte = false;
		return;
	}
	slot_info si = slot_inf(s);
	*base = A32_BASE;
	*ofs = a32_cofs(si.ofs);
	*byte = si.ty == T_I1 || si.ty == T_I8;
}
//the dirty pins of node id's state map into the context (a cold tail that calls C before it leaves)
void e_smap_st(ectx& E, u32 id)
{
	const nfn& f = *E.f;
	if (f.smap[id] == NIR_NOSMAP)
		return;
#if NGC_AOT
	if (a32_emit_map(E, id))
		return;
#endif
	u32 p = f.smap[id];
	for (u32 i = 0; i < f.pool[p]; i++)
	{
		u64 e = f.pool[p + 1 + i];
		u32 base;
		s32 ofs;
		bool byte;
		if (sm_kind(e) == SMK_F32)
		{
			a32_emit_f32st(E, id, sm_slot(e), hr_reg(sm_loc(e) & 0xFF), sm_loc(e) >> 8);
			continue;
		}
		slot_at(E, sm_slot(e), &base, &ofs, &byte);
		e_chk(E, e_ldst(*E.c, true, hr_cls(sm_loc(e)), hr_reg(sm_loc(e)), base, ofs, byte), "a slot out of reach", id);
	}
}
//a site w/o a runtime (a32_emit_t , tests) . mode 1 : udf #0xA5n , n the kind . 2 : the test's trampoline frame :
//[sp , #RT_FRAME] the return , +4 an evcall thunk , +8 an interp thunk . gblk , gchg (d0) their cycles off r10 , an exit stores its pc (r = the
//register , else ip = pc_k (kind 2) or npc (3)) and returns through the return word ; an evcall (5) / interp (1)
//calls its thunk w/ r3 = two words after the call (d0 , d1) : op | ty << 16 , aux / the guest word , its pc
//whole functions (NGC_AOT) : a call (6) as an evcall , its thunk at +12 , r0 the target (r , 16 : pc_k) , d1 the effect
//record's number , r0-r3 at +24 .. +36 (arguments and results of it) ; a ret (7) an exit to r (16 : the context's lr) ; chk_npc (8) mode 1 only
#if NGC_AOT
//the tests' look (node , before / after) : nothing it runs in changes
static void e_look(ectx& E, u32 id, u32 q)
{
	cbuf& c = E.b->cb;
	a_push(c, 0x500F);
	a_mrs(c, A_R1);
	a_push(c, 6);
	a_vpush(c, 0, 8);
	a_vpush(c, 16, 16);
	a_movk(c, A_R0, id);
	a_mov(c, A_R1, a_imm(q));
	a_ldr(c, A32_IP, A_SP, RT_FRAME + 16 + 24 + 8 + 64 + 128);
	a_blx(c, A32_IP);
	a_vpop(c, 16, 16);
	a_vpop(c, 0, 8);
	a_pop(c, 6);
	a_msr(c, A_R1);
	a_pop(c, 0x500F);
}
#endif
void e_site(ectx& E, u32 id, u32 kind, u32 r, u32 pc_k, u32 d0, u32 d1)
{
	cbuf& c = E.b->cb;
#if NGC_AOT
	if (E.nat)
	{
		an_c_site(E, id, kind, r, pc_k, d0, d1);
		return;
	}
#endif
	if (E.tmode == 1)
	{
#if NGC_AOT
		E.nsite++;
#endif
		a_udf(c, 0xA50 | kind);
		return;
	}
	switch (kind)
	{
	case 0:
		a_sub(c, A32_DC, A32_DC, a_imm(d0));
		return;
#if NGC_AOT
	case 6:
		for (u32 q = 0; q < 4; q++)
			a_str(c, q, A_SP, RT_FRAME + 24 + 4 * q);
		if (r == 16)
			a_movk(c, A_R0, pc_k);
		else
			a_mov(c, A_R0, a_reg(r));
		a_adr(c, A_R3, cb_pc(c) + 16);
		a_ldr(c, A32_IP, A_SP, RT_FRAME + 12);
		a_blx(c, A32_IP);
		a_b(c, cb_pc(c) + 12);
		cb_u32(c, d0);
		cb_u32(c, d1);
		for (u32 q = 0; q < 4; q++)
			a_ldr(c, q, A_SP, RT_FRAME + 24 + 4 * q);
		return;
	case 7:
		if (r == 16)
		{
			r = A32_IP;
			a_ldr(c, r, A32_BASE, a32_cofs(slot_inf(S_LR).ofs));
		}
		a_str(c, r, A32_BASE, a32_cofs(CTX_OFS(pc)));
		a_ldr(c, A_PC, A_SP, RT_FRAME);
		return;
#endif
	case 1:
	case 5:
		a_adr(c, A_R3, cb_pc(c) + 16);
		a_ldr(c, A32_IP, A_SP, RT_FRAME + (kind == 5 ? 4 : 8));
		a_blx(c, A32_IP);
		a_b(c, cb_pc(c) + 12);
		cb_u32(c, d0);
		cb_u32(c, d1);
		return;
	case 2:
	case 3:
		if (kind == 2)
			a_movk(c, A32_IP, pc_k);
		else
			a_ldr(c, A32_IP, A32_BASE, a32_cofs(CTX_OFS(npc)));
		r = A32_IP;
		[[fallthrough]];
	case 4:
		a_str(c, r, A32_BASE, a32_cofs(CTX_OFS(pc)));
		a_ldr(c, A_PC, A_SP, RT_FRAME);
		return;
	}
	e_fail(E, "no such site", id);
}

//the evcall's argument masks : the M op's operand types (a32_evcall imms are loaded into r0-r2 masked like irint)
static u32 arg_mask(u32 ty)
{
	switch (ty)
	{
	case T_I1:
		return 1;
	case T_I8:
		return 0xFF;
	case T_I16:
		return 0xFFFF;
	case T_CR4:
		return 0xF;
	}
	return 0xFFFFFFFF;
}

//the bytes a node may take (rows' maxsz , generic rows by their A32 forms , rt sites at RT_A32_SITE_MAX)
static u32 node_max(u32 op)
{
	switch (op)
	{
	case OP_h_copy:
	case OP_h_pinrd:
	case OP_h_pinwr:
	case OP_h_fill:
	case OP_h_spill:
	case OP_h_ldctx:
	case OP_h_stctx:
	case OP_h_br:
		return 8;
	case OP_h_const:
		return 8;
	case OP_h_interp:
		return RT_A32_INTERP_MAX;
	case OP_h_gblk:
	case OP_h_gchg:
	case OP_h_exit:
	case OP_h_exit_npc:
	case OP_h_exit_ind:
#if NGC_AOT
	case OP_h_call:
	case OP_h_call_ind:
	case OP_h_ret:
	case OP_h_chk_npc:
#endif
		return RT_A32_SITE_MAX;
	}
	return hopi(op).maxsz;
}

static void e_node(ectx& E, u32 id);
#if NGC_AOT
#define SPILL_AT(E) (E).spl
#else
#define SPILL_AT(E) RT_SPILL_OFS
#endif

//NGC_JIT_PROF_CNT : the block's counter . every register is live , the flags too
static void e_count(ectx& E, u32 b)
{
	cbuf& c = *E.c;
	const u32 a = (u32)(uintptr_t)jp_counter(b), l0 = c.len;
	if (!a)
		return;
	a_push(c, 3);
	a_movw(c, A_R0, a & 0xFFFF);
	a_movt(c, A_R0, a >> 16);
	a_ldr(c, A_R1, A_R0, 0);
	a_add(c, A_R1, A_R1, a_imm(1));
	a_str(c, A_R1, A_R0, 0);
	a_pop(c, 3);
	jp_mark(JP_CNT, b, l0, c.len);
}

#if NGC_AOT
void (*a32_row)(const nfn& f, u32 id, const cbuf& c, u32 l0, u32 l1, bool cold);
#endif
//the block's nodes
static void e_block(ectx& E, u32 b)
{
	nfn& f = *E.f;
	cbuf& c = *E.c;
	for (u32 i = blk_beg(f, b); i < blk_lim(f, b) && !E.bad; i++)
	{
		u32 id = f.seq[i];
		u32 mx = node_max(f.n[id].op);
#if NGC_AOT
		mx += E.tmode == 2 && (f.n[id].op == OP_h_call || f.n[id].op == OP_h_call_ind) ? 2 * 16 : 0;
		//(its map's stores in front)
		if ((f.props & P_GRA) && !E.nat && f.smap[id] != NIR_NOSMAP)
			mx += A32_MAP_MAX((u32)f.pool[f.smap[id]]);
		mx += E.tmode == 2 && f.n[id].op == OP_h_gblk ? 2 * 64 : 0;
		//(mtmsr's second way)
		mx += E.nat && f.n[id].op == OP_h_interp ? 48 : 0;
		//(the frame's slots past vldr's reach : by r12)
		if (nir_big(f) && (f.n[id].op == OP_h_ldctx || f.n[id].op == OP_h_stctx || f.n[id].op == OP_h_spill || f.n[id].op == OP_h_fill))
			mx += 12;
#endif
		//the literal pool before its oldest use leaves reach (P4 select makes no users)
		if (E.pool.nu && ap_due(c, E.pool, mx + 8))
			ap_flush(c, E.pool, true);
		u32 l0 = c.len;
#if NGC_AOT
		if (E.nat)
			an_node(E, id, false);
#endif
		e_node(E, id);
#if NGC_AOT
		if (E.nat)
			an_node(E, id, true);
#endif
		if (jp_on && !E.tmode)
			jp_node(f, id, b, l0, c.len, false);
#if NGC_AOT
		if (a32_row)
			a32_row(f, id, c, l0, c.len, false);
#endif
		if (c.len - l0 > mx && !c.oflow)
			e_fail(E, "bigger than its maxsz", id);
	}
}


//evm_t's ram path inline (rt_call.cpp , gmem.h mem_ram_pa) : ea in r0 (a store's value in r1) , r2 r3 r12 free (the call
//clobbers them anyway) . the segments gmem_fast lets through (gmem_fast >> (ea >> 29) & 1 : 0x51 , 0x11 w/ the window's
//two views , 0 while maintenance is queued ; tmode : 0x51 , native code : the context's copy) , pa = ea & 0x1FFFFFFF , pa + n <= RAM_SIZE , then
//one access at mem_base - pa + (4 - n) (the a32 target is le : ram byte reversed below r11 , no swaps) . the two misses
//are the b<cc>s at fs[0] and fs[1] , bound to the call site by the caller
static bool ram_fast(ectx& E, u32 mop, u32* fs)
{
	cbuf& c = *E.c;
	u32 n, st = 0, sx = 0;
	switch (mop)
	{
	case OP_ld8:
		n = 1;
		break;
	case OP_ld16:
		n = 2;
		break;
	case OP_ld16s:
		n = 2;
		sx = 1;
		break;
	case OP_ld32:
		n = 4;
		break;
	case OP_st8:
		n = 1;
		st = 1;
		break;
	case OP_st16:
		n = 2;
		st = 1;
		break;
	case OP_st32:
		n = 4;
		st = 1;
		break;
	default:
		return false;
	}
	a_shift(c, 3, A32_ARG0, AS_LSR, 29);
#if NGC_AOT
	if (E.nat)
		a_ldr(c, 2, A32_BASE, CTX_OFS(AN_FAST));
	else
#endif
	if (E.tmode)
		a_mov(c, 2, a_imm(0x51));
	else
	{
		u32 g = (u32)(uintptr_t)&gmem_fast;
		a_movw(c, 2, g & 0xFFFF);
		a_movt(c, 2, g >> 16);
		a_ldr(c, 2, 2, 0);
	}
	a_shiftr(c, 2, 2, AS_LSR, 3);
	a_tst(c, 2, a_imm(1));
	fs[0] = a_b_fwd(c, AC_EQ);
	a_bic(c, 12, A32_ARG0, a_imm(0xE0000000));
	a_add(c, 3, 12, a_imm(n));
	a_cmp(c, 3, a_imm(RAM_SIZE));
	fs[1] = a_b_fwd(c, AC_HI);
	a_sub(c, 12, A32_BASE, a_reg(12));
	s32 o = (s32)(4 - n);
	if (st)
	{
		if (n == 4)
			a_str(c, A32_ARG0 + 1, 12, o);
		else if (n == 2)
			a_strh(c, A32_ARG0 + 1, 12, o);
		else
			a_strb(c, A32_ARG0 + 1, 12, o);
	}
	else if (n == 4)
		a_ldr(c, A32_ARG0, 12, o);
	else if (n == 2)
		sx ? a_ldrsh(c, A32_ARG0, 12, o) : a_ldrh(c, A32_ARG0, 12, o);
	else
		a_ldrb(c, A32_ARG0, 12, o);
	return true;
}

static void e_node(ectx& E, u32 id)
{
	nfn& f = *E.f;
	const irn& n = f.n[id];
	cbuf& c = *E.c;
	rt_bld& b = *E.b;
	const op_info& o = kOps[n.op];
	//a shift the next dp row reads through its shifter (the peephole)
	if (n.fl & NF_FUSED)
		return;
	//rows w/o side effects nobody reads (ra gave the results no register) ; never a flags writer (a reader follows)
	if (o.nr && !(o.fl & (OF_SIDE | OF_CALL | OF_TERM)) && !(hopi(n.op).hf & HF_WF) && f.hreg[id][0] == HR_NONE && (o.nr < 2 || f.hreg[id][1] == HR_NONE))
		return;
	const dprow* dp = dp_of(n.op);
	if (dp)
	{
		e_dp(E, id, *dp);
		return;
	}
	switch (n.op)
	{
	//---- generic ----
	case OP_h_copy: {
		u32 d = dreg(f, id), cls = hr_cls(f.hreg[id][0]);
		u32 s = okind(n.a[0]) == K_HREG ? hr_reg(opay(n.a[0])) : hreg_of(f, n.a[0]);
		if (s == d)
			return;
		if (cls == A32C_G)
			a_mov(c, d, a_reg(s));
		else if (cls == A32C_D || cls == A32C_P)
			a_vmov_dd(c, d, s);
		else if (cls == A32C_S)
			a_vmov_ss(c, d, s);
		else
		{
			//q : its two d halves
			a_vmov_dd(c, 2 * d, 2 * s);
			a_vmov_dd(c, 2 * d + 1, 2 * s + 1);
		}
		return;
	}
	case OP_h_const: {
		if (hr_cls(f.hreg[id][0]) != A32C_G)
		{
			//---- step 0 : fp constants (a32_emit_fp.cpp) ----
			if (!a32_emit_fp(E, id))
				e_fail(E, "an fp constant", id);
			return;
		}
		u64 v = okind(n.a[0]) == K_POOL ? f.pool[pool_idx(n.a[0])] : f.aux[id];
		a_movk(c, dreg(f, id), (u32)v);
		return;
	}
	case OP_h_pinrd:
		return;
	case OP_h_pinwr: {
		u32 h = f.aux[id], s = hreg_of(f, n.a[1]);
		if (hr_reg(h) == s)
			return;
		if (hr_cls(h) == A32C_G)
			a_mov(c, hr_reg(h), a_reg(s));
		else if (hr_cls(h) == A32C_S)
			a_vmov_ss(c, hr_reg(h), s);
		else
			a_vmov_dd(c, hr_reg(h), s);
		return;
	}
	case OP_h_fill:
		e_chk(E, e_ldst(c, false, hr_cls(f.hreg[id][0]), dreg(f, id), A_SP, SPILL_AT(E) + 8 * (s32)kv(f, n.a[0]), false), "a fill", id);
		return;
	case OP_h_spill:
		e_chk(E, e_ldst(c, true, hcls_of(f, n.a[1]), hreg_of(f, n.a[1]), A_SP, SPILL_AT(E) + 8 * (s32)kv(f, n.a[0]), false), "a spill", id);
		return;
	case OP_h_ldctx:
	case OP_h_stctx: {
		u32 base;
		s32 ofs;
		bool byte;
		slot_at(E, slot_of(n.a[0]), &base, &ofs, &byte);
		if (n.op == OP_h_ldctx)
			e_chk(E, e_ldst(c, false, hr_cls(f.hreg[id][0]), dreg(f, id), base, ofs, byte), "a slot out of reach", id);
		else if (okind(n.a[1]) != K_VAL)
			e_fail(E, "an imm store", id);
		else
			e_chk(E, e_ldst(c, true, hcls_of(f, n.a[1]), hreg_of(f, n.a[1]), base, ofs, byte), "a slot out of reach", id);
		return;
	}
	case OP_h_gchg:
		if (E.tmode)
			e_site(E, id, 0, 0, 0, jit_blen(f, f.gidx[id]));
		else
			rt_a32_gchg(b, jit_blen(f, f.gidx[id]));
		return;
	case OP_h_gblk:
#if NGC_AOT
		//(the tests : what it says goes there , they look at the context and put it back)
		if (E.tmode == 2 && (f.props & P_GRA))
		{
			e_look(E, id, 0);
			e_smap_st(E, id);
			e_look(E, id, 1);
		}
#endif
		if (E.tmode)
			e_site(E, id, 0, 0, 0, jit_blen(f, f.gidx[id]));
		else
			rt_a32_gblk(b, f.aux[id], jit_blen(f, f.gidx[id]), f.smap ? f.smap[id] : NIR_NOSMAP);
		return;
	case OP_h_interp:
		if (E.tmode)
			e_site(E, id, 1, 0, 0, f.gidx[id] < f.ng ? f.g[f.gidx[id]].word : 0, f.gidx[id] < f.ng ? f.g[f.gidx[id]].gpc : 0);
		else
			rt_a32_interp(b, f.gidx[id], jit_rem_at(f, id));
		return;
	case OP_h_br: {
		u32 t = blk_id(n.a[0]);
		if (E.pos[E.cur] + 1 < f.nb && E.order[E.pos[E.cur] + 1] == t)
			return;
		e_branch(E, AC_AL, t);
		return;
	}
	case OP_h_exit:
	case OP_h_exit_npc:
	case OP_h_exit_ind: {
		u32 k = kv(f, n.a[n.op == OP_h_exit_ind ? 1 : 0]);
		u32 rem = jit_rem_after(f, id);
#if NGC_AOT
		if ((f.props & P_GRA) && !E.nat)
			e_smap_st(E, id);
#endif
		if (E.tmode)
			e_site(E, id, n.op == OP_h_exit ? 2 : n.op == OP_h_exit_npc ? 3
			                                                            : 4,
			       n.op == OP_h_exit_ind ? hreg_of(f, n.a[0]) : 0, f.aux[id]);
		else if (n.op == OP_h_exit)
			rt_a32_exit(b, k, f.aux[id], rem);
		else if (n.op == OP_h_exit_npc)
			rt_a32_exit_npc(b, k, rem);
		else
			rt_a32_exit_ind(b, k, hreg_of(f, n.a[0]), rem);
		return;
	}
#if NGC_AOT
	//(it says where a value is)
	case OP_h_phi:
	case OP_h_cvput:
	case OP_h_cvget:
		return;
	//(no runtime for them yet : placeholders , the tests' sites)
	case OP_h_call:
	case OP_h_call_ind:
	case OP_h_ret:
	case OP_h_chk_npc: {
		const bool ret = n.op == OP_h_ret, ind = n.op == OP_h_call_ind;
		if (!E.tmode)
		{
			e_fail(E, "whole functions aren't run yet", id);
			return;
		}
		e_site(E, id, ret ? 7 : n.op == OP_h_chk_npc ? 8
		                                             : 6,
		       (ind || ret) && okind(n.a[0]) == K_VAL ? hreg_of(f, n.a[0]) : 16, f.aux[id], f.aux[id], ret || n.op == OP_h_chk_npc ? 0 : opay(n.a[ind]) & 0xFFFF);
		return;
	}
#endif
	//---- a32 ----
	case OP_a32_mvn:
		if (is_kop(n.a[0]))
			e_chk(E, a_mvn(c, dreg(f, id), a_imm(kv(f, n.a[0]))), "an imm the row doesn't encode", id);
		else
			a_mvn(c, dreg(f, id), a_reg(hreg_of(f, n.a[0]), f.aux[id] >> 5, f.aux[id] & 31));
		return;
	case OP_a32_lsl:
	case OP_a32_lsr:
	case OP_a32_asr:
	case OP_a32_ror:
		e_shift(E, id, sh_of(n.op), 0);
		return;
	case OP_a32_lsls:
		e_shift(E, id, AS_LSL, 1);
		return;
	case OP_a32_lsrs:
		e_shift(E, id, AS_LSR, 1);
		return;
	case OP_a32_mul:
		if (is_kop(n.a[1]))
			e_fail(E, "an imm operand", id);
		else
			a_mul(c, dreg(f, id), hreg_of(f, n.a[0]), hreg_of(f, n.a[1]));
		return;
	case OP_a32_smull:
	case OP_a32_umull: {
		if (f.hreg[id][0] == HR_NONE || f.hreg[id][1] == HR_NONE || dreg(f, id, 0) == dreg(f, id, 1))
		{
			e_fail(E, "the two results", id);
			return;
		}
		u32 lo = dreg(f, id, 0), hi = dreg(f, id, 1), a = hreg_of(f, n.a[0]), m = hreg_of(f, n.a[1]);
		if (n.op == OP_a32_smull)
			a_smull(c, lo, hi, a, m);
		else
			a_umull(c, lo, hi, a, m);
		return;
	}
	case OP_a32_clz:
		a_clz(c, dreg(f, id), hreg_of(f, n.a[0]));
		return;
	case OP_a32_sxtb:
		a_sxtb(c, dreg(f, id), hreg_of(f, n.a[0]));
		return;
	case OP_a32_sxth:
		a_sxth(c, dreg(f, id), hreg_of(f, n.a[0]));
		return;
	case OP_a32_uxtb:
		a_uxtb(c, dreg(f, id), hreg_of(f, n.a[0]));
		return;
	case OP_a32_uxth:
		a_uxth(c, dreg(f, id), hreg_of(f, n.a[0]));
		return;
	case OP_a32_ubfx:
		e_chk(E, a_ubfx(c, dreg(f, id), hreg_of(f, n.a[0]), f.aux[id] & 31, (f.aux[id] >> 8) & 63), "a bad field", id);
		return;
	case OP_a32_bfi:
		e_chk(E, a_bfi(c, dreg(f, id), hreg_of(f, n.a[1]), f.aux[id] & 31, (f.aux[id] >> 8) & 63), "a bad field", id);
		return;
	case OP_a32_setcc: {
		u32 d = dreg(f, id);
		a_mov(c, d, a_imm(0));
		a_mov(c, d, a_imm(1), kv(f, n.a[0]));
		return;
	}
	case OP_a32_csel: {
		u32 d = dreg(f, id), cc = kv(f, n.a[0]);
		if (!is_kop(n.a[1]))
			a_mov(c, d, a_reg(hreg_of(f, n.a[1])), cc);
		else if (a32_modimm(kv(f, n.a[1])) >= 0)
			a_mov(c, d, a_imm(kv(f, n.a[1])), cc);
		else
			e_chk(E, a_mvn(c, d, a_imm(~kv(f, n.a[1])), cc), "an imm the row doesn't encode", id);
		return;
	}
	case OP_a32_crf: {
		//exactly one of lt gt eq holds after a cmp : three conditional movs
		static const u32 vn[3] = { 8, 4, 2 }, vw[3] = { 1, 0x100, 0x10000 };
		static const u8 cs[3] = { AC_LT, AC_GT, AC_EQ }, cu[3] = { AC_LO, AC_HI, AC_EQ };
		u32 kind = kv(f, n.a[0]), d = dreg(f, id);
		const u8* cc = (kind & 1) ? cu : cs;
		const u32* v = (kind & 2) ? vw : vn;
		for (u32 k = 0; k < 3; k++)
			a_mov(c, d, a_imm(v[k]), (kind & 4) && k < 2 ? cc[k ^ 1] : cc[k]);
		return;
	}
	case OP_a32_crpack: {
		//word * 0x08040201 (= (1 + 2^9) (1 + 2^18) : two adds , no constant) : the four bytes' low bits meet in bits
		//24-27 (lt 27 .. so 24 , no carries)
		u32 d = dreg(f, id), a = hreg_of(f, n.a[0]);
		a_add(c, d, a, a_reg(a, AS_LSL, 9));
		a_add(c, d, d, a_reg(d, AS_LSL, 18));
		a_shift(c, d, d, AS_LSR, 24);
		return;
	}
	case OP_a32_crunpk: {
		//nibble * 0x08040201 >> 3 : bit 3 to 0 , 2 to 8 , 1 to 16 , 0 to 24 ; & 0x01010101 (ip : the result is never
		//ip , the operand is read by then)
		u32 d = dreg(f, id), a = hreg_of(f, n.a[0]);
		a_add(c, d, a, a_reg(a, AS_LSL, 9));
		a_add(c, d, d, a_reg(d, AS_LSL, 18));
		a_shift(c, d, d, AS_LSR, 3);
		a_movk(c, A32_IP, 0x01010101);
		a_and(c, d, d, a_reg(A32_IP));
		return;
	}
	case OP_a32_ldm: {
		u32 d = dreg(f, id), ofs = f.aux[id];
		if (ofs <= 4095)
			a_ldr(c, d, A32_BASE, (s32)ofs);
		else
			e_chk(E, a_add(c, d, A32_BASE, a_imm(ofs & ~0xFFFu)) && a_ldr(c, d, d, (s32)(ofs & 0xFFF)), "a context word out of reach", id);
		return;
	}
	case OP_a32_stm:
		if (!is_kop(n.a[0]) && f.aux[id] <= 4095)
			a_str(c, hreg_of(f, n.a[0]), A32_BASE, (s32)f.aux[id]);
		else
			e_fail(E, "a context word out of reach", id);
		return;
	case OP_a32_bcc: {
		u32 cc = kv(f, n.a[0]), t = blk_id(n.a[1]), e = blk_id(n.a[2]);
		u32 nx = E.pos[E.cur] + 1 < f.nb ? E.order[E.pos[E.cur] + 1] : NIR_NOBLK;
		if (e == nx)
			e_branch(E, cc, t);
		else if (t == nx)
			e_branch(E, ac_inv(cc), e);
		else
		{
			e_branch(E, cc, t);
			e_branch(E, AC_AL, e);
		}
		return;
	}
	case OP_a32_evcall:
	case OP_a32_evcallv: {
		//imm arguments into their registers (the others are there , ra) , then the call site
		u64 pw = f.pool[f.aux[id]];
		u32 mop = (u32)(pw >> 32);
		const op_info& mo = kOps[mop];
		for (u32 k = 0; k < 3; k++)
			if (is_kop(n.a[k]))
			{
				u32 at = k < mo.na ? (mo.at[k] == T_ANY ? n.ty : mo.at[k]) : (u32)T_I32;
				a_movk(c, A32_ARG0 + k, kv(f, n.a[k]) & arg_mask(at));
			}
		//ram loads / stores : inline when the ea is ram (evm_t's test , mem_ram_pa) , the call site otherwise
		u32 fs[2] = { 0, 0 }, fd = 0;
		bool fast = ram_fast(E, mop, fs);
		u32 l0 = c.len;
		if (fast)
		{
			fd = a_b_fwd(c);
			a_bind(c, fs[0]);
			a_bind(c, fs[1]);
		}
		if (E.tmode)
			e_site(E, id, 5, 0, 0, mop | (n.op == OP_a32_evcall ? (u32)n.ty : (u32)T_NONE) << 16, (u32)pw);
		else
			rt_a32_evcall(b, mop, (u32)pw, n.op == OP_a32_evcall ? (u32)n.ty : (u32)T_NONE, f.gidx[id], jit_rem_at(f, id));
		if (c.len - l0 > RT_A32_SITE_MAX + 4 && !c.oflow)
			e_fail(E, "a call site past RT_A32_SITE_MAX", id);
		if (fast)
			a_bind(c, fd);
		return;
	}
	}
	//---- step 0 : the row modules ----
	if (a32_emit_mem(E, id) || a32_emit_fp(E, id))
		return;
#if NGC_AOT
	if (a32_emit_aot(E, id))
		return;
#endif
	e_fail(E, "no emitter", id);
}

static ectx ex;

//layout : from the entry on a block's successor behind it , the one deeper in loops first (the fall through of two) ;
//where a trace ends the next one starts at the deepest successor left over . the exit blocks , and what nothing leads to ,
//behind all of it
static void layout(ectx& E, const nfn& f)
{
	static u8 st[NIR_MAXB];//0 unseen , 1 a successor of a placed one , 2 placed
	memset(st, 0, f.nb);
	u32 k = 0, cur = 0;
	while (cur != NIR_NOBLK)
	{
		st[cur] = 2;
		E.pos[cur] = (u16)k;
		E.order[k++] = (u16)cur;
		u32 nx = NIR_NOBLK;
		for (u32 s = 2; s-- > 0;)
		{
			u32 t = f.b[cur].succ[s];
			if (t == NIR_NOBLK || st[t] == 2)
				continue;
			st[t] = 1;
			if (!(f.b[t].fl & BF_EXIT) && (nx == NIR_NOBLK || f.b[t].depth > f.b[nx].depth))
				nx = t;
		}
		for (u32 i = 0; i < f.nb && nx == NIR_NOBLK; i++)
			if (st[i] == 1 && !(f.b[i].fl & BF_EXIT))
			{
				nx = i;
				for (u32 j = i + 1; j < f.nb; j++)
					if (st[j] == 1 && !(f.b[j].fl & BF_EXIT) && f.b[j].depth > f.b[nx].depth)
						nx = j;
			}
		cur = nx;
	}
	for (u32 i = 0; i < f.nb; i++)
		if (st[i] != 2)
		{
			E.pos[i] = (u16)k;
			E.order[k++] = (u16)i;
		}
}

bool a32_emit_t(nfn& f, rt_bld& b, u32 tmode);
bool a32_emit(nfn& f, rt_bld& b)
{
	return a32_emit_t(f, b, 0);
}
//tmode : e_site's (tests w/o a runtime , every host)
bool a32_emit_t(nfn& f, rt_bld& b, u32 tmode)
{
	ectx& E = ex;
	E.tmode = (u8)tmode;
	E.f = &f;
	E.b = &b;
	E.c = &b.cb;
	if (!(f.props & P_RA) || f.nb > NIR_MAXB)
	{
		nir_fail(f, "a32_emit: needs ra");
		return false;
	}
	layout(E, f);
#if NGC_AOT
	if (f.fr.on)
		aot_order(f, E.order, E.pos);
#endif
	cbuf& c = b.cb;
	u32 base = c.len;
	E.nfix = 0;
	E.ncold = 0;
	E.bad = false;
	memset(E.bound, 0, sizeof(E.bound));
#if NGC_AOT
	E.nsite = 0;
	//(a size , not a frame : many names run over the pins' flags . slots may take more than the runtime's)
	E.syn = nir_big(f) && (tmode == 1 || f.nspill > RT_NSPILL) ? RT_SPILL_OFS + 8 * f.nspill : RT_SYN_OFS;
	E.spl = RT_SPILL_OFS;
	E.pfl = RT_PFLG_OFS;
	E.nm = 0;
	E.tail = false;
	E.nat = f.fr.on;
	if (E.nat)
		an_begin(E);
#endif
	ap_init(E.pool);
	if (jp_on && !tmode)
		jp_begin();
	for (u32 i = 0; i < f.nb && !E.bad; i++)
	{
		u32 bk = E.order[i];
		E.cur = bk;
		E.boff[bk] = c.len;
		E.bound[bk] = 1;
		//forward branches aimed here
		for (u32 x = 0; x < E.nfix; x++)
			if (E.fix[x].blk == bk)
			{
				a_patch_b(c, E.fix[x].at, cb_pc(c));
				E.fix[x] = E.fix[--E.nfix];
				x--;
			}
		if (jp_cnt && !tmode)
			e_count(E, bk);
#if NGC_AOT
		//(nothing leads there : a table's way for another index)
		if (E.nat && f.rpoi[bk] == NIR_NOBLK)
			continue;
#endif
		e_block(E, bk);
	}
	if (!E.bad && E.nfix)
		e_fail(E, "a branch to a block outside the layout", f.seq[0]);
	if (E.bad)
	{
		if (!f.fail)
			nir_fail(f, "a32_emit: failed");
		return false;
	}
	//the literal pool after the cold blocks
	if (E.pool.nw)
		ap_flush(c, E.pool, false);
	//---- step 0 : the row modules' cold tails , after the pool (nothing falls into them) ----
#if NGC_AOT
	E.tail = true;
	if (E.nat)
		an_cold(E);
#endif
	for (u32 i = 0; i < E.ncold && !E.bad; i++)
	{
		const u32 l0 = c.len;
		for (u32 j = 0; j < E.cold[i].nat; j++)
			a_bind(c, E.cold[i].at[j]);
		if (E.cold[i].kind < ECK_MEM)
			a32_emit_fp_tail(E, i);
#if NGC_AOT
		else if (E.cold[i].kind >= ECK_AOT)
			a32_emit_aot_tail(E, i);
#endif
		else
			a32_emit_mem_tail(E, i);
		if (jp_on && !tmode)
			jp_node(f, E.cold[i].id, 0, l0, c.len, true);
#if NGC_AOT
		if (a32_row)
			a32_row(f, E.cold[i].id, c, l0, c.len, true);
#endif
	}
	if (E.bad)
	{
		if (!f.fail)
			nir_fail(f, "a32_emit: failed");
		return false;
	}
#if NGC_AOT
	if (E.nat && !an_end(E))
		return false;
#endif
	u32 words = (c.len - base) / 4;
	a32_st.blocks++;
	a32_st.pool += E.pool.words;
	a32_st.insns += words - E.pool.words;
	a32_st.bytes += c.len - base;
	//NGC_JIT_DUMP=a32_emit : the body (before rt_end's tails and records)
	if (jit_dump_on("a32_emit") && !c.oflow)
	{
		static char dis[64 * 1024];
#if NGC_JIT_A32
		printf("---- a32_emit @%08X : %u insns\n%s", f.pc0, words, jit_dis(c.p + base, c.len - base, c.at + base, dis, sizeof(dis)));
#else
		//not an A32 host : jit_dis would read the bytes as the host's , the words in hex
		u32 o = 0;
		for (u32 i = base; i + 4 <= c.len && o + 32 < sizeof(dis); i += 4)
			o += snprintf(dis + o, sizeof(dis) - o, "  %08llX: %08X\n", (unsigned long long)(c.at + i), cb_get32(c, i));
		printf("---- a32_emit @%08X : %u insns\n%s", f.pc0, words, dis);
#endif
	}
	//an overflowed buffer : rt_end refuses it
	return true;
}
#if NGC_AOT
u32 a32_emit_sites()
{
	return ex.nsite;
}
#endif
