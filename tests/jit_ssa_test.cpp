//ssa module (P1) : Braun ssa on lift , the cheap passes (gdead , ctrack w/ seeds + entry guards , dce) , out of ssa ,
//irint's time (per block charge + refunds) and its events . the multi block fuzz : random programs w/ loops (bdnz) ,
//forward branches , calls / returns , interp'd ops (fp , cr logic ..) in between , one region by irint vs the
//interpreter's guest blocks up to the same point (a region exit or the first event boundary) , every profile
//no regs.h here : its register name macros would hit the gc_context member names
#include "unit.h"
#include "jit_fuzz.h"
#include "gc/gc.h"
#include "gc/cpu_if.h"
#include "gc/sched.h"
#include "gc/gc_context.h"
#include "gc/mem/gmem.h"
#include "gc/gekko/spr.h"
#undef spr
#include "gc/gekko/cpu_ops.h"
#include "gc/gekko/mtag.h"
#include "gc/jit/region.h"
#include "gc/jit/lift.h"
#include "gc/jit/ssa.h"
#include "gc/jit/passes.h"
#include "gc/jit/irint.h"
#include "gc/jit/cpu_irint.h"
#include "gc/jit/jit.h"
#include "gc/jit/rt.h"
#include "gc/jit/pins.h"
#include "gc/jit/jit_hint.h"
#include "gc/gc_config.h"
#include "gc/mem/mem.h"
#include "gc/jit/a32_sel.h"
#include <cfenv>

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d : %s\n",__FILE__,__LINE__,#c); } } while(0)

#define PC0 FZ_PC
#define I_B_SELF 0x48000000u

//test profiles : the full shape w/o passes , w/ out of ssa (the jit pipelines' shape) , slot mode
static const jit_pass* const pipe_lift[] = { &P_lift };
static const jit_pass* const pipe_ossa[] = { &P_gdead, &P_lift, &P_ctrack, &P_dce, &P_ossa };
static const jit_pass* const pipe_lossa[] = { &P_lift, &P_ossa };
static const jit_profile kFullNoOpt = { "full_noopt", 255, 16, true, true, false, false, 0, pipe_lift, 1 };
static const jit_profile kFullOssa = { "full_ossa", 255, 16, true, true, false, false, 0, pipe_ossa, 5 };
static const jit_profile kFullLOssa = { "full_lift_ossa", 255, 16, true, true, false, false, 0, pipe_lossa, 2 };
static const jit_profile kSlot = { "slot", GISA_BLK_CAP, 1, false, false, false, true, 0, pipe_lift, 1 };
static const jit_profile kSlotFull = { "slot_full", 255, 16, true, true, false, true, 0, pipe_lift, 1 };

static nir_arena* ar;
static irx* X;
static nfn F;
static char err[256];

static gc_context* C()
{
	return gc_ctx();
}

static void put_code(u32 pc0, const u32* code, u32 n)
{
	for (u32 i = 0; i < n; i++)
		g_w32((pc0 & 0x01FFFFFF) + i * 4, code[i]);
}

static bool compile(u32 pc, const jit_profile& p)
{
	jit_dbg o = jit_debug;
	jit_debug.validate = true;
	F.ar = ar;
	rgn_form(F, pc, p, 0);
	bool ok = pm_run(F, p, err, sizeof(err));
	jit_debug = o;
	if (!ok)
	{
		printf("  %s: %s\n", p.name, err);
		nir_dump(F, stdout);
		return false;
	}
	cfg_build(F);
	return true;
}

static u32 count_op(const nfn& f, u32 op, u32 b = NIR_NOBLK)
{
	u32 n = 0;
	for (u32 i = 0; i < f.nseq; i++)
		if (f.n[f.seq[i]].op == op)
			n++;
	if (b != NIR_NOBLK)
	{
		n = 0;
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
			if (f.n[f.seq[i]].op == op)
				n++;
	}
	return n;
}

//the block whose gblk is at pc
static u32 blk_of(const nfn& f, u32 pc)
{
	for (u32 b = 0; b < f.nb; b++)
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
			if (f.n[f.seq[i]].op == OP_gblk && f.aux[f.seq[i]] == pc)
				return b;
	return NIR_NOBLK;
}

//---- snapshots (the fuzz harness's compare) ----
#define CPU_BYTES offsetof(gc_context, cp)
struct snap
{
	u8 ctx[CPU_BYTES];
	u8 win[FZ_WIN_SIZE];
};
static snap s0, s1, s2;
static void take(snap& s)
{
	memcpy(s.ctx, gc_ctx(), CPU_BYTES);
	memcpy(s.win, gptr(FZ_WIN & 0x01FFFFFF, FZ_WIN_SIZE), FZ_WIN_SIZE);
}
static void put(const snap& s)
{
	memcpy(gc_ctx(), s.ctx, CPU_BYTES);
	memcpy(gptr(FZ_WIN & 0x01FFFFFF, FZ_WIN_SIZE), s.win, FZ_WIN_SIZE);
	//the host rounding mode follows fpscr[rn] (mtfsf .. changed it)
	static const int rm[4] = { FE_TONEAREST, FE_TOWARDZERO, FE_UPWARD, FE_DOWNWARD };
	fesetround(rm[gc_ctx()->fpscr & 3]);
}
struct cfield
{
	const char* name;
	u32 ofs, size, n;
};
#define CF(f, cnt) { #f, (u32)offsetof(gc_context, f), (u32)(sizeof(((gc_context*)0)->f) / (cnt)), cnt }
static const cfield cfields[] = {
	CF(fpr, 64), CF(gpr, 32), CF(cr, 8), CF(xer, 1), CF(pc, 1), CF(npc, 1), CF(msr, 1), CF(fpscr, 1), CF(cnt, 1), CF(exc_pending, 1), CF(resv_addr, 1), CF(resv_valid, 1), CF(spr_lr, 1), CF(spr_ctr, 1), CF(spr_srr0, 1), CF(spr_srr1, 1), CF(spr_gqr, 8), CF(spr_hid2, 1), CF(spr_wpar, 1), CF(scyc, 1), CF(snext, 1), CF(mtag, 1), CF(sr, 16), CF(tb_ofs, 1), CF(dec_tick, 1), CF(dec_base, 1), CF(gp_fill, 1), CF(gp_bursts, 1), CF(gp_buf, 1), CF(spr, 1024)
};
//--fp fast : how far off a lane may be
static u64 fp_tol = 2ull << 29;
//noflags : cr , xer , fpscr not compared (an event exit w/o strict flags , d15 : dead flags may be stale there)
static u32 diff(const snap& a, const snap& b, bool print, bool noflags = false)
{
	u32 n = 0;
	for (u32 i = 0; i < sizeof(cfields) / sizeof(cfields[0]); i++)
	{
		const cfield& f = cfields[i];
		if (noflags && (f.ofs == offsetof(gc_context, cr) || f.ofs == offsetof(gc_context, xer) || f.ofs == offsetof(gc_context, fpscr)))
			continue;
		for (u32 k = 0; k < f.n; k++)
		{
			u32 o = f.ofs + k * f.size;
			if (memcmp(a.ctx + o, b.ctx + o, f.size) == 0)
				continue;
			//(--fp fast : a single op whose operands a region knows to be singles runs as f32 , tier 1's as f64 : 2 ulp)
			if (jit_fp_fast && f.ofs == offsetof(gc_context, fpr))
			{
				u64 x, y;
				memcpy(&x, a.ctx + o, 8);
				memcpy(&y, b.ctx + o, 8);
				if ((x > y ? x - y : y - x) <= fp_tol)
					continue;
				//(fctiwz : the high word is undefined , a32_fsctiw's is all ones)
				u32 xh = (u32)(x >> 32), yh = (u32)(y >> 32);
				if ((u32)x == (u32)y && (xh == 0xFFF80000 || xh == 0xFFFFFFFF) && (yh == 0xFFF80000 || yh == 0xFFFFFFFF))
					continue;
			}
			if (print && n < 8)
			{
				u64 x = 0, y = 0;
				memcpy(&x, a.ctx + o, f.size > 8 ? 8 : f.size);
				memcpy(&y, b.ctx + o, f.size > 8 ? 8 : f.size);
				printf("    %s[%u] : interp %llX , irint %llX\n", f.name, k, (unsigned long long)x, (unsigned long long)y);
			}
			n++;
		}
	}
	for (u32 i = 0; i < FZ_WIN_SIZE; i += 4)
	{
		if (memcmp(a.win + i, b.win + i, 4) == 0)
			continue;
		if (print && n < 8)
			printf("    ram window +0x%X differs\n", i);
		n++;
	}
	return n;
}

//the interpreter's guest blocks (gekko_int.cpp) while scyc < lim
static void interp_to(u64 lim)
{
	gc_context* c = C();
	while (c->scyc < lim)
	{
		c->ileft = GISA_BLK_CAP;
		for (;;)
		{
			u32 op = g_fetch32(c->pc);
			if (op == I_B_SELF)
			{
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
	}
}

//coverage of the fuzz : exits by kind , phis , blocks
static u32 cov_ek[EK_COUNT], cov_phi, cov_blk, cov_run;

//s0 -> one region by irint (p) vs the interpreter to the same point , false on a difference
static bool run_cmp(const jit_profile& p, bool print, u32* ek_out = 0)
{
	put(s0);
	if (!compile(C()->pc, p))
		return false;
	cov_phi += ssa_st_last.phis - ssa_st_last.trivial;
	cov_blk += F.nb;
	cov_run++;
	u32 ek = irint_run(*X, F);
	if (ek < EK_COUNT)
		cov_ek[ek]++;
	if (ek_out)
		*ek_out = ek;
	u64 end = C()->scyc;
	take(s2);
	put(s0);
	interp_to(end < C()->snext ? end : C()->snext);
	take(s1);
	u32 d = diff(s1, s2, print, ek == EK_EVENT && !gdead_strict);
	put(s0);
	return d == 0;
}

//---- program generator ----
static u32 pool[gisa::GOP_COUNT];
static u32 npool;

static u32 set_fld(u32 w, u32 lo, u32 width, u32 v)
{
	u32 m = ((1u << width) - 1) << lo;
	return (w & ~m) | ((v << lo) & m);
}

//a straight line op : data r0-r26 , memory bases r28-r31 (+ r27 index)
static u32 gen_op()
{
	for (u32 t = 0; t < 64; t++)
	{
		u32 g = pool[fz_rnd() % npool];
		u32 w = fz_word(g);
		if (!w)
			continue;
		const gisa::op_desc& d = gisa::desc(g);
		bool mem = (d.flags & (gisa::F_LOAD | gisa::F_STORE | gisa::F_CACHE)) || d.mem;
		for (u32 i = 0; i < d.nopr; i++)
		{
			u32 k = d.opr[i].kind;
			if (k != gisa::K_rD && k != gisa::K_rS && k != gisa::K_rA && k != gisa::K_rA0 && k != gisa::K_rB)
				continue;
			u32 v = fz_rnd() % 8;//few registers : values cross blocks
			if (mem && (k == gisa::K_rA || k == gisa::K_rA0))
				v = 28 + fz_rnd() % 4;
			else if (mem && k == gisa::K_rB)
				v = 27;
			w = set_fld(w, d.opr[i].lo, 5, v);
		}
		//small displacements : update forms in loops stay in the window
		for (u32 i = 0; i < d.nopr; i++)
			if (d.opr[i].kind == gisa::K_d || d.opr[i].kind == gisa::K_d12)
				w = set_fld(w, d.opr[i].lo, gisa::fwidth(d.opr[i].kind), (fz_rnd() % 128) - 64);
		if (gisa::decode(w) == g)
			return w;
	}
	return 0x60000000;//nop
}

static u32 bc_w(u32 bo, u32 bi, s32 disp, u32 lk)
{
	return 0x40000000 | (bo << 21) | (bi << 16) | ((u32)disp & 0xFFFC) | lk;
}

//nb blocks , block i : some ops , then a terminator . loops are bdnz (ctr small at entry , events bound the rest)
static u32 gen_prog(u32* w)
{
	u32 nb = 2 + fz_rnd() % 7;
	u32 start[16], len[16];
	u32 n = 0;
	//layout first : lengths
	for (u32 b = 0; b < nb; b++)
	{
		len[b] = fz_rnd() % 6;
		start[b] = n;
		n += len[b] + 1;
	}
	for (u32 b = 0; b < nb; b++)
	{
		u32 a = start[b];
		for (u32 i = 0; i < len[b]; i++)
			w[a + i] = gen_op();
		u32 at = a + len[b];
		s32 here = (s32)at * 4;
		u32 r = fz_rnd() % 16;
		u32 tb = fz_rnd() % nb;
		s32 to = (s32)start[tb] * 4 - here;
		if (r < 5)
			w[at] = bc_w(16, 0, (s32)start[fz_rnd() % (b + 1)] * 4 - here, 0);//bdnz back (or to itself)
		else if (r < 9 && tb > b)
			w[at] = bc_w((fz_rnd() & 1) ? 12 : 4, fz_rnd() % 32, to, 0);//bt / bf forward
		else if (r < 10 && tb > b)
			w[at] = 0x48000000 | ((u32)to & 0x03FFFFFC);//b forward
		else if (r < 11)
			w[at] = bc_w(20, 0, to, 1);//bl (a call , leaves the region)
		else if (r < 12)
			w[at] = 0x4E800020;//blr
		else if (r < 13)
			w[at] = bc_w((fz_rnd() & 1) ? 12 : 4, fz_rnd() % 32, to, 0);//bt / bf anywhere (back edges w/o a counter)
		else
			w[at] = gen_op();//falls through
	}
	w[n++] = I_B_SELF;
	return n;
}

static void fz_prog_state()
{
	fz_state();
	gc_context* c = C();
	for (u32 i = 28; i < 32; i++)
		c->gpr[i] = FZ_WIN + 0x10000 + (fz_rnd() & 0x7FF0);
	c->gpr[27] = fz_rnd() & 0xFC;
	c->spr_ctr = 1 + fz_rnd() % 5;
	c->spr_lr = PC0 + 4 * (fz_rnd() % 16);
	c->pc = PC0;
	c->npc = PC0 + 4;
	c->snext = c->scyc + 8 + fz_rnd() % ((fz_rnd() & 1) ? 64 : 1500);
}

static u32 prog_fuzz(const jit_profile* const* profs, u32 np, u32 iters)
{
	static u32 w[256];
	u32 bad = 0, rep = 0;
	for (u32 it = 0; it < iters; it++)
	{
		fz_prog_state();
		u32 n = gen_prog(w);
		put_code(PC0, w, n);
		take(s0);
		for (u32 i = 0; i < np; i++)
		{
			if (run_cmp(*profs[i], false))
				continue;
			bad++;
			if (rep++ >= 3)
				continue;
			printf("  prog %s (it %u , snext +%llu) :", profs[i]->name, it, (unsigned long long)(C()->snext - C()->scyc));
			for (u32 k = 0; k < n; k++)
				printf(" %08X", w[k]);
			printf("\n");
			run_cmp(*profs[i], true);
			if (rep == 1)
			{
				put(s0);
				jit_dbg o = jit_debug;
				snprintf(jit_debug.dump, sizeof(jit_debug.dump), "lift,dce,ossa");
				compile(C()->pc, *profs[i]);
				jit_debug = o;
				put(s0);
			}
		}
	}
	return bad;
}

static void build_pool()
{
	npool = 0;
	for (u32 g = 0; g < gisa::GOP_COUNT; g++)
	{
		const gisa::op_desc& d = gisa::desc(g);
		if (!fz_safe(g) || (d.flags & (gisa::F_BRANCH | gisa::F_TRAP | gisa::F_PRIV)) || (d.mem & (gisa::MF_MULTI | gisa::MF_STR)))
			continue;
		pool[npool++] = g;
	}
}

//---- structural tests ----
#define ADDI(d, a, k) (0x38000000 | ((d) << 21) | ((a) << 16) | ((u32)(k) & 0xFFFF))
#define BDNZ(disp) bc_w(16, 0, disp, 0)

static void t_ssa_loop()
{
	//li r3,0 ; b loop ; loop: addi r3,r3,1 ; addi r5,r5,2 ; addi r7,r6,0 (r6 read only) ; bdnz loop ; b .
	static const u32 code[] = { ADDI(3, 0, 0), 0x48000004, ADDI(3, 3, 1), ADDI(5, 5, 2), ADDI(7, 6, 0), BDNZ(-12), I_B_SELF };
	put_code(PC0, code, 7);
	fz_state();
	C()->pc = PC0;
	C()->spr_ctr = 5;
	C()->snext = C()->scyc + 1000;
	take(s0);
	CHECK(compile(PC0, kFullNoOpt));
	CHECK((F.props & P_SSA) && F.b[0].gpc == 0 && !(F.b[0].fl & BF_GHEAD));
	u32 h = blk_of(F, PC0 + 8);
	CHECK(h != NIR_NOBLK && h != 0);
	//phis for r3 , r5 , ctr in the loop head , not for r6 (read only : trivial , the live in load)
	u32 nphi = count_op(F, OP_phi, h);
	CHECK(nphi == 3);
	CHECK(ssa_st_last.trivial >= 1 && ssa_st_last.livein >= 3);
	for (u32 i = blk_beg(F, h); i < blk_lim(F, h); i++)
	{
		const irn& n = F.n[F.seq[i]];
		if (n.op == OP_ld_slot)
			CHECK(false);//no reloads in the loop
		if (n.op == OP_phi)
			CHECK((F.aux[F.seq[i]] & SSA_PHI_HOME) && list_len(F, pool_idx(n.a[0])) == F.b[h].npred);
	}
	CHECK(run_cmp(kFullNoOpt, true));
	CHECK(run_cmp(kIrintFull, true));
	CHECK(run_cmp(kFullOssa, true));
	CHECK(run_cmp(kFullLOssa, true));
	CHECK(run_cmp(kSlotFull, true));
	CHECK(run_cmp(kIrint, true));
	//out of ssa : no phis , no cross block values (the validator ran) , the stores of the loop carried slots stay
	put(s0);
	CHECK(compile(PC0, kFullOssa));
	CHECK(!(F.props & P_SSA) && count_op(F, OP_phi) == 0);
	//an event mid loop : the loop head's gblk leaves w/ the values stored
	for (u32 k = 1; k < 16; k++)
	{
		put(s0);
		C()->snext = C()->scyc + k;
		take(s0);
		u32 ek;
		CHECK(run_cmp(kIrintFull, true, &ek));
		CHECK(run_cmp(kFullOssa, true));
	}
}

//the region entry is a loop head : phis of the preheader's live ins and the back edge
static void t_ssa_entry_loop()
{
	//loop: addi r3,r3,1 ; addi r4,r3,7 ; bdnz loop ; b .
	static const u32 code[] = { ADDI(3, 3, 1), ADDI(4, 3, 7), BDNZ(-8), I_B_SELF };
	put_code(PC0, code, 4);
	fz_state();
	C()->pc = PC0;
	C()->spr_ctr = 4;
	C()->snext = C()->scyc + 1000;
	take(s0);
	CHECK(compile(PC0, kIrintFull));
	u32 h = blk_of(F, PC0);
	CHECK(h != NIR_NOBLK && h != 0 && F.b[h].npred == 2 && count_op(F, OP_phi, h) == 2);
	CHECK(run_cmp(kIrintFull, true));
	CHECK(run_cmp(kFullOssa, true));
}

//helpers : after an interp'd op the block reads the context again ; a successor's read gets a load before the
//terminator
static void t_ssa_forget()
{
	//addi r3,r3,1 ; crand 0,1,2 ; addi r5,r3,1 ; bt 0 , +8 ; addi r6,r3,2 ; b .
	static const u32 code[] = { ADDI(3, 3, 1), 0x4C011202, ADDI(5, 3, 1), bc_w(12, 0, 8, 0), ADDI(6, 3, 2), I_B_SELF };
	put_code(PC0, code, 6);
	for (u32 k = 0; k < 8; k++)
	{
		fz_state();
		C()->pc = PC0;
		C()->snext = C()->scyc + 1000;
		take(s0);
		CHECK(run_cmp(kIrintFull, true));
		CHECK(run_cmp(kFullNoOpt, true));
		CHECK(run_cmp(kFullOssa, true));
		CHECK(run_cmp(kIrint, true));
	}
	//force the interp path for crand (the interp profile does every insn that way)
	lift_init();
	lift_fn* old = lift_table.f[gisa::GOP_crand];
	lift_table.f[gisa::GOP_crand] = 0;
	CHECK(compile(PC0, kFullNoOpt));
	CHECK(count_op(F, OP_interp) == 1);
	CHECK(run_cmp(kFullNoOpt, true));
	CHECK(run_cmp(kIrintFull, true));
	lift_table.f[gisa::GOP_crand] = old;
}

static void t_ctrack()
{
	//li r3,5 ; addi r3,r3,1 ; addi r4,r3,-6 ; b .
	static const u32 code[] = { ADDI(3, 0, 5), ADDI(3, 3, 1), ADDI(4, 3, -6), I_B_SELF };
	put_code(PC0, code, 4);
	fz_state();
	C()->pc = PC0;
	take(s0);
	memset(&pass_st, 0, sizeof(pass_st));
	CHECK(compile(PC0, kIrint));
	CHECK(count_op(F, OP_add) == 0);
	bool s3 = false, s4 = false;
	for (u32 i = 0; i < F.nseq; i++)
	{
		const irn& n = F.n[F.seq[i]];
		if (n.op == OP_st_slot && slot_of(n.a[0]) == s_gpr(3))
			s3 = okind(n.a[1]) == K_IMM && imm_val(n.a[1]) == 6;
		if (n.op == OP_st_slot && slot_of(n.a[0]) == s_gpr(4))
			s4 = okind(n.a[1]) == K_IMM && imm_val(n.a[1]) == 0;
	}
	CHECK(s3 && s4);
	CHECK(run_cmp(kIrint, true));
}

//seeds : r13 / r2 / so from the context , an entry guard , EK_PRECOND runs the block w/ the interpreter
static void t_seed()
{
	//addi r3,r13,8 ; addi r4,r2,-4 ; b .  (its own pc : it loses its seeds below)
	static const u32 code[] = { ADDI(3, 13, 8), ADDI(4, 2, -4), I_B_SELF };
	const u32 pcs = PC0 + 0x400;
	put_code(pcs, code, 3);
	fz_state();
	C()->pc = pcs;
	C()->gpr[13] = 0x80401234;
	C()->gpr[2] = 0x8;
	C()->snext = C()->scyc + 100000;
	take(s0);
	memset(&pass_st, 0, sizeof(pass_st));
	CHECK(compile(pcs, kIrint));
	CHECK(pass_st.seeds == 2 && pass_st.guards == 1);
	bool s3 = false;
	for (u32 i = 0; i < F.nseq; i++)
	{
		const irn& n = F.n[F.seq[i]];
		if (n.op == OP_st_slot && slot_of(n.a[0]) == s_gpr(3) && okind(n.a[1]) == K_VAL)
		{
			const irn& k = F.n[val_id(n.a[1])];
			s3 = k.op == OP_const && F.aux[val_id(n.a[1])] == 0x8040123C;
		}
	}
	CHECK(s3);
	CHECK(run_cmp(kIrint, true));
	//the guard fails : the interpreter runs the block , same result
	u64 gf = irint_rst.guard_fails;
	put(s0);
	C()->gpr[13] = 0x80405678;
	take(s0);
	static snap want;
	interp_to(C()->scyc + 1);
	take(want);
	put(s0);
	u32 ek = irint_run(*X, F);
	take(s2);
	CHECK(ek == EK_PRECOND && irint_rst.guard_fails == gf + 1 && diff(want, s2, true) == 0);
	//a few more : the pc loses its seeds
	put(s0);
	bool dropped = false;
	for (u32 i = 0; i < GUARD_MAXFAIL && !dropped; i++)
		dropped = ctrack_guard_failed(pcs);
	CHECK(dropped);
	memset(&pass_st, 0, sizeof(pass_st));
	CHECK(compile(pcs, kIrint));
	CHECK(pass_st.seeds == 0 && pass_st.guards == 0);
	CHECK(run_cmp(kIrint, true));
	//so == 0 folds cr0.so of a compare : cmpwi r3,0 ; b .  (so set : no seed)
	static const u32 cmp[] = { 0x2C030000, I_B_SELF };
	put_code(pcs + 0x100, cmp, 2);
	for (u32 so = 0; so < 2; so++)
	{
		put(s0);
		C()->pc = pcs + 0x100;
		C()->xer.so = (u8)so;
		take(s0);
		CHECK(run_cmp(kIrint, true));
		memset(&pass_st, 0, sizeof(pass_st));
		CHECK(compile(pcs + 0x100, kIrint));
		CHECK(so || lift_table.f[gisa::GOP_cmpi] == 0 || pass_st.seeds == 1);
		CHECK(!so || pass_st.seeds == 0);
	}
	//noseed
	ctrack_seed = false;
	memset(&pass_st, 0, sizeof(pass_st));
	put(s0);
	C()->pc = pcs + 0x100;
	CHECK(compile(pcs + 0x100, kIrint));
	CHECK(pass_st.seeds == 0);
	ctrack_seed = true;
	put(s0);
}

static void t_gdead()
{
	//addic. r3,r3,1 ; addic. r4,r4,1 ; b .
	static const u32 code[] = { 0x34630001, 0x34840001, I_B_SELF };
	put_code(PC0, code, 3);
	nfn f;
	f.ar = ar;
	rgn_form(f, PC0, kIrint, 0);
	const jit_pass* p = &P_gdead;
	p->run(f, kIrint);
	u32 a = f.seq[0], b = f.seq[1];
	CHECK((f.n[a].fl & NF_NORC) && (f.n[a].fl & NF_NOCA) && !(f.n[b].fl & (NF_NORC | NF_NOCA)));
	CHECK((f.dead[a] & 0xF0000000u) == 0xF0000000u && (f.dead[a] >> 32) == gisa::XS_CA && f.dead[b] == 0);
	//a trapping insn in between reads every flag
	static const u32 trap[] = { 0x34630001, 0x7C83026C, 0x34840001, I_B_SELF };//eciwx r4,r3,r0
	put_code(PC0, trap, 4);
	rgn_form(f, PC0, kIrint, 0);
	p->run(f, kIrint);
	CHECK(!(f.n[f.seq[0]].fl & (NF_NORC | NF_NOCA)));
	//a loop : the head's event check sees the continuation only (d15) , unless strict
	//loop: addic. r3,r3,1 ; bdnz loop ; addic. r4,r4,1 ; b .  -> cr0 / ca of the loop's addic. are read by nothing
	//but the exit . strict : live at the loop head (an event may be delivered there)
	static const u32 lp[] = { 0x34630001, BDNZ(-4), 0x34840001, I_B_SELF };
	put_code(PC0, lp, 4);
	rgn_form(f, PC0, kIrintFull, 0);
	p->run(f, kIrintFull);
	CHECK(f.nb == 2 && (f.n[f.seq[0]].fl & NF_NORC));
	gdead_strict = true;
	rgn_form(f, PC0, kIrintFull, 0);
	p->run(f, kIrintFull);
	CHECK(!(f.n[f.seq[0]].fl & NF_NORC));
	gdead_strict = false;
	fz_state();
	C()->pc = PC0;
	C()->spr_ctr = 3;
	C()->snext = C()->scyc + 100000;
	take(s0);
	CHECK(run_cmp(kIrintFull, true));
	CHECK(run_cmp(kIrint, true));
}

static void t_dce()
{
	//addi r3,r4,1 ; addi r3,r4,2 ; b .  : the first add is dead (r3 written twice , one store)
	static const u32 code[] = { ADDI(3, 4, 1), ADDI(3, 4, 2), I_B_SELF };
	put_code(PC0, code, 3);
	fz_state();
	C()->pc = PC0;
	take(s0);
	CHECK(compile(PC0, kIrintNoOpt));
	u32 na = count_op(F, OP_add);
	memset(&pass_st, 0, sizeof(pass_st));
	CHECK(compile(PC0, kIrint));
	CHECK(na == 2 && count_op(F, OP_add) == 1 && pass_st.dce >= 1 && (F.props & P_USES));
	u32 nst = 0;
	for (u32 i = 0; i < F.nseq; i++)
		if (F.n[F.seq[i]].op == OP_st_slot)
			nst++;
	CHECK(nst == 1);
	CHECK(run_cmp(kIrint, true));
}

//irint's time : per block charge , refunds on early exits , exact cycle for time observers mid block
static void t_time()
{
	//addi ; mftb r5 ; addi ; bt 2 , out ; addi ; mftb r6 ; b .   (bt leaves the region in the light profile)
	static const u32 code[] = { ADDI(3, 3, 1), 0x7CAC42E6, ADDI(3, 3, 1), bc_w(12, 2, 16, 0), ADDI(3, 3, 1), 0x7CCC42E6, I_B_SELF, I_B_SELF };
	put_code(PC0, code, 8);
	for (u32 k = 0; k < 6; k++)
	{
		fz_state();
		C()->pc = PC0;
		C()->snext = C()->scyc + 1 + k * 3;
		take(s0);
		CHECK(run_cmp(kIrint, true));
		CHECK(run_cmp(kIrintFull, true));
		CHECK(run_cmp(kIrintNoOpt, true));
		CHECK(run_cmp(kIrintInterp, true));
	}
	//dc : sched_next - the charged block end
	fz_state();
	C()->pc = PC0;
	C()->snext = C()->scyc + 1000;
	u64 t0 = C()->scyc;
	CHECK(compile(PC0, kIrintNoOpt));
	irint_run(*X, F);
	CHECK(C()->dc == (s32)(1000 - 4) && C()->scyc == t0 + 4);
}

//--cpu irint (full profile , the cache) vs the interpreter : events inside loops
static u32 ev_pc, ev_r3, ev_n;
static u64 ev_cyc;
static void ev_cb(u32 param, u32 late)
{
	ev_pc = C()->pc;
	ev_r3 = C()->gpr[3];
	ev_cyc = sched_now();
	ev_n++;
}
struct run_res
{
	u32 ev_pc, ev_r3, ev_n, r3, r4, r5, pc_end;
	u64 ev_cyc, cyc;
};
static run_res run_prog(cpu_if* core, const u32* code, u32 n, u64 at)
{
	cpu_if* old = cpu;
	cpu = core;
	gc_reset(0x80003100);
	put_code(0x80003100, code, n);
	static const u32 vec[] = { 0x38630064, 0x38630064, I_B_SELF };
	put_code(0x80000700, vec, 3);
	C()->gpr[3] = 0;
	C()->gpr[5] = 0;
	ev_pc = ev_r3 = ev_n = 0;
	ev_cyc = 0;
	sched_add(sched_now() + at, ev_cb, 0);
	sched_add(sched_now() + at * 3 + 7, ev_cb, 1);
	gc_set_test_mode(true, 100000);
	cpu->run();
	gc_set_test_mode(false, 0);
	run_res r = { ev_pc, ev_r3, ev_n, C()->gpr[3], C()->gpr[4], C()->gpr[5], C()->pc, ev_cyc, sched_now() };
	cpu = old;
	gc_reset(0x80003100);
	return r;
}

static void t_cpu_loops()
{
	cpu_if* ir = GetIrint();
	//w/ ngc_unit --cpu irint it is the running core already
	bool own = cpu != ir;
	CHECK(!own || ir->init());
	//li r4,30 ; mtctr r4 ; loop: addi r3,r3,1 ; addi r5,r5,3 ; bdnz loop ; li r4,9 ; loop2: addi r3,r3,2 ; addic. r4,r4,-1 ;
	//bne loop2 ; tw ; b .
	static const u32 code[] = { ADDI(4, 0, 30), 0x7C8903A6, ADDI(3, 3, 1), ADDI(5, 5, 3), BDNZ(-8), ADDI(4, 0, 9), ADDI(3, 3, 2), 0x3484FFFF, 0x4082FFF8, 0x7FE00008, I_B_SELF };
	const jit_profile* profs[] = { &kIrintFull, &kIrint, &kFullOssa };
	for (u32 pi = 0; pi < 3; pi++)
	{
		irint_set_profile(profs[pi]);
		for (u64 at = 1; at < 160; at += 7)
		{
			run_res a = run_prog(GetInterpreter(), code, 11, at), b = run_prog(ir, code, 11, at);
			bool s = a.ev_pc == b.ev_pc && a.ev_r3 == b.ev_r3 && a.ev_n == b.ev_n && a.r3 == b.r3 && a.r4 == b.r4 && a.r5 == b.r5 && a.pc_end == b.pc_end && a.ev_cyc == b.ev_cyc && a.cyc == b.cyc;
			CHECK(s);
			if (!s)
				printf("  %s at %llu : interp ev %08X r3 %u n %u , end r3 %u r5 %u pc %08X cyc %llu ; irint ev %08X r3 %u n %u , end r3 %u r5 %u pc %08X cyc %llu\n", profs[pi]->name, (unsigned long long)at, a.ev_pc, a.ev_r3, a.ev_n, a.r3, a.r5, a.pc_end, (unsigned long long)a.cyc, b.ev_pc, b.ev_r3, b.ev_n, b.r3, b.r5, b.pc_end, (unsigned long long)b.cyc);
		}
	}
	irint_set_profile(0);
	if (own)
		ir->term();
}

static int t_jit_ssa()
{
	fails = 0;
	if (!ar)
		ar = nir_arena_new();
	if (!X)
		X = irx_new();
	lift_init();
	jit_debug_env();
	build_pool();
	t_ssa_loop();
	t_ssa_entry_loop();
	t_ssa_forget();
	t_ctrack();
	t_seed();
	t_gdead();
	t_dce();
	t_time();
	gc_reset(0x80003100);
	t_cpu_loops();
	//the multi block fuzz , every profile
	static const jit_profile* const profs[] = { &kIrintNoOpt, &kIrint, &kIrintInterp, &kIrintFull, &kFullNoOpt, &kFullOssa, &kFullLOssa, &kSlot, &kSlotFull };
	u32 np = sizeof(profs) / sizeof(profs[0]);
	u32 bad = prog_fuzz(profs, np, 1500);
	//strict flags and no seeds : the other pass variants
	gdead_strict = true;
	ctrack_seed = false;
	bad += prog_fuzz(profs, np, 300);
	gdead_strict = false;
	ctrack_seed = true;
	printf("jit_ssa : %u ops in the program pool , %u runs , %u blocks , %u phis , exits fixed %u cond %u call %u ind %u ret %u exc %u event %u , %u mismatches\n", npool, cov_run, cov_blk, cov_phi, cov_ek[EK_FIXED], cov_ek[EK_COND], cov_ek[EK_CALL], cov_ek[EK_IND], cov_ek[EK_RET], cov_ek[EK_EXC], cov_ek[EK_EVENT], bad);
	fails += bad;
	gc_reset(0x80003100);
	return fails;
}
UNIT_TEST(jit_ssa, t_jit_ssa);

//---- jit_region : tier 2 (kJitA32Rgn , pins.h) ----
//the same random programs as regions of the a32 back end . every host : lowered w/ the validators after every pass (pins
//and ra_validate's pin checks) and emitted . where translated code runs (A32) : one region (its loops , side exits ,
//events at any of its block heads) from the state against the interpreter up to the same cycle (--fp exact) , against
//tier 1's blocks w/ --fp fast (the fpr lanes are pinned then , and the interpreter isn't bit exact to it)
bool a32_emit_t(nfn& f, rt_bld& b, u32 tmode);

static bool rg_lower(bool print)
{
	static rt_bld B;
	static u8 code[512 * 1024];
	nfn* f = 0;
	bool ok = jit_lower(kJitA32Rgn, C()->pc, 0, &f, err, sizeof(err));
	if (ok)
	{
		memset(&B, 0, sizeof(B));
		cb_init(B.cb, code, sizeof(code), 0x10000000);
		B.f = f;
		ok = a32_emit_t(*f, B, 1) && !B.cb.oflow;
		if (!ok)
			snprintf(err, sizeof(err), "emit : %s", f->fail ? nir_fail_msg(*f) : "?");
	}
	if (!ok && print)
		printf("  jit_region : %s\n", err);
	return ok;
}

static void set_fpr(u32 r, f64 d)
{
	memcpy(&C()->fpr[r].ps0, &d, 8);
	memcpy(&C()->fpr[r].ps1, &d, 8);
}
#if NGC_JIT_A32
static u32 rg_ev, rg_done, rg_stale;
//tier 1 blocks while scyc < lim
static bool tier1_to(u64 lim)
{
	gc_context* c = C();
	//(no way on : an entry guard failed , compiled again for the state it is)
	for (u64 was = 0; c->scyc < lim;)
	{
		if (g_fetch32(c->pc) == I_B_SELF)
		{
			c->npc = c->pc;
			c->scyc += 1;
			continue;
		}
		if ((was == c->scyc || !rt_ran(c->pc, c->mtag)) && !jit_compile(kJitA32, c->pc, 0, err, sizeof(err)))
			return false;
		was = c->scyc;
		u32 ek = 0, why = rt_step(&ek);
		if (why == RT_TIME)
			break;
		if (why != RT_DONE && why != RT_EXIT)
			return false;
	}
	return true;
}
//s1 , s2 at an event (or where the runs stop) : what differs has to be written again before it is read , both go on to the
//program's end and are the same there . one that doesn't get there : what neither wrote is left out
static u32 later(bool fast, bool print)
{
	static snap a, b;
	u32 d = diff(s1, s2, false, true);
	u64 end = ((gc_context*)s1.ctx)->scyc;
	bool over = true;
	a = s1;
	b = s2;
	for (u32 k = 0; k < 2; k++)
	{
		put(k ? a : b);
		C()->snext = end + 100000;
		interp_to(end + 1024);
		over &= g_fetch32(C()->pc) == I_B_SELF;
		take(k ? s1 : s2);
	}
	gc_context *x = (gc_context*)s1.ctx, *y = (gc_context*)s2.ctx, *xa = (gc_context*)a.ctx, *ya = (gc_context*)b.ctx;
	if (!over)
	{
		for (u32 r = 0; r < 32; r++)
			if (x->gpr[r] == xa->gpr[r] && y->gpr[r] == ya->gpr[r])
				y->gpr[r] = x->gpr[r];
		if (x->spr_lr == xa->spr_lr && y->spr_lr == ya->spr_lr)
			y->spr_lr = x->spr_lr;
		if (x->spr_ctr == xa->spr_ctr && y->spr_ctr == ya->spr_ctr)
			y->spr_ctr = x->spr_ctr;
		for (u32 r = 0; r < 64; r++)
		{
			u64 *p = (u64*)x->fpr + r, *q = (u64*)y->fpr + r;
			if (*p == ((u64*)xa->fpr)[r] && *q == ((u64*)ya->fpr)[r])
				*q = *p;
		}
	}
	rg_stale += d != 0;
	return diff(s1, s2, print, fast || !over);
}
//ran : its blocks ran on their own before (what they hit is hinted , P_cse's loads)
static bool rg_run(bool fast, bool ran, bool print)
{
	put(s0);
	rt_flush();
	if (ran)
	{
		C()->snext = C()->scyc + 100000;
		tier1_to(C()->scyc + 400);//(or up to where there is no code)
		put(s0);
	}
	if (!jit_compile(kJitA32Rgn, C()->pc, ran ? RF_RAN : 0, err, sizeof(err)))
	{
		if (print)
			printf("  jit_region : %s\n", err);
		return false;
	}
	u32 ek = 0, why = rt_step(&ek);
	if (why == RT_TIME)
		rg_ev++;
	else if (why == RT_DONE || why == RT_EXIT)
		rg_done++;
	else
	{
		if (print)
			printf("  jit_region : rt_step %u\n", why);
		return false;
	}
	u64 end = C()->scyc;
	take(s2);
	put(s0);
	rt_flush();
	//(the region may have gone on past the event , --cycle-checks reduced : up to where it stopped)
	const u64 sn = C()->snext;
	if (end > sn)
		C()->snext = end;
	if (!fast)
		interp_to(end);
	else if (!tier1_to(end))
	{
		if (print)
			printf("  jit_region : tier 1 : %s\n", err);
		return false;
	}
	if (C()->snext == end)
		C()->snext = sn;
	take(s1);
	//(fast : nor at an alignment exception)
	const bool ev = why == RT_TIME && !gdead_strict;
	u32 d = ev ? later(fast, print) : diff(s1, s2, print, !gdead_strict && fast);
	put(s0);
	return d == 0;
}
//the program to its end (or 400 cycles) in regions w/ an event every few cycles , each goes on from the context , against
//tier 1 w/o events
static bool rg_chain(bool fast, bool print)
{
	put(s0);
	rt_flush();
	gc_context* c = C();
	u64 lim = c->scyc + 400;
	u32 k = 1 + fz_rnd() % 23;
	c->snext = c->scyc + k;
	for (u64 was = 0; c->scyc < lim && mem_ram_pa(c->pc, 4) != 0xFFFFFFFF && g_fetch32(c->pc) != I_B_SELF;)
	{
		if ((was == c->scyc || !rt_ran(c->pc, c->mtag)) && !jit_compile(kJitA32Rgn, c->pc, 0, err, sizeof(err)))
			return false;
		was = c->scyc;
		u32 ek = 0, why = rt_step(&ek);
		if (why == RT_TIME)
			c->snext = c->scyc + k;
		else if (why != RT_DONE && why != RT_EXIT)
			return false;
	}
	u64 end = c->scyc;
	take(s2);
	put(s0);
	rt_flush();
	c->snext = end + 100000;
	if (!fast)
		interp_to(end);
	else if (!tier1_to(end))
		return false;
	c->snext = ((gc_context*)s2.ctx)->snext;
	take(s1);
	bool ok = (gdead_strict ? diff(s1, s2, print) : later(fast, print)) == 0;
	if (!ok && print)
		printf("  chain , an event every %u\n", k);
	put(s0);
	return ok;
}

//---- what the fuzz seldom hits ----
//code from the state of a fresh program (set) in regions , an event every ev cycles (0 : none) , up to its b .
static bool rg_go(const jit_target& t, u32 rfl, u32 ev)
{
	gc_context* c = C();
	for (u32 i = 0; i < 2000 && g_fetch32(c->pc) != I_B_SELF; i++)
	{
		c->snext = c->scyc + (ev ? ev : 100000);
		jblock* b = rt_lookup(c->pc, c->mtag);
		if ((!b || b->rgn != (t.prof == kJitA32Rgn.prof)) && !jit_compile(t, c->pc, rfl, err, sizeof(err)))
			return false;
		u32 ek = 0, why = rt_step(&ek);
		if (why != RT_TIME && why != RT_DONE && why != RT_EXIT)
			return false;
	}
	return g_fetch32(c->pc) == I_B_SELF;
}
static u64 fpr_bits(u32 r, u32 l)
{
	u64 v;
	memcpy(&v, l ? &C()->fpr[r].ps1 : &C()->fpr[r].ps0, 8);
	return v;
}
static void set_cr1(bool eq)
{
	memset(&C()->cr[1], 0, sizeof(C()->cr[1]));
	C()->cr[1].bit2 = eq;
}
static void rg_begin(const u32* w, u32 n)
{
	fz_prog_state();
	C()->fpscr = 0;
	put_code(PC0, w, n);
	rt_flush();
	hint_clear();
}
//f32 pins and events : words that look like anything , steps of an ulp , lanes some way doesn't write
static void rg_f32_ev()
{
	//loop: lfs f1,0(r3) ; addi r3,r3,4 ; beq cr1,+8 ; addi r5,r5,1 ; stfs f1,0(r4) ; addi r4,r4,4 ; bdnz loop ; b .
	static const u32 copy[] = { 0xC0230000, 0x38630004, bc_w(12, 6, 8, 0), 0x38A50001, 0xD0240000, 0x38840004, bc_w(16, 0, -24, 0), I_B_SELF };
	//(a signalling nan goes through a vcvt between blocks , --fp fast quiets it)
	static const u32 v[4][8] = { { 0x11223344, 0xFFFFFF00, 0x3F800000, 0xFFFFFF00, 0xFFC000FF, 0x40000000, 0, 0xFFFFFF00 },
	                             { 1, 0, 1, 0, 1, 0, 1, 0 },
	                             { 0x3F800000, 0x3F800001, 0x3F800002, 0x3F800001, 0x4B000000, 0x4B000001, 0x4B000002, 0x4B000003 },
	                             { 0x7F800000, 0xFF800000, 0x7F7FFFFF, 0x80000000, 0x7FC00000, 0x80000001, 0x007FFFFF, 0 } };
	static const f32 f1[4] = { 7, 1.4e-45f, 1, 3e38f };
	const u32 S = FZ_WIN + 0x100, D = FZ_WIN + 0x1000;
	u32 bad = 0;
	for (u32 k = 0; k < 4; k++)
		for (u32 ev = 1; ev < 40; ev++)
			for (u32 rgn = 0; rgn < 2; rgn++)
			{
				rg_begin(copy, 8);
				C()->gpr[3] = S;
				C()->gpr[4] = D;
				C()->spr_ctr = 8;
				set_cr1(ev & 1);
				set_fpr(1, f1[k]);
				for (u32 i = 0; i < 8; i++)
					g_w32((S & 0x01FFFFFF) + 4 * i, v[k][i]);
				CHECK(rg_go(rgn ? kJitA32Rgn : kJitA32, 0, ev));
				for (u32 i = 0; i < 8; i++)
					bad += g_r32((D & 0x01FFFFFF) + 4 * i) != v[k][i];
			}
	CHECK(bad == 0);
	//loop: ps_add f1,f1,f2 ; bdnz loop ; b .
	static const u32 cnt[] = { 0x1021102A, bc_w(16, 0, -4, 0), I_B_SELF };
	for (u32 ev = 0; ev < 8; ev++)
	{
		rg_begin(cnt, 3);
		set_fpr(1, 8388608.0);
		set_fpr(2, 1.0);
		C()->spr_ctr = 100;
		CHECK(rg_go(kJitA32Rgn, 0, ev));
		f64 w = 8388708.0;
		u64 x;
		memcpy(&x, &w, 8);
		CHECK(C()->spr_ctr == 0 && fpr_bits(1, 0) == x && fpr_bits(1, 1) == x);
	}
	//a double the region may leave alone stays one : loop: beq cr1,+8 ; fadds f1,f2,f2 ; addi r3,r3,1 ; bdnz loop ; b .
	static const u32 part[] = { bc_w(12, 6, 8, 0), 0xEC22102A, 0x38630001, bc_w(16, 0, -12, 0), I_B_SELF };
	for (u32 ev = 0; ev < 16; ev++)
	{
		rg_begin(part, 5);
		f64 d = 1.0 / 3, two = 2;
		bool skip = ev & 1;
		set_fpr(1, d);
		set_fpr(2, 1.0);
		set_cr1(skip);
		C()->spr_ctr = 6;
		CHECK(rg_go(kJitA32Rgn, 0, ev / 2));
		u64 x;
		memcpy(&x, skip ? &d : &two, 8);
		CHECK(fpr_bits(1, 0) == x && fpr_bits(1, 1) == x);
	}
}
//an unaligned lmw between two pipe writes raises w/ the pins' values in the context
static void rg_al4g()
{
	//loop: addi r5,r5,1 ; stw r6,0(r4) ; lmw r31,0(r3) ; stw r6,0(r4) ; add r3,r3,r7 ; bdnz loop ; b .
	static const u32 code[] = { 0x38A50001, 0x90C40000, 0xBBE30000, 0x90C40000, 0x7C633A14, bc_w(16, 0, -20, 0), I_B_SELF };
	static const u32 self = I_B_SELF;
	bool was = gc_cfg.gx_relaxed;
	gc_context* c = C();
	for (u32 k = 0; k < 2; k++)
	{
		gc_cfg.gx_relaxed = k;
		rg_begin(code, 7);
		u32 v600 = g_fetch32(0x80000600);
		put_code(0x80000600, &self, 1);
		c->gpr[3] = FZ_WIN + 0x100;
		c->gpr[7] = 5;
		c->gpr[4] = 0xCC008000;
		c->gpr[5] = 100;
		c->spr_ctr = 6;
		c->msr &= ~0x40u;
		c->snext = c->scyc + 100000;
		c->gp_fill = 0;
		c->pi.fifo_base = c->pi.fifo_wptr = 0x500000;
		c->pi.fifo_end = 0x500FE0;
		hint_bump(PC0 + 4, HINT_GP);
		hint_bump(PC0 + 12, HINT_GP);
		CHECK(jit_compile(kJitA32Rgn, PC0, 0, err, sizeof(err)));
		u32 ek = 0;
		rt_step(&ek);
		CHECK(c->gpr[5] == 102 && c->gpr[3] == FZ_WIN + 0x105 && c->spr_srr0 == PC0 + 8 && c->gp_fill == 12);
		put_code(0x80000600, &v600, 1);
		c->gp_fill = 0;
	}
	gc_cfg.gx_relaxed = was;
}
//--cycle-checks : the region's head , a loop's and the b . look for events , the ways forward don't . the same time either way
static void rg_gchk()
{
	//loop: beq cr1,+8 ; addi r3,r3,1 ; addi r5,r5,1 ; bdnz loop ; b .
	static const u32 code[] = { bc_w(12, 6, 8, 0), 0x38630001, 0x38A50001, bc_w(16, 0, -12, 0), I_B_SELF };
	const bool was = jit_cycle_full;
	gc_context* c = C();
	u64 cyc[2] = {};
	for (u32 ev = 0; ev < 12; ev++)
		for (u32 k = 0; k < 2; k++)
		{
			jit_cycle_full = k;
			rg_begin(code, 5);
			set_cr1(ev & 1);
			c->spr_ctr = 40;
			c->gpr[3] = c->gpr[5] = 0;
			const u64 t = c->scyc;
			const u32 h = pass_st.heads, un = pass_st.unchecked;
			CHECK(jit_compile(kJitA32Rgn, PC0, 0, err, sizeof(err)));
			const u32 dh = pass_st.heads - h, du = pass_st.unchecked - un;
			CHECK(k ? !dh && !du : dh > 2 && du == dh - 2);
			CHECK(rg_go(kJitA32Rgn, 0, ev / 2));
			CHECK(c->gpr[3] == (ev & 1 ? 0u : 40u) && c->gpr[5] == 40 && !c->spr_ctr);
			cyc[k] = c->scyc - t;
			CHECK(!k || ev / 2 || cyc[0] == cyc[1]);
		}
	jit_cycle_full = was;
}
//loads P_cse must not answer : a register on a way that never ran , ram a gather pipe store wrote after all
static void rg_cse_io()
{
	//loop: beq cr1,+12 ; stw r5,0(r6) ; lwz r7,0(r6) ; addi r3,r3,1 ; bdnz loop ; b . (pi intsr : a write clears)
	static const u32 io[] = { bc_w(12, 6, 12, 0), 0x90A60000, 0x80E60000, 0x38630001, bc_w(16, 0, -16, 0), I_B_SELF };
	gc_context* c = C();
	u32 r[2];
	for (u32 k = 0; k < 2; k++)
	{
		rg_begin(io, 6);
		set_cr1(true);
		c->spr_ctr = 2;
		CHECK(rg_go(kJitA32, 0, 0));//the way around it
		c->pc = PC0;
		set_cr1(false);
		c->spr_ctr = 1;
		c->gpr[6] = 0xCC003000;
		c->gpr[5] = 0x3FFF;
		if (k)
		{
			//(only what ran is in the table : the side block never did)
			CHECK(rt_ran(PC0, c->mtag) && !rt_ran(PC0 + 4, c->mtag));
			CHECK(jit_compile(kJitA32Rgn, PC0, RF_RAN, err, sizeof(err)));
		}
		CHECK(rg_go(k ? kJitA32Rgn : kJitA32, RF_RAN * k, 0));
		r[k] = c->gpr[7];
	}
	CHECK(r[1] == r[0]);
	//lwz r3,0(r28) ; stw r4,0(r29) ; lwz r5,0(r28) ; b .
	static const u32 gp[] = { 0x807C0000, 0x909D0000, 0x80BC0000, I_B_SELF };
	rg_begin(gp, 4);
	c->gpr[28] = c->gpr[29] = FZ_WIN + 0x40;
	c->gpr[4] = 0x22222222;
	g_w32((FZ_WIN + 0x40) & 0x01FFFFFF, 0x11111111);
	hint_bump(PC0 + 4, HINT_GP);
	hint_bump(PC0 + 4, HINT_SLOWMEM);
	CHECK(rg_go(kJitA32Rgn, RF_RAN, 0));
	CHECK(c->gpr[3] == 0x11111111 && c->gpr[5] == 0x22222222);
}
//accesses of all sizes to the same few bytes
static u32 rg_overlap(u32 iters)
{
	static const u32 op[] = { 32, 32, 36, 36, 34, 38, 40, 44, 48, 52, 50, 54 };//lwz stw lbz stb lhz sth lfs stfs lfd stfd
	u32 w[20], bad = 0;
	u64 m0 = cse_st.mem;
	for (u32 it = 0; it < iters; it++)
	{
		fz_prog_state();
		C()->fpscr = 0;
		C()->snext = C()->scyc + 100000;
		C()->gpr[28] = FZ_WIN + 0x40;
		C()->gpr[29] = FZ_WIN + 0x40 + 4 * (fz_rnd() % 4);
		for (u32 i = 0; i < 6; i++)//(no nans : an lfs quiets them)
			g_w32(((FZ_WIN + 0x40) & 0x01FFFFFF) + 4 * i, 0x40000000 | (fz_rnd() & 0x00FFFFFF));
		for (u32 i = 0; i < 4; i++)
			set_fpr(i, (f64)(s32)fz_rnd());
		u32 n = 0, k = 4 + fz_rnd() % 12;
		while (n < k)
		{
			u32 o = op[fz_rnd() % 12], b = fz_rnd() % 8 ? 28 : 29, d = fz_rnd() % 4 ? 4 * (fz_rnd() % 4) : fz_rnd() % 16;
			w[n++] = o << 26 | (o >= 48 ? fz_rnd() % 4 : fz_rnd() % 8) << 21 | b << 16 | d;
		}
		w[n++] = I_B_SELF;
		put_code(PC0, w, n);
		take(s0);
		hint_clear();
		if (rg_run(true, true, bad < 3))
			continue;
		if (bad++ < 3)
		{
			printf("  jit_region overlap :");
			for (u32 i = 0; i < n; i++)
				printf(" %08X", w[i]);
			printf("\n");
		}
	}
	CHECK(cse_st.mem > m0);
	return bad;
}
//--jit-alias-guard : loads off two pointers , stores to a constant place and off a third , apart and over each other by any
//number of bytes . a guard that fails leaves w/ nothing done , the region after it has none
static u32 rg_guard(u32 iters)
{
	u32 w[40], bad = 0, held = 0, failed = 0;
	bool was = jit_alias_guard;
	const u32 T = FZ_WIN + 0x400, HI = (T + 0x8000) >> 16;
	u64 g0 = cse_st.guards;
	for (u32 it = 0; it < iters; it++)
	{
		fz_prog_state();
		C()->fpscr = 0;
		C()->snext = C()->scyc + 100000;
		//apart , touching , over each other , the same place through the other segment
		for (u32 k = 28; k < 31; k++)
		{
			C()->gpr[k] = T + (fz_rnd() % 2 ? 0x200 * (k - 26) : 4 * (fz_rnd() % 33) - 64);
			if (fz_rnd() % 8 == 0)
				C()->gpr[k] ^= 0x40000000;
		}
		for (u32 i = 0; i < 0x300; i++)//(no nans : an lfs quiets them)
			g_w32((T & 0x01FFFFFF) - 0x100 + 4 * i, 0x40000000 | (fz_rnd() & 0x00FFFFFF));
		for (u32 i = 0; i < 4; i++)
			set_fpr(i, (f64)(s32)fz_rnd());
		u32 n = 0, k = 20 + fz_rnd() % 19;
		w[n++] = 0x3C000000 | 9 << 21 | HI;//lis r9
		//r10 : r30 through the stack , the others' places are at offsets of it r30 itself never has
		C()->gpr[1] = T + 0x700;
		const bool sp = fz_rnd() % 3 == 0;
		if (sp)
		{
			w[n++] = 36u << 26 | 30 << 21 | 1 << 16;
			w[n++] = 32u << 26 | 10 << 21 | 1 << 16;
			k += 2;
		}
		while (n < k)
		{
			static const u32 ld[] = { 32, 48, 48, 48, 48, 32, 48, 50, 40, 34 }, sto[] = { 36, 52, 52, 54, 44, 38 };
			bool st = fz_rnd() % 4 == 0;
			u32 o = st ? sto[fz_rnd() % 6] : ld[fz_rnd() % 10], d = 4 * (fz_rnd() % (st ? 8 : 4));
			u32 b = st ? (fz_rnd() % 3 ? 9 : 30) : 28 + fz_rnd() % 2;
			if (b == 9)
				d = (d + T - (HI << 16)) & 0xFFFF;
			else if (b == 30 && sp && fz_rnd() % 2)
			{
				b = 10;
				d = (d - 0x200 * (1 + fz_rnd() % 2)) & 0xFFFF;
			}
			w[n++] = o << 26 | (o >= 48 ? fz_rnd() % 4 : fz_rnd() % 8) << 21 | b << 16 | d;
		}
		w[n++] = I_B_SELF;
		put_code(PC0, w, n);
		take(s0);
		hint_clear();
		rt_flush();
		u64 end = C()->scyc + n - 1;
		jit_alias_guard = false;
		bool ok = tier1_to(end);
		take(s1);
		put(s0);
		rt_flush();
		jit_alias_guard = true;
		u64 g = cse_st.guards;
		ok = ok && jit_compile(kJitA32Rgn, PC0, RF_RAN, err, sizeof(err));
		g = cse_st.guards - g;
		u32 ek = 0, why = ok ? rt_step(&ek) : 0;
		if (ok && why == RT_EXIT && ek == EK_PRECOND)
		{
			C()->npc = ((gc_context*)s0.ctx)->npc;//(any way out sets it)
			take(s2);
			ok = g && !diff(s0, s2, bad < 3, false) && cse_guard_failed(PC0) && !cse_guard_failed(PC0);
			rt_flush();
			g = cse_st.guards;
			ok = ok && jit_compile(kJitA32Rgn, PC0, RF_RAN, err, sizeof(err)) && g == cse_st.guards;
			why = ok ? rt_step(&ek) : 0;
			ok = ok && !(why == RT_EXIT && ek == EK_PRECOND);
			failed++;
		}
		else
			held += g != 0;
		if (ok)
		{
			interp_to(end);
			take(s2);
			ok = !diff(s1, s2, bad < 3, false);
		}
		put(s0);
		if (ok)
			continue;
		if (bad++ < 3)
		{
			printf("  jit_region guard (r28 %08X r29 %08X r30 %08X , step %u %u) :", C()->gpr[28], C()->gpr[29], C()->gpr[30], why, ek);
			for (u32 i = 0; i < n; i++)
				printf(" %08X", w[i]);
			printf("\n");
		}
	}
	jit_alias_guard = was;
	printf("  jit_region guard : %u held , %u failed , %llu ranges , %u mismatches\n", held, failed, (unsigned long long)(cse_st.guards - g0), bad);
	CHECK(held > iters / 20 && failed > iters / 60);
	return bad;
}
//--jit-alias-guard : a pointer that comes back from a stack slot : its accesses aren't in the range the guard looked at
static void rg_guard_spill()
{
	const u32 T = FZ_WIN + 0x400;
#define DF(o, d, a, i) ((o) << 26 | (d) << 21 | (a) << 16 | ((i) & 0xFFFF))
	const u32 w[] = {
		DF(36u, 30, 1, 0), DF(32u, 10, 1, 0),//stw r30,0(r1) ; lwz r10,0(r1)
		DF(32u, 3, 28, 0), DF(32u, 4, 28, 4), DF(32u, 5, 28, 8), DF(32u, 6, 28, 12),
		DF(36u, 7, 30, 0),//stw r7,0(r30)
		DF(32u, 11, 28, 0), DF(32u, 12, 28, 4), DF(32u, 13, 28, 8), DF(32u, 14, 28, 12),
		DF(36u, 7, 10, 0x100),//stw r7,100(r10) = 0(r28)
		DF(32u, 15, 28, 0),//lwz r15,0(r28) : r7
		I_B_SELF
	};
	const u32 n = sizeof(w) / 4;
	bool was = jit_alias_guard;
	for (u32 on = 0; on < 2; on++)
	{
		fz_prog_state();
		C()->snext = C()->scyc + 100000;
		C()->gpr[1] = T + 0x400;
		C()->gpr[30] = T;
		C()->gpr[28] = T + 0x100;
		C()->gpr[7] = 0x12345678;
		put_code(PC0, w, n);
		hint_clear();
		rt_flush();
		jit_alias_guard = on;
		u64 g = cse_st.guards;
		CHECK(jit_compile(kJitA32Rgn, PC0, RF_RAN, err, sizeof(err)));
		u32 ek = 0, why = rt_step(&ek);
		printf("  guard_spill : on %u , guards %u , why %u ek %u , r15 %08X (want 12345678)\n", on, (u32)(cse_st.guards - g), why, ek, C()->gpr[15]);
		CHECK(C()->gpr[15] == 0x12345678);
	}
	jit_alias_guard = was;
}
//a way out to no ram isn't looked at , the region is made
static void rg_noram()
{
	//loop: addi r3,r3,1 ; beqa cr1,0xFFFFFF00 ; bdnz loop ; b .
	static const u32 code[] = { 0x38630001, bc_w(12, 6, -256, 0) | 2, bc_w(16, 0, -8, 0), I_B_SELF };
	rg_begin(code, 4);
	set_cr1(false);
	C()->spr_ctr = 5;
	C()->gpr[3] = 0;
	CHECK(jit_compile(kJitA32Rgn, PC0, 0, err, sizeof(err)));
	CHECK(rg_go(kJitA32Rgn, 0, 0) && C()->gpr[3] == 5);
}
//code the interpreter writes back is looked at too (icfi doesn't)
static void rg_dcst()
{
	static const u32 code[] = { 0x38630001, I_B_SELF };
	static const u32 op[] = { 0x7C00E06C, 0x7C00E0AC };//dcbst , dcbf 0,r28
	u32 smc = jit_smc;
	cpu_if *was = cpu, x = *GetJit();
	x.inval = [](u32 pa, u32 len) { rt_inval(pa, len); };
	jit_smc = SMC_FLUSH;
	cpu = &x;
	for (u32 k = 0; k < 2; k++)
	{
		rg_begin(code, 2);
		CHECK(rg_go(kJitA32, 0, 0) && rt_lookup(PC0, C()->mtag));
		g_w32(PC0 & 0x01FFFFFF, 0x38630002);
		C()->gpr[28] = PC0;
		cpu_op_table[gisa::decode(op[k])](op[k]);
		CHECK(!rt_lookup(PC0, C()->mtag));
	}
	jit_smc = smc;
	cpu = was;
}
//a region's code changed past its entry's block : rt_inval drops it
static void rg_smc()
{
	//loop: addi r3,r3,1 ; bt 2 , +16 ; addi r4,r4,1 ; bdnz loop ; b . ; nop ; nop ; addi r5,r5,1 ; b loop
	static const u32 code[] = { 0x38630001, 0x41820020, 0x38840001, 0x4200FFF4, I_B_SELF, 0x60000000, 0x60000000, 0x60000000, 0x60000000, 0x38A50001, 0x4BFFFFD8 };
	fz_prog_state();
	put_code(PC0, code, 11);
	rt_flush();
	CHECK(jit_compile(kJitA32Rgn, PC0, 0, err, sizeof(err)));
	jblock* b = rt_lookup(PC0, C()->mtag);
	CHECK(b && b->rgn && b->ng >= 6);
	rt_inval(PC0 & 0x01FFFFFF, 44);
	CHECK(rt_lookup(PC0, C()->mtag) == b);
	g_w32((PC0 & 0x01FFFFFF) + 9 * 4, 0x38A50002);
	rt_inval((PC0 & 0x01FFFFFF) + 9 * 4, 4);
	CHECK(rt_lookup(PC0, C()->mtag) == 0 && b && b->dead);
	rt_flush();
}
#endif

//a loop in a loop (r8 , ctr) w/ an if in it . r10 and r11 are constants all along
static u32 gen_nest(u32* w)
{
	u32 n = 0, mix = 1 << (fz_rnd() % 5);//(an op the interpreter runs has everything loaded again)
#define OPS(k) for (u32 i = fz_rnd() % (k); i--;) w[n++] = (fz_rnd() % mix) == 0 ? gen_op() : 0x7C000214 | ((fz_rnd() % 8) << 21) | ((10 + (fz_rnd() & 1)) << 16) | ((fz_rnd() % 8) << 11)
	w[n++] = ADDI(10, 0, fz_rnd());
	w[n++] = 0x3C000000 | (11 << 21) | (fz_rnd() & 0xFFFF);
	OPS(5);
	w[n++] = ADDI(8, 0, 1 + fz_rnd() % 3);
	//(a block that runs into a loop's head has the head's code : the back edge would leave the region)
	if (fz_rnd() & 3)
		w[n++] = 0x48000004;//b +4
	u32 outer = n;
	OPS(3);
	w[n++] = ADDI(9, 0, 1 + fz_rnd() % 3);
	w[n++] = 0x7D2903A6;//mtctr r9
	//entered past its first insn : two heads , phis that only see each other and the value from outside
	u32 in2 = fz_rnd() & 3;
	if (in2)
		w[n++] = in2 == 1 ? 0x48000004 : 0x48000008;
	u32 inner = n;
	if (in2 > 1)
		w[n++] = gen_op();
	OPS(4);
	u32 br = n++;
	OPS(3);
	w[br] = bc_w((fz_rnd() & 1) ? 12 : 4, fz_rnd() % 32, (s32)(n - br) * 4, 0);
	OPS(3);
	//bdnz , now and then two of them to different places in the first block (the loop has two heads : its blocks twice)
	for (u32 k = 1 + (fz_rnd() & 1); k--;)
	{
		w[n] = bc_w(16, 0, ((s32)(inner + fz_rnd() % (br - inner + 1)) - (s32)n) * 4, 0);
		n++;
	}
	OPS(3);
	w[n++] = 0x3508FFFF;//addic. r8,r8,-1
	w[n] = bc_w(4, 2, ((s32)outer - (s32)n) * 4, 0);//bne
	n++;
	OPS(4);
#undef OPS
	w[n++] = I_B_SELF;
	return n;
}

//leaf functions behind the program , bl to them in place of some of its ops
static u32 rg_calls(u32* w, u32 n)
{
	u32 nf = fz_rnd() % 3, n0 = n;
	for (u32 k = 0; k < nf; k++)
	{
		u32 a = n, len = fz_rnd() % 5;
		for (u32 i = 0; i < len; i++)
			w[n++] = gen_op();
		u32 r = fz_rnd() % 4;
		if (r == 0)//bt / bf over an op
		{
			w[n++] = bc_w((fz_rnd() & 1) ? 12 : 4, fz_rnd() % 32, 8, 0);
			w[n++] = gen_op();
		}
		else if (r == 1)//btlr / bflr , an op
		{
			w[n++] = 0x4C000020 | (((fz_rnd() & 1) ? 12 : 4) << 21) | ((fz_rnd() % 32) << 16);
			w[n++] = gen_op();
		}
		w[n++] = 0x4E800020;//blr
		for (u32 i = 1 + fz_rnd() % 3; i--;)
		{
			u32 x = fz_rnd() % n0;
			if (!gisa::ends_block(gisa::decode(w[x]), w[x]))
				w[x] = 0x48000001 | (((a - x) * 4) & 0x03FFFFFC);
		}
	}
	return n;
}

static u32 rg_fuzz(u32 iters, bool fast)
{
	static u32 w[256];
	u32 bad = 0, rep = 0;
	jit_fp_fast = fast;
	for (u32 it = 0; it < iters; it++)
	{
		fz_prog_state();
		//(0xC : ram outside the fastmem window , the slow path in the middle of a region)
		if (fz_rnd() % 4 == 0)
			C()->gpr[28 + fz_rnd() % 4] += 0x40000000;
		if (it & 1)
			C()->snext = C()->scyc + 1 + fz_rnd() % 48;
		u32 n = fz_rnd() % 3 ? gen_prog(w) : gen_nest(w);
		//constants that live through the loops
		for (u32 k = fz_rnd() % 4, x = 0; k; k--, x++)
			if (x < n && !gisa::ends_block(gisa::decode(w[x]), w[x]))
				w[x] = ((fz_rnd() & 1) ? 0x3C000000 : 0x38000000) | ((fz_rnd() % 8) << 21) | (fz_rnd() & 0xFFFF);
		n = rg_calls(w, n);
		put_code(PC0, w, n);
		take(s0);
		//(the hints of the program before : the pcs are the same)
		if (it % 3)
			hint_clear();
		jit_cycle_full = it % 3 == 1;
		bool ok = rg_lower(rep < 3);
#if NGC_JIT_A32
		if (ok && rt_ready())
			ok = rg_run(fast, it % 5 < 2, rep < 3) && (it % 4 || rg_chain(fast, rep < 3));
#endif
		if (ok)
			continue;
		bad++;
		if (rep++ >= 3)
			continue;
		printf("  jit_region %s (it %u , snext +%llu , rn %u) :", fast ? "fast" : "exact", it, (unsigned long long)(C()->snext - C()->scyc), C()->fpscr & 3);
		for (u32 k = 0; k < n; k++)
			printf(" %08X", w[k]);
		printf("\n");
		if (rep == 1)
		{
			jit_dbg o = jit_debug;
			snprintf(jit_debug.dump, sizeof(jit_debug.dump), "ossa,pins,ra");
			rg_lower(false);
			jit_debug = o;
		}
		put(s0);
	}
	return bad;
}

//---- values made in a pin's register ----
#define RLWIMI(a, s, sh, mb, me) (20u << 26 | (s) << 21 | (a) << 16 | (sh) << 11 | (mb) << 6 | (me) << 1)
#define RLWINM(a, s, sh, mb, me) (21u << 26 | (s) << 21 | (a) << 16 | (sh) << 11 | (mb) << 6 | (me) << 1)
#define ADD(d, a, b) (0x7C000214u | (d) << 21 | (a) << 16 | (b) << 11)
#define LWZ(d, o) (0x801C0000u | (d) << 21 | (o))//off r28
#define MR(a, s) (0x7C000378u | (s) << 21 | (a) << 16 | (s) << 11)
//fp : a op of opcode 59 (singles) , 4 (pairs) or 63 , by its xo and fields
#define FA(o, xo, d, a, b, c) ((u32)(o) << 26 | (d) << 21 | (a) << 16 | (b) << 11 | (c) << 6 | (xo) << 1)
#define FMR(d, b) (63u << 26 | (d) << 21 | (b) << 11 | 72u << 1)
static bool rg_one(const u32* w, u32 n, bool fast, bool print)
{
	put_code(PC0, w, n);
	take(s0);
	hint_clear();
	bool ok = rg_lower(print);
#if NGC_JIT_A32
	ok = ok && (!rt_ready() || rg_run(fast, true, print));
#endif
	put(s0);
	return ok;
}
#define FMA(o, d, a, b) FA(o, 29, d, a, b, 14)
#define FMULC(o, d, a) FA(o, 25, d, a, 0, 15)
//(gen_op's fp ones make anything)
static u32 gen_int()
{
	u32 w;
	do
		w = gen_op();
	while (gisa::desc(gisa::decode(w)).flags & (gisa::F_FPU | gisa::F_PS));
	return w;
}
//a value that goes through tied operands (rlwimi , fmadds) into a pinned register whose old content is read on the way .
//fp : a region's f32 ops and tier 1's f64 ones don't round the same , so nothing here cancels or overflows : lanes are
//positive , ops a * c + b or a * c w/ c one of two constants (f14 , f15) , a few percent more each time
static u32 rg_tied(u32 iters, bool fast)
{
	static u32 w[256];
	const bool was = jit_fp_fast;
	jit_fp_fast = fast;
	//(see below : a wrong register is off by far more)
	const u64 tol = fp_tol;
	fp_tol = 1ull << 38;
	u32 bad = 0;
	for (u32 it = 0; it < iters; it++)
	{
		fz_prog_state();
		C()->fpscr = 0;
		mtag_update();
		C()->snext = C()->scyc + (fz_rnd() % 4 ? 100000 : 1 + fz_rnd() % 60);
		C()->spr_ctr = 1 + fz_rnd() % 4;
		for (u32 i = 0; i < 16; i++)
			set_fpr(i, 1 + (f64)(fz_rnd() & 0x7FFFFF) * 3 / 0x800000);
		set_fpr(14, 1.0 / 24);
		set_fpr(15, 1 + 1.0 / 64);
		//(few registers : all of them pins , many : ra is out of registers)
		const u32 ng = fz_rnd() % 2 ? 5 : 14, nf = fz_rnd() % 2 ? 4 : 13, nc = fz_rnd() % 4, cx = fz_rnd() % 12;
#define G() (3 + fz_rnd() % ng)
#define F_() (1 + fz_rnd() % nf)
		u32 n = 0, loop = 0, len = 1 + fz_rnd() % 5;
		for (u32 k = 0; k < len; k++)
		{
			const bool fp = fast && fz_rnd() % 2;
			const u32 t = fp ? fz_rnd() % 4 ? 0 : F_() : fz_rnd() % 4 ? 0
			                                                          : G(),
			          p = fp ? F_() : G(), o = fz_rnd() % 3 ? 59 : 4;
#define SRC() (fp ? fz_rnd() % 3 ? F_() : p : fz_rnd() % 3 ? G() : p)
			//what may be between them
#define MID() \
	for (u32 q = fz_rnd() % 3; q--;) \
		w[n++] = fp ? FMA(o, F_(), SRC(), F_()) : fz_rnd() % 12 < nc ? fast ? gen_int() : gen_op() : cx ? ADD(G(), SRC(), G()) : RLWIMI(G(), SRC(), 0, 8, 15)
			if (fp)
				w[n++] = fz_rnd() % 2 ? FMULC(o, t, SRC()) : FMA(o, t, SRC(), F_());
			else
				w[n++] = fz_rnd() % 2 ? RLWINM(t, SRC(), fz_rnd() % 32, fz_rnd() % 16, 16 + fz_rnd() % 16) : ADD(t, SRC(), G());
			for (u32 q = 1 + fz_rnd() % 4; q--;)
			{
				MID();
				const u32 mb = fz_rnd() % 32;
				if (fp)
					w[n++] = fz_rnd() % 6 ? FMA(o, t, SRC(), t) : fz_rnd() % 2 ? FA(o == 4 ? 4 : 63, 23, t, F_(), t, SRC())
					                                                           : FA(o == 4 ? 4 : 63, 23, t, F_(), SRC(), t);
				else
					w[n++] = RLWIMI(t, fz_rnd() % 8 ? SRC() : t, fz_rnd() % 2 ? 0 : fz_rnd() % 32, mb, mb + fz_rnd() % (32 - mb));
			}
			if (fz_rnd() % 4 == 0)
				MID();
			w[n++] = fp ? FMR(p, t) : MR(p, t);
			//the value is looked at again , or not
			MID();
			if (fz_rnd() % 2)
				w[n++] = fp ? FMA(59, F_(), t, F_()) : ADD(G(), t, G());
			if (fz_rnd() % 4)
				w[n++] = fp ? FMULC(59, t, F_()) : ADDI(t, 0, k);
			if (fz_rnd() % 5 == 0)
			{
				w[n] = bc_w(12, fz_rnd() % 32, 8, 0);
				n++;
				w[n++] = fp ? FMA(59, p, p, F_()) : ADDI(p, p, 1);
			}
			if (fz_rnd() % 5 == 0)
			{
				w[n] = bc_w(16, 0, ((s32)loop - (s32)n) * 4, 0);
				n++;
				//(ctr is 0 : the next one would go around for good)
				w[n++] = ADDI(2, 0, 1 + fz_rnd() % 3);
				w[n++] = 0x7C4903A6;//mtctr r2
				loop = n;
			}
#undef MID
#undef SRC
		}
#undef G
#undef F_
		w[n] = bc_w(16, 0, ((s32)loop - (s32)n) * 4, 0);
		n++;
		w[n++] = I_B_SELF;
		if (rg_one(w, n, fast, bad < 3))
			continue;
		if (bad++ < 3)
		{
			printf("  jit_region tied %s (it %u) :", fast ? "fast" : "exact", it);
			for (u32 k = 0; k < n; k++)
				printf(" %08X", w[k]);
			printf("\n");
		}
	}
	fp_tol = tol;
	jit_fp_fast = was;
	return bad;
}
//the shapes of it by hand
static void rg_tied_hand()
{
	//the first rlwimi reads r3 , r0 goes there after the second
	static const u32 imi[] = { RLWINM(0, 4, 8, 8, 31), RLWIMI(0, 3, 8, 16, 23), RLWIMI(0, 5, 16, 0, 7), MR(3, 0), ADDI(0, 0, 0), BDNZ(-20), I_B_SELF };
	//(not shifted : the rlwimi itself reads it , and r0's first value goes on)
	static const u32 live[] = { RLWINM(0, 4, 8, 8, 31), MR(6, 0), RLWIMI(0, 3, 0, 24, 31), RLWIMI(0, 5, 16, 0, 7), MR(3, 0), ADD(7, 7, 6), ADDI(0, 0, 0), ADDI(6, 0, 0), BDNZ(-32), I_B_SELF };
	//(r10's first value is read again , but after more loads than there are registers left : for ra it ends at the rlwimi)
	static const u32 far[] = { RLWINM(10, 4, 8, 8, 31), MR(11, 10), RLWIMI(10, 3, 4, 16, 23), MR(3, 10), LWZ(14, 0), LWZ(15, 4), LWZ(16, 8), LWZ(17, 12), LWZ(18, 16), LWZ(19, 20), LWZ(20, 24), LWZ(21, 28), ADD(4, 4, 14), ADD(4, 4, 15), ADD(4, 4, 16), ADD(5, 5, 17), ADD(5, 5, 18), ADD(5, 5, 19), ADD(7, 7, 20), ADD(7, 7, 21), ADD(7, 7, 11), ADDI(10, 0, 0), ADDI(11, 0, 0), BDNZ(-92), I_B_SELF };
	//f0 = f2 * f3 + f1 * f4 + f5 * f6 ; f1 = f0
	static const u32 dot[] = { FA(59, 25, 0, 2, 0, 3), FA(59, 29, 0, 1, 0, 4), FA(59, 29, 0, 5, 0, 6), FMR(1, 0), FA(59, 25, 0, 2, 0, 2), BDNZ(-20), I_B_SELF };
	static const struct
	{
		const u32* w;
		u32 n;
		bool fp;
	} t[] = { { imi, 7, false }, { live, 10, false }, { far, 25, false }, { dot, 7, true } };
	const bool was = jit_fp_fast;
	for (u32 k = 0; k < sizeof(t) / sizeof(t[0]); k++)
		for (u32 fast = t[k].fp; fast < 2; fast++)
		{
			jit_fp_fast = fast;
			fz_prog_state();
			C()->fpscr = 0;
			mtag_update();
			C()->spr_ctr = 1;//(more : the same again hides it)
			C()->snext = C()->scyc + 100000;
			for (u32 i = 0; i < 8; i++)
			{
				C()->gpr[i] = 0x10325476 * (i + 1);
				set_fpr(i, 1.5 + i);
			}
			bool ok = rg_one(t[k].w, t[k].n, fast, true);
			if (!ok)
				printf("  jit_region tied : case %u %s\n", k, fast ? "fast" : "exact");
			CHECK(ok);
		}
	jit_fp_fast = was;
}

static int t_jit_region()
{
	fails = 0;
	lift_init();
	build_pool();
	bool of = jit_fp_fast;
	jit_dbg o = jit_debug;
	jit_debug.validate = true;
	//(the fuzz w/ it too , off in the tests before)
	bool ag = jit_alias_guard;
	bool mine = !rt_ready() && rt_init();
	memset(&pin_st, 0, sizeof(pin_st));
	const char* e = getenv("NGC_FUZZ_ITERS");
	u32 it = e ? (u32)atoi(e) : 1500;
#if NGC_JIT_A32
	if (rt_ready())
	{
		rg_smc();
		rg_al4g();
		rg_gchk();
		jit_fp_fast = true;
		rg_f32_ev();
		//(its 1.0 is made in d7 before the other lane is read)
		CHECK((hopi(OP_a32_fppk).hf & HF_SCR) != 0);
		rg_cse_io();
		rg_noram();
		rg_guard_spill();
		rg_dcst();
		fails += rg_overlap(2 * it);
		fails += rg_guard(2 * it);
	}
#endif
	const char* se = getenv("NGC_FUZZ_SEED");
	const u32 rng = fz_seed(se && atoi(se) ? (u32)atoi(se) * 2654435761u : 1);
	rg_tied_hand();
	fails += rg_tied(it, false);
	fails += rg_tied(it, true);
	fz_seed(rng);
	jit_alias_guard = true;
	gdead_strict = true;
	u32 bad = rg_fuzz(it, false);
	bad += rg_fuzz(it, true);
	gdead_strict = false;
	bad += rg_fuzz(it / 3, false);
	bad += rg_fuzz(it / 3, true);
	jit_alias_guard = ag;
	jit_cycle_full = false;
	jit_debug = o;
	jit_fp_fast = of;
	printf("jit_region : %llu regions , %llu pins , %llu loads , %llu stores , %llu moves , %llu joined , %llu copies", (unsigned long long)pin_st.regions, (unsigned long long)pin_st.pins, (unsigned long long)pin_st.loads, (unsigned long long)pin_st.flushes, (unsigned long long)pin_st.moves, (unsigned long long)pin_st.joined, (unsigned long long)pin_st.copies);
#if NGC_JIT_A32
	printf(" , %u left , %u events (%u stale) , %llu slow accesses", rg_done, rg_ev, rg_stale, (unsigned long long)rt_st.fm_faults);
	printf(" , dse %llu regs %llu flags %llu compares %llu heads %llu made %llu again", (unsigned long long)dse_st.regs, (unsigned long long)dse_st.flags, (unsigned long long)dse_st.cmp, (unsigned long long)dse_st.lazy, (unsigned long long)dse_st.made, (unsigned long long)dse_st.again);
#endif
	printf(" , %u mismatches\n", bad);
	fails += bad;
	hint_clear();
	if (mine)
		rt_term();
	gc_reset(0x80003100);
	return fails;
}
UNIT_TEST(jit_region, t_jit_region);
