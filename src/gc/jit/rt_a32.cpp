//rt on A32 : the site emitters , stubs , entry check , link patches (rt.h , docs/dynarec/A32.md A.11) . owner : rt
//module . r11 = mem_base , r10 = dc (ctx.dc is only right around C calls : the stubs and the timed sites store it
//first and reload it after , C may move it) , sp = the frame (8 aligned , nothing below it is used)
//
//h_gblk     subs r10,r10,#blen ; ble tail      tail : adds r10,r10,#blen ; subgt r10,r10,#blen ; bgt back ;
//           str lr,[sp,#SAVE_LR] ; bl s_time ; .word gpc , smap
//h_gchg     sub r10,r10,#blen
//h_exit     [add r10,r10,#rem] ; bl s_link ; .word gpc , kind | blk << 8          (linked : b <block>)
//h_exit_npc ldr ip,[r11,#npc] ; str ip,[r11,#pc] ; [add r10] ; mov r0,#kind ; b s_disp
//h_exit_ind str r,[r11,#pc] ; [add r10] ; mov r0,#kind ; b s_disp
//calls      mov(w/t) r3,#rec ; [str r10,[r11,#dc]] ; bl fn | movw/movt ip,#fn ; blx ip ; [ldr r10,[r11,#dc]]
//           [; cmp r1,#0 ; bne s_cont]   (rt_call.cpp ; r0-r2 the operands , r0 the result , r1 the leave flag)
//entry      [the words , natural order][udf][bl s_stale ; .word blk] entry (16 aligned) :
//           adr lr,table ; per run of consecutive words : sub ip,r11,#pa (mov(w/t) ip,#pa ; sub ip,r11,ip) ; per 4
//           of them : ldmda ip!,{r0-r3} ; ldmia lr!,{r4-r7} ; cmp r3,r4 ; cmpeq r2,r5 ; cmpeq r1,r6 ; cmpeq r0,r7 ;
//           bne stale   (the word at pa is [r11 - pa] , so ldmda gives r3 = pa , r2 = pa + 4 ..)
//link       the exit's bl s_link word <-> b target , __builtin___clear_cache on the word
#include "rt.h"
#include "a32.h"
#include "pass.h"
#include "irint.h"
#include "jit_hint.h"
#include "gc/gc_context.h"
#include "gc/mem/gpipe.h"
#include "gc/mem/gmem.h"
#include "gc/cp/cp.h"
#include "gc/pi/pi.h"
#include "gc/gc_config.h"

//mtmsr w , its usual ways inline ; returns the branch over what follows (the interpreter's site) . r0-r3
u32 rt_a32_msr(cbuf& c, u32 w, u32 gpc)
{
	//the os' interrupt disable , and a restore to the same : only ee moves and it ends 0 , or nothing does . msr and npc are
	//all msr_write leaves then (the mode tag has no ee , pr 0 : no privilege trap)
	a_ldr(c, A_R0, A32_BASE, a32_cofs(CTX_OFS(gpr)) + 4 * ((w >> 21) & 31));
	a_ldr(c, A_R1, A32_BASE, a32_cofs(CTX_OFS(msr)));
	a_eor(c, A_R2, A_R0, a_reg(A_R1));
	a_bic(c, A_R3, A_R2, a_imm(0x8000));
	//ee rises : r2 & r0 & 0x8000
	a_and(c, A_R2, A_R2, a_reg(A_R0));
	a_and(c, A_R2, A_R2, a_imm(0x8000));
	a_orr(c, A_R3, A_R3, a_reg(A_R2));
	a_and(c, A_R2, A_R0, a_imm(0x4000));
	a_dp_r(c, AD_ORR, 1, A_R3, A_R3, A_R2, AS_LSL, 0);
	const u32 slow = a_b_fwd(c, AC_NE);
	a_movk(c, A_R2, gpc + 4);
	a_str(c, A_R0, A32_BASE, a32_cofs(CTX_OFS(msr)));
	a_str(c, A_R2, A32_BASE, a32_cofs(CTX_OFS(npc)));
	const u32 fd = a_b_fwd(c);
	a_bind(c, slow);
	return fd;
}

#define CX(f) a32_cofs(CTX_OFS(f))
//ip = gp_fill . in the ring (gpipe.h) and past gp_lim : gp_publish , gx_fifo_written_n and gp_arm for the usual case (linked , no
//translated code on the pages , room for more) . anything else in C , w/ what is done here done : from sl (8 at most , their number).
//r0-r7 and lr are pushed either way . code : where the context has gmem_code's address , 0 : as a constant . any : gp_lim doesn't matter ,
//there is a full burst
u32 rt_a32_gpb(cbuf& c, s32 code, u32* sl, bool any)
{
	a_push(c, 0xFF | 1u << A_LR);
	a_ldr(c, A_R0, A32_BASE, CX(gp_lim));
	u32 done = 0, nsl = 0;
	if (!any)
	{
		a_cmp(c, A32_IP, a_reg(A_R0));
		done = a_b_fwd(c, AC_CC);
	}
	a_cmp(c, A_R0, a_imm(GP_BURST));
	sl[nsl++] = a_b_fwd(c, AC_LS);
	//r1 the first byte not sent , r2 full bursts , bytes , r3 the byte after them , r6 GP_RING , r7 the gx' shared part
	a_ldr(c, A_R1, A32_BASE, CX(gp_wptr));
	a_movk(c, A_R6, GP_RING);
	a_movk(c, A_R7, (u32)CX(gx));
	a_add(c, A_R7, A_R7, a_reg(A32_BASE));
	a_sub(c, A_R2, A32_IP, a_reg(A_R6));
	a_sub(c, A_R2, A_R2, a_reg(A_R1));
	a_bic(c, A_R2, A_R2, a_imm(GP_BURST - 1));
	a_add(c, A_R3, A_R1, a_reg(A_R2));
	if (code)
		a_ldr(c, A_R4, A32_BASE, code);
	else
		a_movk(c, A_R4, (u32)(uintptr_t)gmem_code);
	for (u32 i = 0; i < 2; i++)
	{
		//the first byte's page , the last one's
		if (i)
			a_sub(c, A_R1, A_R3, a_imm(1));
		a_shift(c, A_R5, A_R1, AS_LSR, GMEM_PAGE_SHIFT + 5);
		a_ldr(c, A_R0, A_R4, a_ix(A_R5, AS_LSL, 2));
		a_ubfx(c, A_R5, A_R1, GMEM_PAGE_SHIFT, 5);
		a_shiftr(c, A_R0, A_R0, AS_LSR, A_R5);
		a_tst(c, A_R0, a_imm(1));
		sl[nsl++] = a_b_fwd(c, AC_NE);
	}
#define GXO(f) ((s32)offsetof(gx_shared, f))
	a_ldr(c, A_R0, A_R7, GXO(cr));
	a_tst(c, A_R0, a_imm(CP_CR_LINK));
	sl[nsl++] = a_b_fwd(c, AC_EQ);
	a_str(c, A_R3, A32_BASE, CX(gp_wptr));
	//(the pi's are past ldr's reach)
	a_movk(c, A_LR, (u32)CX(pi));
	a_add(c, A_LR, A_LR, a_reg(A32_BASE));
	a_ldr(c, A_R0, A_LR, (s32)offsetof(pi_state, fifo_wptr));
	a_add(c, A_R0, A_R0, a_reg(A_R2));
	a_str(c, A_R0, A_LR, (s32)offsetof(pi_state, fifo_wptr));
	a_ldr(c, A_R0, A32_BASE, CX(gp_bursts));
	a_add(c, A_R0, A_R0, a_reg(A_R2, AS_LSR, 5));
	a_str(c, A_R0, A32_BASE, CX(gp_bursts));
	a_mov(c, A_R0, a_imm(0));
	a_str(c, A_R0, A_R7, GXO(quiet));
	//dist , then the bytes and dist are seen before wptr . r5 = dist , r0 = the cp's wptr
	a_add(c, A_R4, A_R7, a_imm(GXO(dist)));
	u32 again = c.len;
	cb_u32(c, 0xE1900F9F | A_R4 << 16 | A_R5 << 12);//ldrex r5 , [r4]
	a_add(c, A_R5, A_R5, a_reg(A_R2));
	cb_u32(c, 0xE1800F90 | A_R4 << 16 | A_LR << 12 | A_R5);//strex lr , r5 , [r4]
	a_cmp(c, A_LR, a_imm(0));
	a_b(c, c.at + again, AC_NE);
	cb_u32(c, 0xF57FF05B);//dmb ish
	a_ldr(c, A_R0, A_R7, GXO(wptr));
	a_add(c, A_R0, A_R0, a_reg(A_R2));
	a_str(c, A_R0, A_R7, GXO(wptr));
	//(the unf bit : dist was lower before , it's set already)
	//gp_arm , gx_fifo_credit : r1 = how far , bytes . the pointers are in the ring as they were when C armed (what can move
	//them elsewhere settles)
	a_ubfx(c, A_R5, A_R5, 0, 32 - (u32)__builtin_clz(PI_FIFO_ADDR));
	a_ldr(c, A_R1, A_R7, GXO(hiwm));
	a_subs(c, A_R1, A_R1, a_reg(A_R5));
	sl[nsl++] = a_b_fwd(c, AC_CC);
	auto lower = [&](u32 v) {
		a_cmp(c, v, a_reg(A_R1));
		a_mov(c, A_R1, a_reg(v), AC_CC);
	};
	a_ldr(c, A_R4, A_R7, GXO(end));
	a_subs(c, A_R4, A_R4, a_reg(A_R0));
	sl[nsl++] = a_b_fwd(c, AC_CC);
	lower(A_R4);
	a_movk(c, A_LR, (u32)CX(pi));
	a_add(c, A_LR, A_LR, a_reg(A32_BASE));
	a_ldr(c, A_R4, A_LR, (s32)offsetof(pi_state, fifo_end));
	a_subs(c, A_R4, A_R4, a_reg(A_R3));
	sl[nsl++] = a_b_fwd(c, AC_CC);
	lower(A_R4);
	//(xrd before the first store over what it freed : the branch at the next gp_lim check orders them)
	a_ldr(c, A_R4, A_R7, GXO(xrd));
	a_ldr(c, A_LR, A_R7, GXO(size));
	a_subs(c, A_R4, A_R0, a_reg(A_R4));
	a_add(c, A_R4, A_R4, a_reg(A_LR), AC_CC);
	a_sub(c, A_LR, A_LR, a_imm(1));
	a_sub(c, A_R4, A_LR, a_reg(A_R4));
	lower(A_R4);
	a_mov(c, A_R4, a_imm(GP_BATCH * GP_BURST + GP_OVER));
	lower(A_R4);
	a_bic(c, A_R1, A_R1, a_imm(GP_BURST - 1));
	a_cmp(c, A_R1, a_imm(GP_ARM_MIN));
	sl[nsl++] = a_b_fwd(c, AC_CC);
#undef GXO
	a_add(c, A_R6, A_R6, a_reg(A_R3));
	a_add(c, A_R6, A_R6, a_reg(A_R1));
	a_sub(c, A_R6, A_R6, a_imm(GP_OVER));
	a_str(c, A_R6, A32_BASE, CX(gp_lim));
	if (!any)
		a_bind(c, done);
	verify(nsl <= 8);
	return nsl;
}
#if NGC_JIT_HOST && NGC_JIT_A32

//r10 op= k (k < 256 : a modimm ; else through ip , a site may touch it)
static void dc_add(cbuf& c, u32 op, u32 k)
{
	if (!k)
		return;
	if (a32_modimm(k) >= 0)
		a_dp_i(c, op, 0, A32_DC, A32_DC, k);
	else
	{
		a_movk(c, A32_IP, k);
		a_dp_r(c, op, 0, A32_DC, A32_DC, A32_IP, AS_LSL, 0);
	}
}

void rt_a32_gblk(rt_bld& b, u32 gpc, u32 blen, u32 sm)
{
	if (b.ntail >= RT_MAXTAIL)
	{
		b.bad = 1;
		return;
	}
	u32 si = 0xFFFFFFFF;
	if (sm != NIR_NOSMAP)
	{
		const nfn& f = *b.f;
		u32 n = (u32)f.pool[sm];
		if (rt.nsm + n + 1 >= RT_MAXSM)
		{
			b.bad = 1;
			return;
		}
		si = rt.nsm;
		for (u32 i = 0; i <= n; i++)
			rt.sm[rt.nsm++] = f.pool[sm + i];
	}
	//new = old - blen > 0 : there was time (old > blen) . else the tail looks (rt_host_tails) : old > 0 goes on after
	//the branch
	u32 at;
	if (a32_modimm(blen) >= 0)
	{
		a_dp_i(b.cb, AD_SUB, 1, A32_DC, A32_DC, blen);
		at = a_b_fwd(b.cb, AC_LE);
	}
	else
	{
		a_cmp(b.cb, A32_DC, a_imm(0));
		at = a_b_fwd(b.cb, AC_LE);
		dc_add(b.cb, AD_SUB, blen);
		blen = 0;
	}
	b.tail[b.ntail].a2 = blen;
	b.tail[b.ntail].at = at;
	b.tail[b.ntail].kind = RT_TK_TIME;
	b.tail[b.ntail].a0 = gpc;
	b.tail[b.ntail].a1 = si;
	b.ntail++;
}

void rt_a32_gchg(rt_bld& b, u32 blen)
{
	dc_add(b.cb, AD_SUB, blen);
}

void rt_a32_exit(rt_bld& b, u32 kind, u32 gpc, u32 rem)
{
	if (rt.nsite >= RT_MAXSITE)
	{
		b.bad = 1;
		return;
	}
	dc_add(b.cb, AD_ADD, rem);
	rt.site[rt.nsite++] = (u32)(b.cb.p + b.cb.len - rt.tcb);
	a_bl(b.cb, (u64)(uintptr_t)rt.s_link);
	cb_u32(b.cb, gpc);
	cb_u32(b.cb, (kind & 0xFF) | (b.blk << 8));
	b.nexit++;
}

static void disp(rt_bld& b, u32 kind, u32 rem)
{
	dc_add(b.cb, AD_ADD, rem);
	a_movk(b.cb, A_R0, kind);
	//what go() handles itself doesn't look up
	bool c = kind == EK_STOPB || kind == EK_PRECOND || kind == EK_IDLE;
	a_b(b.cb, (u64)(uintptr_t)(c ? rt.s_disp : rt.s_dispf));
	b.nexit++;
}

void rt_a32_exit_npc(rt_bld& b, u32 kind, u32 rem)
{
	a_ldr(b.cb, A32_IP, A32_BASE, CX(npc));
	a_str(b.cb, A32_IP, A32_BASE, CX(pc));
	disp(b, kind, rem);
}

void rt_a32_exit_ind(rt_bld& b, u32 kind, u32 r, u32 rem)
{
	//r may be r0 : stored before mov r0 , #kind
	a_str(b.cb, r & 15, A32_BASE, CX(pc));
	disp(b, kind, rem);
}

//---- calls ----
static void call(rt_bld& b, u32 op, const rt_rec& r)
{
	u32 idx = rt.nrec++;
	a_movk(b.cb, A_R3, idx);
	//the leanest C side the record allows ; the timed ones read / move dc
	u32 k = rt_call_kind(r);
	if (k)
		a_str(b.cb, A32_DC, A32_BASE, CX(dc));
	a_call(b.cb, (u64)(uintptr_t)rt_call_fn(op, k));
	if (k)
		a_ldr(b.cb, A32_DC, A32_BASE, CX(dc));
	if (k == 2)
	{
		a_cmp(b.cb, A_R1, a_imm(0));
		a_b(b.cb, (u64)(uintptr_t)rt.s_cont, AC_NE);
	}
}

void rt_a32_evcall(rt_bld& b, u32 op, u32 aux, u32 ty, u32 gi, u32 rem)
{
	rt_rec* r = rt_rec_ev(b, op, aux, ty, gi, rem);
	if (r)
		call(b, op, *r);
}

void rt_a32_interp(rt_bld& b, u32 gi, u32 rem)
{
	rt_rec* r = rt_rec_interp(b, gi, rem);
	if (!r)
		return;
	u32 fd = 0;
	bool ee = r->gop == gisa::GOP_mtmsr;
	if (ee)
		fd = rt_a32_msr(b.cb, r->word, r->gpc);
	call(b, OP_interp, *r);
	if (ee)
		a_bind(b.cb, fd);
}

//---- fastmem ----
void rt_a32_fmsite(rt_bld& b, u32 op, u32 aux, u32 ty, u32 gi, u32 rem, u32 ea, u32 val, u32 n, bool ld, u32 fl, s32 d, u32 go)
{
	if (rt.nfm >= RT_MAXFM)
	{
		b.bad = 1;
		return;
	}
	rt_rec* r = rt_rec_ev(b, op, aux, ty, gi, rem);
	if (!r)
		return;
	rt_fm& s = rt.fm[rt.nfm++];
	s.at = (u32)(b.cb.p + b.cb.len - rt.tcb);
	s.rec = rt.nrec++;
	s.ea = (u8)ea;
	s.val = (u8)val;
	s.kind = (u8)(n | (ld ? FM_LD : 0));
	s.fl = (u8)fl;
	s.d = (s16)d;
	s.go = (u8)go;
	s.pos = (u8)(fl >> 8);
	rt_st.fm_emitted++;
}

//---- the host hooks (rt.h) ----
//movw / movt ip , fn ; blx ip (stubs are entered rarely : one form , any placement , thumb C too)
void rt_a32_call_c(cbuf& c, const void* fn)
{
	u32 a = (u32)(uintptr_t)fn;
	a_movw(c, A32_IP, a & 0xFFFF);
	a_movt(c, A32_IP, a >> 16);
	a_blx(c, A32_IP);
}
//the save area (rt.h) : ip first (the base) , r0-r11 , [lr] , APSR , FPSCR , d0-d31
static_assert(RT_A32_SAVE_RET + 4 <= 4095 && RT_A32_ALLOC >= RT_A32_SAVE_RET + 4, "the save area in ldr / str reach");
void rt_a32_save_all(cbuf& c, bool slr)
{
	a_str(c, A32_IP, A_SP, RT_SAVE_OFS + 4 * A32_IP);
	a_add(c, A32_IP, A_SP, a_imm(RT_SAVE_OFS));
	a_stm(c, A32_IP, AM_IA, false, 0x0FFF);
	if (slr)
		a_str(c, A_LR, A_SP, RT_A32_SAVE_LR);
	//mrs r0 , apsr ; vmrs r1 , fpscr
	a_mrs(c, A_R0);
	a_vmrs(c, A_R1);
	a_str(c, A_R0, A_SP, RT_A32_SAVE_PSR);
	a_str(c, A_R1, A_SP, RT_A32_SAVE_FPSCR);
	a_add(c, A32_IP, A32_IP, a_imm(RT_A32_SAVE_D - RT_SAVE_OFS));
	a_vstm(c, A32_IP, AM_IA, true, 0, 16);
	a_vstm(c, A32_IP, AM_IA, false, 16, 16);
}
void rt_a32_restore_all(cbuf& c, bool slr)
{
	//vmsr fpscr , r1 ; msr apsr_nzcvq , r0
	a_ldr(c, A_R0, A_SP, RT_A32_SAVE_PSR);
	a_ldr(c, A_R1, A_SP, RT_A32_SAVE_FPSCR);
	a_vmsr(c, A_R1);
	a_msr(c, A_R0);
	a_add(c, A32_IP, A_SP, a_imm(RT_A32_SAVE_D));
	a_vldm(c, A32_IP, AM_IA, true, 0, 16);
	a_vldm(c, A32_IP, AM_IA, false, 16, 16);
	if (slr)
		a_ldr(c, A_LR, A_SP, RT_A32_SAVE_LR);
	//ldm ip , {r0-r12} : ip (the base) loads last
	a_add(c, A32_IP, A_SP, a_imm(RT_SAVE_OFS));
	a_ldm(c, A32_IP, AM_IA, false, 0x1FFF);
}

//r0 : go on there , 0 : back to C
static void leave(cbuf& c)
{
	a_cmp(c, A_R0, a_imm(0));
	a_b(c, (u64)(uintptr_t)rt.s_toc, AC_EQ);
	a_bx(c, A_R0);
}
static u8* here(cbuf& c)
{
	//16 aligned entries
	while (c.len & 15)
		a_udf(c);
	return c.p + c.len;
}
void rt_a32_st_dc(cbuf& c)
{
	a_str(c, A32_DC, A32_BASE, CX(dc));
}
void rt_a32_ld_dc(cbuf& c)
{
	a_ldr(c, A32_DC, A32_BASE, CX(dc));
}

//---- fp ----
void rt_a32_evall(rt_bld& b, u32 op, u32 aux, u32 gi, const u8* ha, const u8* hr, bool fpx, bool time, u32 rem)
{
	rt_rec* r = rt_rec_evall(b, op, aux, gi, ha, hr, fpx);
	if (!r)
		return;
	if (time)
	{
		r->fl |= RR_TIME;
		r->rem = (u16)rem;
	}
	u32 idx = rt.nrec++;
	a_str(b.cb, A_LR, A_SP, RT_A32_SAVE_LR);
	a_bl(b.cb, (u64)(uintptr_t)rt.s_evall);
	cb_u32(b.cb, idx);
}

void rt_a32_gpburst(rt_bld& b, u32 op, u32 aux, u32 gi, u32 rem)
{
	static const u8 no[3] = { HR_NONE, HR_NONE, HR_NONE };
	rt_rec* r = rt_rec_evall(b, op, aux, gi, no, no, false);
	if (!r)
		return;
	r->rem = (u16)rem;
	u32 idx = rt.nrec++;
	a_str(b.cb, A_LR, A_SP, RT_A32_SAVE_LR);
	a_bl(b.cb, (u64)(uintptr_t)rt.s_gpb);
	cb_u32(b.cb, idx);
}

void rt_a32_gpmiss(rt_bld& b, u32 op, u32 aux, u32 gi, u32 rem, u32 ea)
{
	u8 ha[3] = { (u8)ea, HR_NONE, HR_NONE };
	static const u8 no[2] = { HR_NONE, HR_NONE };
	rt_rec* r = rt_rec_evall(b, op, aux, gi, ha, no, false);
	if (!r)
		return;
	r->rem = (u16)rem;
	u32 idx = rt.nrec++;
	a_str(b.cb, A_LR, A_SP, RT_A32_SAVE_LR);
	a_bl(b.cb, (u64)(uintptr_t)rt.s_gpmiss);
	cb_u32(b.cb, idx);
}

//a stub after a_bl : [lr] the record . every register kept , fn(rec , frame) , on past the record
static void stub_all(cbuf& c, const void* fn)
{
	rt_a32_save_all(c, false);
	a_add(c, A_R0, A_LR, a_imm(4));
	a_str(c, A_R0, A_SP, RT_A32_SAVE_RET);
	a_mov(c, A_R0, a_reg(A_LR));
	a_mov(c, A_R1, a_reg(A_SP));
	rt_a32_call_c(c, fn);
	rt_a32_restore_all(c, true);
	a_ldr(c, A_PC, A_SP, RT_A32_SAVE_RET);
}
void rt_host_stubs()
{
	cbuf c;
	cb_init(c, rt.tcb, 64 * 1024, (u64)(uintptr_t)rt.tcb);
	//r4-r12 , lr (40 bytes : r12 keeps sp 8 aligned) , d8-d15
	const u32 csave = 0x1FF0;
	//to C : dc , drop the frame , callee saved regs , return (the C caller reads ctx.dc , rt.reason / rt.ek)
	rt.s_toc = here(c);
	rt_a32_st_dc(c);
	a_add(c, A_SP, A_SP, a_imm(RT_A32_ALLOC));
	a_vpop(c, 8, 8);
	a_pop(c, csave | (1u << A_PC));
	//enter(base , code) : the frame , r11 = mem_base , r10 = dc , bx code
	rt.s_enter = here(c);
	a_push(c, csave | (1u << A_LR));
	a_vpush(c, 8, 8);
	a_sub(c, A_SP, A_SP, a_imm(RT_A32_ALLOC));
	a_mov(c, A32_BASE, a_reg(A_R0));
	rt_a32_ld_dc(c);
	a_bx(c, A_R1);
	//exits : bl stub_link ; record (lr)
	rt.s_link = here(c);
	a_mov(c, A_R0, a_reg(A_LR));
	rt_a32_st_dc(c);
	rt_a32_call_c(c, (const void*)rt_c_link);
	rt_a32_ld_dc(c);
	leave(c);
	//indirect exits : ctx.pc set , r0 = kind
	rt.s_disp = here(c);
	rt_a32_st_dc(c);
	rt_a32_call_c(c, (const void*)rt_c_disp);
	rt_a32_ld_dc(c);
	leave(c);
	//the dispatch cache first (r0 : the kind , kept for s_disp) , every register is free at an exit
	rt.s_dispf = here(c);
	a_ldr(c, A_R1, A32_BASE, CX(pc));
	a_ldr(c, A_R2, A32_BASE, CX(mtag) & ~3);
	a_movk(c, A32_IP, (u32)(uintptr_t)&rt_dc.e[0]);
	a_ubfx(c, A_R2, A_R2, (CX(mtag) & 3) * 8, 16);
	a_ubfx(c, A_R3, A_R1, 2, 11);
	a_ldr(c, A_R7, A32_IP, -4);
	a_add(c, A_R3, A32_IP, a_reg(A_R3, AS_LSL, 4));
	//ldm r3 , {r4-r6} : pc , mtag , code
	a_ldm(c, A_R3, AM_IA, false, 0x70);
	a_cmp(c, A_R7, a_imm(0));
	a_cmp(c, A_R4, a_reg(A_R1), AC_EQ);
	a_cmp(c, A_R5, a_reg(A_R2), AC_EQ);
	a_str(c, A_R1, A32_BASE, CX(npc), AC_EQ);
	a_bx(c, A_R6, AC_EQ);
	a_b(c, (u64)(uintptr_t)rt.s_disp);
	//a call record asked to leave (exception , smc) : C set pc , time , the kind (the site reloaded r10)
	rt.s_cont = here(c);
	rt_a32_call_c(c, (const void*)rt_c_cont);
	rt_a32_ld_dc(c);
	leave(c);
	//timeout tails : str lr,[sp,#SAVE_LR] ; bl stub_timeout ; record . every register into the save area (smaps)
	rt.s_time = here(c);
	rt_a32_save_all(c, false);
	a_mov(c, A_R0, a_reg(A_LR));
	a_mov(c, A_R1, a_reg(A_SP));
	rt_a32_st_dc(c);
	rt_a32_call_c(c, (const void*)rt_c_time);
	rt_a32_ld_dc(c);
	leave(c);
	//entry check failed : bl stub_stale ; record (C doesn't move dc here , s_toc stores r10)
	rt.s_stale = here(c);
	a_mov(c, A_R0, a_reg(A_LR));
	rt_a32_call_c(c, (const void*)rt_c_stale);
	leave(c);
	//---- fastmem ----
	//a fault at a fastmem site : the handler aimed the pc here (rt.fm_cur , rt.fm_ret) . every register (lr , the
	//flags , FPSCR , d0-d31) to the save area , the slow access (it writes a load's result and r10 into the frame) ,
	//back , on after the access word
	rt.s_fmslow = here(c);
	rt_a32_save_all(c, true);
	rt_a32_st_dc(c);
	a_mov(c, A_R0, a_reg(A_SP));
	rt_a32_call_c(c, (const void*)rt_c_fmslow);
	rt_a32_restore_all(c, true);
	a_ldr(c, A_PC, A_SP, RT_A32_SAVE_RET);
	//---- fp ----
	//fp cold tails : str lr,[sp,#SAVE_LR] ; bl s_evall ; record . every register saved , rt_c_evall (no time , no exits) ,
	//restored , on past the record
	rt.s_evall = here(c);
	stub_all(c, (const void*)rt_c_evall);
	rt.s_gpmiss = here(c);
	stub_all(c, (const void*)rt_c_gpmiss);
	//s_gpb , ip = gp_fill
	rt.s_gpb = here(c);
	u32 sl[8];
	const u32 nsl = rt_a32_gpb(c, 0, sl);
	a_pop(c, 0xFF | 1u << A_LR);
	a_add(c, A32_IP, A_LR, a_imm(4));
	a_ldr(c, A_LR, A_SP, RT_A32_SAVE_LR);
	a_bx(c, A32_IP);
	for (u32 i = 0; i < nsl; i++)
		a_bind(c, sl[i]);
	a_pop(c, 0xFF | 1u << A_LR);
	//the rest in C : r0-r3 , d0-d7 , d16-d31 (the row writes the flags and ip) , fpscr too when the fp is exact (its flags) ,
	//rt_c_gpburst , on past the record
	a_push(c, 0x0F);
	a_ldr(c, A_R0, A_LR, 0);
	a_add(c, A_R2, A_LR, a_imm(4));
	if (!jit_fp_fast)
		a_vmrs(c, A_R3);
	a_push(c, 0x0C);
	a_vpush(c, 16, 16);
	a_vpush(c, 0, 8);
	rt_a32_st_dc(c);
	rt_a32_call_c(c, (const void*)rt_c_gpburst);
	rt_a32_ld_dc(c);
	a_vpop(c, 0, 8);
	a_vpop(c, 16, 16);
	a_pop(c, 0x0C);
	if (!jit_fp_fast)
		a_vmsr(c, A_R3);
	a_mov(c, A32_IP, a_reg(A_R2));
	a_pop(c, 0x0F);
	a_ldr(c, A_LR, A_SP, RT_A32_SAVE_LR);
	a_bx(c, A32_IP);
	here(c);
	verify(!c.oflow);
	rt.stub_end = (c.len + 4095) & ~4095u;
}

//rd = the address tgt , before the code (adr , or sub rd , pc , #hi ; sub rd , rd , #lo past a modimm)
static void adr_back(cbuf& c, u32 rd, u64 tgt)
{
	u32 n = (u32)(cb_pc(c) + 8 - tgt);
	if (a32_modimm(n) >= 0)
	{
		a_adr(c, rd, tgt);
		return;
	}
	a_sub(c, rd, A_PC, a_imm(n & ~0xFFu));
	a_sub(c, rd, rd, a_imm(n & 0xFFu));
}

//the guest words from wd[w0] as compiled , else to stale
static void check(cbuf& c, u32 w0, u32 n, u64 tab, u64 stale)
{
	adr_back(c, A_LR, tab);
	for (u32 i = 0; i < n;)
	{
		//a run of consecutive words from pa
		u32 pa = (u32)(rt.wd[w0 + i] >> 32), e = i + 1;
		while (e < n && (u32)(rt.wd[w0 + e] >> 32) == pa + 4 * (e - i))
			e++;
		if (a32_modimm(pa) >= 0)
			a_sub(c, A32_IP, A32_BASE, a_imm(pa));
		else
		{
			a_movk(c, A32_IP, pa);
			a_sub(c, A32_IP, A32_BASE, a_reg(A32_IP));
		}
		while (i < e)
		{
			u32 k = e - i < 4 ? e - i : 4;
			//ip : r3 = the word at pa .. r(4-k) ; lr : r4 = the table's .. r(3+k)
			a_ldm(c, A32_IP, AM_DA, true, (0xFu << (4 - k)) & 0xF);
			a_ldm(c, A_LR, AM_IA, true, ((1u << k) - 1) << 4);
			for (u32 j = 0; j < k; j++)
				a_cmp(c, 3 - j, a_reg(4 + j), j ? AC_EQ : AC_AL);
			a_b(c, stale, AC_NE);
			i += k;
		}
	}
}

void rt_host_entry(rt_bld& b)
{
	cbuf& c = b.cb;
	u32 w0 = b.wd0, n = rt.nwd - b.wd0;
	if (jit_smc != SMC_FULL)
	{
		while (c.len & 15)
			a_udf(c);
		b.pre = c.len;
		return;
	}
	//the table , udf up to the stale record (16 aligned entry after it)
	u64 tab = cb_pc(c);
	for (u32 i = 0; i < n; i++)
		cb_u32(c, (u32)rt.wd[w0 + i]);
	while ((c.len & 15) != 8)
		a_udf(c);
	u64 stale = cb_pc(c);
	a_bl(c, (u64)(uintptr_t)rt.s_stale);
	cb_u32(c, b.blk);
	b.pre = c.len;
	check(c, w0, n, tab, stale);
}

//timeout tails : the caller's lr (allocatable) into the save area , bl stub_timeout ; .word gpc , smap
void rt_host_tails(rt_bld& b)
{
	for (u32 i = 0; i < b.ntail; i++)
	{
		a_bind(b.cb, b.tail[i].at);
		if (b.tail[i].kind == RT_TK_TIME)
		{
			//the charge back , time left after all : on (ip isn't live at a block head)
			if (b.tail[i].a2)
			{
				a_dp_i(b.cb, AD_ADD, 1, A32_DC, A32_DC, b.tail[i].a2);
				a_dp_i(b.cb, AD_SUB, 0, A32_DC, A32_DC, b.tail[i].a2, AC_GT);
				a_b(b.cb, b.cb.at + b.tail[i].at + 4, AC_GT);
			}
			a_str(b.cb, A_LR, A_SP, RT_A32_SAVE_LR);
			a_bl(b.cb, (u64)(uintptr_t)rt.s_time);
			cb_u32(b.cb, b.tail[i].a0 | b.rgn);//(bit 0 : a region)
			cb_u32(b.cb, b.tail[i].a1);
		}
	}
}

u32 rt_host_site(const u8* rec)
{
	return (u32)(rec - 4 - rt.tcb);
}

//b / bl at site to tgt
static void put_b(u32 site, u32 op, const u8* tgt)
{
	u8* s = rt.tcb + site;
	u32 w = op | ((u32)((tgt - (s + 8)) >> 2) & 0xFFFFFF);
	//one aligned word store (the cpu thread is the only one that runs tcb code)
	*(volatile u32*)(void*)s = w;
	rt_iflush(s, 4);
}

void rt_host_link(u32 site, const u8* tgt)
{
	put_b(site, 0xEA000000, tgt);
}

void rt_host_unlink(u32 site)
{
	put_b(site, 0xEB000000, rt.s_link);
}

const u8* rt_host_linked(u32 site)
{
	const u8* s = rt.tcb + site;
	u32 w;
	memcpy(&w, s, 4);
	if ((w & 0x0F000000) != 0x0A000000)
		return 0;
	return s + 8 + ((s32)(w << 8) >> 6);
}

//r0-r12 , (sp) , lr words , then d0-d31 (s2k , s2k+1 : dk's halves)
//---- fp ----
//a saved register (rt_host_saved's layout) <- v
void rt_host_put(u8* frame, u32 loc, u64 v)
{
	u32 r = hr_reg(loc);
	switch (hr_cls(loc))
	{
	case A32C_G:
		memcpy(frame + RT_SAVE_OFS + 4 * r, &v, 4);
		break;
	case A32C_S:
		memcpy(frame + RT_A32_SAVE_D + 4 * r, &v, 4);
		break;
	case A32C_D:
	case A32C_P:
		memcpy(frame + RT_A32_SAVE_D + 8 * r, &v, 8);
		break;
	}
}

//time and pc exact , as rt_c_fmslow
void rt_c_gpburst(u32 idx)
{
	const rt_rec& r = rt.rec[idx];
	gc_context* c = gc_ctx();
	c->scyc = rt.dcref - (u64)(s64)c->dc - r.rem;
	c->pc = r.gpc;
	c->npc = r.gpc + 4;
	if (c->gp_fill >= GP_MISS)
		gp_mid_end(c);
	gp_burst();
	rt_set_end(c->scyc + r.rem);
}
//the first write of a run isn't to the pipe : the run's writes fault (GP_MISS) and go to their eas one by one . too many
//and the block is compiled again w/ plain stores (each site counts its own , rt_c_fmslow)
void rt_c_gpmiss(const u8* recp, u8* frame)
{
	u32 idx;
	memcpy(&idx, recp, 4);
	const rt_rec& r = rt.rec[idx];
	gc_context* c = gc_ctx();
	gp_settle();
	gp_mid.fill = c->gp_fill;
	gp_mid.ea = (u32)rt_host_saved(frame, r.xa[0]);
	c->gp_fill = GP_MISS;
}
void rt_c_evall(const u8* recp, u8* frame)
{
	u32 idx;
	memcpy(&idx, recp, 4);
	const rt_rec& r = rt.rec[idx];
	gc_context* c = gc_ctx();
	c->pc = r.gpc;
	c->npc = r.gpc + 4;
	const op_info& o = kOps[r.xop];
	u64 a[3] = { 0, 0, 0 };
	for (u32 j = 0; j < o.na; j++)
		if (r.xa[j] != HR_NONE)
			a[j] = ty_mask(o.at[j], rt_host_saved(frame, r.xa[j]));
	u64 v[2] = { 0, 0 };
	if (r.fl & RR_TIME)
	{
		//the gather pipe rows' tail (a32_emit_mem.cpp) , as rt_c_fmslow
		u32* R = (u32*)(frame + RT_SAVE_OFS);
		c->dc = (s32)R[A32_DC];
		c->scyc = rt.dcref - (u64)(s64)c->dc - r.rem;
		r.ev(v, a, r.aux);
		rt_set_end(c->scyc + r.rem);
		R[A32_DC] = (u32)c->dc;
		if (o.na == 2 && !gp_hit((u32)a[0]) && hint_bump(r.gpc, HINT_NOGP) == GP_MAXMISS)
			rt_retire(r.blk);
		return;
	}
	r.ev(v, a, r.aux);
	for (u32 k = 0; k < o.nr; k++)
		if (r.xr[k] != HR_NONE)
			rt_host_put(frame, r.xr[k], ty_mask(o.rt[k], v[k]));
	if (r.fl & RR_FPX)
	{
		rt_st.fpx++;
		//that many and the block is compiled again w/ the insn on the interpreter
		if (hint_bump(r.gpc, HINT_FPX) == FPX_MAXFAIL)
			rt_retire(r.blk);
	}
	else
		rt_st.evall++;
}

u64 rt_host_saved(const u8* frame, u32 loc)
{
	u64 v = 0;
	u32 r = hr_reg(loc);
	switch (hr_cls(loc))
	{
	case A32C_G:
		memcpy(&v, frame + RT_SAVE_OFS + 4 * r, 4);
		break;
	case A32C_S:
		memcpy(&v, frame + RT_A32_SAVE_D + 4 * r, 4);
		break;
	case A32C_D:
	case A32C_P:
		memcpy(&v, frame + RT_A32_SAVE_D + 8 * r, 8);
		break;
	default:
		memcpy(&v, frame + RT_A32_SAVE_D + 16 * r, 8);
		break;
	}
	return v;
}

#else

void rt_a32_gblk(rt_bld& b, u32 gpc, u32 blen, u32 sm)
{
	b.bad = 1;
}

void rt_a32_gchg(rt_bld& b, u32 blen)
{
	b.bad = 1;
}

void rt_a32_exit(rt_bld& b, u32 kind, u32 gpc, u32 rem)
{
	b.bad = 1;
}

void rt_a32_exit_npc(rt_bld& b, u32 kind, u32 rem)
{
	b.bad = 1;
}

void rt_a32_exit_ind(rt_bld& b, u32 kind, u32 r, u32 rem)
{
	b.bad = 1;
}

void rt_a32_evcall(rt_bld& b, u32 op, u32 aux, u32 ty, u32 gi, u32 rem)
{
	b.bad = 1;
}

void rt_a32_interp(rt_bld& b, u32 gi, u32 rem)
{
	b.bad = 1;
}

void rt_a32_fmsite(rt_bld& b, u32 op, u32 aux, u32 ty, u32 gi, u32 rem, u32 ea, u32 val, u32 n, bool ld, u32 fl, s32 d, u32 go)
{
	b.bad = 1;
}
//---- fp ----
void rt_a32_evall(rt_bld& b, u32 op, u32 aux, u32 gi, const u8* ha, const u8* hr, bool fpx, bool time, u32 rem)
{
	b.bad = 1;
}

void rt_a32_gpburst(rt_bld& b, u32 op, u32 aux, u32 gi, u32 rem)
{
	b.bad = 1;
}

void rt_a32_gpmiss(rt_bld& b, u32 op, u32 aux, u32 gi, u32 rem, u32 ea)
{
	b.bad = 1;
}

#endif
