//programs of our own (dsp_tb.cpp) : the cpu side through its registers , dma , boot , and how many clocks things take
#include "dsp_dut.h"
#include <algorithm>
#include <string>

#define CSR_RES 0x0001
#define CSR_PIINT 0x0002
#define CSR_HALT 0x0004
#define CSR_INT 0x0080
#define CSR_MASK 0x0100
#define CSR_ROM 0x0800

static std::vector<u16> asm_(const char* src)
{
	std::vector<u16> w(0x1000);
	char err[256] = "";
	s32 n = dsp_asm(src, w.data(), 0x1000, err, sizeof(err));
	if (n < 0)
		fprintf(out, "%s\n", err);
	w.resize(n < 0 ? 0 : (size_t)n);
	return w;
}

static bool wait(dsp_dut& d, u32 a, u16 mask, u16 v, u32 n = 20000)
{
	for (; n; n--)
	{
		d.v->h_a = a;
		d.tick();
		if ((d.v->eval(), d.v->h_q & mask) == v)
			return true;
	}
	d.fail("the cpu waits forever", v, d.v->h_q);
	return false;
}
//the mail isn't taken yet : wait
static void send(dsp_dut& d, u32 m)
{
	wait(d, 0, 0x8000, 0);
	d.cpu_w(0, (u16)(m >> 16));
	d.cpu_w(1, (u16)m);
}
static u32 recv(dsp_dut& d)
{
	if (!wait(d, 2, 0x8000, 0x8000, 200000))
		return 0;
	u32 h = d.cpu_r(2);
	return h << 16 | d.cpu_r(3);
}

//reset , w/ a program where the boot dma takes it from
static void boot(dsp_dut& d, const std::vector<u16>& p, u16 csr)
{
	for (u32 i = 0; i < 512; i++)
	{
		u16 w = i < p.size() ? p[i] : 0;
		d.ram[0x01000000 + i * 2] = (u8)(w >> 8);
		d.ram[0x01000001 + i * 2] = (u8)w;
	}
	d.cpu_w(5, (u16)(csr | CSR_HALT | CSR_RES));
	wait(d, 5, CSR_RES, 0);
	d.cpu_w(5, csr);
}

//the vectors : each counts itself in dram 0xF00 + n
#define VEC "\tjmp start\n\tjmp e1\n\tjmp bad\n\tjmp bad\n\tjmp bad\n\tjmp bad\n\tjmp bad\n\tjmp e7\nbad:\thalt\n"

//echo : mail out = mail in + 1 , and an interrupt
static const char* const p_echo = VEC
    "e1:\n\trti\n"
    "e7:\tsr @0xF10, $ac1.m\n\tlr $ac1.m, @0xF07\n\taddis $ac1, #1\n\tsr @0xF07, $ac1.m\n\tlr $ac1.m, @0xF10\n\trti\n"
    "start:\tset16\n\tlri $ac0.m, #0\n\tsr @0xF07, $ac0.m\n\tlri $cr, #0xFF\n\tsbset #9\n\tsbset #11\n"
    "l:\tlr $ac0.m, @0xFFFE\n\tandcf $ac0.m, #0x8000\n\tjlnz l\n\tlr $ac0.l, @0xFFFF\n"
    "\tandi $ac0.m, #0x7FFF\n\tincm $ac0\n"
    "o:\tlr $ac1.m, @0xFFFC\n\tandf $ac1.m, #0x8000\n\tjlnz o\n"
    "\tsr @0xFFFC, $ac0.m\n\tsr @0xFFFD, $ac0.l\n\tsi @0xFFFB, #1\n\tjmp l\n";

//5 mails : main memory address , dsp address , control , bytes ; answers when it is over
static const char* const p_dma = VEC
    "e1:\ne7:\thalt\n"
    "g:\tlr $ac0.m, @0xFFFE\n\tandcf $ac0.m, #0x8000\n\tjlnz g\n\tlr $ac0.l, @0xFFFF\n\tret\n"
    "start:\tset16\n"
    "l:\tcall g\n\tandi $ac0.m, #0x7FFF\n\tsr @0xFFCE, $ac0.m\n\tsr @0xFFCF, $ac0.l\n"
    "\tcall g\n\tsr @0xFFCD, $ac0.l\n\tcall g\n\tsr @0xFFC9, $ac0.l\n\tcall g\n\tsr @0xFFCB, $ac0.l\n"
    "w:\tlr $ac0.m, @0xFFC9\n\tandf $ac0.m, #4\n\tjlnz w\n"
    "\tsi @0xFFFC, #0x1234\n\tsi @0xFFFD, #0x5678\n\tjmp l\n";

//a dma and the program right behind it , as real ones do : 1 K in to 0x200 , copied to 0x600 while it comes ; 0x200 out ,
//cleared while it goes . the original moves 32 bits a clock from the 8th clock on
static const char* const p_race = VEC
    "e1:\ne7:\thalt\n"
    "g:\tlr $ac0.m, @0xFFFE\n\tandcf $ac0.m, #0x8000\n\tjlnz g\n\tlr $ac0.l, @0xFFFF\n\tret\n"
    "start:\tset16\n"
    "l:\tcall g\n\tandi $ac0.m, #0x7FFF\n\tsr @0xFFCE, $ac0.m\n\tsr @0xFFCF, $ac0.l\n\tsi @0xFFCD, #0x200\n\tsi @0xFFC9, #0\n"
    "\tlri $ar0, #0x200\n\tlri $ar3, #0x600\n\tlri $ac1.m, #0\n\tsi @0xFFCB, #0x400\n\tnop\n\tnop\n\tnop\n\tnop\n\tnop\n\tnop\n\tnop\n"
    "\tbloopi #0xFF, c\n\tlrri $ac0.l, @$ar0\nc:\tsrri @$ar3, $ac0.l\n"
    "w:\tlr $ac0.m, @0xFFC9\n\tandf $ac0.m, #4\n\tjlnz w\n"
    "\tcall g\n\tandi $ac0.m, #0x7FFF\n\tsr @0xFFCE, $ac0.m\n\tsr @0xFFCF, $ac0.l\n\tsi @0xFFC9, #1\n"
    "\tlri $ar0, #0x200\n\tsi @0xFFCB, #0x400\n\tnop\n\tnop\n\tnop\n\tnop\n\tnop\n\tnop\n\tnop\n"
    "\tloopi #0xFF\n\tsrri @$ar0, $ac1.m\n"
    "v:\tlr $ac0.m, @0xFFC9\n\tandf $ac0.m, #4\n\tjlnz v\n"
    "\tsi @0xFFFC, #0x1234\n\tsi @0xFFFD, #0x5678\n\tjmp l\n";

//the accelerator and a dma at once : 4 mails : a step , main memory address , control , an aram address (16 bit samples) ;
//8 times 4 samples to 0x800 , the step further each time
static const char* const p_both = VEC
    "e1:\ne7:\thalt\n"
    "g:\tlr $ac0.m, @0xFFFE\n\tandcf $ac0.m, #0x8000\n\tjlnz g\n\tlr $ac0.l, @0xFFFF\n\tandi $ac0.m, #0x7FFF\n\tret\n"
    "start:\tset16\n\tsi @0xFFD1, #2\n\tsi @0xFFD6, #0x7F\n\tlri $ar2, #0xFFD3\n"
    "l:\tcall g\n\tmrr $ax1.l, $ac0.l\n\tcall g\n\tsr @0xFFCE, $ac0.m\n\tsr @0xFFCF, $ac0.l\n\tsi @0xFFCD, #0x200\n"
    "\tcall g\n\tsr @0xFFC9, $ac0.l\n\tcall g\n\tlri $ar3, #0x800\n\tsi @0xFFCB, #0x400\n"
    "\tbloopi #8, c\n\tsi @0xFFD8, #0\n\tsr @0xFFD9, $ac0.l\n\tbloopi #4, b\n\tlrr $ix3, @$ar2\nb:\tsrri @$ar3, $ix3\n"
    "\taddaxl $ac0, $ax1.l\nc:\tnop\n"
    "w:\tlr $ac0.m, @0xFFC9\n\tandf $ac0.m, #4\n\tjlnz w\n"
    "\tsi @0xFFFC, #0x1234\n\tsi @0xFFFD, #0x5678\n\tjmp l\n";

static void t_echo(dsp_dut& d)
{
	d.what = "mails";
	for (u32 k = 0; k < 4; k++)
	{
		boot(d, asm_(p_echo), CSR_MASK);
		u32 ints = 0;
		for (u32 i = 0; i < 100 && !d.fails; i++)
		{
			u32 m = (u32)d.r.next() & 0x7FFEFFFF;
			send(d, m);
			if (i > 2 && d.r.pct(40))
			{
				d.posted7 = 1;
				d.cpu_w(5, CSR_MASK | CSR_PIINT);
				ints++;
			}
			d.eq("echo", (m + 0x10000) | 0x80000000, recv(d));
			wait(d, 5, CSR_INT, CSR_INT);
			d.eq("interrupt line", 1, d.v->h_irq);
			d.cpu_w(5, CSR_MASK | CSR_INT);
			d.eq("interrupt off", 0, d.cpu_r(5) & CSR_INT);
			d.eq("interrupt line off", 0, d.v->h_irq);
		}
		for (u32 i = 0; i < 200; i++)
			d.tick();
		d.eq("interrupts taken", ints, d.dram(0xF07));
		//halt stops it , a mail stays till it runs
		d.cpu_w(5, CSR_MASK | CSR_HALT);
		send(d, 5);
		for (u32 i = 0; i < 300; i++)
			d.tick();
		d.eq("halted , mail in", 0x8000, d.cpu_r(0) & 0x8000);
		d.cpu_w(5, CSR_MASK);
		d.eq("runs again", 0x80010005, recv(d));
		//the next reset hits it at work
		send(d, 7);
		for (u32 i = d.r.u32n(40); i--;)
			d.tick();
	}
}

static void t_dma(dsp_dut& d, u32 n)
{
	d.what = "dma";
	tb_rng& r = d.r;
	std::vector<u16> p = asm_(p_dma);
	std::vector<u8> ram;
	static u16 m[2][0x1000];
	for (u8& b : d.ram)
		b = (u8)r.next();
	//aram ends where main memory does : what goes past the 24 MB would be found there
	for (u8& b : d.aram)
		b = (u8)r.next() | 1;
	std::vector<u8> aram = d.aram;
	boot(d, p, 0);
	send(d, 0), send(d, 0), send(d, 0), send(d, 0);
	recv(d);
	for (u32 i = 0; i < 0x1000; i++)
		m[0][i] = d.dram(i), m[1][i] = d.iram(i);
	ram = d.ram;
	for (u32 k = 0; k < n && !d.fails; k++)
	{
		u32 ctl = r.u32n(4), len = (r.pct(70) ? r.u32n(0x100) : r.u32n(0x1200)) & ~3u, at = r.u32n(0x2000), mm = r.u32n(RAM_SIZE + 0x1000) & (r.pct(50) ? ~0u : ~0x1Fu);
		if (r.pct(10))
			mm = RAM_SIZE - 64 + r.u32n(64);
		if (r.pct(5))
			mm |= 0x7C000000;
		if (ctl == 2)
			at = 0x400 + r.u32n(0x700), len &= 0x3FF;//not over itself
		send(d, mm), send(d, at), send(d, ctl), send(d, len | r.u32n(4));
		d.eq("answer", 0x92345678, recv(d));
		u32 a = mm & 0x03FFFFFC, da = at & ~1u;
		u16* q = m[ctl >> 1];
		for (u32 i = 0; i < len; i += 2, a += 2, da++)
		{
			bool ok = a + 2 <= RAM_SIZE;
			if (ctl & 1)
			{
				if (ok)
					ram[a] = (u8)(q[da & 0xFFF] >> 8), ram[a + 1] = (u8)q[da & 0xFFF];
			}
			else
				q[da & 0xFFF] = ok ? (u16)(ram[a] << 8 | ram[a + 1]) : 0;
		}
		if (memcmp(ram.data(), d.ram.data(), ram.size()))
			d.fail("main memory", ctl, len);
		if (memcmp(aram.data(), d.aram.data(), aram.size()))
			d.fail("aram , by a dma", ctl, len);
		for (u32 i = 0; i < 0x1000; i++)
			if (m[0][i] != d.dram(i) || m[1][i] != d.iram(i))
			{
				d.fail("dsp memory", (u64)ctl << 32 | (u64)at << 16 | len, i);
				break;
			}
	}
	//reset in the middle of one
	for (u32 k = 0; k < 20 && !d.fails; k++)
	{
		send(d, 0x4000), send(d, 0), send(d, 1), send(d, 0x1000);
		for (u32 i = r.u32n(600); i--;)
			d.tick();
		boot(d, p, 0);
		send(d, 0x4000), send(d, 0x20), send(d, 1), send(d, 0x20);
		d.eq("after a reset", 0x92345678, recv(d));
	}
}

static void t_race(dsp_dut& d)
{
	d.what = "behind a dma";
	std::vector<u16> p = asm_(p_race);
	u32 lat = d.lat;
	boot(d, p, 0);
	for (u32 k = 0; k < 24 && !d.fails; k++)
	{
		d.lat = k % 6 * 40 + 2;
		u32 a = (u32)d.r.next() % (RAM_SIZE / 2) & ~3u, b = RAM_SIZE / 2 + ((u32)d.r.next() % (RAM_SIZE / 2 - 0x400) & ~3u);
		send(d, a), send(d, b);
		d.eq("answer", 0x92345678, recv(d));
		for (u32 i = 0; i < 0xFF && !d.fails; i++)
			d.eq("a word that a dma brought", (u32)d.ram[a + i * 2] << 8 | d.ram[a + i * 2 + 1], d.dram(0x600 + i));
		if (!d.fails && memcmp(&d.ram[a], &d.ram[b], 0x400))
			d.fail("a dma out of what was written behind it", a, b);
	}
	d.lat = lat;
}

static void t_both(dsp_dut& d)
{
	d.what = "accelerator and dma";
	std::vector<u16> p = asm_(p_both);
	u32 lat = d.lat, stall = d.stall, ans = 0x5678;
	for (u8& b : d.aram)
		b = (u8)d.r.next();
	boot(d, p, 0);
	d.inval(0, 0);
	for (u32 k = 0; k < 6000 && !d.fails; k++)
	{
		static const u16 steps[8] = { 0x200, 0x220, 0x1E0, 0xFE00, 0xFE20, 0xFDE0, 0x20, 0x3E0 };
		d.lat = k % 5 * 12;
		//often lines of the same few sets , back and forth : one that goes out is asked for again
		u32 step = d.r.pct(80) ? steps[d.r.u32n(8)] : d.r.u32n(0x80), at = 0x1000 + d.r.u32n(6) * 0x200 + d.r.u32n(0x40), a = d.r.u32n(0x800000) & ~3u, ctl = d.r.u32n(2);
		bool res = d.r.pct(4);
		if (res && d.r.pct(50))
			d.lat = 500;
		d.stall = res && d.r.pct(50) ? 95 : stall;
		send(d, step), send(d, a), send(d, ctl), send(d, at);
		//a reset in the middle of it , to a program that answers something else
		if (res)
		{
			for (u32 i = d.r.u32n(400); i--;)
				d.tick();
			std::vector<u16>::iterator q = std::find(p.begin(), p.end(), (u16)ans);
			if (q == p.end())
				return d.fail("no answer in the program", ans, 0);
			*q = (u16)(ans = 0x5678 + k);
			boot(d, p, 0);
			continue;
		}
		d.eq("answer", 0x92340000 | ans, recv(d));
		for (u32 i = 0; i < 32 && !d.fails; i++)
		{
			u32 w = (((at + i / 4 * step) & 0xFFFF) + i % 4) * 2;
			d.eq("a sample", (u32)d.aram[w] << 8 | d.aram[w + 1], d.dram(0x800 + i));
		}
		for (u32 i = 0; i < 0x200 && !d.fails; i++)
			d.eq("a dma's word", (u32)d.ram[a + i * 2] << 8 | d.ram[a + i * 2 + 1], d.dram(0x200 + i));
	}
	d.lat = lat, d.stall = stall;
}

//every register as reset leaves it , vs the c++ core's
static void t_reset(dsp_dut& d)
{
	d.what = "reset";
	std::string s = "\tsr @0xE00, $ar0\n\tlri $ar0, #0xE01\n\tlri $wr0, #0xFFFF\n";
	for (u32 i = 1; i < 0x20; i++)
		if (i != 8 && (i < 0xC || i > 0xF))
			s += std::string("\tsrri @$ar0, $") + dsp_reg_names[i] + "\n";
	s += "\thalt\n";
	std::vector<u16> p = asm_(s.c_str());
	boot(d, p, 0);
	wait(d, 5, CSR_HALT, CSR_HALT);
	for (u32 i = 0; i < 20; i++)
		d.tick();
	dsp_lle_state& r = REF;
	memset((void*)&r, 0, sizeof(r));
	dsp_lle_regs_reset(r);
	r.pc = 0;
	std::copy(p.begin(), p.end(), dsp_iram);
	CPU_DSP.csr = 0;
	for (u32 i = 0; i < 100 && !(CPU_DSP.csr & DSP_CSR_HALT); i++)
		dsp_exec(r);
	CPU_DSP.csr = 0;
	for (u32 i = 0; i < 27; i++)
		d.eq("a register after reset", dsp_dram[0xE00 + i], d.dram(0xE00 + i));
	//w/ the rom bit it starts at 0x8000
	d.cpu_w(5, CSR_ROM | CSR_HALT | CSR_RES);
	wait(d, 5, CSR_RES, 0);
	for (u32 i = 0; i < 20; i++)
		d.tick();
	d.eq("rom start", 0x8000, d.P(u_seq__DOT__npc));
}

//clocks , w/ the c++ core along . each body runs 100 times in a bloop
struct rate
{
	const char *name, *body;
	double max;//clocks a turn
};
static const rate rates[] = {
	{ "4 macs w/ 2 loads", "\tmaddx'ld $ax0.h, $ax1.h : $ax0.h, $ax1.h, @$ar0\n\tmaddx'ld $ax0.h, $ax1.h : $ax0.h, $ax1.h, @$ar0\n\tmaddx'ld $ax0.h, $ax1.h : $ax0.h, $ax1.h, @$ar0\n\tmaddx'ld $ax0.h, $ax1.h : $ax0.h, $ax1.h, @$ar0\n", 4 },
	{ "one mac", "\tmaddx'ld $ax0.h, $ax1.h : $ax0.h, $ax1.h, @$ar0\n", 1 },
	{ "copy a word", "\tlrri $ac0.m, @$ar0\n\tsrri @$ar3, $ac0.m\n", 2 },
	{ "4 adds in a row", "\tadd $ac0, $ac1\n\tadd $ac1, $ac0\n\tadd $ac0, $ac1\n\taddp $ac0\n", 4 },
	{ "multiplier from an accumulator just made", "\tadd $ac0, $ac1\n\tmulc $ac0.m, $ax0.h\n", 3 },
	{ "address from memory", "\tlrr $ar1, @$ar0\n\tlrr $ac0.m, @$ar1\n", 3 },
	{ "address from an accumulator", "\tmrr $ar1, $ac1.m\n\tlrr $ac0.m, @$ar1\n", 3 },
	{ "jump , always", "\tjmp n\n\tnop\nn:\tnop\n", 3 },
	{ "test and jump , taken", "\ttst $ac0\n\tjz n\n\tnop\nn:\tnop\n", 8 },
	{ "test and jump , not taken", "\ttst $ac0\n\tjnz n\n\tnop\nn:\tnop\n", 9 },
	{ "call and ret", "\tcall sub\n\tnop\n", 6 },
	{ "loopi of 10", "\tloopi #10\n\tsrri @$ar3, $ac0.l\n", 13 },
	{ "bloopi of 2", "\tbloopi #2, n\n\tnop\nn:\tnop\n", 8 },
	{ "write prod.m1", "\tclrp\n\tmrr $prod.m1, $ac0.m\n\tnop\n", 6 },
	{ "register read", "\tlrs $ac0.m, @0xCD\n\tnop\n", 6 },
	{ "register write", "\tsrs @0xCD, $ac0.m\n\tnop\n", 2 },
	{ "adpcm sample to memory", "\tlrr $ix3, @$ar1\n\tsrri @$ar3, $ix3\n", 6 },
	{ "raw sample to memory", "\tlrr $ix3, @$ar2\n\tsrri @$ar3, $ix3\n", 9 },
};
static void t_rate(dsp_dut& d)
{
	d.what = "clocks";
	d.lockstep = true;
	d.up();
	for (u32 i = 0; i < ARAM_SIZE; i++)
		d.aram[i] = dspif_aram_rw()[i] = (u8)(i * 37 + (i >> 8));
	fprintf(out, "%-44s %8s %8s\n", "clocks a turn , the loop's nop off", "c++", "rtl");
	for (const rate& t : rates)
	{
		std::string s = "\tbloopi #100, e\n";
		s += t.body;
		s += "e:\tnop\n\tnop\n\thalt\nsub:\tret\n";
		std::vector<u16> p = asm_(s.c_str());
		dsp_lle_state& r = REF;
		memset((void*)&r, 0, sizeof(r));
		dsp_lle_regs_reset(r);
		memset(dsp_iram, 0, sizeof(dsp_iram));
		memset(dsp_dram, 0, sizeof(dsp_dram));
		std::copy(p.begin(), p.end(), dsp_iram);
		r.pc = 0;
		r.cr = 0xFF;
		r.ar[0] = 0x100, r.ar[1] = 0xFFDD, r.ar[2] = 0xFFD3, r.ar[3] = 0x800;
		if (strstr(t.name, "address"))
			r.ar[1] = 0;
		r.ifx[0xD6] = 0x7F;
		r.ifx[0xD9] = 2;
		if (strstr(t.name, "raw"))
			r.ifx[0xD1] = 2;
		for (u32 i = 0; i < 16; i++)
			r.ifx[0xA0 + i] = (u16)(0x100 * i);
		r.sr |= DSR_IE;
		CPU_DSP.csr = 0;
		CPU_DSP.cmb_valid = CPU_DSP.dmb_valid = 0;
		d.load(true);
		d.hlt(false);
		d.v->eval();
		u64 c0 = d.t.clk, y0 = d.ref_cyc;
		for (u32 i = 0; i < 40000 && !d.fails && !d.P(u_hw__DOT__hlt); i++)
		{
			d.tick();
		}
		double c = (double)(d.t.clk - c0) / 100 - 1, q = (double)(d.ref_cyc - y0) / 100 - 1;
		d.drain();
		d.compare(true);
		fprintf(out, "%-44s %8.2f %8.2f\n", t.name, q, c);
		if (c > t.max + 0.4)
			d.fail(t.name, (u64)t.max, (u64)c);
	}
}

int dsp_programs(dsp_dut& d)
{
	d.lockstep = false;
	for (u32 i = 0; i < 4; i++)
		d.tick();
	t_echo(d);
	t_dma(d, 400);
	t_race(d);
	t_both(d);
	t_reset(d);
	t_rate(d);
	return (int)d.fails;
}
