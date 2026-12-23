#pragma once
//crl_dsp w/ its memories , and the c++ core next to it (dsp_tb.cpp) . an instruction leaves the rtl's D stage in order (fin) ,
//the c++ core runs it one instruction later , when what it read from outside (the busy bit , the mailboxes) is known .
//state is compared w/ the pipeline empty : the bench halts the dsp wherever it likes , as the cpu could
#include "tb.h"
#include "Vcrl_dsp.h"
#include "Vcrl_dsp___024root.h"
#include "dsp_env.h"
#include "gc/gc.h"
#include "gc/gc_config.h"
#include "gc/gc_context.h"
#include "gc/dsp/dsp.h"
#include "gc/dsp/dsp_core.h"
#include "gc/mem/gmem.h"
#include <deque>
#include <vector>

#define CPU_DSP (gc_ctx()->dsp)
#define REF (gc_ctx()->dsp.lle)
#define P(n) v->rootp->crl_dsp__DOT__##n
extern FILE* out;//the bench's stdout , the c++ core's log goes nowhere

//what the c++ core stored in dram since the last compare (its calls are wrapped)
extern std::vector<u16> ref_wr;
extern u64 ref_wr_n;

enum
{
	B_RUN = 5
};
enum
{
	P_SUM,
	P_MUL,
	P_RAW
};

struct dsp_dut
{
	tb<Vcrl_dsp> t;
	Vcrl_dsp* v;
	tb_rng r;
	u32 stall = 25, lat = 20;//of the memories
	std::vector<u8> ram, aram;
	u64 fins = 0, steps = 0;
	u32 fails = 0;
	const char* what = "";
	bool pend = false;//an instruction the c++ core hasn't run
	u16 pend_pc = 0;
	bool lockstep = true;
	u32 io_n = 0;//register reads since the last fin
	u8 io_a[4];
	u16 io_d[4];
	u32 took_mail = 0;//reads of CMBL
	u32 took7 = 0, posted7 = 0;
	std::vector<u16> dut_wr;
	u64 last_fin = 0;//clock
	u32 cost = 0, ref_cost = 0;//of the last instruction , both
	u64 clk_mm = 0, clk_ar = 0;
	bool halt_dsp = false;//its halt instruction
	//memory models
	struct mreq
	{
		bool we;
		u32 a, n;
		u64 at;
	};
	std::deque<mreq> mq, aq;
	u32 mi = 0, ai = 0;//words of the first done
	void (*on_step)(dsp_dut& d, u16 pc) = 0;
	void (*on_dma)(dsp_dut& d, bool start) = 0;//written DSBL , over

	explicit dsp_dut(u32 seed) : t([](Vcrl_dsp* m) { m->h_we = m->h_re = m->ld_we = m->mm_rdy = m->mm_wrdy = m->mm_rv = m->ar_rdy = m->ar_rv = m->ar_inv = 0; }), v(t.v), r(seed ^ 0xD59u), ram(RAM_SIZE), aram(ARAM_SIZE)
	{
	}
	u32 rd32(const std::vector<u8>& m, u32 a)
	{
		return a + 4 <= m.size() ? (u32)(m[a] << 24 | m[a + 1] << 16 | m[a + 2] << 8 | m[a + 3]) : 0;
	}
	void fail(const char* w, u64 a, u64 b)
	{
		if (fails++ < 12)
			fprintf(out, "dsp: %s : %s : c++ %llX rtl %llX (after %llu instructions , last at %04X)\n", what, w, (unsigned long long)a, (unsigned long long)b, (unsigned long long)steps, pend_pc);
	}
	//the last instructions , for a failure
	struct ran
	{
		u16 pc, op, imm, ar[4], sr;
	};
	ran last[16] = {};
	void trail()
	{
		fprintf(out, "  accelerator : format %02X scale %02X address %02X%04X to %02X%04X , coefs %04X %04X gain %04X in %04X , yn %04X %04X\n", REF.ifx[0xD1], REF.ifx[0xDA], REF.ifx[0xD8], REF.ifx[0xD9], REF.ifx[0xD6], REF.ifx[0xD7],
		        REF.ifx[0xA0 + (REF.ifx[0xDA] >> 4) * 2], REF.ifx[0xA1 + (REF.ifx[0xDA] >> 4) * 2], REF.ifx[0xDE], REF.ifx[0xDF], REF.ifx[0xDB], REF.ifx[0xDC]);
		for (u64 i = steps > 12 ? steps - 12 : 0; i < steps; i++)
		{
			char b[128];
			const ran& q = last[i & 15];
			dsp_dis(q.op, q.imm, b, sizeof(b));
			fprintf(out, "  %04X : %04X %04X  %-44s ar %04X %04X %04X %04X sr %04X\n", q.pc, q.op, q.imm, b, q.ar[0], q.ar[1], q.ar[2], q.ar[3], q.sr);
		}
	}
	void eq(const char* w, u64 a, u64 b)
	{
		if (a != b)
			fail(w, a, b);
	}
	void ref_run()
	{
		if (!pend)
			return;
		pend = false;
		dsp_lle_state& s = REF;
		s.dma_end = 0;
		CPU_DSP.cmb_valid = 0;
		for (u32 i = 0; i < io_n; i++)
		{
			if (io_a[i] == 0xC9)
				s.dma_end = io_d[i] & 4 ? ~0ull : 0;
			if (io_a[i] == 0xCB)
				s.dma_end = io_d[i] ? ~0ull : 0;
			if (io_a[i] == 0xFE)
				CPU_DSP.cmb_valid = io_d[i] >> 15;
			if (io_a[i] == 0xFC)
				CPU_DSP.dmb_valid = io_d[i] >> 15;
			if (io_a[i] == 0xFF)
				took_mail++;
		}
		io_n = 0;
		s.acc_at = 0;
		s.stall = 0;
		ran& q = last[steps & 15];
		q = { pend_pc, dsp_imem_rd(pend_pc), dsp_imem_rd((u16)(pend_pc + 1)), { s.ar[0], s.ar[1], s.ar[2], s.ar[3] }, s.sr };
		ref_cost = dsp_exec(s);
		eq("pc", dsp_op_pc, pend_pc);
		ref_cost += s.stall;
		s.stall = 0;
		if (halt_dsp != ((CPU_DSP.csr & DSP_CSR_HALT) != 0))
			fail("halt", !halt_dsp, halt_dsp);
		CPU_DSP.csr &= ~DSP_CSR_HALT;
		halt_dsp = false;
		steps++;
		if (on_step)
			on_step(*this, pend_pc);
	}
	void tick()
	{
		//memories
		v->mm_rdy = !r.pct(stall) && mq.size() < 8;
		v->ar_rdy = !r.pct(stall) && aq.size() < 4;
		bool mr = !mq.empty() && !mq[0].we && mq[0].at <= t.clk, ar = !aq.empty() && aq[0].at <= t.clk;
		if (!v->mm_rv || !hold_mm)
			v->mm_rv = mr && !r.pct(stall);
		if (v->mm_rv)
			v->mm_rd = rd32(ram, mq[0].a + mi * 4);
		v->mm_wrdy = !mq.empty() && mq[0].we && !r.pct(stall);
		v->ar_rv = ar && !r.pct(stall);
		if (v->ar_rv)
			v->ar_q = rd32(aram, aq[0].a + ai * 4);
		v->eval();
		hold_mm = v->mm_rv && !v->mm_rrdy;
		//what this clock does
		if (v->mm_v && v->mm_rdy)
		{
			if (!v->mm_n || v->mm_n > 8 || (v->mm_a & 7) + v->mm_n > 8)
				fail("burst", 0, v->mm_n);
			mq.push_back({ (bool)v->mm_we, (u32)v->mm_a << 2, v->mm_n, t.clk + lat + r.u32n(lat + 1) });
		}
		if (v->mm_rv && v->mm_rrdy && ++mi == mq[0].n)
			mi = 0, mq.pop_front();
		else if (v->mm_wv && v->mm_wrdy)
		{
			u32 a = mq[0].a + mi * 4, d = v->mm_wd;
			for (u32 i = 0; i < 4 && a + 4 <= ram.size(); i++)
				ram[a + i] = (u8)(d >> (24 - i * 8));
			if (++mi == mq[0].n)
				mi = 0, mq.pop_front();
		}
		if (v->ar_v && v->ar_rdy)
		{
			if (v->ar_we)
			{
				u32 a = (u32)v->ar_a << 1;
				aram[a] = (u8)(v->ar_d >> 8);
				aram[a + 1] = (u8)v->ar_d;
			}
			else
				aq.push_back({ false, (u32)v->ar_a << 1, 8, t.clk + lat + r.u32n(lat + 1) });
		}
		if (v->ar_rv && ++ai == 8)
			ai = 0, aq.pop_front();
		if (P(e_v) && P(u_mem__DOT__e_dram))
			dut_wr.push_back(P(e_sta));
		if (on_dma && (P(w_io) && P(w_ioa) == 0xCB))
			on_dma(*this, true);
		bool dm = dma();
		if (on_dma && dma_was && !dm)
			on_dma(*this, false);
		dma_was = dm;
		if (P(io_ok) && P(r_v))
		{
			//of the one still in D (a move that waits for its end) : not of the last fin's
			if (P(u_seq__DOT__ph) && !io_late)
			{
				if (lockstep)
					ref_run();
				io_late = true;
			}
			io_a[io_n & 3] = P(r_ioa);
			io_d[io_n++ & 3] = P(io_d);
		}
		if (P(u_seq__DOT__xt))
		{
			if (lockstep)
				ref_run();
			if (P(u_seq__DOT__xi) == 7)
			{
				if (!posted7)
					fail("an interrupt nobody sent", 0, 1);
				took7++;
				posted7 = 0;
				REF.exc |= 0x80;
			}
			xt_n++;
		}
		fin = P(u_seq__DOT__fin);
		if (fin)
		{
			fins++;
			if (lockstep)
				ref_run();
			io_late = false;
			pend = true;
			pend_pc = P(u_seq__DOT__ir_pc);
			halt_dsp = P(c_halt);
			cost = (u32)(t.clk - last_fin);
			last_fin = t.clk;
		}
		t.tick();
	}
	bool dma_was = false, hold_mm = false, io_late = false, fin = false;
	u64 xt_n = 0;
	bool empty()
	{
		return !P(a_v) && !P(r_v) && !P(e_v) && !P(w_v) && !P(w_io) && !P(u_seq__DOT__ph) && !P(u_seq__DOT__le) && !P(u_hw__DOT__u_acc__DOT__s);
	}
	bool dma()
	{
		return P(u_hw__DOT__ms) != 0;
	}
	void hlt(bool h)
	{
		P(u_hw__DOT__hlt) = h;
	}
	//the c++ core takes an exception w/ the instruction after it : a halt between the two runs that one too .
	//false : it is one that isn't to run
	bool (*skip)(const dsp_lle_state& s) = 0;
	bool drain()
	{
		drain1();
		if (P(u_seq__DOT__ck) || fails)
			return true;
		dsp_lle_state s = REF;
		s.pc = P(u_seq__DOT__npc);
		if (skip && skip(s))
			return false;
		u64 n = fins;
		hlt(false);
		v->eval();
		for (u32 i = 0; i < 20000 && fins == n; i++)
			tick();
		drain1();
		return true;
	}
	void drain1()
	{
		hlt(true);
		v->eval();
		u32 n = 0;
		while (!empty())
		{
			tick();
			if (++n > 20000)
			{
				fail("it hangs", 0, 0);
				return;
			}
		}
		if (lockstep)
			ref_run();
	}
	//the 40 bit product as its registers
	void prod(u16* q)
	{
		s64 pm = (s64)(P(u_alu__DOT__pm) << 28) >> 28;
		u64 b = P(u_alu__DOT__pb), s = (b + (u64)(P(u_alu__DOT__pmn) ? -pm : pm)) & 0xFFFFFFFFFFull;
		u32 f = P(u_alu__DOT__pf);
		q[0] = (u16)s, q[1] = (u16)(s >> 16), q[2] = (u16)(s >> 32), q[3] = 0;
		if (f == P_RAW)
			q[0] = (u16)b, q[1] = (u16)(b >> 16), q[2] = (u16)(b >> 32), q[3] = (u16)(pm >> 16);
		else if (f == P_MUL && s < 0xFFF00000)
			q[3] = (u16)(q[1] + 0x10), q[1] = 0xFFF0, q[2] = 0xFF;
	}
	u16& dram(u32 a)
	{
#define BANK(b) (a & 1 ? P(u_mem__DOT__g_b__BRA__##b##__KET____DOT__u_l__DOT__mem)[a >> 1 & 511] : P(u_mem__DOT__g_b__BRA__##b##__KET____DOT__u_h__DOT__mem)[a >> 1 & 511])
		switch (a >> 10 & 3)
		{
		case 0:
			return BANK(0);
		case 1:
			return BANK(1);
		case 2:
			return BANK(2);
		}
		return BANK(3);
	}
	u16& iram(u32 a)
	{
		return a & 1 ? P(u_io__DOT__mem)[a >> 1 & 2047] : P(u_ie__DOT__mem)[a >> 1 & 2047];
	}
	u16& ring(u32 n, u32 i)
	{
		switch (n)
		{
		case 0:
			return P(u_seq__DOT__u_st0__DOT__u_m__DOT__mem)[i];
		case 1:
			return P(u_seq__DOT__u_st1__DOT__u_m__DOT__mem)[i];
		case 2:
			return P(u_seq__DOT__u_st2__DOT__u_m__DOT__mem)[i];
		}
		return P(u_seq__DOT__u_st3__DOT__u_m__DOT__mem)[i];
	}
#define ST_ALL(X) X(0) X(1) X(2) X(3)
	//the c++ core's state into the rtl , halted and empty
	void load(bool mem)
	{
		const dsp_lle_state& s = REF;
		for (u32 i = 0; i < 4; i++)
		{
			P(u_agu__DOT__ar)[i] = s.ar[i];
			P(u_agu__DOT__ix)[i] = s.ix[i];
			P(u_agu__DOT__wr)[i] = s.wr[i];
			P(u_alu__DOT__ax)[i] = (u16)(i & 2 ? s.ax[i & 1] >> 16 : s.ax[i & 1]);
			for (u32 k = 0; k < (i ? 4 : 8); k++)
				ring(i, k) = s.stk[i][k];
		}
#define X(i) P(u_seq__DOT__u_st##i##__DOT__t) = s.st[i], P(u_seq__DOT__u_st##i##__DOT__p) = s.pt[i], P(u_seq__DOT__u_st##i##__DOT__n) = s.sp[i];
		ST_ALL(X)
#undef X
		P(u_agu__DOT__cr_q) = (u8)s.cr;
		P(u_alu__DOT__ac)[0] = (u64)s.ac[0] & 0xFFFFFFFFFFull;
		P(u_alu__DOT__ac)[1] = (u64)s.ac[1] & 0xFFFFFFFFFFull;
		P(u_alu__DOT__pb) = (u64)s.ph << 32 | (u64)s.pm1 << 16 | s.pl;
		P(u_alu__DOT__pm) = (u64)s.pm2 << 16;
		P(u_alu__DOT__pmn) = 0;
		P(u_alu__DOT__pf) = P_RAW;
		P(u_alu__DOT__srq) = s.sr;
		P(u_seq__DOT__npc) = s.pc;
		P(u_seq__DOT__ir_v) = P(u_seq__DOT__q_v) = 0;
		P(u_seq__DOT__rep) = s.rep;
		P(u_seq__DOT__fresh) = s.lp_new != 0;
		P(u_seq__DOT__exc) = (u8)s.exc;
		P(u_seq__DOT__xw) = s.exc_wait;
		P(u_seq__DOT__ck) = 1;
		P(u_seq__DOT__xn) = 0;
		P(u_seq__DOT__pr4) = 1;
#define ACC(n) P(u_hw__DOT__u_acc__DOT__##n)
		ACC(fmt) = (u8)s.ifx[0xD1];
		ACC(ca) = (u32)(s.ifx[0xD8] >> 15) << 27 | (s.ifx[0xD8] & 0x7FF) << 16 | s.ifx[0xD9];
		ACC(ea) = (u32)s.ifx[0xD6] << 16 | s.ifx[0xD7];
		ACC(psq) = (u8)s.ifx[0xDA];
		ACC(y1) = s.ifx[0xDB];
		ACC(y2) = s.ifx[0xDC];
		ACC(val) = s.acc_stop ? s.ifx[0xDB] : s.acc_val;
		ACC(cv) = 0;
		ACC(rdy) = s.acc_ready != 0;
		ACC(stop) = s.acc_stop != 0;
		ACC(v0) = ACC(v1) = 0;
		for (u32 i = 0; i < 256; i++)
			P(u_hw__DOT__u_sh__DOT__mem)[i] = i == 0xFD ? (u16)CPU_DSP.dmb : s.ifx[i];
		P(u_hw__DOT__cm) = CPU_DSP.cmb;
		P(u_hw__DOT__c_v) = CPU_DSP.cmb_valid != 0;
		P(u_hw__DOT__dmb) = CPU_DSP.dmb;
		P(u_hw__DOT__d_v) = CPU_DSP.dmb_valid != 0;
		P(u_hw__DOT__di) = (CPU_DSP.csr & DSP_CSR_DSPINT) != 0;
		if (mem)
		{
			for (u32 i = 0; i < 0x1000; i++)
			{
				dram(i) = dsp_dram[i];
				iram(i) = dsp_iram[i];
			}
		}
		pend = false;
		last_fin = t.clk;
		io_n = 0;
		steps = fins = 0;
		posted7 = 0;
		dut_wr.clear();
		ref_wr.clear();
	}
	//all of it , at a halt . full : all of dram , not just what either wrote
	void compare(bool full)
	{
		const dsp_lle_state& s = REF;
		char n[32];
#define NM(...) (snprintf(n, sizeof(n), __VA_ARGS__), n)
		for (u32 i = 0; i < 4; i++)
		{
			eq(NM("ar%u", i), s.ar[i], P(u_agu__DOT__ar)[i]);
			eq(NM("ix%u", i), s.ix[i], P(u_agu__DOT__ix)[i]);
			eq(NM("wr%u", i), s.wr[i], P(u_agu__DOT__wr)[i]);
			eq(NM("ax%u.%c", i & 1, i & 2 ? 'h' : 'l'), (u16)(i & 2 ? s.ax[i & 1] >> 16 : s.ax[i & 1]), P(u_alu__DOT__ax)[i]);
			for (u32 k = 0; k < (i ? 4 : 8); k++)
				eq(NM("stack %u word %u", i, k), s.stk[i][k], ring(i, k));
		}
#define X(i) eq("st" #i, s.st[i], P(u_seq__DOT__u_st##i##__DOT__t)), eq("st" #i "'s place", s.pt[i], P(u_seq__DOT__u_st##i##__DOT__p)), eq("st" #i "'s depth", s.sp[i], P(u_seq__DOT__u_st##i##__DOT__n));
		ST_ALL(X)
#undef X
		eq("cr", s.cr, P(u_agu__DOT__cr_q));
		eq("ac0", (u64)s.ac[0] & 0xFFFFFFFFFFull, P(u_alu__DOT__ac)[0]);
		eq("ac1", (u64)s.ac[1] & 0xFFFFFFFFFFull, P(u_alu__DOT__ac)[1]);
		u16 q[4];
		prod(q);
		eq("prod.l", s.pl, q[0]);
		eq("prod.m1", s.pm1, q[1]);
		eq("prod.h", s.ph, q[2]);
		eq("prod.m2", s.pm2, q[3]);
		eq("sr", s.sr, P(u_alu__DOT__srq));
		eq("next pc", s.pc, P(u_seq__DOT__npc));
		eq("loop count", s.rep, P(u_seq__DOT__rep));
		eq("bloop's first", s.lp_new != 0, P(u_seq__DOT__fresh));
		eq("exceptions", s.exc & 0x7F, P(u_seq__DOT__exc) & 0x7F);
		eq("ACCA", (u32)(s.ifx[0xD8] >> 15) << 27 | (s.ifx[0xD8] & 0x7FF) << 16 | s.ifx[0xD9], ACC(ca));
		eq("YN1", s.ifx[0xDB], ACC(y1));
		eq("YN2", s.ifx[0xDC], ACC(y2));
		eq("PSCALE", s.ifx[0xDA], ACC(psq));
		eq("sample ready", s.acc_ready != 0 && !s.acc_stop, ACC(rdy) && !ACC(stop));
		eq("accelerator stopped", s.acc_stop != 0, ACC(stop));
		if (s.acc_ready && !s.acc_stop)
			eq("next sample", s.acc_val, ACC(val));
		for (u32 i = 0; i < 256; i++)
		{
			//those have registers of their own , or none (FD)
			if ((i >= 0xD8 && i <= 0xDD) || i == 0xFD)
				continue;
			eq(NM("register FF%02X", i), s.ifx[i], P(u_hw__DOT__u_sh__DOT__mem)[i]);
		}
		eq("mail out , low", CPU_DSP.dmb & 0xFFFF, P(u_hw__DOT__dmb) & 0xFFFF);
		eq("interrupt to the cpu", (CPU_DSP.csr & DSP_CSR_DSPINT) != 0, P(u_hw__DOT__di));
		for (const std::vector<u16>* l : { &dut_wr, &ref_wr })
			for (u16 a : *l)
				if (a < 0x1000 && dsp_dram[a] != dram(a))
					fail(NM("dram %04X", a), dsp_dram[a], dram(a));
		dut_wr.clear();
		ref_wr.clear();
		if (full)
			for (u32 a = 0; a < 0x1000; a++)
				if (dsp_dram[a] != dram(a))
					fail(NM("dram %04X", a), dsp_dram[a], dram(a));
	}
	//out of reset by hand , halted
	void up()
	{
		P(u_hw__DOT__bs) = B_RUN;
		hlt(true);
		v->eval();
		for (u32 i = 0; i < 4; i++)
			tick();
	}
	void rom(const u16* ir, const u16* cf)
	{
		v->ld_we = 1;
		for (u32 i = 0; i < DSP_IROM_N; i++)
			v->ld_c = 0, v->ld_a = i, v->ld_d = ir[i], tick();
		for (u32 i = 0; i < DSP_COEF_N; i++)
			v->ld_c = 1, v->ld_a = i, v->ld_d = cf[i], tick();
		v->ld_we = 0;
	}
	void cpu_w(u32 a, u16 d)
	{
		v->h_we = 1;
		v->h_a = a;
		v->h_d = d;
		tick();
		v->h_we = 0;
	}
	u16 cpu_r(u32 a)
	{
		v->h_a = a;
		v->h_re = 1;
		v->eval();
		u16 d = v->h_q;
		tick();
		v->h_re = 0;
		return d;
	}
};

//dsp_rand.cpp , dsp_prog.cpp , dsp_replay.cpp . they return the failures
int dsp_single(dsp_dut& d, u32 iters, u32 part, u32 parts);
int dsp_random(dsp_dut& d, u32 iters, u32 len);
int dsp_vectors(dsp_dut& d, const char* name);
int dsp_programs(dsp_dut& d);
int dsp_replay(dsp_dut& d, const char* name, u32 check);
void dsp_cover(FILE* f);
