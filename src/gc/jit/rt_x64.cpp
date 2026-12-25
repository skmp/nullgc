//rt : the x86-64 site emitters , stubs , entry check , link patches (rt.h) . owner : rt module
//
//h_gblk     cmp dword [r15+dc],0 ; jle tail ; sub dword [r15+dc],blen        tail : call stub_timeout ; .dd gpc , smap
//h_exit     [add dword [r15+dc],rem] ; call stub_link ; .dd gpc , kind | blk << 8     (linked : jmp <block>)
//h_exit_npc mov eax,[r15+npc] ; mov [r15+pc],eax ; [add dc] ; mov edi,kind ; jmp stub_disp
//h_exit_ind mov [r15+pc],r ; [add dc] ; mov edi,kind ; jmp stub_disp
//calls      mov ecx,rec ; call rt_c_ev / rt_c_evt / rt_c_call (a veneer if out of reach) [; test edx,edx ; jnz stub_cont]
//           (rt_call.cpp , edx != 0 : leave , stub_cont goes on at ctx.pc)
//entry      call stub_stale ; .dd blk (16 aligned) entry : cmp dword [r15 - pa] , word ; jne stale per guest word
//link       the exit's call rel32 <-> jmp rel32 (byte 0 E8 / E9)
#include "rt.h"
#include "gc/gc_context.h"

#if NGC_JIT_X64

static xm ctx(int ofs)
{
	return xm_b(X64_BASE, ofs);
}

static void refund(cbuf& c, u32 rem)
{
	if (rem)
		x_alu_mi(c, XA_ADD, 32, ctx(CTX_OFS(dc)), (s32)rem);
}

void rt_x64_gblk(rt_bld& b, u32 gpc, u32 blen, u32 sm)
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
	x_alu_mi(b.cb, XA_CMP, 32, ctx(CTX_OFS(dc)), 0);
	u32 at = x_jcc32(b.cb, XC_LE);
	if (blen)
		x_alu_mi(b.cb, XA_SUB, 32, ctx(CTX_OFS(dc)), (s32)blen);
	b.tail[b.ntail].at = at;
	b.tail[b.ntail].kind = RT_TK_TIME;
	b.tail[b.ntail].a0 = gpc;
	b.tail[b.ntail].a1 = si;
	b.ntail++;
}

void rt_x64_exit(rt_bld& b, u32 kind, u32 gpc, u32 rem)
{
	if (rt.nsite >= RT_MAXSITE)
	{
		b.bad = 1;
		return;
	}
	refund(b.cb, rem);
	rt.site[rt.nsite++] = (u32)(b.cb.p + b.cb.len - rt.tcb);
	x_call(b.cb, (u64)(uintptr_t)rt.s_link);
	cb_u32(b.cb, gpc);
	cb_u32(b.cb, (kind & 0xFF) | (b.blk << 8));
	b.nexit++;
}

static void disp(rt_bld& b, u32 kind, u32 rem)
{
	refund(b.cb, rem);
	x_mov_ri(b.cb, 32, X_RDI, kind);
	x_jmp(b.cb, (u64)(uintptr_t)rt.s_disp);
	b.nexit++;
}

void rt_x64_exit_npc(rt_bld& b, u32 kind, u32 rem)
{
	x_ld(b.cb, 32, X_RAX, ctx(CTX_OFS(npc)));
	x_st(b.cb, 32, ctx(CTX_OFS(pc)), X_RAX);
	disp(b, kind, rem);
}

void rt_x64_exit_ind(rt_bld& b, u32 kind, u32 r, u32 rem)
{
	x_st(b.cb, 32, ctx(CTX_OFS(pc)), r & 15);
	disp(b, kind, rem);
}

//---- calls ----
static void call(rt_bld& b, u32 op, const rt_rec& r)
{
	u32 idx = rt.nrec++;
	x_mov_ri(b.cb, 32, X_RCX, idx);
	//the leanest C side the record allows
	u32 k = rt_call_kind(r);
	bool ex = k == 2;
	u64 t = (u64)(uintptr_t)rt_call_fn(op, k);
	//out of reach (the mmap fallback) : the generic one through its veneer
	if (!cb_reach32(b.cb, b.cb.len + 1, t))
		t = (u64)(uintptr_t)rt.v_call[k];
	x_call(b.cb, t);
	if (ex)
	{
		x_test(b.cb, 32, X_RDX, X_RDX);
		x_jcc(b.cb, XC_NE, (u64)(uintptr_t)rt.s_cont);
	}
}

void rt_x64_evcall(rt_bld& b, u32 op, u32 aux, u32 ty, u32 gi, u32 rem)
{
	rt_rec* r = rt_rec_ev(b, op, aux, ty, gi, rem);
	if (r)
		call(b, op, *r);
}

void rt_x64_interp(rt_bld& b, u32 gi, u32 rem)
{
	rt_rec* r = rt_rec_interp(b, gi, rem);
	if (r)
		call(b, OP_interp, *r);
}

//---- the host hooks (rt.h) ----
//mov rax , fn ; call rax
static void call_c(cbuf& c, const void* fn)
{
	x_mov_ri(c, 64, X_RAX, (u64)(uintptr_t)fn);
	x_call_r(c, X_RAX);
}
//rax : go on there , 0 : back to C
static void leave(cbuf& c)
{
	x_test(c, 64, X_RAX, X_RAX);
	x_jcc(c, XC_E, (u64)(uintptr_t)rt.s_toc);
	x_jmp_r(c, X_RAX);
}
static u8* here(cbuf& c)
{
	//16 aligned entries
	while (c.len & 15)
		x_int3(c);
	return c.p + c.len;
}
//movdqu [rsp + d] , xmm n
static void st_xmm(cbuf& c, u32 n, s32 d)
{
	cb_u8(c, 0xF3);
	if (n >= 8)
		cb_u8(c, 0x44);
	cb_u8(c, 0x0F);
	cb_u8(c, 0x7F);
	cb_u8(c, 0x84 | ((n & 7) << 3));
	cb_u8(c, 0x24);
	cb_u32(c, (u32)d);
}

//the stubs are emitted at tcb offset 0 by the x86-64 encoder (no asm file) and survive flushes . translated code
//runs on the frame the enter stub builds , stubs call C through `mov rax , imm64 ; call rax` (any tcb placement)
void rt_host_stubs()
{
	cbuf c;
	cb_init(c, rt.tcb, 64 * 1024, (u64)(uintptr_t)rt.tcb);
	static const u8 csave[6] = { X_RBX, X_RBP, X_R12, X_R13, X_R14, X_R15 };
	//to C : drop the frame , callee saved regs , ret (the C caller reads rt.reason / rt.ek)
	rt.s_toc = here(c);
	x_alu_ri(c, XA_ADD, 64, X_RSP, RT_ALLOC);
	for (u32 i = 6; i-- > 0;)
		x_pop(c, csave[i]);
	x_ret(c);
	//enter(base , code) : the frame , r15 = mem_base , jmp code
	rt.s_enter = here(c);
	for (u32 i = 0; i < 6; i++)
		x_push(c, csave[i]);
	x_alu_ri(c, XA_SUB, 64, X_RSP, RT_ALLOC);
	x_mov(c, 64, X_R15, X_RDI);
	x_jmp_r(c, X_RSI);
	//exits : call stub_link ; record (the return address)
	rt.s_link = here(c);
	x_pop(c, X_RDI);
	call_c(c, (const void*)rt_c_link);
	leave(c);
	//indirect exits : ctx.pc set , edi = kind
	rt.s_disp = here(c);
	call_c(c, (const void*)rt_c_disp);
	leave(c);
	//a call record asked to leave (exception , smc) : C set pc , time , the kind
	rt.s_cont = here(c);
	call_c(c, (const void*)rt_c_cont);
	leave(c);
	//timeout tails : call stub_timeout ; record . every register into the save area first (smaps)
	rt.s_time = here(c);
	for (u32 r = 0; r < 16; r++)
		if (r != X_RSP)
			x_st(c, 64, xm_b(X_RSP, 8 + RT_SAVE_OFS + 8 * r), r);
	for (u32 r = 0; r < 16; r++)
		st_xmm(c, r, 8 + RT_SAVE_OFS + 16 * 8 + 16 * r);
	x_pop(c, X_RDI);
	x_mov(c, 64, X_RSI, X_RSP);
	call_c(c, (const void*)rt_c_time);
	leave(c);
	//entry check failed : call stub_stale ; record
	rt.s_stale = here(c);
	x_pop(c, X_RDI);
	call_c(c, (const void*)rt_c_stale);
	leave(c);
	//veneers to the call records' C side , for blocks out of rel32 reach of it (the mmap fallback) : jmp [rip+0]
	const void* vf[3] = { (const void*)rt_c_ev, (const void*)rt_c_evt, (const void*)rt_c_call };
	for (u32 i = 0; i < 3; i++)
	{
		rt.v_call[i] = here(c);
		cb_u8(c, 0xFF);
		cb_u8(c, 0x25);
		cb_u32(c, 0);
		cb_u64(c, (u64)(uintptr_t)vf[i]);
	}
	here(c);
	verify(!c.oflow);
	rt.stub_end = (c.len + 4095) & ~4095u;
}

//stale : call stub_stale ; .dd blk  , then the entry (16 aligned) : cmp dword [r15 - pa] , word ; jne stale per word
void rt_host_entry(rt_bld& b)
{
	u64 stale = cb_pc(b.cb);
	x_call(b.cb, (u64)(uintptr_t)rt.s_stale);
	cb_u32(b.cb, b.blk);
	while (b.cb.len & 15)
		x_int3(b.cb);
	b.pre = b.cb.len;
	for (u32 i = b.wd0; i < rt.nwd && jit_smc == SMC_FULL; i++)
	{
		x_alu_mi(b.cb, XA_CMP, 32, xm_b(X64_BASE, -(s32)(u32)(rt.wd[i] >> 32)), (s32)(u32)rt.wd[i]);
		x_jcc(b.cb, XC_NE, stale);
	}
}

//timeout tails : call stub_timeout ; .dd gpc , smap
void rt_host_tails(rt_bld& b)
{
	for (u32 i = 0; i < b.ntail; i++)
	{
		cb_bind32(b.cb, b.tail[i].at);
		if (b.tail[i].kind == RT_TK_TIME)
		{
			x_call(b.cb, (u64)(uintptr_t)rt.s_time);
			cb_u32(b.cb, b.tail[i].a0);
			cb_u32(b.cb, b.tail[i].a1);
		}
	}
}

u32 rt_host_site(const u8* rec)
{
	return (u32)(rec - 5 - rt.tcb);
}

//call / jmp rel32
static void put_call(u8* site, u8 op, const u8* tgt)
{
	s32 d = (s32)(tgt - (site + 5));
	memcpy(site + 1, &d, 4);
	site[0] = op;
}

void rt_host_link(u32 site, const u8* tgt)
{
	put_call(rt.tcb + site, 0xE9, tgt);
	rt_iflush(rt.tcb + site, 5);
}

void rt_host_unlink(u32 site)
{
	put_call(rt.tcb + site, 0xE8, rt.s_link);
	rt_iflush(rt.tcb + site, 5);
}

const u8* rt_host_linked(u32 site)
{
	const u8* s = rt.tcb + site;
	if (s[0] != 0xE9)
		return 0;
	s32 d;
	memcpy(&d, s + 1, 4);
	return s + 5 + d;
}

//16 gprs , then 16 xmms
u64 rt_host_saved(const u8* frame, u32 loc)
{
	const u8* save = frame + RT_SAVE_OFS;
	u64 v = 0;
	if (hr_cls(loc) == X64C_G)
		memcpy(&v, save + 8 * hr_reg(loc), 8);
	else
		memcpy(&v, save + 16 * 8 + 16 * hr_reg(loc), 8);
	return v;
}

#else

void rt_x64_gblk(rt_bld& b, u32 gpc, u32 blen, u32 sm)
{
	b.bad = 1;
}

void rt_x64_exit(rt_bld& b, u32 kind, u32 gpc, u32 rem)
{
	b.bad = 1;
}

void rt_x64_exit_npc(rt_bld& b, u32 kind, u32 rem)
{
	b.bad = 1;
}

void rt_x64_exit_ind(rt_bld& b, u32 kind, u32 r, u32 rem)
{
	b.bad = 1;
}

void rt_x64_evcall(rt_bld& b, u32 op, u32 aux, u32 ty, u32 gi, u32 rem)
{
	b.bad = 1;
}

void rt_x64_interp(rt_bld& b, u32 gi, u32 rem)
{
	b.bad = 1;
}

#endif
