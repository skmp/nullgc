//A32 emit , memory rows and their cold tails (a32_emit.h) . owner : sel module
//fastmem rows (ops_a32_mem.def) : bic ip , ea , #gmem_ea_mask ; [sub ip , r11 , ip] ; the access , a fastmem site
//record for it (rt_a32_fmsite : a fault there runs the M op's evcall record and resumes after it)
#include "a32_emit.h"
#include "a32_sel.h"
#include "rt.h"
#include "gc/gc_context.h"
#include "gc/mem/gmem.h"
#include "gc/mem/gpipe.h"
#if NGC_AOT
#include "gc/aot/aot_nat.h"
#endif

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

#if NGC_AOT
void e_fault(ectx& E, u32 id, u32 fl, u32 go, const u8* ord)
{
	const nfn& f = *E.f;
	an_flt& x = av_add(an_cur->flt);
	x.at = E.c->len;
	x.gpc = f.gidx[id] < f.ng ? f.g[f.gidx[id]].gpc : 0;
	x.rem = (s16)an_rem(E, id);
	x.pos = fl & FMF_POS ? (u8)(fl >> 8) : 0xFF;
	x.go = (u8)go;
	x.said = an_said(f, id);
	if (ord)
		memcpy(x.ord, ord, sizeof(x.ord));
	if (go > 255 || f.gidx[id] >= f.ng)
		e_fail(E, "an access nobody can do again", id);
}
#endif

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
	a_ldr(c, A_LR, A32_BASE, CTX_OFS(gp_lim));
	a_cmp(c, A32_IP, a_reg(A_LR));
	e_cold_br(E, cb, AC_CS);
	E.cold[cb].back = c.len;
	if (st)
		E.cold[ci].back = c.len;
}
//---- a32_mem ----
//r11 + ofs of gp_buf byte o of a run (gpopen's r11 - fill counted in)
static s32 gpp_ofs(u32 o, u32 n)
{
	return CTX_OFS(gp_buf) + GP_BUF_SIZE - (s32)(o + n);
}
static void e_access(cbuf& c, bool s, u32 v, u32 rn, s32 o, u32 n, bool ld, bool sx)
{
	bool ok;
	if (s)
		ok = ld ? a_vldr_s(c, v, rn, o) : a_vstr_s(c, v, rn, o);
	else if (n == 4)
		ok = ld ? a_ldr(c, v, rn, o) : a_str(c, v, rn, o);
	else if (n == 1)
		ok = ld ? a_ldrb(c, v, rn, o) : a_strb(c, v, rn, o);
	else if (!ld)
		ok = a_strh(c, v, rn, o);
	else
		ok = sx ? a_ldrsh(c, v, rn, o) : a_ldrh(c, v, rn, o);
	verify(ok);
}
static bool e_opt(ectx& E, u32 id)
{
	nfn& f = *E.f;
	const irn& n = f.n[id];
	cbuf& c = *E.c;
	if (n.op == OP_a32_hptr && okind(n.a[0]) == K_IMM)
	{
		//a constant pa , a multiple of 1 kb
		u32 r = dreg(f, id), pa = (u32)imm_val(n.a[0]), p = A32_BASE;
		for (u32 m = 0x3FC00; m <= 0x1FC0000; m = m == 0x3FC00 ? 0x1FC0000 : ~0u)
			if (pa & m)
			{
				a_sub(c, r, p, a_imm(pa & m));
				p = r;
			}
		if (p == A32_BASE)
			a_mov(c, r, a_reg(A32_BASE));
		return !(pa & ~0x1FFFC00u);
	}
	for (u32 k = 0; k < kOps[n.op].na; k++)
		if (okind(n.a[k]) != K_VAL && (n.a[k] || !(kOps[n.op].ak[k] & AK_OPT)))
			return false;
	static const u8 rn[7] = { 1, 2, 2, 4, 1, 2, 4 };
	switch (n.op)
	{
	case OP_a32_hptr: {
		u32 r = dreg(f, id);
		a_bic(c, r, hreg_of(f, n.a[0]), a_imm(E.tmode ? 0x80000000 : gmem_ea_mask()));
		a_sub(c, r, A32_BASE, a_reg(r));
		return true;
	}
	case OP_a32_hld8:
	case OP_a32_hld16:
	case OP_a32_hld16s:
	case OP_a32_hld32:
	case OP_a32_hst8:
	case OP_a32_hst16:
	case OP_a32_hst32: {
		u32 x = n.op - OP_a32_hld8;
		bool ld = kFm[x].ld != 0;
		u32 vc = ld ? hr_cls(f.hreg[id][0]) : hcls_of(f, n.a[1]);
		//(a pair : the word in both halves)
		const bool dup = ld && vc == A32C_P;
		bool s = (vc == A32C_S || vc == A32C_P) && !dup;
		u32 p = hreg_of(f, n.a[0]), v = ld ? dreg(f, id) : hreg_of(f, n.a[1]);
		u64 w = f.pool[f.aux[id]];
		//(a pair's lane : ps0 the high half)
		if (dup)
			v = A32_IP;
		else if (vc == A32C_P)
			v = 2 * v + (hma_lane(w) ^ 1);
#if NGC_AOT
		//(the aot's alone : P_unit , a pair above d15)
		if (!E.nat && ((dup && hma_one(w)) || (!ld && vc == A32C_P && v >= 32)))
		{
			e_fail(E, "a pair's word as only the aot has it", id);
			return true;
		}
		//(neon has no distance in it , a pair above d15 no s registers)
		if (const bool up = !ld && vc == A32C_P && v >= 32; E.nat && (dup || up))
		{
			const s32 o = hma_d(w);
			const u32 d = ld ? dreg(f, id) : 0;
			if (dup && hma_one(w))
				a_vone(c, d);
			if (o && (up || !(o > 0 ? a_sub(c, A32_IP, p, a_imm((u32)o)) : a_add(c, A32_IP, p, a_imm((u32)-o)))))
				e_fail(E, "an access out of reach", id);
			e_fault(E, id, e_gpos(f, id), hma_go(w));
			up ? a_vst1x(c, v, p) : e_ldd(c, d, o ? (u32)A32_IP : p, hma_one(w));
			return true;
		}
#endif
		if (!E.tmode)
			rt_a32_fmsite(*E.b, kFm[x].mop, (u32)w, ld ? (u32)T_I32 : (u32)T_NONE, f.gidx[id], jit_rem_at(f, id), p, s ? mk_hr(A32C_S, v) : v, rn[x], ld, FMF_HP | e_gpos(f, id), hma_d(w), hma_go(w));
#if NGC_AOT
		if (E.nat)
			e_fault(E, id, e_gpos(f, id), hma_go(w));
#endif
		e_access(c, s, v, p, 4 - (s32)rn[x] - hma_d(w), rn[x], ld, kFm[x].sx != 0);
		if (dup)
			a_vdup_r(c, dreg(f, id), A32_IP);
		return true;
	}
	case OP_a32_hld64:
	case OP_a32_hst64: {
		bool ld = n.op == OP_a32_hld64;
		u32 p = hreg_of(f, n.a[0]), v = ld ? dreg(f, id) : hreg_of(f, n.a[1]);
		u64 w = f.pool[f.aux[id]];
		if (!E.tmode)
			rt_a32_fmsite(*E.b, ld ? OP_fmldp : OP_fmstp, 0, ld ? (u32)T_V2F32 : (u32)T_NONE, f.gidx[id], jit_rem_at(f, id), p, mk_hr(A32C_D, v), 8, ld, FMF_HP | e_gpos(f, id), hma_d(w), hma_go(w));
#if NGC_AOT
		if (E.nat)
			e_fault(E, id, e_gpos(f, id), hma_go(w));
#endif
		verify(ld ? a_vldr(c, v, p, -hma_d(w)) : a_vstr(c, v, p, -hma_d(w)));
		return true;
	}
	case OP_a32_gptst: {
		u32 ci = e_cold(E, ECK_GPM, id);
		if (ci >= ECOLD_MAX)
			return true;
		a_eor(c, A32_IP, hreg_of(f, n.a[0]), a_imm(0xCC000000));
		a_cmp(c, A32_IP, a_imm(0x8000));
		e_cold_br(E, ci, AC_NE);
		E.cold[ci].back = c.len;
		return true;
	}
	case OP_a32_gpopen: {
		u32 r = dreg(f, id);
		a_ldr(c, r, A32_BASE, CTX_OFS(gp_fill));
		a_sub(c, r, A32_BASE, a_reg(r));
		return true;
	}
	case OP_a32_gpp8:
	case OP_a32_gpp16:
	case OP_a32_gpp32:
	case OP_a32_gppf32: {
		u32 sz = n.op == OP_a32_gpp8 ? 1 : n.op == OP_a32_gpp16 ? 2
		                                                        : 4;
		u32 p = hreg_of(f, n.a[0]), v = hreg_of(f, n.a[1]);
		u64 w = f.pool[f.aux[id]];
		s32 o = gpp_ofs(hma_go(w), sz);
		if (sz == 2)
		{
			//past strh's reach
			a_add(c, A32_IP, p, a_imm((u32)o & ~0xFFu));
			p = A32_IP;
			o &= 0xFF;
		}
		if (n.op == OP_a32_gppf32)
		{
			//(vstr wants the word aligned , gp_fill is any)
			a_vmov_rs(c, A32_IP, v);
			v = A32_IP;
		}
		if (!E.tmode && !hma_k(w))
			rt_a32_fmsite(*E.b, sz == 1 ? OP_st8 : sz == 2 ? OP_st16
			                                               : OP_st32,
			              (u32)w, T_NONE, f.gidx[id], jit_rem_at(f, id), p, v, sz, false, FMF_GP, hma_d(w), hma_go(w));
		e_access(c, false, v, p, o, sz, false, false);
		return true;
	}
	case OP_a32_gpclose: {
		u32 cb = e_cold(E, ECK_GPB, id);
		if (cb >= ECOLD_MAX)
			return true;
		a_ldr(c, A32_IP, A32_BASE, CTX_OFS(gp_fill));
		a_add(c, A32_IP, A32_IP, a_imm(f.aux[id]));
		a_str(c, A32_IP, A32_BASE, CTX_OFS(gp_fill));
		a_ldr(c, A_LR, A32_BASE, CTX_OFS(gp_lim));
		a_cmp(c, A32_IP, a_reg(A_LR));
		e_cold_br(E, cb, AC_CS);
		E.cold[cb].back = c.len;
		return true;
	}
	case OP_a32_al4g: {
		u32 ci = e_cold(E, ECK_AL4G, id);
		if (ci >= ECOLD_MAX)
			return true;
		a_tst(c, hreg_of(f, n.a[0]), a_imm(3));
		e_cold_br(E, ci, AC_NE);
		E.cold[ci].back = c.len;
		return true;
	}
	}
	return false;
}
//true : it was one of these
static bool e_opt_tail(ectx& E, u32 i)
{
	const nfn& f = *E.f;
	cbuf& c = *E.c;
	u32 id = E.cold[i].id;
	const irn& n = f.n[id];
	u32 gi = f.gidx[id], rem = jit_rem_at(f, id);
	if (n.op != OP_a32_gptst && n.op != OP_a32_gpclose && n.op != OP_a32_al4g)
		return false;
#if NGC_AOT
	if (E.nat && n.op != OP_a32_al4g)
		an_c_gp(E, id, n.op == OP_a32_gptst);
	else if (E.nat)
		an_c_al4(E, id, hreg_of(f, n.a[0]), (u32)f.pool[f.aux[id]], hma_go(f.pool[f.aux[id]]));
	else
#endif
	if (E.tmode)
		a_udf(c, 0xA5F);
	else if (n.op == OP_a32_gptst)
		rt_a32_gpmiss(*E.b, OP_st32, 0, gi, rem, hreg_of(f, n.a[0]));
	else if (n.op == OP_a32_gpclose)
		rt_a32_gpburst(*E.b, OP_gp_w32, 0, gi, rem);
	else
	{
		//the pins , the run's bytes so far count , then the exception (it leaves : any register is free)
		u32 ea = hreg_of(f, n.a[0]);
		u64 w = f.pool[f.aux[id]];
		//(registers over blocks : r0 may be one of the map's)
		const bool gra = (f.props & P_GRA) != 0;
		if (gra)
			e_smap_st(E, id);
		if (ea != A_R0)
			a_mov(c, A_R0, a_reg(ea));
		if (!gra)
			e_smap_st(E, id);
		a_ldr(c, A32_IP, A32_BASE, CTX_OFS(gp_fill));
		a_add(c, A32_IP, A32_IP, a_imm(hma_go(w)));
		a_str(c, A32_IP, A32_BASE, CTX_OFS(gp_fill));
		rt_a32_gpburst(*E.b, OP_gp_w32, 0, gi, rem);
		rt_a32_evcall(*E.b, OP_al4, (u32)w, T_NONE, gi, rem);
	}
	if (!a_b(c, c.at + E.cold[i].back))
		e_fail(E, "a cold tail out of reach", id);
	return true;
}

void a32_emit_mem_tail(ectx& E, u32 i)
{
	if (e_opt_tail(E, i))
		return;
	const nfn& f = *E.f;
	cbuf& c = *E.c;
	u32 id = E.cold[i].id, n, mop;
	bool st;
	if (!gp_row(f.n[id].op, &n, &mop, &st))
	{
		e_fail(E, "a cold tail of no module", id);
		return;
	}
#if NGC_AOT
	if (E.nat)
	{
		if (E.cold[i].kind == ECK_GPB)
			an_c_gp(E, id, false);
		else
			an_c_gst(E, id, mop, hreg_of(f, f.n[id].a[0]), hreg_of(f, f.n[id].a[1]));
	}
	else
#endif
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
	if (n.op >= OP_a32_hptr && n.op <= OP_a32_al4g && e_opt(E, id))
		return true;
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
	//a word to / from an s register (vldr / vstr : no register offset)
	bool s = r->n == 4 && (r->ld ? hr_cls(f.hreg[id][0]) : hcls_of(f, n.a[1])) == A32C_S;
	if (ea == A32_IP || (!s && v == A32_IP))
	{
		e_fail(E, "an operand in ip", id);
		return true;
	}
	a_bic(c, A32_IP, ea, a_imm(E.tmode ? 0x80000000 : gmem_ea_mask()));
	if (r->n != 4 || s)
		a_sub(c, A32_IP, A32_BASE, a_reg(A32_IP));
	if (!E.tmode)
		rt_a32_fmsite(*E.b, r->mop, f.aux[id] & ((1u << FMA_GO_SHIFT) - 1), r->ld ? (s ? (u32)T_I32 : (u32)n.ty) : (u32)T_NONE, f.gidx[id], jit_rem_at(f, id), ea, s ? mk_hr(A32C_S, v) : v, r->n, r->ld, e_gpos(f, id), 0, f.aux[id] >> FMA_GO_SHIFT);
#if NGC_AOT
	if (E.nat)
		e_fault(E, id, e_gpos(f, id), f.aux[id] >> FMA_GO_SHIFT);
#endif
	s32 o = 4 - r->n;
	if (s)
		e_access(c, true, v, A32_IP, 0, 4, r->ld, false);
	else if (r->n == 4)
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
