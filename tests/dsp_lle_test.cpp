//lle dsp core : assembler / disassembler , every instruction against a wii's dsp (data/dsp_wii_ops.bin) , stacks , loops ,
//exceptions , dma , mails , accelerator (pcm , adpcm) , a ucode of ours through the cpu side interface
//expected values marked wii were measured (docs/hw/DSP.md) , the rest is documented
#include "unit.h"
#include "gc/gc.h"
#include "gc/gc_config.h"
#include "gc/gc_context.h"
#include "gc/sched.h"
#include "gc/dsp/dsp.h"
#include "gc/dsp/dsp_core.h"
#include "gc/dsp/dsp_isa.h"
#include "gc/dsp/dsp_lle.h"
#include "gc/mem/mem.h"
#include <string>
#include <vector>

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d : %s\n",__FILE__,__LINE__,#c); } } while(0)
#define EQ(a, b) do { u64 x_ = (u64)(a), y_ = (u64)(b); if (x_ != y_) { fails++; printf("FAIL %s:%d : %s = %llX , not %llX\n",__FILE__,__LINE__,#a,(unsigned long long)x_,(unsigned long long)y_); } } while(0)

#define DSPR(o) (0xCC005000 + (o))
#define S (gc_ctx()->dsp.lle)

static void run(u64 n)
{
	u64 t = sched_now() + n;
	while (sched_next <= t)
	{
		if (sched_next > sched_cyc)
			sched_cyc = sched_next;
		sched_run_due();
	}
	sched_cyc = t;
	sched_run_due();
}

//the core on for a test , the hle again after it
struct lle_on
{
	lle_on()
	{
		gc_cfg.dsp_lle = true;
		dsp_init();
		gc_reset(0x80003100);
		dsp_isa_init();
	}
	~lle_on()
	{
		gc_cfg.dsp_lle = false;
		dsp_init();
		gc_reset(0x80003100);
	}
};

static std::vector<u16> as(const char* src)
{
	std::vector<u16> w(0x1000);
	char err[256];
	s32 n = dsp_asm(src, w.data(), 0x1000, err, sizeof(err));
	if (n < 0)
	{
		fails++;
		printf("FAIL asm : %s\n", err);
		n = 0;
	}
	w.resize((size_t)n);
	return w;
}

//assembled at 0 , run from 0x10 till it sits on a "halt" , the dsp's cycles
static u64 go(const char* src, u32 max = 100000)
{
	std::vector<u16> w = as(src);
	memset(dsp_iram, 0, sizeof(dsp_iram));
	memcpy(dsp_iram, w.data(), w.size() * 2);
	memset(dsp_dram, 0, sizeof(dsp_dram));
	dsp_lle_regs_reset(S);
	S.pc = 0x10;
	for (u32 i = 0; i < max && dsp_iram[S.pc & 0xFFF] != 0x0021; i++)
	{
		S.cyc += dsp_exec(S);
		S.cyc += S.stall;
		S.stall = 0;
	}
	CHECK(dsp_iram[S.pc & 0xFFF] == 0x0021);
	return S.cyc;
}

//exceptions count at 0x0FF0 + n
#define VEC "\tjmp 0x10\n\tjmp x1\n\tjmp bad\n\tjmp x3\n\tjmp x4\n\tjmp x5\n\tjmp bad\n\tjmp x7\n"
#define X(n) "x" #n ":\tsr @0x0FE0, $ac0.m\n\tlr $ac0.m, @0x0FF" #n "\n\taddis $ac0, #1\n\tsr @0x0FF" #n ", $ac0.m\n\tlr $ac0.m, @0x0FE0\n\trti\n"
#define XS "\thalt\nbad:\tjmp bad\n" X(1) X(3) X(4) X(5) X(7)

static void t_asm()
{
	dsp_isa_init();
	u32 bad = 0, diff = 0;
	for (u32 op = 0; op < 0x10000; op++)
	{
		if (dsp_op_of[op] == DOP_BAD)
		{
			bad++;
			continue;
		}
		char t[128], err[128];
		u16 w[4];
		u32 n = dsp_dis((u16)op, 0x1234, t, sizeof(t));
		s32 k = dsp_asm(t, w, 4, err, sizeof(err));
		if (k != (s32)n)
		{
			if (diff++ < 4)
				printf("asm : %04X %s -> %d %s\n", op, t, k, k < 0 ? err : "");
			continue;
		}
		//what isn't decoded may differ , the text can't
		char t2[128];
		dsp_dis(w[0], 0x1234, t2, sizeof(t2));
		if (strcmp(t, t2) || dsp_op_of[w[0]] != dsp_op_of[op] || (n == 2 && w[1] != 0x1234))
		{
			if (diff++ < 4)
				printf("asm : %04X %s -> %04X %s\n", op, t, w[0], t2);
		}
	}
	EQ(diff, 0);
	EQ(bad, 1218);
	char err[128];
	u16 w[16];
	CHECK(dsp_asm("\tlri $ar0, nolabel\n", w, 16, err, sizeof(err)) < 0);
	CHECK(dsp_asm("\tsbset #5\n", w, 16, err, sizeof(err)) < 0);
	//outside the memory , a two word op over its end
	CHECK(dsp_asm(".org -1\n\tnop\n", w, 16, err, sizeof(err)) < 0);
	CHECK(dsp_asm(".org 17\n\tnop\n", w, 16, err, sizeof(err)) < 0);
	CHECK(dsp_asm(".org 15\n\tlri $ar0, #1\n", w, 16, err, sizeof(err)) < 0);
	EQ(dsp_asm(".org x-1\n\tnop\nx equ 5\n", w, 16, err, sizeof(err)), 5);
	//an equ of a later label
	EQ(dsp_asm("e equ x-1\n\tlri $ar0, #e\n\tnop\nx:\n", w, 16, err, sizeof(err)), 3);
	EQ(w[1], 2);
}

//one instruction a case , state before and after : 32 registers , 16 words of dram at 0x0E20 , 4 words of code
static void t_wii_ops()
{
	FILE* f = fopen(NGC_TEST_DATA "/dsp_wii_ops.bin", "rb");
	CHECK(f != 0);
	if (!f)
		return;
	u8 b[200];
	u32 n = 0, bad = 0;
	while (fread(b, 1, 200, f) == 200)
	{
		u16 w[100], r[48];
		for (u32 i = 0; i < 100; i++)
			w[i] = (u16)(b[i * 2] << 8 | b[i * 2 + 1]);
		const u16 *in = w, *op = w + 48, *out = w + 52;
		dsp_lle_state& s = S;
		dsp_lle_regs_reset(s);
		for (u32 i = 0; i < 4; i++)
		{
			s.ar[i] = in[i];
			s.ix[i] = in[4 + i];
			s.wr[i] = in[8 + i];
		}
		for (u32 i = 0; i < 2; i++)
		{
			s.ac[i] = (s64)(s8)in[16 + i] * (1ll << 32) + ((s64)in[30 + i] << 16) + in[28 + i];
			s.ax[i] = (u32)in[26 + i] << 16 | in[24 + i];
		}
		s.cr = in[18] & 0xFF;
		s.sr = in[19] & 0xFEFF;
		s.pl = in[20];
		s.pm1 = in[21];
		s.ph = in[22] & 0xFF;
		s.pm2 = in[23];
		memcpy(dsp_dram + 0xE20, in + 32, 32);
		memset(dsp_iram, 0, sizeof(dsp_iram));
		memcpy(dsp_iram + 0x200, op, 8);
		//the code after them , ilrr reads it
		static const u16 tail[4] = { 0x00F3, 0x0E13, 0x8E00, 0x00E0 };
		memcpy(dsp_iram + 0x204, tail, 8);
		s.pc = 0x200;
		for (u32 i = 0; i < 64 && s.pc != 0x204; i++)
			dsp_exec(s);
		for (u32 i = 0; i < 4; i++)
		{
			r[i] = s.ar[i];
			r[4 + i] = s.ix[i];
			r[8 + i] = s.wr[i];
			r[12 + i] = out[12 + i];
		}
		for (u32 i = 0; i < 2; i++)
		{
			r[16 + i] = (u16)(s.ac[i] >> 32);
			r[30 + i] = (u16)(s.ac[i] >> 16);
			r[28 + i] = (u16)s.ac[i];
			r[26 + i] = (u16)(s.ax[i] >> 16);
			r[24 + i] = (u16)s.ax[i];
		}
		r[18] = s.cr;
		r[19] = s.sr;
		r[20] = s.pl;
		//only the sum of the product's halves is modelled
		dsp_lle_state o = s;
		o.pl = out[20];
		o.pm1 = out[21];
		o.ph = out[22];
		o.pm2 = out[23];
		bool ok = dsp_prod(o) == dsp_prod(s);
		r[21] = out[21];
		r[22] = out[22];
		r[23] = out[23];
		memcpy(r + 32, dsp_dram + 0xE20, 32);
		//the cases' own slot moves these , they are the wii's bookkeeping
		n++;
		if (!ok || memcmp(r, out, 96))
		{
			if (bad++ < 8)
			{
				char t[128];
				dsp_dis(op[0], op[1], t, sizeof(t));
				printf("wii op %u : %04X %04X %s :", n - 1, op[0], op[1], t);
				for (u32 i = 0; i < 48; i++)
				{
					if (r[i] != out[i])
						printf(" [%u] %04X not %04X", i, r[i], out[i]);
				}
				printf("%s\n", ok ? "" : " product");
			}
		}
	}
	fclose(f);
	CHECK(n > 1500);
	EQ(bad, 0);
}

static void t_loops()
{
	//counts in ac0.l , ac0.m (all wii)
	static const struct
	{
		const char* src;
		u32 l, m;
	} t[] = {
		{ "\tbloopi #3, e\n\tinc $ac0\ne:\tincm $ac0\n", 3, 3 },
		{ "\tbloopi #0, e\n\tinc $ac0\ne:\tincm $ac0\n", 0, 0 },
		{ "\tbloopi #3, e\n\tinc $ac0\n\taddi $ac0, #0x10\ne equ x-1\nx:\n", 3, 0x30 },
		{ "\tbloopi #3, e\n\tinc $ac0\n\tbloopi #4, e\n\tnop\ne:\tincm $ac0\n", 1, 4 },
		{ "\tbloopi #3, e\n\tinc $ac0\n\tbloopi #4, f\n\tnop\nf:\tincm $ac0\ne:\tnop\n", 3, 12 },
		//a block of one word is missed
		{ "\tbloopi #3, e\ne:\tinc $ac0\n\tnop\n", 1, 0 },
		{ "\tbloopi #3, e\n\taddi $ac0, #0x10\ne equ x-1\nx:\n\tnop\n", 0, 0x30 },
		{ "\tbloopi #3, e\n\tinc $ac0\n\tloopi #5\ne:\tincm $ac0\n", 3, 15 },
		{ "\tbloopi #3, e\n\tinc $ac0\ne:\tloopi #5\n\tincm $ac0\n", 11, 5 },
		{ "\tbloopi #3, e\n\tinc $ac0\n\tloopi #0\ne:\tincm $ac0\n", 3, 0 },
		{ "\tbloopi #3, e\n\tinc $ac0\n\tifz\ne:\tincm $ac0\n", 3, 0 },
		{ "\tbloopi #3, e\n\tinc $ac0\n\tjz fin\ne equ x-1\nx:\n", 1, 0 },
		{ "\tlri $ax0.l, #300\n\tloop $ax0.l\n\tinc $ac0\n", 300, 0 },
		{ "\tlri $ac1.m, #0x8001\n\tbloop $ac1.m, e\n\tnop\ne:\tinc $ac0\n", 0x8001, 0 },
		//40 bit mode : the count saturates
		{ "\tset40\n\tlri $ac1.m, #0x100\n\tlri $ac1.h, #1\n\tbloop $ac1.m, e\n\tnop\ne:\tinc $ac0\n", 0x7FFF, 0 },
		{ "\tcall s\n\tcall s\n\tjmp fin\ns:\tinc $ac0\n\tret\n", 2, 0 },
	};
	for (const auto& c : t)
	{
		int was = fails;
		go((std::string("\t.org 0x10\n") + c.src + "fin:\thalt\n").c_str(), 400000);
		EQ((u16)S.ac[0], c.l);
		EQ((u16)(S.ac[0] >> 16), c.m);
		if (fails != was)
			printf("%s", c.src);
	}
}

static void t_stacks_exceptions()
{
	//4 values fit , nothing masks the 5th's exception , it is one instruction late (wii)
	go(VEC "\t.org 0x10\n\tlri $st1, #1\n\tlri $st1, #2\n\tlri $st1, #3\n\tlri $st1, #4\n\tnop\n\tnop\n" XS);
	EQ(dsp_dram[0xFF1], 0);
	EQ(S.st[1], 4);
	go(VEC "\t.org 0x10\n\tlri $st1, #1\n\tlri $st1, #2\n\tlri $st1, #3\n\tlri $st1, #4\n\tlri $st1, #5\n\tinc $ac1\n\tinc $ac1\n" XS);
	EQ(dsp_dram[0xFF1], 1);
	EQ(S.st[1], 5);
	//a pop of none
	go(VEC "\t.org 0x10\n\tmrr $ax0.l, $st3\n\tnop\n\tnop\n\tnop\n" XS);
	EQ(dsp_dram[0xFF1], 1);
	//only bloop writes st2 , it reads 0 w/o one
	go(VEC "\t.org 0x10\n\tlri $st2, #0x123\n\tmrr $ax0.l, $st2\n\tnop\n\tnop\n" XS);
	EQ((u16)S.ax[0], 0);
	EQ(dsp_dram[0xFF1], 0);
	//lifo
	go(VEC "\t.org 0x10\n\tlri $st0, #1\n\tlri $st0, #2\n\tmrr $ax0.l, $st0\n\tmrr $ax0.h, $st0\n" XS);
	EQ(S.ax[0], 0x00010002);
}

#define ACC(f, sa, ea, ca) "\tsi @0xFFD1, #" f "\n\tsi @0xFFD4, #0\n\tsi @0xFFD5, #" sa "\n\tsi @0xFFD6, #0\n\tsi @0xFFD7, #" ea "\n\tsi @0xFFD8, #0\n\tsi @0xFFD9, #" ca "\n"
#define GET "\tlr $ac0.m, @0xFFDD\n\tsrri @$ar0, $ac0.m\n"
#define RAW "\tlr $ac0.m, @0xFFD3\n\tsrri @$ar0, $ac0.m\n"

static void t_accelerator()
{
	u8* a = dspif_aram_rw();
	static const u8 d[16] = { 0x25, 0xA1, 0xE0, 0xE4, 0x90, 0x60, 0x6D, 0x6E, 0x37, 0x4A, 0x7A, 0xF8, 0xB5, 0x61, 0x62, 0xF6 };
	memcpy(a, d, 16);
	//raw , the sizes , the end -> the start , the exception only w/ IE
	go(VEC "\t.org 0x10\n\tlri $cr, #0xFF\n\tlri $sr, #0x200\n" ACC("2", "1", "3", "2") RAW RAW RAW ACC("1", "0", "9", "3") RAW RAW ACC("0", "0", "9", "1") RAW RAW "\tnop\n\tnop\n" XS);
	static const u16 raw[7] = { 0x9060, 0x6D6E, 0xE0E4, 0xE4, 0x90, 5, 0xA };
	for (u32 i = 0; i < 7; i++)
		EQ(dsp_dram[i], raw[i]);
	EQ(dsp_dram[0xFF3], 1);
	go(VEC "\t.org 0x10\n" ACC("2", "0", "1", "1") RAW "\tlri $sr, #0x200\n\tnop\n\tnop\n" XS);
	EQ(dsp_dram[0xFF3], 0);
	//pcm16 , gain 1/2 , at the end the last one stays (wii)
	go(VEC "\t.org 0x10\n\tlri $sr, #0x200\n" ACC("0xA", "0", "2", "0") "\tsi @0xFFDA, #0\n\tsi @0xFFDE, #0x400\n\tsi @0xFFDB, #0\n\tsi @0xFFDC, #0\n" GET GET GET GET "\tnop\n\tnop\n" XS);
	static const u16 pcm[4] = { 0x12D0, 0xF072, 0xC830, 0xC830 };
	for (u32 i = 0; i < 4; i++)
		EQ(dsp_dram[i], pcm[i]);
	EQ(dsp_dram[0xFF5], 1);
	//pcm8 : unsigned . gain scale 1 : the low 16 bits , no saturation (wii)
	go(VEC "\t.org 0x10\n" ACC("9", "0", "9", "0") "\tsi @0xFFDE, #0x800\n\tsi @0xFFDC, #0\n" GET GET ACC("0x1A", "0", "9", "0") "\tsi @0xFFDB, #0\n\tsi @0xFFDC, #0\n" GET GET XS);
	EQ(dsp_dram[0], 0x25);
	EQ(dsp_dram[1], 0xA1);
	EQ(dsp_dram[2], 0x0800);
	EQ(dsp_dram[3], 0x2000);
	//adpcm : predictor 1 , 2 of history , across a frame header
	static const u8 ad[16] = { 0x13, 0x17, 0x8F, 0, 0, 0, 0, 0x01, 0x25, 0x70, 0, 0, 0, 0, 0, 0 };
	memcpy(a, ad, 16);
	go(VEC "\t.org 0x10\n\tsi @0xFFA2, #0x0C00\n\tsi @0xFFA3, #0xFD00\n\tsi @0xFFA4, #0x0400\n\tsi @0xFFA5, #0\n" ACC("0", "2", "0x1F", "2") "\tsi @0xFFDA, #0x13\n\tsi @0xFFDB, #0x40\n\tsi @0xFFDC, #0x20\n" GET GET GET GET ACC("0", "2", "0x1F", "0xF") "\tsi @0xFFDA, #0x13\n\tsi @0xFFDB, #0\n\tsi @0xFFDC, #0\n" GET GET "\tlr $ac0.m, @0xFFDA\n\tsrri @$ar0, $ac0.m\n\tlr $ac0.m, @0xFFD9\n\tsrri @$ar0, $ac0.m\n" XS);
	s32 h1 = 0x40, h2 = 0x20;
	static const s32 nib[4] = { 1, 7, -8, -1 };
	for (u32 i = 0; i < 4; i++)
	{
		s32 v = (nib[i] * 8 * 2048 + 1024 + 0x0C00 * h1 - 0x300 * h2) >> 11;
		EQ(dsp_dram[i], (u16)v);
		h2 = h1;
		h1 = v;
	}
	EQ(dsp_dram[4], 8);
	//the header 0x25 : scale 32 , predictor 2
	EQ(dsp_dram[5], (u16)((7 * 32 * 2048 + 1024 + 0x0400 * 8) >> 11));
	EQ(dsp_dram[6], 0x25);
	EQ(dsp_dram[7], 0x13);
	//raw write , w/ the write bit only
	go(VEC "\t.org 0x10\n\tsi @0xFFD1, #2\n\tsi @0xFFD6, #0\n\tsi @0xFFD7, #0xFF\n\tsi @0xFFD8, #0x8000\n\tsi @0xFFD9, #4\n\tsi @0xFFD3, #0xBEEF\n\tsi @0xFFD8, #0\n\tsi @0xFFD3, #0x1111\n" XS);
	EQ(a[8] << 8 | a[9], 0xBEEF);
	EQ(a[10] << 8 | a[11], 0);
}

static void t_cycles()
{
	//wii : a cycle a word , jumps not taken 3 , one word flow 2 , ilrr 3 , ACDSAMP every 4th at the earliest
	static const struct
	{
		const char* src;
		u32 c;
	} t[] = {
		{ "\tnop\n\tmul $ax0.l, $ax0.h\n\tlri $ax0.l, #1\n", 4 },
		{ "\tjmp a\na:\n", 2 },
		{ "\tjz a\n\tnop\na:\n", 4 },
		{ "\ttst $ac0\n\tjnz a\na:\n", 4 },
		{ "\tcall s\n\tjmp x\ns:\tret\nx:\n", 6 },
		{ "\tilrr $ac0.m, @$ar0\n", 3 },
		{ "\tloopi #9\n\tnop\n", 10 },
		{ "\tlr $ax0.l, @0xFFDD\n\tlr $ax0.l, @0xFFDD\n\tlr $ax0.l, @0xFFDD\n", 10 },
	};
	for (const auto& c : t)
	{
		int was = fails;
		EQ(go((std::string("\t.org 0x10\n") + c.src + "\thalt\n").c_str()), c.c);
		if (fails != was)
			printf("%s", c.src);
	}
}

static void mail_to(u32 m)
{
	WriteMem16(DSPR(DSP_CMB_HI), (u16)(m >> 16));
	WriteMem16(DSPR(DSP_CMB_LO), (u16)m);
	for (u32 n = 0; (ReadMem16(DSPR(DSP_CMB_HI)) & 0x8000) && n < 1000; n++)
		run(100);
	CHECK(!(ReadMem16(DSPR(DSP_CMB_HI)) & 0x8000));
}

static u32 mail_from()
{
	for (u32 n = 0; !(ReadMem16(DSPR(DSP_DMB_HI)) & 0x8000) && n < 10000; n++)
		run(100);
	return ReadMem32(DSPR(DSP_DMB_HI));
}

//a ucode that takes (address , bytes) , fetches them , adds 1 to each word , writes them back and mails + interrupts
static void t_ucode()
{
	std::vector<u16> w = as(R"(
	jmp 0x10
	.org 0x0E
	jmp cpuint
	.org 0x10
	lri $cr, #0xFF
	clr $ac0
	sr @0x0110, $ac0.m
	lri $sr, #0x800
	si @0xFFFC, #0x8ABC
	si @0xFFFD, #0x0001
next:
	call get
	sr @0x0100, $ac0.m
	sr @0x0101, $ac0.l
	call get
	sr @0x0102, $ac0.l
	lri $ax1.l, #0
	call dma
	lri $ar0, #0x0200
	lr $ac1.m, @0x0102
	lsr $ac1, #-1
	bloop $ac1.m, e
	lrr $ac0.m, @$ar0
	addis $ac0, #1
e:	srri @$ar0, $ac0.m
	lri $ax1.l, #1
	call dma
	si @0xFFFC, #0x8ABC
	lr $ac0.m, @0x0110
	sr @0xFFFD, $ac0.m
	si @0xFFFB, #1
	jmp next
get:
	lrs $ac0.m, @0xFFFE
	andcf $ac0.m, #0x8000
	jlnz get
	lrs $ac0.l, @0xFFFF
	andi $ac0.m, #0x7FFF
	ret
dma:
	lr $ac0.m, @0x0100
	srs @0xFFCE, $ac0.m
	lr $ac0.m, @0x0101
	srs @0xFFCF, $ac0.m
	si @0xFFCD, #0x0200
	sr @0xFFC9, $ax1.l
	lr $ac0.m, @0x0102
	srs @0xFFCB, $ac0.m
busy:
	lrs $ac0.m, @0xFFC9
	andf $ac0.m, #4
	jlnz busy
	ret
cpuint:
	sr @0x0111, $ac0.m
	lr $ac0.m, @0x0110
	addis $ac0, #1
	sr @0x0110, $ac0.m
	lr $ac0.m, @0x0111
	rti
)");
	for (u32 i = 0; i < w.size(); i++)
		WriteMem16(0x80010000 + i * 2, w[i]);
	for (u32 i = 0; i < 32; i++)
		WriteMem16(0x80020000 + i * 2, (u16)(i * 0x111));
	WriteMem16(DSPR(DSP_CSR), DSP_CSR_BOOTROM | DSP_CSR_HALT | DSP_CSR_RES);
	run(DSP_RES_CYC);
	WriteMem16(DSPR(DSP_CSR), DSP_CSR_BOOTROM);
	EQ(mail_from(), 0x8071FEED);
	u32 bytes = (u32)(w.size() * 2 + 31) & ~31;
	const u32 boot[10] = { 0x80F3A001, 0x00010000, 0x80F3C002, 0, 0x80F3A002, bytes, 0x80F3B002, 0, 0x80F3D001, 0x10 };
	for (u32 m : boot)
		mail_to(m);
	EQ(mail_from(), 0x8ABC0001);
	CHECK(!(ReadMem16(DSPR(DSP_CSR)) & DSP_CSR_DSPINT));
	mail_to(0x80020000);
	mail_to(0x80000000 | 64);
	EQ(mail_from(), 0x8ABC0000);
	CHECK(ReadMem16(DSPR(DSP_CSR)) & DSP_CSR_DSPINT);
	for (u32 i = 0; i < 32; i++)
		EQ(ReadMem16(0x80020000 + i * 2), i * 0x111 + 1);
	//asleep in its mail loop : an interrupt from the cpu gets it , once
	run(1000000);
	WriteMem16(DSPR(DSP_CSR), DSP_CSR_BOOTROM | DSP_CSR_PIINT);
	run(10000);
	EQ(dsp_dram[0x110], 1);
	//halted it stands still , then goes on
	WriteMem16(DSPR(DSP_CSR), DSP_CSR_BOOTROM | DSP_CSR_HALT);
	u64 cyc = S.cyc;
	run(100000);
	EQ(S.cyc, cyc);
	WriteMem16(DSPR(DSP_CSR), DSP_CSR_BOOTROM);
	mail_to(0x80020000);
	mail_to(0x80000000 | 4);
	EQ(mail_from(), 0x8ABC0001);
	EQ(ReadMem16(0x80020000), 2);
	EQ(ReadMem16(0x80020004), 0x223);
}

//the same run twice : the same cycle count and memory
static void t_deterministic()
{
	u64 c[2];
	for (u64& x : c)
	{
		gc_reset(0x80003100);
		t_ucode();
		x = S.cyc;
	}
	EQ(c[0], c[1]);
}

static int dsp_lle_tests()
{
	fails = 0;
	lle_on on;
	t_asm();
	t_wii_ops();
	t_loops();
	t_stacks_exceptions();
	t_accelerator();
	t_cycles();
	gc_reset(0x80003100);
	t_ucode();
	t_deterministic();
	return fails;
}
UNIT_TEST(dsp_lle, dsp_lle_tests);
