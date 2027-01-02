//jit lockstep (see lockstep.h) , core
#include "lockstep.h"
#include "cpu_jit.h"
#include "jit.h"
#include "rt.h"
#include "region.h"
#include "gc/gc_context.h"
#include "gc/sched.h"
#include "gc/mem/gmem.h"
#include "gc/gekko/cpu_ops.h"
#include <fenv.h>

extern std::atomic<bool> b_cpu_run;
extern bool int_stop_on_self_branch;

ls_stats ls_st;
static bool failed;

bool ls_failed()
{
	return failed;
}

void ls_reset()
{
	failed = false;
	memset(&ls_st, 0, sizeof(ls_st));
}

//the cpu part of the context : everything before the mmio blocks
#define LS_CPU ((u32)offsetof(gc_context, cp))

//---- the interpreter's stores ----
#define LS_MAXW 64
#define LS_MAXB 128
struct lsw
{
	u32 pa, len;
	u8 old[LS_MAXB];
	u8 nw[LS_MAXB];//the interpreter's bytes after the block
};
static lsw wl[LS_MAXW];
static u32 nwl;

static void rd(u32 pa, u32 len, u8* out)
{
	for (u32 i = 0; i < len; i++)
		out[i] = g_r8(pa + i);
}
static void wr(u32 pa, u32 len, const u8* in)
{
	for (u32 i = 0; i < len; i++)
		g_w8(pa + i, in[i]);
}

//sprs whose writes stay in the context (the rest : dec / tb / dma / unknown , not replayed)
static bool spr_plain(u32 n)
{
	switch (n)
	{
	case 1://xer
	case 8://lr
	case 9://ctr
	case 18://dsisr
	case 19://dar
	case 26://srr0
	case 27://srr1
	case 272:
	case 273:
	case 274:
	case 275://sprg0-3
	case 920://hid2
	case 921://wpar
		return true;
	}
	return n >= 912 && n <= 919;//gqr0-7
}

//the insn at ctx.pc may run twice (on the interpreter , then the jit) : its memory is ram , its effects are the
//context's ; a store's bytes are logged w/ their old value . false : not replayable
static bool ls_ok(u32 g, u32 op)
{
	using namespace gisa;
	gc_context* c = gc_ctx();
	const op_desc& d = desc(g);
	if (d.mem & MF_EC)
		return false;
	if ((d.flags & F_SPR) && g == GOP_mtspr && !spr_plain(spr_num(op)))
		return false;
	if (!(d.flags & (F_LOAD | F_STORE)) && !(d.mem & MF_CL))
		return true;
	u32 ra = has(g, K_rA0) ? field(g, K_rA0, op) : has(g, K_rA) ? field(g, K_rA, op)
	                                                            : 0;
	u32 ea = ra ? c->gpr[ra] : 0;
	u32 len = d.mem & MF_SIZE;
	if (d.mem & MF_X)
		ea += c->gpr[field(g, K_rB, op)];
	else if (has(g, K_d))
		ea += (u32)(s32)field(g, K_d, op);
	else if (has(g, K_d12))
		ea += (u32)(s32)field(g, K_d12, op);
	if (d.mem & MF_MULTI)
		len = (32 - (has(g, K_rD) ? field(g, K_rD, op) : field(g, K_rS, op))) * 4;
	else if (d.mem & MF_STR)
	{
		len = has(g, K_NB) ? field(g, K_NB, op) : (u32)c->xer.byte_count;
		len = has(g, K_NB) && len == 0 ? 32 : len;
	}
	else if (d.mem & MF_CL)
	{
		ea &= ~31u;
		len = 32;
	}
	else if (d.mem & MF_PSQ)
		len = 8;//the most a pair can take
	if (len == 0)
		return true;
	if (len > LS_MAXB)
		return false;
	u32 pa = mem_ram_pa(ea, len);
	if (pa == 0xFFFFFFFF)
		return false;
	if (d.flags & F_STORE || (d.mem & MF_CL))
	{
		if (nwl >= LS_MAXW)
			return false;
		lsw& w = wl[nwl++];
		w.pa = pa;
		w.len = len;
		rd(pa, len, w.old);
	}
	return true;
}

//the interpreter's loop body (gekko_int.cpp) for one guest block , each insn checked first . false : not replayable
//(the insns before it ran , ls_block rolls them back)
static bool ls_interp(u32 cap, bool* stopb)
{
	gc_context* c = gc_ctx();
	c->ileft = cap;
	*stopb = false;
	for (;;)
	{
		if (mem_ram_pa(c->pc, 4) == 0xFFFFFFFF)
			return false;
		u32 op = g_fetch32(c->pc);
		if (op == 0x48000000)
		{
			if (int_stop_on_self_branch)
			{
				*stopb = true;
				return true;
			}
			c->npc = c->pc;
			c->scyc += 1;
			return true;
		}
		u32 g = gisa::decode(op);
		if (!ls_ok(g, op))
			return false;
		c->npc = c->pc + 4;
		cpu_op_table[g](op);
		c->pc = c->npc;
		c->scyc += 1;
		if (--c->ileft == 0)
			return true;
	}
}

//---- the report ----
struct lsf
{
	const char* name;
	u32 ofs, size, n;
};
#define LF(f, cnt) { #f, (u32)offsetof(gc_context, f), (u32)(sizeof(((gc_context*)0)->f) / (cnt)), cnt }
static const lsf lsfields[] = {
	LF(fpr, 32), LF(fpden, 2), LF(gpr, 32), LF(cr, 8), LF(xer, 1), LF(pc, 1), LF(npc, 1), LF(msr, 1), LF(fpscr, 1), LF(cnt, 1), LF(exc_pending, 1), LF(resv_addr, 1), LF(resv_valid, 1), LF(spr_lr, 1), LF(spr_ctr, 1), LF(spr_srr0, 1), LF(spr_srr1, 1), LF(spr_gqr, 8), LF(spr_hid2, 1), LF(spr_wpar, 1), LF(scyc, 1), LF(snext, 1), LF(mtag, 1), LF(sr, 16), LF(tb_ofs, 1), LF(dec_tick, 1), LF(dec_base, 1), LF(gp_fill, 1), LF(gp_bursts, 1), LF(gp_buf, 1), LF(spr, 1024)
	//not compared : dc , exc_taken , ileft , spr[CTX_SFREE] (bookkeeping , kept differently by the cores)
};
static u64 fval(const u8* p, u32 size)
{
	if (size == 1)
		return *p;
	if (size == 2)
	{
		u16 v;
		memcpy(&v, p, 2);
		return v;
	}
	if (size == 4)
	{
		u32 v;
		memcpy(&v, p, 4);
		return v;
	}
	u64 v;
	memcpy(&v, p, 8);
	return v;
}

static u8 s0[LS_CPU], si[LS_CPU];

static u32 ls_diff(const u8* a, const u8* b, bool print)
{
	u32 n = 0;
	for (u32 i = 0; i < sizeof(lsfields) / sizeof(lsfields[0]); i++)
	{
		const lsf& f = lsfields[i];
		for (u32 k = 0; k < f.n; k++)
		{
			u32 o = f.ofs + k * f.size;
			if (o == offsetof(gc_context, spr[CTX_SFREE]) || o == offsetof(gc_context, spr[CTX_SFREE + 1]))
				continue;
			if (memcmp(a + o, b + o, f.size) == 0)
				continue;
			if (print && n < 16)
				printf("  %s[%u] : interp %llX , jit %llX\n", f.name, k, (unsigned long long)fval(a + o, f.size), (unsigned long long)fval(b + o, f.size));
			n++;
		}
	}
	return n;
}

static void ls_report(u32 pc, u32 mtag, u32 rfl)
{
	printf("jit-lockstep: diverged at %08X (mtag %04X) after %llu blocks\n", pc, mtag, (unsigned long long)ls_st.blocks);
	printf(" block :\n");
	u32 p = pc;
	for (u32 i = 0; i < GISA_BLK_CAP && mem_ram_pa(p, 4) != 0xFFFFFFFF; i++, p += 4)
	{
		u32 w = g_fetch32(p);
		u32 g = gisa::decode(w);
		printf("  %08X %08X %s\n", p, w, gisa::desc(g).name);
		if (gisa::ends_block(g, w))
			break;
	}
	printf(" context (interp , jit) :\n");
	ls_diff(si, (const u8*)gc_ctx(), true);
	u8 jb[LS_MAXB];
	for (u32 i = 0; i < nwl; i++)
	{
		rd(wl[i].pa, wl[i].len, jb);
		if (memcmp(jb, wl[i].nw, wl[i].len))
			printf("  ram %08X+%u : interp %02X.. , jit %02X..\n", wl[i].pa, wl[i].len, wl[i].nw[0], jb[0]);
	}
	//the region again , as the jit compiled it (its IR up to where the pipeline got) , and its host code
	nfn* f;
	char err[192];
	bool ok = jit_lower(jit_host(), pc, rfl, &f, err, sizeof(err));
	printf(" region (%s) :\n", ok ? "lowered" : err);
	nir_dump(*f, stdout);
	jblock* b = rt_lookup(pc, mtag);
	if (b)
	{
		static char dis[1 << 16];
		printf(" host code :\n%s", jit_dis(b->code, b->len, (u64)(uintptr_t)b->code, dis, sizeof(dis)));
	}
	else
		printf(" host code : none (the irint fallback ran it)\n");
}

u32 ls_block(u32 rfl)
{
	gc_context* c = gc_ctx();
	u8* cx = (u8*)c;
	ls_st.blocks++;
	memcpy(s0, cx, LS_CPU);
	nwl = 0;
	bool stopb = false;
	bool ok = ls_interp((rfl & RF_EXACT) ? 1 : GISA_BLK_CAP, &stopb);
	//(s0 holds the cpu part only , not a whole gc_context)
	u32 pc0;
	u16 mt0;
	memcpy(&pc0, s0 + offsetof(gc_context, pc), sizeof(pc0));
	memcpy(&mt0, s0 + offsetof(gc_context, mtag), sizeof(mt0));
	//the interpreter's result , then back to the start
	memcpy(si, cx, LS_CPU);
	for (u32 i = 0; i < nwl; i++)
		rd(wl[i].pa, wl[i].len, wl[i].nw);
	for (u32 i = nwl; i-- > 0;)
		wr(wl[i].pa, wl[i].len, wl[i].old);
	//(an event the interpreter's run added stays , e.g. a draw done the gx thread had sent : it isn't added again)
	const u64 fr = sched_free;
	memcpy(cx, s0, LS_CPU);
	sched_free = fr;
	//host rounding follows fpscr[rn] (an mtfs* in the block moved it)
	static const int rm[4] = { FE_TONEAREST, FE_TOWARDZERO, FE_UPWARD, FE_DOWNWARD };
	fesetround(rm[c->fpscr & 3]);
	if (!ok || !b_cpu_run)
	{
		//not replayable (or the interpreter halted) : the jit alone
		ls_st.skipped++;
		return cpu_jit_region(rfl);
	}
	//a 'b .' in test mode ends both sides' block before it (the jit side w/ EK_STOPB)
	u32 ek = cpu_jit_region(rfl);
	ls_st.checked++;
	bool bad = ls_diff(si, cx, false) != 0;
	u8 jb[LS_MAXB];
	for (u32 i = 0; i < nwl && !bad; i++)
	{
		rd(wl[i].pa, wl[i].len, jb);
		bad = memcmp(jb, wl[i].nw, wl[i].len) != 0;
	}
	if (bad)
	{
		ls_st.diverged++;
		failed = true;
		ls_report(pc0, mt0, rfl);
	}
	return ek;
}
