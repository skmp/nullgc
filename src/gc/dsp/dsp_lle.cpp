//lle dsp core : memories , hardware registers , dma , accelerator , boot , time (docs/hw/DSP.md)
//runs on the emulation thread from a scheduler event : every LLE_SLICE dsp cycles it catches up to the cpu's time .
//what the cpu does to the dsp meanwhile is seen from the start of the slice on , what the dsp does shows at its end
#include "dsp.h"
#include "dsp_core.h"
#include "dsp_lle.h"
#include "dsp_isa.h"
#include "gc/gc_config.h"
#include "gc/gc_context.h"
#include "gc/cpu_if.h"
#include "gc/sched.h"
#include "gc/mem/gmem.h"
#include "gc/host/video_out.h"
#include <algorithm>

#define lle (gc_ctx()->dsp.lle)

u16 dsp_iram[DSP_IRAM_N];
u16 dsp_dram[DSP_DRAM_N];
static u16 dsp_irom[DSP_IROM_N];
static u16 dsp_coef[DSP_COEF_N];
static bool have_irom, have_coef;//the user's
dsp_lle_stats dsp_stats;
u16 dsp_op_pc;
static u64 side_n;//stores and accelerator accesses so far

//run states
enum
{
	LLE_OFF,//in reset
	LLE_RUN,
	LLE_SLEEP,//an idle loop only the cpu can end
};

//dsp cycles a scheduler event covers , ~1.6 us
#define LLE_SLICE 128
//a sleeping dsp notices the cpu this much later
#define LLE_WAKE 16

//hardware registers , offsets in 0xFF00
#define IFX_COEF 0xA0
#define IFX_DSCR 0xC9
#define IFX_DSBL 0xCB
#define IFX_DSPA 0xCD
#define IFX_DSMAH 0xCE
#define IFX_DSMAL 0xCF
#define IFX_FORMAT 0xD1
#define IFX_ACDRAW 0xD3
#define IFX_ACSAH 0xD4
#define IFX_ACSAL 0xD5
#define IFX_ACEAH 0xD6
#define IFX_ACEAL 0xD7
#define IFX_ACCAH 0xD8
#define IFX_ACCAL 0xD9
#define IFX_PSCALE 0xDA
#define IFX_YN1 0xDB
#define IFX_YN2 0xDC
#define IFX_ACDSAMP 0xDD
#define IFX_GAIN 0xDE
#define IFX_ACIN 0xDF
#define IFX_AMDM 0xEF
#define IFX_DIRQ 0xFB
#define IFX_DMBH 0xFC
#define IFX_DMBL 0xFD
#define IFX_CMBH 0xFE
#define IFX_CMBL 0xFF

#define DSCR_DIR 1//1 : to main memory
#define DSCR_IMEM 2
#define DSCR_BUSY 4

//dma : cycles to start , bytes a cycle after that (a wii's)
#define DMA_SETUP 8
#define DMA_CYC_B 4

static FILE* trace;

//what the log says once : a kind and a 16 bit address (or opcode)
enum
{
	ONCE_OP,
	ONCE_IROM,
	ONCE_FETCH,
	ONCE_ACW,
	ONCE_DMA,
	ONCE_IFX_RD,
	ONCE_IFX_WR,
	ONCE_COEF,
	ONCE_DRD,
	ONCE_DWR,
	ONCE_CALL,
	ONCE_KINDS,
};

static bool once(u32 kind, u32 a)
{
	static u8 seen[ONCE_KINDS][0x10000 / 8];
	u8* p = &seen[kind][(a & 0xFFFF) >> 3];
	u8 m = (u8)(1 << (a & 7));
	bool r = !(*p & m);
	*p |= m;
	return r;
}

static void regs_log(const dsp_lle_state& s)
{
	printf("dsp:   ar %04X %04X %04X %04X ix %04X %04X %04X %04X ax %08X %08X ac %010llX %010llX st0 %04X sr %04X\n", s.ar[0], s.ar[1], s.ar[2], s.ar[3],
	       s.ix[0], s.ix[1], s.ix[2], s.ix[3], s.ax[0], s.ax[1], (unsigned long long)s.ac[0] & 0xFFFFFFFFFFull, (unsigned long long)s.ac[1] & 0xFFFFFFFFFFull, s.st[0], s.sr);
}

void dsp_lle_unknown(const dsp_lle_state& s, u16 op)
{
	if (once(ONCE_OP, op))
		printf("dsp: unknown instruction %04X at %04X\n", op, dsp_op_pc);
}

void dsp_lle_halt()
{
	dspif_halt();
}

u16 dsp_imem_rd(u16 a)
{
	if (a < DSP_IRAM_N)
		return dsp_iram[a];
	if (a >= 0x8000 && a < 0x8000 + DSP_IROM_N)
	{
		if (!have_irom && once(ONCE_IROM, dsp_op_pc))
			printf("dsp: %04X reads the instruction rom (at %04X) , there is none (--dsp-rom)\n", dsp_op_pc, a);
		return dsp_irom[a & (DSP_IROM_N - 1)];
	}
	if (once(ONCE_FETCH, a >> 12))
		printf("dsp: instruction fetch outside the memories , %04X\n", a);
	return 0;
}

//accelerator exceptions : one that is masked when it happens is lost
static void acc_raise(dsp_lle_state& s, u32 n)
{
	if (s.sr & DSR_IE)
		s.exc |= 1 << n;
}

//accelerator , 27 bit addresses in samples of the format's size , aram past the end reads 0
static u32 ifx32(const dsp_lle_state& s, u32 r)
{
	return (s.ifx[r] << 16) | s.ifx[r + 1];
}
static u32 acc_addr(const dsp_lle_state& s, u32 r)
{
	return ifx32(s, r) & 0x07FFFFFF;
}

static u8 aram_b(u32 a)
{
	return a < ARAM_SIZE ? dspif_aram()[a] : 0;
}

//the current address after an access , true if that was the last one
static bool acc_next(dsp_lle_state& s, u32 a)
{
	bool end = a == acc_addr(s, IFX_ACEAH);
	a = end ? acc_addr(s, IFX_ACSAH) : (a + 1) & 0x07FFFFFF;
	s.ifx[IFX_ACCAH] = (u16)((s.ifx[IFX_ACCAH] & 0x8000) | a >> 16);
	s.ifx[IFX_ACCAL] = (u16)a;
	return end;
}

//a sample's bits at a , size : 0 a nibble , 1 a byte , 2 , 3 a word
static u16 acc_fetch(u32 a, u32 size)
{
	if (size == 0)
	{
		if ((a & 3) == 0)
			dsp_stats.acc_words++;
		return a & 1 ? aram_b(a >> 1) & 15 : aram_b(a >> 1) >> 4;
	}
	if (size == 1)
	{
		if ((a & 1) == 0)
			dsp_stats.acc_words++;
		return aram_b(a);
	}
	dsp_stats.acc_words++;
	return (u16)(aram_b(a * 2) << 8 | aram_b(a * 2 + 1));
}

static s16 clamp16(s64 v)
{
	return (s16)(v < -0x8000 ? -0x8000 : v > 0x7FFF ? 0x7FFF
	                                                : v);
}

//the sample at the current address , from the registers as they are
static u16 acc_decode(const dsp_lle_state& s)
{
	u32 f = s.ifx[IFX_FORMAT];
	u32 src = (f >> 2) & 3;
	s64 v;
	if (src & 1)
		v = (s64)(s16)s.ifx[IFX_ACIN] * (s16)s.ifx[IFX_GAIN];
	else
	{
		//4 and 8 bit pcm is unsigned
		u16 raw = acc_fetch(acc_addr(s, IFX_ACCAH), f & 3);
		if (src == 0)
			v = (s64)((s32)((u32)raw << 28) >> 28) * (1 << (s.ifx[IFX_PSCALE] & 15)) * 2048 + 1024;
		else
			v = (s64)(s16)raw * (s16)s.ifx[IFX_GAIN];
	}
	const u16* c = &s.ifx[IFX_COEF + ((s.ifx[IFX_PSCALE] >> 4) & 7) * 2];
	v += (s64)(s16)c[0] * (s16)s.ifx[IFX_YN1] + (s64)(s16)c[1] * (s16)s.ifx[IFX_YN2];
	//gain scale : 1/2048 , 1 , 1/65536 , 3 leaves the sign . 1 doesn't saturate
	static const u8 shift[4] = { 11, 0, 16, 32 };
	u32 gs = (f >> 4) & 3;
	return gs == 1 ? (u16)v : (u16)clamp16(v >> shift[gs]);
}

//the accelerator works one sample ahead : a read takes the one that is ready , moves the history and the address on
//and decodes the next . writing YN2 starts it
u16 dsp_acc_sample(dsp_lle_state& s)
{
	//past the end : the last one again
	if (s.acc_stop)
		return s.ifx[IFX_YN1];
	dsp_stats.acc_samp++;
	u16 r = s.acc_ready ? s.acc_val : acc_decode(s);
	u32 src = (s.ifx[IFX_FORMAT] >> 2) & 3;
	s.ifx[IFX_YN2] = s.ifx[IFX_YN1];
	s.ifx[IFX_YN1] = r;
	bool end = src != 1 && acc_next(s, acc_addr(s, IFX_ACCAH));
	//adpcm : 16 nibble frames , the first 2 are the header (predictor , scale) , taken with the sample before it
	if (src == 0 && !end && (s.ifx[IFX_ACCAL] & 15) == 0)
	{
		u32 h = acc_addr(s, IFX_ACCAH);
		s.ifx[IFX_PSCALE] = aram_b(h >> 1) & 0x7F;
		acc_next(s, h);
		acc_next(s, acc_addr(s, IFX_ACCAH));
	}
	//the ones from ACIN go on
	if (end && !(src & 1))
	{
		acc_raise(s, DEXC_ACSOV);
		s.acc_stop = 1;
		return r;
	}
	//ACIN w/o stepping isn't ahead
	s.acc_ready = src != 1;
	if (s.acc_ready)
		s.acc_val = acc_decode(s);
	return r;
}

static u16 acc_raw_rd(dsp_lle_state& s)
{
	dsp_stats.acc_raw_rd++;
	u32 a = acc_addr(s, IFX_ACCAH);
	u16 v = acc_fetch(a, s.ifx[IFX_FORMAT] & 3);
	if (acc_next(s, a))
		acc_raise(s, DEXC_ACRROV);
	return v;
}

static void acc_raw_wr(dsp_lle_state& s, u16 v)
{
	if (!(s.ifx[IFX_ACCAH] & 0x8000))
	{
		if (once(ONCE_ACW, 0))
			printf("dsp: accelerator write w/ a read address , dropped\n");
		return;
	}
	dsp_stats.acc_raw_wr++;
	dsp_stats.acc_words++;
	u32 a = acc_addr(s, IFX_ACCAH);
	if (a * 2 + 1 < ARAM_SIZE)
	{
		dspif_aram_rw()[a * 2] = (u8)(v >> 8);
		dspif_aram_rw()[a * 2 + 1] = (u8)v;
	}
	if (acc_next(s, a))
		acc_raise(s, DEXC_ACRWOV);
}

//the image a dma or the boot put in iram , for --dsp-dump
static void ucode_seen(u32 at, u32 n, u32 mm)
{
	if (n < 8 || n > DSP_IRAM_N)
		return;
	u8 b[DSP_IRAM_N * 2];
	for (u32 i = 0; i < n; i++)
	{
		u16 w = dsp_iram[(at + i) & (DSP_IRAM_N - 1)];
		b[i * 2] = (u8)(w >> 8);
		b[i * 2 + 1] = (u8)w;
	}
	u32 crc = vo_crc32(0, b, n * 2);
	static u32 seen[64], seen_n;
	for (u32 i = 0; i < seen_n; i++)
	{
		if (seen[i] == crc)
			return;
	}
	if (seen_n < 64)
		seen[seen_n++] = crc;
	printf("dsp: iram %04X loaded w/ 0x%X bytes from 0x%08X , crc 0x%08X\n", at, n * 2, mm, crc);
	if (gc_cfg.dsp_dump)
	{
		char name[512];
		snprintf(name, sizeof(name), "%s%08X_%04X.bin", gc_cfg.dsp_dump, crc, at);
		FILE* f = fopen(name, "wb");
		if (f)
		{
			fwrite(b, 1, n * 2, f);
			fclose(f);
		}
	}
}

//main memory <-> dsp memory , len bytes , main memory past ram reads 0
static void dma_copy(u32 ctl, u32 mm, u32 at, u32 len)
{
	bool im = ctl & DSCR_IMEM;
	u16* m = im ? dsp_iram : dsp_dram;
	u32 mask = im ? DSP_IRAM_N - 1 : DSP_DRAM_N - 1;
	dsp_stats.dma_n[ctl & 3]++;
	dsp_stats.dma_bytes[ctl & 3] += len;
	if ((im ? at >= DSP_IRAM_N : at >= DSP_DRAM_N) && once(ONCE_DMA, at ^ (ctl & 3)))
		printf("dsp: dma %s %04X , not ram\n", ctl & DSCR_DIR ? "from" : "to", at);
	mm &= 0x03FFFFFC;
	for (u32 i = 0; i < len; i += 4)
	{
		u32 a = mm + i, d = at + i / 2;
		u8 b[4] = { 0, 0, 0, 0 };
		bool ok = a + 4 <= RAM_SIZE;
		u32 d0 = d & mask, d1 = (d + 1) & mask;
		if (ctl & DSCR_DIR)
		{
			b[0] = (u8)(m[d0] >> 8);
			b[1] = (u8)m[d0];
			b[2] = (u8)(m[d1] >> 8);
			b[3] = (u8)m[d1];
			if (ok)
				g_copy_in(a, b, 4);
		}
		else
		{
			if (ok)
				g_copy_out(b, a, 4);
			m[d0] = (u16)(b[0] << 8 | b[1]);
			m[d1] = (u16)(b[2] << 8 | b[3]);
		}
		if (im)
			dsp_stats.iram[d0] |= 2, dsp_stats.iram[d1] |= 2;
		else
			dsp_stats.dram[d0] |= 4, dsp_stats.dram[d1] |= 4;
	}
	if (im && !(ctl & DSCR_DIR) && len)
		ucode_seen(at, len / 2, mm);
	//over translated code : out to the dispatcher , it drops the pages
	if (gmem_dirty_pending())
		sched_break();
}

static void dma_start(dsp_lle_state& s)
{
	u32 len = s.ifx[IFX_DSBL] & 0xFFFC;
	//the data moves at once , the busy bit takes its time
	dma_copy(s.ifx[IFX_DSCR] & 3, ifx32(s, IFX_DSMAH), s.ifx[IFX_DSPA] & 0xFFFE, len);
	s.dma_end = s.cyc + DMA_SETUP + len / DMA_CYC_B;
}

static u16 ifx_rd(dsp_lle_state& s, u32 r)
{
	switch (r)
	{
	case IFX_DSCR:
		return (s.ifx[r] & 3) | (s.cyc < s.dma_end ? DSCR_BUSY : 0);
	case IFX_DSBL:
		return s.cyc < s.dma_end ? s.ifx[r] : 0;
	case IFX_ACDRAW:
		side_n++;
		return acc_raw_rd(s);
	case IFX_ACDSAMP:
		side_n++;
		//a sample takes 4 cycles , a read before that waits
		if (s.cyc < s.acc_at)
			s.stall += (u32)(s.acc_at - s.cyc);
		s.acc_at = std::max(s.cyc, s.acc_at) + 4;
		return dsp_acc_sample(s);
	case IFX_DMBH:
		//what was written last , w/ the valid bit of the mail that waits
		return (u16)((s.ifx[r] & 0x7FFF) | (dspif_mail_busy() ? 0x8000 : 0));
	case IFX_DMBL:
		return (u16)dspif_mail_peek();
	case IFX_CMBH:
		return (u16)(dspif_cpu_mail_peek() >> 16);
	case IFX_CMBL:
		side_n++;
		dsp_stats.mails_in += dspif_cpu_mail_valid();
		return (u16)dspif_cpu_mail_take();
	}
	if (r < IFX_COEF && once(ONCE_IFX_RD, r))
		printf("dsp: read of an unknown register FF%02X at %04X\n", r, dsp_op_pc);
	return s.ifx[r];
}

static void ifx_wr(dsp_lle_state& s, u32 r, u16 v)
{
	switch (r)
	{
	case IFX_ACDRAW:
		acc_raw_wr(s, v);
		return;
	case IFX_CMBH:
	case IFX_CMBL:
	case IFX_ACDSAMP:
		return;
	case IFX_DSCR:
		s.ifx[r] = v & 3;
		return;
	case IFX_DSBL:
		s.ifx[r] = v;
		dma_start(s);
		return;
	case IFX_ACSAH:
	case IFX_ACEAH:
		s.ifx[r] = v & 0x07FF;
		return;
	case IFX_ACCAH:
		s.ifx[r] = v & 0x87FF;
		return;
	case IFX_YN2:
		s.ifx[r] = v;
		s.acc_stop = 0;
		s.acc_ready = ((s.ifx[IFX_FORMAT] >> 2) & 3) != 1;
		if (s.acc_ready)
			s.acc_val = acc_decode(s);
		return;
	case IFX_FORMAT:
		s.ifx[r] = v & 0x3F;
		return;
	case IFX_PSCALE:
		s.ifx[r] = v & 0x7F;
		return;
	case IFX_AMDM:
		s.ifx[r] = v & 1;
		return;
	case IFX_DIRQ:
		if (v & 1)
		{
			dsp_stats.irqs++;
			dspif_raise_int();
		}
		return;
	case IFX_DMBH:
		s.ifx[r] = v;
		return;
	case IFX_DMBL:
		dsp_stats.mails_out++;
		dspif_mail_set((u32)s.ifx[IFX_DMBH] << 16 | v);
		return;
	}
	if (r < IFX_COEF && once(ONCE_IFX_WR, r))
		printf("dsp: write to an unknown register FF%02X = %04X at %04X\n", r, v, dsp_op_pc);
	s.ifx[r] = v;
}

//who reads what of the coefficient rom , for --dsp-stats
static struct
{
	u16 pc, lo, hi;
	u64 n;
} coef_by[64];

static void coef_rd(u16 a)
{
	for (u32 i = 0; i < 64; i++)
	{
		auto& c = coef_by[i];
		if (c.n && c.pc != dsp_op_pc)
			continue;
		if (!c.n)
			c.pc = dsp_op_pc, c.lo = a, c.hi = a;
		c.lo = std::min(c.lo, a);
		c.hi = std::max(c.hi, a);
		c.n++;
		return;
	}
}

u16 dsp_dmem_rd(dsp_lle_state& s, u16 a)
{
	if (a < DSP_DRAM_N)
	{
		dsp_stats.dram[a] |= 1;
		return dsp_dram[a];
	}
	if (a >= 0x1000 && a < 0x1000 + DSP_COEF_N)
	{
		dsp_stats.coef[a & (DSP_COEF_N - 1)] |= 1;
		coef_rd(a);
		if (!have_coef && once(ONCE_COEF, dsp_op_pc))
			printf("dsp: %04X reads the coefficient rom (at %04X) , there is none (--dsp-coef)\n", dsp_op_pc, a);
		return dsp_coef[a & (DSP_COEF_N - 1)];
	}
	if (a >= 0xFF00)
		return ifx_rd(s, a & 0xFF);
	if (once(ONCE_DRD, a))
		printf("dsp: data read outside the memories , %04X at %04X\n", a, dsp_op_pc);
	return 0;
}

void dsp_dmem_wr(dsp_lle_state& s, u16 a, u16 v)
{
	side_n++;
	if (a < DSP_DRAM_N)
	{
		dsp_stats.dram[a] |= 2;
		dsp_dram[a] = v;
	}
	else if (a >= 0xFF00)
		ifx_wr(s, a & 0xFF, v);
	else if (once(ONCE_DWR, a))
		printf("dsp: data write outside the memories , %04X at %04X\n", a, dsp_op_pc);
}

//boot loader in place of the rom's : mails 0x8071FEED , takes (0x80F3xxxx , value) pairs , loads and jumps
//0xA001 main memory address , 0xA002 bytes , 0xC002 iram address of the code , 0xB001 , 0xB002 , 0xC001 the same for
//dram , 0xD001 entry point : boots
#define ROM_READY 0x8071FEED
enum
{
	RS_START,
	RS_CMD,
	RS_VALUE,
};
enum
{
	RB_IMM,
	RB_ILEN,
	RB_IAT,
	RB_DMM,
	RB_DLEN,
	RB_DAT,
};

static u32 rom_boot(dsp_lle_state& s)
{
	if (s.rom_st == RS_START)
	{
		if (dspif_mail_busy())
			return 4;
		dspif_mail_set(ROM_READY);
		s.rom_st = RS_CMD;
		return 32;
	}
	if (!dspif_cpu_mail_valid())
		return 4;
	u32 m = dspif_cpu_mail_take();
	if (s.rom_st == RS_CMD)
	{
		if (((m | 0x80000000) & 0xFFFF0000) == 0x80F30000)
		{
			s.rom_cmd = m & 0xFFFF;
			s.rom_st = RS_VALUE;
		}
		else
			printf("dsp: rom loader : unexpected mail 0x%08X\n", m);
		return 16;
	}
	s.rom_st = RS_CMD;
	switch (s.rom_cmd)
	{
	case 0xA001:
		s.boot[RB_IMM] = m;
		return 16;
	case 0xA002:
		s.boot[RB_ILEN] = m & 0xFFFF;
		return 16;
	case 0xC002:
		s.boot[RB_IAT] = m & 0xFFFF;
		return 16;
	case 0xB001:
		s.boot[RB_DMM] = m;
		return 16;
	case 0xB002:
		s.boot[RB_DLEN] = m & 0xFFFF;
		return 16;
	case 0xC001:
		s.boot[RB_DAT] = m & 0xFFFF;
		return 16;
	case 0xD001:
		if (s.boot[RB_ILEN])
			dma_copy(DSCR_IMEM, s.boot[RB_IMM], s.boot[RB_IAT], s.boot[RB_ILEN]);
		if (s.boot[RB_DLEN])
			dma_copy(0, s.boot[RB_DMM], s.boot[RB_DAT], s.boot[RB_DLEN]);
		s.pc = (u16)m;
		//what the rom leaves in the flags and the product (measured)
		s.sr = 0x2060;
		s.pm1 = 0xFFF0;
		s.ph = 0xFF;
		s.pm2 = 0x10;
		s.rom_st = RS_START;
		return 64 + (s.boot[RB_ILEN] + s.boot[RB_DLEN]) / 2;
	}
	printf("dsp: rom loader : unknown command 0x80F3%04X = 0x%08X\n", s.rom_cmd, m);
	return 16;
}

u32 dsp_rom_run(dsp_lle_state& s)
{
	if (s.pc == 0x8000)
		return rom_boot(s);
	if (once(ONCE_CALL, s.pc))
	{
		printf("dsp: jump to the rom routine %04X , there is none (--dsp-rom) , returns\n", s.pc);
		regs_log(s);
	}
	//called : back , jumped to : nowhere to go
	if (s.sp[0])
		s.pc = dsp_pop_pc(s);
	else
		dspif_halt();
	return 4;
}

void dsp_lle_regs_reset(dsp_lle_state& s)
{
	memset(&s, 0, sizeof(s));
	s.cr = 0xFF;
	for (u32 i = 0; i < 4; i++)
		s.wr[i] = 0xFFFF;
}

static void trace_op(const dsp_lle_state& s)
{
	char t[128];
	dsp_dis(dsp_imem_rd(s.pc), dsp_imem_rd(s.pc + 1), t, sizeof(t));
	fprintf(trace, "%10llu %04X %-40s ar %04X %04X %04X %04X ix %04X %04X %04X %04X ax %08X %08X p %010llX ac %010llX %010llX sr %04X\n",
	        (unsigned long long)s.cyc, s.pc, t, s.ar[0], s.ar[1], s.ar[2], s.ar[3], s.ix[0], s.ix[1], s.ix[2], s.ix[3], s.ax[0], s.ax[1],
	        (unsigned long long)dsp_prod(s) & 0xFFFFFFFFFFull, (unsigned long long)s.ac[0] & 0xFFFFFFFFFFull, (unsigned long long)s.ac[1] & 0xFFFFFFFFFFull, s.sr);
}

//what an instruction sees , up to the hardware registers : the idle check
#define LLE_SEEN offsetof(dsp_lle_state, ifx)

//runs to dsp cycle end , true if it is in an idle loop only the cpu can end
//idle : a backward jump finds everything (registers , no store or accelerator access since) as it was the last time it
//came here . nothing but the cpu or the end of a dma changes what such a loop polls , so the turns up to that are skipped
static bool lle_run(dsp_lle_state& s, u64 end)
{
	static dsp_lle_state seen;
	u64 seen_n = 0, seen_wr = 0;
	bool have = false;
	while (s.cyc < end && dspif_running())
	{
		u16 pc = s.pc;
		if (pc >= 0x8000 && !have_irom)
		{
			//the boot loader waits for mails : asleep till there is one
			u32 was = s.rom_st;
			bool wait = pc == 0x8000 && (was == RS_START ? dspif_mail_busy() : !dspif_cpu_mail_valid());
			if (wait)
			{
				dsp_stats.idle_cyc += end - s.cyc;
				dsp_stats.cyc += end - s.cyc;
				s.cyc = end;
				return true;
			}
			u32 c = dsp_rom_run(s);
			s.cyc += c;
			dsp_stats.cyc += c;
			continue;
		}
		if (trace)
			trace_op(s);
		if (pc < DSP_IRAM_N)
			dsp_stats.iram[pc] |= 1;
		u32 c = dsp_exec(s) + s.stall;
		s.stall = 0;
		s.cyc += c;
		dsp_stats.cyc += c;
		dsp_stats.n++;
		if (s.pc > pc || s.rep)
			continue;
		u64 wr = side_n;
		if (have && seen_wr == wr && memcmp(&seen, &s, LLE_SEEN) == 0)
		{
			//a turn : dn instructions , dc cycles
			u64 dc = s.cyc - seen.cyc, dn = dsp_stats.n - seen_n;
			//a turn that saw the dma busy says nothing about the time after it
			bool busy = seen.cyc < s.dma_end;
			u64 to = busy ? std::min(std::max(s.dma_end, s.cyc), end) : end;
			dsp_stats.idle_n += dn;
			dsp_stats.idle_cyc += dc;
			if (busy)
				dsp_stats.dma_wait += dc;
			if (to > s.cyc)
			{
				u64 k = (to - s.cyc) / dc;
				s.cyc += k * dc;
				dsp_stats.cyc += k * dc;
				dsp_stats.idle_cyc += k * dc;
				if (busy)
					dsp_stats.dma_wait += k * dc;
				dsp_stats.n += k * dn;
				dsp_stats.idle_n += k * dn;
			}
			//not one that saw a dma busy , that ends by itself
			if (!busy && !s.exc)
				return true;
		}
		memcpy(&seen, &s, sizeof(s));
		seen_n = dsp_stats.n;
		seen_wr = wr;
		have = true;
	}
	return false;
}

//what the dsp did from one ai dma buffer's start to the next : the audio frame , its deadline is the buffer's length
//top : the ones w/ the most cycles of work and dma waits
struct aid_frame
{
	u64 at, len, work, wait, n;
};
static aid_frame aid_top[4];
static u32 aid_frames;
static u64 aid_work_sum;

void dsp_lle_stats_aid()
{
	static aid_frame was;
	if (!gc_cfg.dsp_lle || !gc_cfg.dsp_stats)
		return;
	const dsp_lle_stats& t = dsp_stats;
	aid_frame now = { sched_now() / DSP_CYC, 0, t.cyc - t.idle_cyc, t.dma_wait, t.n - t.idle_n };
	aid_frame f = { was.at, now.at - was.at, now.work - was.work, now.wait - was.wait, now.n - was.n };
	bool first = was.at == 0;
	was = now;
	if (first)
		return;
	aid_frames++;
	aid_work_sum += f.work + f.wait;
	for (u32 i = 0; i < 4; i++)
		if (f.work + f.wait > aid_top[i].work + aid_top[i].wait)
			std::swap(f, aid_top[i]);
}

static void lle_event(u32 param, u32 late);

static void lle_sched(u32 cyc)
{
	lle.ev = sched_in(cyc * DSP_CYC, lle_event, 0);
}

static void lle_event(u32 param, u32 late)
{
	lle.ev = 0;
	if (lle.st_run == LLE_OFF || !dspif_running())
		return;
	u64 now = (sched_now() - late - lle.t0) / DSP_CYC;
	if (lle_run(lle, now))
	{
		lle.st_run = LLE_SLEEP;
		return;
	}
	//its halt instruction : lle_halt goes on from here
	if (dspif_running())
		lle_sched(LLE_SLICE);
}

//the cpu did something a sleeping dsp may be waiting for , the time it slept goes by as idle
static void lle_wake()
{
	if (lle.st_run != LLE_SLEEP || !dspif_running())
		return;
	u64 now = (sched_now() - lle.t0) / DSP_CYC;
	if (now > lle.cyc)
	{
		dsp_stats.cyc += now - lle.cyc;
		dsp_stats.idle_cyc += now - lle.cyc;
		lle.cyc = now;
	}
	lle.st_run = LLE_RUN;
	lle_sched(LLE_WAKE);
}

//dsp_core
bool dsp_rom_load(const char* name, u16* d, u32 n)
{
	if (!name)
		return false;
	FILE* f = fopen(name, "rb");
	u8 b[0x2000 + 1];//(a longer file isn't one)
	size_t k = f ? fread(b, 1, sizeof(b), f) : 0;
	if (f)
		fclose(f);
	if (k != n * 2)
	{
		printf("dsp: %s isn't a %u byte rom image , not used\n", name, n * 2);
		return false;
	}
	for (u32 i = 0; i < n; i++)
		d[i] = (u16)(b[i * 2] << 8 | b[i * 2 + 1]);
	return true;
}

static void lle_reset()
{
	static bool up;
	if (!up)
	{
		up = true;
		dsp_isa_init();
		have_irom = dsp_rom_load(gc_cfg.dsp_rom, dsp_irom, DSP_IROM_N);
		have_coef = dsp_rom_load(gc_cfg.dsp_coef, dsp_coef, DSP_COEF_N);
		if (gc_cfg.dsp_trace)
			trace = fopen(gc_cfg.dsp_trace, "w");
		if (gc_cfg.dsp_trace && !trace)
			printf("dsp: %s can't be written , no trace\n", gc_cfg.dsp_trace);
	}
	sched_cancel(lle.ev);
	dsp_lle_regs_reset(lle);
}

//boot select clear : the init code , 1024 bytes from main memory 0x01000000 , starts at 0
#define INIT_MM 0x01000000
#define INIT_BYTES 1024

static void lle_start(bool boot_rom)
{
	lle_reset();
	lle.st_run = LLE_RUN;
	lle.t0 = sched_now();
	if (boot_rom)
		lle.pc = 0x8000;
	else
		dma_copy(DSCR_IMEM, INIT_MM, 0, INIT_BYTES);
	lle_sched(LLE_SLICE);
}

static void lle_halt(bool halted)
{
	if (lle.st_run == LLE_OFF)
		return;
	if (halted)
	{
		sched_cancel(lle.ev);
		lle.ev = 0;
		return;
	}
	//its time stood still
	lle.t0 = sched_now() - lle.cyc * DSP_CYC;
	lle.st_run = LLE_RUN;
	lle_sched(LLE_SLICE);
}

static void lle_cpu_int()
{
	lle.exc |= 1 << DEXC_INT;
	lle_wake();
}

static void lle_nop()
{
}

const dsp_core dsp_core_lle = {
	"lle",
	lle_reset,
	lle_start,
	lle_halt,
	lle_wake,//cpu_mail
	lle_wake,//dsp_mail_read
	lle_nop,//dsp_mail_poll
	lle_cpu_int,
	0,
	0,
	0,
};

static u32 count(const u8* p, u32 n, u8 m)
{
	u32 r = 0;
	for (u32 i = 0; i < n; i++)
		r += (p[i] & m) != 0;
	return r;
}

void dsp_lle_term()
{
	if (trace)
		fclose(trace);
	trace = 0;
	if (!gc_cfg.dsp_lle || !gc_cfg.dsp_stats)
		return;
	const dsp_lle_stats& t = dsp_stats;
	f64 sec = (f64)t.cyc / DSP_CLOCK;
	printf("dsp-stats: %.3f s running , %llu instructions (%.2f M/s) , %.2f%% of the time in idle loops , busy %.2f M/s\n", sec, (unsigned long long)t.n,
	       sec ? t.n / sec / 1e6 : 0, t.cyc ? 100.0 * t.idle_cyc / t.cyc : 0, sec ? (t.n - t.idle_n) / sec / 1e6 : 0);
	printf("dsp-stats: %u ai dma buffers , %.0f cycles of work and dma waits on average\n", aid_frames, aid_frames ? (double)aid_work_sum / aid_frames : 0);
	for (const aid_frame& f : aid_top)
	{
		if (f.len)
			printf("dsp-stats: busiest buffer : at %.3f s , %llu instructions , %llu cycles , dma waits %llu , of %llu (%.1f%%)\n", f.at / 81e6, (unsigned long long)f.n,
			       (unsigned long long)f.work, (unsigned long long)f.wait, (unsigned long long)f.len, 100.0 * (f.work + f.wait) / f.len);
	}
	printf("dsp-stats: iram loaded %u ran %u , dram read %u written %u dma %u , coef rom read %u (words)\n", count(t.iram, DSP_IRAM_N, 2),
	       count(t.iram, DSP_IRAM_N, 1), count(t.dram, DSP_DRAM_N, 1), count(t.dram, DSP_DRAM_N, 2), count(t.dram, DSP_DRAM_N, 4), count(t.coef, DSP_COEF_N, 1));
	for (const auto& c : coef_by)
	{
		if (c.n)
			printf("dsp-stats: coef rom : %04X read %04X-%04X , %llu times\n", c.pc, c.lo, c.hi, (unsigned long long)c.n);
	}
	static const char* const dn[4] = { "to dram", "from dram", "to iram", "from iram" };
	for (u32 i = 0; i < 4; i++)
		printf("dsp-stats: dma %s : %llu , %llu bytes , %.1f KB/s\n", dn[i], (unsigned long long)t.dma_n[i], (unsigned long long)t.dma_bytes[i], sec ? t.dma_bytes[i] / sec / 1e3 : 0);
	printf("dsp-stats: accelerator : %llu samples , %llu raw reads , %llu raw writes , %llu aram words , %.1f KB/s\n", (unsigned long long)t.acc_samp,
	       (unsigned long long)t.acc_raw_rd, (unsigned long long)t.acc_raw_wr, (unsigned long long)t.acc_words, sec ? t.acc_words * 2 / sec / 1e3 : 0);
	printf("dsp-stats: mails in %u out %u , interrupts to the cpu %u , stacks %u %u %u %u , exceptions", t.mails_in, t.mails_out, t.irqs, t.depth[0], t.depth[1], t.depth[2], t.depth[3]);
	for (u32 i = 1; i < 8; i++)
		printf(" %llu", (unsigned long long)t.exc[i]);
	printf("\ndsp-stats: ops");
	for (u32 i = 0; i <= DOP_COUNT; i++)
	{
		if (t.op[i])
			printf(" %s:%llu", dsp_ops[i].name, (unsigned long long)t.op[i]);
	}
	printf("\ndsp-stats: ext");
	for (u32 i = 1; i < DEX_COUNT; i++)
	{
		if (t.ext[i])
			printf(" %s:%llu", dsp_exts[i].name, (unsigned long long)t.ext[i]);
	}
	printf("\n");
}
