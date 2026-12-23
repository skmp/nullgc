#include "boot.h"
#include "gc/gc.h"
#include "gc/gc_config.h"
#include "gc/mem/mem.h"
#include "gc/di/di.h"
#include "gc/gekko/exceptions.h"

//low memory is ram , no mmio dispatch needed
#define osg_w32(ofs, v) g_w32((ofs), (v))
#define osg_r32(ofs) g_r32(ofs)
#define PA(ea) ((ea) & 0x01FFFFFF)

//exception vectors the ipl leaves , until the title's os puts its own there
//sc : the os uses it as a full sync point (sync , isync , back) , apploaders and early os code call it
//dec : rfi , a decrementer exception is taken once per 0->1 of bit 0 , so a stray one just returns
//the rest stay 0 : an exception there is a real fault (invalid opcode at the vector)
static const u32 boot_vec_sc[] = { 0x7C0004AC, 0x4C00012C, 0x4C000064 };//sync , isync , rfi
static const u32 boot_vec_dec[] = { 0x4C000064 };//rfi
static void boot_vec(u32 vec, const u32* code, u32 n)
{
	for (u32 i = 0; i < n; i++)
		osg_w32(vec + i * 4, code[i]);
	gmem_dirty(vec, n * 4);
}

static void boot_vectors()
{
	g_fill(BOOT_VEC_START, 0, BOOT_VEC_END - BOOT_VEC_START);
	boot_vec(EXC_DEC, boot_vec_dec, 1);
	boot_vec(EXC_SC, boot_vec_sc, 3);
}

void bootrom_fakeboot()
{
	osg_w32(OSG_BOOT_MAGIC, BOOT_MAGIC_NORMAL);
	osg_w32(OSG_VERSION, BOOT_VERSION);
	osg_w32(OSG_MEM_SIZE, BOOT_MEM_SIZE);
	osg_w32(OSG_CONSOLE, BOOT_CONSOLE_RETAIL);
	osg_w32(OSG_ARENA_LO, 0);//0 : the title's own arena start (see boot.h)
	osg_w32(OSG_ARENA_HI, BOOT_MEM_TOP);
	osg_w32(OSG_FST, 0);
	osg_w32(OSG_FST_MAX, 0);
	osg_w32(OSG_TV_MODE, BOOT_TV_NTSC);
	osg_w32(OSG_ARAM_SIZE, BOOT_ARAM_SIZE);
	osg_w32(OSG_SIM_MEM, BOOT_MEM_SIZE);
	osg_w32(OSG_BI2, 0);
	osg_w32(OSG_BUS_CLOCK, BOOT_BUS_CLOCK);
	osg_w32(OSG_CPU_CLOCK, BOOT_CPU_CLOCK);
	boot_vectors();
}

//ppc encodings for the runner
#define P_D(op, rt, ra, d) (((u32)(op) << 26) | ((rt) << 21) | ((ra) << 16) | ((u32)(d) & 0xFFFF))
#define P_ADDI(rt, ra, d) P_D(14, rt, ra, d)
#define P_LI(rt, d) P_ADDI(rt, 0, d)
#define P_ADDIS(rt, ra, d) P_D(15, rt, ra, d)
#define P_ORI(ra, rs, d) P_D(24, rs, ra, d)
#define P_ANDI_(ra, rs, d) P_D(28, rs, ra, d)
#define P_CMPWI(ra, d) P_D(11, 0, ra, d)
#define P_LWZ(rt, d, ra) P_D(32, rt, ra, d)
#define P_STW(rs, d, ra) P_D(36, rs, ra, d)
#define P_STWU(rs, d, ra) P_D(37, rs, ra, d)
#define P_CLRRWI(ra, rs, n) ((21u << 26) | ((rs) << 21) | ((ra) << 16) | ((31 - (n)) << 1))
#define P_SRWI(ra, rs, n) ((21u << 26) | ((rs) << 21) | ((ra) << 16) | ((32 - (n)) << 11) | ((n) << 6) | (31 << 1))
#define P_MTCTR(rs) (0x7C0903A6 | ((rs) << 21))
#define P_BCTRL 0x4E800421
#define P_BCTR 0x4E800420
#define P_BLR 0x4E800020
#define P_DCBI(ra, rb) (0x7C0003AC | ((ra) << 16) | ((rb) << 11))
#define P_SYNC 0x7C0004AC
#define P_B(rel) ((18u << 26) | ((u32)(rel) & 0x03FFFFFC))
#define P_BEQ(rel) ((16u << 26) | (12 << 21) | (2 << 16) | ((u32)(rel) & 0xFFFC))
#define P_BNE(rel) ((16u << 26) | (4 << 21) | (2 << 16) | ((u32)(rel) & 0xFFFC))
#define P_LI32(r, v) P_ADDIS(r, 0, (v) >> 16), P_ORI(r, r, (v) & 0xFFFF)

//word indices of the labels , checked by boot_stub_build
#define BS_LOOP 18
#define BS_WAIT 43
#define BS_INV 55
#define BS_SYNC 61
#define BS_DONE 63
#define BS_REPORT 69
#define BS_WORDS 70
#define BS_REL(from, to) (((to) - (from)) * 4)

//the runner , r31 = BOOT_STUB_DATA , r30 = di regs
//  entry(&init , &main , &close) ; init(report)
//  while (main(&dst , &len , &ofs)) di dma read (cmd 0xA8 , ofs>>2 , len -> dst) , wait for TSTART to drop ,
//    ack DISR , a DEINT stops it , dcbi what it wrote (the apploader looks through the cache)
//  close() -> entry , jump there
static const u32 boot_stub[] = {
	P_LI32(1, BOOT_STUB_STACK),//0
	P_LI(0, 0),
	P_STWU(0, -32, 1),
	P_LI32(31, BOOT_STUB_DATA),//4
	P_LI32(30, 0xCC006000),//6
	P_ADDI(3, 31, BSD_INIT),//8
	P_ADDI(4, 31, BSD_MAIN),
	P_ADDI(5, 31, BSD_CLOSE),
	P_LWZ(12, BSD_ENTRY, 31),
	P_MTCTR(12),
	P_BCTRL,
	P_LWZ(3, BSD_REPORT, 31),//14
	P_LWZ(12, BSD_INIT, 31),
	P_MTCTR(12),
	P_BCTRL,
	//loop : 18
	P_ADDI(3, 31, BSD_DST),
	P_ADDI(4, 31, BSD_LEN),
	P_ADDI(5, 31, BSD_OFS),
	P_LWZ(12, BSD_MAIN, 31),
	P_MTCTR(12),
	P_BCTRL,
	P_CMPWI(3, 0),//24
	P_BEQ(BS_REL(25, BS_DONE)),
	P_LWZ(12, BSD_READS, 31),
	P_ADDI(12, 12, 1),
	P_STW(12, BSD_READS, 31),
	P_LWZ(5, BSD_DST, 31),//29
	P_LWZ(4, BSD_LEN, 31),
	P_ADDI(4, 4, 31),//dma length in 32 byte units , rounded up
	P_CLRRWI(4, 4, 5),
	P_LWZ(6, BSD_OFS, 31),
	P_ADDIS(7, 0, (DI_CMD_READ << 8)),
	P_STW(7, DI_CMDBUF0, 30),
	P_SRWI(6, 6, 2),
	P_STW(6, DI_CMDBUF1, 30),
	P_STW(4, DI_CMDBUF2, 30),
	P_STW(5, DI_MAR, 30),
	P_STW(4, DI_LENGTH, 30),
	P_LI(7, DI_CR_DMA | DI_CR_TSTART),
	P_STW(7, DI_CR, 30),
	//wait : 43
	P_LWZ(7, DI_CR, 30),
	P_ANDI_(7, 7, DI_CR_TSTART),
	P_BNE(BS_REL(45, BS_WAIT)),
	P_LWZ(7, DI_SR, 30),//46
	P_ANDI_(8, 7, DI_SR_DEINT),
	P_LI(7, DI_SR_INTS),
	P_STW(7, DI_SR, 30),
	P_CMPWI(8, 0),
	P_BEQ(BS_REL(51, BS_INV)),
	P_LI(7, 1),//52
	P_STW(7, BSD_FAIL, 31),
	P_B(0),//54 : stop , the di printed why
	//inv : 55
	P_CMPWI(4, 0),
	P_BEQ(BS_REL(56, BS_SYNC)),
	P_DCBI(0, 5),
	P_ADDI(5, 5, 32),
	P_ADDI(4, 4, -32),
	P_B(BS_REL(60, BS_INV)),
	P_SYNC,//61
	P_B(BS_REL(62, BS_LOOP)),
	//done : 63
	P_LWZ(12, BSD_CLOSE, 31),
	P_MTCTR(12),
	P_BCTRL,
	P_STW(3, BSD_GAME, 31),
	P_MTCTR(3),
	P_BCTR,
	//report : 69
	P_BLR,
};

u32 boot_stub_build(u32* code, u32 max)
{
	static_assert(sizeof(boot_stub) / 4 == BS_WORDS, "boot stub label table");
	static_assert(BS_WORDS * 4 <= BOOT_STUB_DATA - BOOT_STUB, "boot stub over its variables");
	u32 n = BS_WORDS;
	if (n > max)
		return 0;
	memcpy(code, boot_stub, sizeof(boot_stub));
	return n;
}

//disc -> ram , physical
static bool boot_disc_copy(u64 ofs, u32 pa, u32 len)
{
	u8 buf[0x1000];
	if (pa >= RAM_SIZE || len > RAM_SIZE - pa)
		return false;
	while (len)
	{
		u32 n = len < sizeof(buf) ? len : (u32)sizeof(buf);
		if (!di_disc_read(ofs, buf, n))
			return false;
		g_copy_in(pa, buf, n);
		ofs += n;
		pa += n;
		len -= n;
	}
	return true;
}

static bool boot_disc()
{
	u8 h[GCM_HDR_SIZE];
	di_disc_read(0, h, sizeof(h));
	if (boot_be32(&h[OSG_DISC_MAGIC]) != GCM_MAGIC)
	{
		printf("boot: %s is not a gamecube disc image\n", gc_cfg.disc_file ? gc_cfg.disc_file : "disc");
		return false;
	}
	//disc id , like the ipl's disc id read
	g_copy_in(PA(OSG_DISC_ID), h, 0x20);

	//bi2 at the top of memory , the region picks the video mode
	u8 bi2[GCM_BI2_SIZE];
	di_disc_read(GCM_BI2, bi2, sizeof(bi2));
	g_copy_in(PA(BOOT_BI2_ADDR), bi2, sizeof(bi2));
	osg_w32(OSG_BI2, BOOT_BI2_ADDR);
	osg_w32(OSG_TV_MODE, boot_be32(&bi2[GCM_BI2_REGION]) == 2 ? BOOT_TV_PAL : BOOT_TV_NTSC);

	//fst right below bi2 , arena hi below the fst
	u32 hi = BOOT_BI2_ADDR;
	u32 fst_ofs = boot_be32(&h[GCM_FST_OFS]);
	u32 fst_size = boot_be32(&h[GCM_FST_SIZE]);
	u32 fst_max = boot_be32(&h[GCM_FST_MAX]);
	if (fst_max < fst_size)
		fst_max = fst_size;
	if (fst_size)
	{
		if (fst_max > hi - BOOT_LOW_LIMIT)
		{
			printf("boot: fst too big (0x%X)\n", fst_max);
			return false;
		}
		hi = (hi - fst_max) & ~31u;
		if (!boot_disc_copy(fst_ofs, PA(hi), fst_size))
		{
			printf("boot: fst 0x%X+0x%X not on the disc\n", fst_ofs, fst_size);
			return false;
		}
		osg_w32(OSG_FST, hi);
		osg_w32(OSG_FST_MAX, fst_max);
	}
	osg_w32(OSG_ARENA_HI, hi);

	//apploader
	u8 ah[GCM_APP_HDR_SIZE];
	di_disc_read(GCM_APPLOADER, ah, sizeof(ah));
	u32 a_entry = boot_be32(&ah[GCM_APP_ENTRY]);
	u32 a_size = boot_be32(&ah[GCM_APP_SIZE]) + boot_be32(&ah[GCM_APP_TRAILER]);
	if (a_size == 0 || a_size > BOOT_STUB - BOOT_APPLOADER || a_entry < BOOT_APPLOADER || a_entry >= BOOT_APPLOADER + a_size)
	{
		printf("boot: bad apploader (entry 0x%08X size 0x%X)\n", a_entry, a_size);
		return false;
	}
	boot_disc_copy(GCM_APPLOADER + GCM_APP_HDR_SIZE, PA(BOOT_APPLOADER), a_size);

	//runner + its variables
	u32 code[BS_WORDS];
	u32 n = boot_stub_build(code, BS_WORDS);
	for (u32 i = 0; i < n; i++)
		g_w32(PA(BOOT_STUB) + i * 4, code[i]);
	gmem_dirty(PA(BOOT_STUB), n * 4);
	g_fill(PA(BOOT_STUB_DATA), 0, 0x40);
	g_w32(PA(BOOT_STUB_DATA) + BSD_ENTRY, a_entry);
	g_w32(PA(BOOT_STUB_DATA) + BSD_REPORT, BOOT_STUB + BS_REPORT * 4);

	char id[7], date[11];
	for (u32 i = 0; i < 6; i++)
		id[i] = (h[i] >= 0x20 && h[i] < 0x7F) ? (char)h[i] : '?';
	id[6] = 0;
	for (u32 i = 0; i < 10; i++)
		date[i] = (ah[i] >= 0x20 && ah[i] < 0x7F) ? (char)ah[i] : '?';
	date[10] = 0;
	printf("boot: disc %s , apploader %s , %u bytes , entry 0x%08X\n", id, date, a_size, a_entry);

	gc_reset_cpu(BOOT_STUB);
	boot_cpu_state();
	return true;
}

static bool boot_any()
{
	if (!gc_cfg.dol_file)
	{
		if (di_disc_present())
			return boot_disc();
		printf("boot: no dol and no disc\n");
		return false;
	}

	u32 entry = 0x80003100;
	if (!LoadDol(gc_cfg.dol_file, &entry))
	{
		printf("can't load %s\n", gc_cfg.dol_file);
		return false;
	}
	//a disc in the drive : its id is there , as if the ipl had read it
	if (di_disc_present())
	{
		u8 h[0x20];
		di_disc_read(0, h, sizeof(h));
		if (boot_be32(&h[OSG_DISC_MAGIC]) == GCM_MAGIC)
			g_copy_in(PA(OSG_DISC_ID), h, sizeof(h));
	}
	gc_reset_cpu(entry);
	boot_cpu_state();
	return true;
}

//the loaders' stores : the ipl's cpu's (gmem.h)
bool bootrom_boot()
{
	gmem_ipl_begin();
	bool ok = boot_any();
	gmem_ipl_end();
	return ok;
}

//cpu state , after a cpu reset (msr ir/dr/fp , hid2 , stack set there)
#include "gc/gekko/bits.h"
#include "gc/gekko/spr.h"

void boot_cpu_state()
{
	//bat0 : 0x80000000 cached , bat1 : 0xC0000000 uncached (i+g) , 256 mb each onto physical 0
	IBAT0U = 0x80001FFF;
	IBAT0L = 0x00000002;
	DBAT0U = 0x80001FFF;
	DBAT0L = 0x00000002;
	IBAT1U = 0xC0001FFF;
	IBAT1L = 0x0000002A;
	DBAT1U = 0xC0001FFF;
	DBAT1L = 0x0000002A;
	//caches on , branch prediction on
	HID0 = HID0_ICE | HID0_DCE | HID0_SGE | HID0_BTIC | HID0_BHT | HID0_DPM;
}
