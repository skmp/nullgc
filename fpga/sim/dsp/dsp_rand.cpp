//random states and random code (dsp_tb.cpp)
#include "dsp_dut.h"

//what the c++ core ran : instructions , parallel halves , both together
static u64 cov_op[DOP_COUNT + 1], cov_ext[DEX_COUNT];
static u8 cov_x[DOP_COUNT + 1][DEX_COUNT];

static void cover(dsp_dut&, u16 pc)
{
	u16 op = dsp_imem_rd(pc);
	u32 i = dsp_op_of[op];
	cov_op[i]++;
	if (dsp_has_ext(op))
	{
		u32 x = dsp_ext_of[dsp_ext_byte(op)];
		cov_ext[x]++;
		cov_x[i][x] = 1;
	}
}

void dsp_cover(FILE* f)
{
	u32 op = 0, ex = 0, x = 0, xn = 0;
	for (u32 i = 0; i < DOP_COUNT; i++)
	{
		op += cov_op[i] != 0;
		if (!cov_op[i])
			fprintf(f, "never ran : %s\n", dsp_ops[i].name);
		if (dsp_ops[i].op < 0x3000)
			continue;
		//0x3xxx has 7 bits
		for (u32 k = 0; k < DEX_COUNT; k++)
			if (dsp_ops[i].op >= 0x4000 || dsp_exts[k].op < 0x80)
				xn++, x += cov_x[i][k];
	}
	for (u32 i = 0; i < DEX_COUNT; i++)
		ex += cov_ext[i] != 0;
	fprintf(f, "coverage : instructions %u of %u , parallel halves %u of %u , pairs %u of %u ; exceptions 1 %llu 3 %llu 4 %llu 5 %llu 7 %llu\n", op, (u32)DOP_COUNT, ex, (u32)DEX_COUNT, x, xn,
	        (unsigned long long)dsp_stats.exc[1], (unsigned long long)dsp_stats.exc[3], (unsigned long long)dsp_stats.exc[4], (unsigned long long)dsp_stats.exc[5], (unsigned long long)dsp_stats.exc[7]);
}

static u16 r16(tb_rng& r)
{
	static const u16 e[] = { 0, 1, 2, 0x7FFF, 0x8000, 0x8001, 0xFFFF, 0xFFFE, 0x4000, 0xC000, 0x40, 0x41, 0x7F, 0x3F, 0x10, 0x50, 0x70 };
	return r.pct(40) ? e[r.u32n(17)] : (u16)r.next();
}
//an address : dram , a few words of it so that loads meet stores , the coefficient rom , registers , anything
static u16 addr(tb_rng& r)
{
	u32 k = r.u32n(100);
	if (k < 55)
		return (u16)(0x400 * r.u32n(4) + r.u32n(8));
	if (k < 80)
		return (u16)r.u32n(0x1000);
	if (k < 86)
		return (u16)(0x1000 + r.u32n(0x800));
	if (k < 96)
		return (u16)(0xFF00 + (r.pct(70) ? 0xD0 + r.u32n(16) : r.u32n(256)));
	return (u16)r.next();
}
static u16 wrap(tb_rng& r)
{
	u32 k = r.u32n(4);
	return k == 0 ? 0xFFFF : k == 1   ? (u16)((1 << r.u32n(17)) - 1)
	                         : k == 2 ? (u16)r.u32n(64)
	                                  : r16(r);
}
static u16 step(tb_rng& r)
{
	return r.pct(70) ? (u16)(r.u32n(9) - 4) : r16(r);
}
static void acc_regs(tb_rng& r, dsp_lle_state& s)
{
	s.ifx[0xD1] = r.pct(80) ? (u16)(r.u32n(16) | r.u32n(3) << 4) : (u16)r.u32n(64);
	u32 sa = r.u32n(0x4000), ea = sa + r.u32n(r.pct(50) ? 8 : 200), ca = r.pct(60) ? sa + r.u32n(ea - sa + 1) : r.u32n(0x4000);
	if (r.pct(3))
		ca = (0x1000000u << r.u32n(2)) - r.u32n(4), ea = ca + r.u32n(4);
	if (r.pct(1))
		ca = 0x7FFFFFF;
	s.ifx[0xD4] = (u16)(sa >> 16 & 0x7FF), s.ifx[0xD5] = (u16)sa;
	s.ifx[0xD6] = (u16)(ea >> 16 & 0x7FF), s.ifx[0xD7] = (u16)ea;
	s.ifx[0xD8] = (u16)((ca >> 16 & 0x7FF) | (r.pct(30) ? 0x8000 : 0)), s.ifx[0xD9] = (u16)ca;
	s.ifx[0xDA] = (u16)r.u32n(128);
}

static void state(tb_rng& r)
{
	dsp_lle_state& s = REF;
	memset((void*)&s, 0, sizeof(s));
	for (u32 i = 0; i < 4; i++)
	{
		s.ar[i] = addr(r);
		s.ix[i] = step(r);
		s.wr[i] = wrap(r);
		s.st[i] = r16(r);
		u32 n = i ? 4 : 8;
		s.pt[i] = (u8)r.u32n(n);
		s.sp[i] = (u8)(r.pct(60) ? r.u32n(3) : r.u32n(n + 1));
		for (u32 k = 0; k < n; k++)
			s.stk[i][k] = r16(r);
	}
	for (u32 i = 0; i < 2; i++)
	{
		s64 h = r.pct(60) ? (r.pct(50) ? 0 : -1) : (s64)(s8)r.next();
		s.ac[i] = h * (1ll << 32) + ((s64)r16(r) << 16) + r16(r);
		s.ax[i] = (u32)r16(r) << 16 | r16(r);
	}
	s.pl = r16(r), s.pm1 = r16(r), s.pm2 = r16(r);
	s.ph = (u16)(r.pct(60) ? (r.pct(50) ? 0 : 0xFF) : r.u32n(256));
	s.cr = (u16)(r.pct(40) ? 0xFF : r.pct(60) ? r.u32n(16)
	                                          : r.u32n(256));
	s.sr = (u16)(r.next() & 0xFEFF);
	if (r.pct(20))
		s.exc = (u16)(1 << (r.pct(50) ? 1 : 3 + r.u32n(3))), s.exc_wait = (u8)(s.exc == 2 ? r.u32n(3) : 0);
	for (u32 i = 0; i < 256; i++)
		s.ifx[i] = r16(r);
	s.ifx[0xC9] &= 3;
	s.ifx[0xEF] &= 1;
	s.ifx[0xFD] = 0;
	for (u32 i : { 0xD3, 0xDD, 0xFB, 0xFE, 0xFF })
		s.ifx[i] = 0;
	acc_regs(r, s);
	s.acc_val = r16(r);
	s.acc_ready = r.pct(50);
	s.acc_stop = r.pct(10);
	CPU_DSP.cmb = (u32)r.next();
	CPU_DSP.dmb = (u32)r.next();
	CPU_DSP.cmb_valid = r.pct(50);
	CPU_DSP.dmb_valid = r.pct(50);
	CPU_DSP.csr = r.pct(50) ? DSP_CSR_DSPINT : 0;
	CPU_DSP.booted = 1;
}

//instructions that go somewhere , or repeat
static bool flow(u32 id)
{
	return (id >= DOP_IFCC && id <= DOP_RTICC) || id == DOP_LOOP || id == DOP_LOOPI || id == DOP_BLOOP || id == DOP_BLOOPI || id == DOP_JRCC || id == DOP_CALLRCC || id == DOP_HALT;
}
//the next instruction is one of the few that aren't the same on purpose (DSP.md 5) : two loads from the hardware
//registers , flow in a loop / loopi (not modelled in the c++ core either) , starting a dma
static bool skipped(const dsp_lle_state& s)
{
	//an exception comes first
	u16 pc = s.pc;
	for (u32 n = 7; n && !s.rep; n--)
		if ((s.exc >> n & 1) && (n == 1 ? s.exc_wait < 2 : (s.sr & (n == 7 ? DSR_EIE : DSR_IE)) != 0))
			pc = (u16)(n * 2);
	u16 op = dsp_imem_rd(pc), imm = dsp_imem_rd((u16)(pc + 1));
	u32 id = dsp_op_of[op];
	if (id >= DOP_COUNT || (dsp_has_ext(op) && dsp_ext_of[dsp_ext_byte(op)] >= DEX_COUNT))
		return true;
	if (s.rep && flow(id))
		return true;
	if (dsp_has_ext(op))
	{
		u8 x = dsp_ext_byte(op);
		u32 e = dsp_ext_of[x];
		if (e >= DEX_LS)
		{
			u32 a = e < DEX_LDAX ? 0 : e < DEX_LD ? x >> 5 & 1
			                                      : x & 3;
			//one access , but the c++ core does both reads . a load w/ a store : what the read starts loses the store
			if (s.ar[a] >> 10 == 0x3F && s.ar[3] >> 10 == 0x3F)
				return true;
		}
	}
	//the stores that would start a dma , wherever their address is from
	if (id == DOP_SI)
		return (op & 0xFF) == 0xCB;
	if (id == DOP_SR)
		return imm == 0xFFCB;
	if (id == DOP_SRS || id == DOP_SRSH)
		return s.cr == 0xFF && (op & 0xFF) == 0xCB;
	for (u32 i = 0; i < 4; i++)
		if (s.ar[i] == 0xFFCB)
			return true;
	return false;
}

static u16 any_op(tb_rng& r)
{
	const dsp_op& o = dsp_ops[r.u32n(DOP_COUNT)];
	u16 w = (u16)(o.op | (r.next() & 0xFFFF & ~o.mask));
	if (o.op >= 0x3000 && r.pct(75))
	{
		const dsp_op& e = dsp_exts[r.u32n(DEX_COUNT)];
		u16 x = (u16)(e.op | (r.next() & 0xFF & ~e.mask));
		if (o.op >= 0x4000)
			w = (u16)((w & 0xFF00) | x);
		else if (x < 0x80)
			w = (u16)((w & 0xFF80) | x);
	}
	return w;
}

int dsp_single(dsp_dut& d, u32 iters, u32 part, u32 parts)
{
	d.up();
	d.on_step = cover;
	d.skip = skipped;
	d.what = "single";
	tb_rng& r = d.r;
	for (u32 i = 0; i < 0x1000; i++)
		dsp_dram[i] = (u16)r.next(), dsp_iram[i] = any_op(r);
	for (u32 i = 0; i < 0x10000; i++)
		d.aram[i] = dspif_aram_rw()[i] = (u8)r.next();
	bool mem = true;
	u32 n = 0;
	for (u32 op = part; op < 0x10000 && d.fails < 12; op += parts)
	{
		if (dsp_op_of[op] >= DOP_COUNT)
			continue;
		for (u32 k = 0; k < iters; k++)
		{
			state(r);
			u32 at = 0x10 + r.u32n(0xFD0);
			REF.pc = (u16)at;
			u16 imm = r.pct(40) ? addr(r) : r16(r);
			dsp_iram[at] = (u16)op;
			dsp_iram[at + 1] = imm;
			//a block that ends here
			if (r.pct(15))
				REF.st[2] = (u16)(at + r.u32n(2)), REF.sp[2] = 1, REF.st[3] = (u16)(1 + r.u32n(2));
			REF.lp_new = r.pct(10);
			if (REF.lp_new)
				REF.exc = 0;
			//it and what comes after it : hazards , an exception that it raises
			u32 want = 1 + r.u32n(3);
			d.load(mem);
			mem = false;
			d.iram(at) = (u16)op;
			d.iram(at + 1) = imm;
			d.v->eval();
			for (u32 q = 0; q < 200 && d.fins < want; q++)
			{
				//the c++ core has to be where the rtl is to know
				if (d.empty())
				{
					d.ref_run();
					if (skipped(REF))
						break;
				}
				d.hlt(d.pend);
				d.v->eval();
				d.tick();
			}
			if (d.drain())
				d.compare(k == 0 && (op & 0xFF) == part);
			n++;
			if (d.fails)
			{
				char s[128];
				dsp_dis((u16)op, imm, s, sizeof(s));
				fprintf(out, "opcode %04X %04X : %s\n", op, imm, s);
				d.trail();
				return (int)d.fails;
			}
		}
	}
	fprintf(out, "%u cases\n", n);
	return (int)d.fails;
}

//a memory of random code : most of it runs on , jumps are near , blocks and counts short
static void code(tb_rng& r)
{
	for (u32 i = 0; i < 0x1000;)
	{
		u16 w = any_op(r);
		u32 id = dsp_op_of[w];
		if ((flow(id) && r.pct(60)) || (id == DOP_HALT && r.pct(90)))
			continue;
		u16 imm = r.pct(50) ? addr(r) : r16(r);
		if (id == DOP_JCC || id == DOP_CALLCC)
			imm = (u16)((i + r.u32n(40) - 8) & 0xFFF);
		if (id == DOP_BLOOP || id == DOP_BLOOPI)
			imm = (u16)(i + 1 + r.u32n(r.pct(60) ? 5 : 12));
		if ((id == DOP_LOOPI || id == DOP_BLOOPI) && r.pct(90))
			w = (u16)((w & 0xFF00) | r.u32n(6));
		//keep the addresses good
		if (id == DOP_LRI && r.pct(50))
		{
			u32 k = r.u32n(12);
			w = (u16)(0x0080 | k);
			imm = k < 4 ? addr(r) : k < 8 ? step(r)
			                              : wrap(r);
		}
		if (id == DOP_SI && r.pct(80))
			w = (u16)(0x1600 | (0xD0 + r.u32n(16)));
		dsp_iram[i++] = w;
		if (dsp_ops[id].words == 2 && i < 0x1000)
			dsp_iram[i++] = imm;
	}
}

int dsp_random(dsp_dut& d, u32 iters, u32 len)
{
	d.up();
	d.on_step = cover;
	d.skip = skipped;
	d.what = "random";
	tb_rng& r = d.r;
	for (u32 i = 0; i < 0x10000; i++)
		dspif_aram_rw()[i] = (u8)r.next();
	memcpy(d.aram.data(), dspif_aram(), ARAM_SIZE);
	static u16 dram0[0x1000];
	u64 total = 0, clocks = 0;
	for (u32 k = 0; k < iters && !d.fails; k++)
	{
		if (k % 64 == 0)
			code(r);
		for (u32 i = 0; i < 0x1000; i++)
			dsp_dram[i] = r16(r);
		state(r);
		REF.pc = (u16)(r.pct(90) ? r.u32n(0x1000) : 0x8000 + r.u32n(0x1000));
		//how far the c++ core gets till something it isn't compared for
		dsp_lle_state s0 = REF;
		u32 c0[5] = { CPU_DSP.cmb, CPU_DSP.cmb_valid, CPU_DSP.dmb, CPU_DSP.dmb_valid, CPU_DSP.csr };
		memcpy(dram0, dsp_dram, sizeof(dram0));
		u32 n = 0;
		struct undo
		{
			u32 a;
			u8 v[2];
		};
		std::vector<undo> un;
		while (n < len && !skipped(REF))
		{
			u32 a = ((u32)(REF.ifx[0xD8] & 0x7FF) << 16 | REF.ifx[0xD9]) * 2;
			u8 old[2] = { 0, 0 };
			if (a + 1 < ARAM_SIZE)
				memcpy(old, dspif_aram() + a, 2);
			u64 wn = dsp_stats.acc_raw_wr;
			dsp_exec(REF);
			CPU_DSP.csr &= ~DSP_CSR_HALT;
			if (wn != dsp_stats.acc_raw_wr && a + 1 < ARAM_SIZE)
				un.push_back({ a, { old[0], old[1] } });
			n++;
		}
		for (size_t i = un.size(); i--;)
			memcpy(dspif_aram_rw() + un[i].a, un[i].v, 2);
		REF = s0;
		CPU_DSP.cmb = c0[0], CPU_DSP.cmb_valid = c0[1], CPU_DSP.dmb = c0[2], CPU_DSP.dmb_valid = c0[3], CPU_DSP.csr = c0[4];
		memcpy(dsp_dram, dram0, sizeof(dram0));
		//the cpu's interrupt changes the way : no knowing how far
		bool ints = r.pct(20);
		if (ints)
			n = std::min(n, 20u);
		d.load(true);
		d.v->eval();
		u32 hp = r.pct(50) ? 0 : 1 + r.u32n(30), cp = r.u32n(4);
		u64 c = d.t.clk;
		u32 lim = 0;
		while (d.fins < n && !d.fails && ++lim < 200000)
		{
			d.hlt(r.pct(hp));
			d.v->eval();
			if (ints && !d.posted7 && r.pct(10))
			{
				d.P(u_seq__DOT__exc) |= 0x80;
				d.posted7 = 1;
				d.v->eval();
			}
			d.tick();
			if (d.halt_dsp)
				d.hlt(false);
			if (r.pct(cp))
			{
				if (!d.drain())
					break;
				d.compare(false);
				if (ints && skipped(REF))
					break;
			}
			//past an interrupt : look before each one
			if (ints)
			{
				if (!d.drain() || skipped(REF))
					break;
			}
		}
		if (lim >= 200000)
			d.fail("it hangs", 0, 0);
		clocks += d.t.clk - c;
		if (d.drain())
			d.compare(true);
		for (const undo& u : un)
			if (memcmp(dspif_aram() + u.a, d.aram.data() + u.a, 2))
				d.fail("aram", dspif_aram()[u.a], d.aram[u.a]);
		total += d.steps;
		if (d.fails)
			fprintf(out, "run %u :\n", k), d.trail();
	}
	fprintf(out, "%u runs , %llu instructions , %llu clocks\n", iters, (unsigned long long)total, (unsigned long long)clocks);
	return (int)d.fails;
}

//wii vectors (tests/dsp_lle_test.cpp t_wii_ops) : 48 words before , 4 of code , 48 after
int dsp_vectors(dsp_dut& d, const char* name)
{
	FILE* f = fopen(name, "rb");
	if (!f)
		return 1;
	d.up();
	d.on_step = cover;
	d.skip = skipped;
	d.what = "wii vector";
	u8 b[200];
	u32 n = 0;
	int bad = 0;
	while (fread(b, 1, 200, f) == 200)
	{
		u16 w[100];
		for (u32 i = 0; i < 100; i++)
			w[i] = (u16)(b[i * 2] << 8 | b[i * 2 + 1]);
		const u16 *in = w, *op = w + 48, *res = w + 52;
		dsp_lle_state& s = REF;
		dsp_lle_regs_reset(s);
		for (u32 i = 0; i < 4; i++)
			s.ar[i] = in[i], s.ix[i] = in[4 + i], s.wr[i] = in[8 + i];
		for (u32 i = 0; i < 2; i++)
		{
			s.ac[i] = (s64)(s8)in[16 + i] * (1ll << 32) + ((s64)in[30 + i] << 16) + in[28 + i];
			s.ax[i] = (u32)in[26 + i] << 16 | in[24 + i];
		}
		s.cr = in[18] & 0xFF;
		s.sr = in[19] & 0xFEFF;
		s.pl = in[20], s.pm1 = in[21], s.ph = in[22] & 0xFF, s.pm2 = in[23];
		memset(dsp_dram, 0, sizeof(dsp_dram));
		memcpy(dsp_dram + 0xE20, in + 32, 32);
		memset(dsp_iram, 0, sizeof(dsp_iram));
		memcpy(dsp_iram + 0x200, op, 8);
		static const u16 tail[4] = { 0x00F3, 0x0E13, 0x8E00, 0x00E0 };
		memcpy(dsp_iram + 0x204, tail, 8);
		s.pc = 0x200;
		d.load(true);
		d.hlt(false);
		d.v->eval();
		for (u32 i = 0; i < 500 && !(d.P(u_seq__DOT__npc) == 0x204 && d.fins); i++)
			d.tick();
		d.drain();
		d.compare(true);
		//and the wii's own answer , of the product only the sum
		u16 q[48], p[4];
		memcpy(q, res, sizeof(q));
		for (u32 i = 0; i < 4; i++)
			q[i] = d.P(u_agu__DOT__ar)[i], q[4 + i] = d.P(u_agu__DOT__u_xr__DOT__mem)[i], q[8 + i] = d.P(u_agu__DOT__u_xr__DOT__mem)[i + 4];
		for (u32 i = 0; i < 2; i++)
		{
			u64 a = d.P(u_alu__DOT__ac)[i];
			q[16 + i] = (u16)(s8)(a >> 32), q[30 + i] = (u16)(a >> 16), q[28 + i] = (u16)a;
			q[24 + i] = d.P(u_alu__DOT__ax)[i], q[26 + i] = d.P(u_alu__DOT__ax)[2 + i];
		}
		q[18] = d.P(u_agu__DOT__cr_q);
		q[19] = d.P(u_alu__DOT__srq);
		d.prod(p);
		auto sum = [](const u16* h) { return (((u64)(h[2] & 0xFF) << 32) + ((u64)h[1] << 16) + ((u64)h[3] << 16) + h[0]) & 0xFFFFFFFFFFull; };
		q[20] = p[0];
		if (sum(p) != sum(res + 20))
			q[21] = (u16)~res[21];
		for (u32 i = 0; i < 16; i++)
			q[32 + i] = d.dram(0xE20 + i);
		if (memcmp(q, res, sizeof(q)))
		{
			if (bad++ < 8)
				fprintf(out, "wii op %u : %04X %04X differs\n", n, op[0], op[1]);
		}
		n++;
	}
	fclose(f);
	fprintf(out, "%u vectors , %d differ from the wii\n", n, bad);
	return bad + (int)d.fails + (n < 1500);
}
