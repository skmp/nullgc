//dvd interface : command decode , timing model , registers w/o and w/ a disc (a gcm built here) ,
//hle disc boot pieces (os globals , bi2/fst placement , arena , apploader copy , the runner)
#include "unit.h"
#include "gc/gc.h"
#include "gc/gc_config.h"
#include "gc/gc_context.h"
#include "gc/sched.h"
#include "gc/di/di.h"
#include "gc/pi/pi.h"
#include "gc/bootrom/boot.h"
#include "gc/mem/mem.h"
#include <unistd.h>

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d : %s\n",__FILE__,__LINE__,#c); } } while(0)

#define DIR(x) (0xCC006000 + (x))

//runs events until the di command is done
static void di_wait()
{
	for (u32 i = 0; i < 1000 && gc_ctx()->di.ev; i++)
	{
		sched_cyc = sched_next;
		sched_run_due();
	}
}

static void di_cmd(u32 c0, u32 c1, u32 c2, u32 mar, u32 len, u32 cr)
{
	WriteMem32(DIR(DI_CMDBUF0), c0);
	WriteMem32(DIR(DI_CMDBUF1), c1);
	WriteMem32(DIR(DI_CMDBUF2), c2);
	WriteMem32(DIR(DI_MAR), mar);
	WriteMem32(DIR(DI_LENGTH), len);
	WriteMem32(DIR(DI_CR), cr);
}

static void t_decode()
{
	CHECK(di_decode(0x12000000) == DI_OP_INQUIRY);
	CHECK(di_decode(0xA8000000) == DI_OP_READ);
	CHECK(di_decode(0xA8000040) == DI_OP_READ_ID);
	CHECK(di_decode(0xAB000000) == DI_OP_SEEK);
	CHECK(di_decode(0xE0000000) == DI_OP_REQ_ERROR);
	CHECK(di_decode(0xE1000000) == DI_OP_AUDIO_STREAM);
	CHECK(di_decode(0xE2000000) == DI_OP_AUDIO_STATUS);
	CHECK(di_decode(0xE3000000) == DI_OP_STOP_MOTOR);
	CHECK(di_decode(0xE4000000) == DI_OP_AUDIO_CFG);
	CHECK(di_decode(0x00000000) == DI_OP_BAD);
	CHECK(di_decode(0xFF000000) == DI_OP_BAD);
}

static void t_timing()
{
	gc_reset(0x80003100);
	di_state& d = gc_ctx()->di;
	d.motor = 1;
	d.head = 0;
	//non media commands : the overhead only
	CHECK(di_op_cycles(DI_OP_INQUIRY, 0, 0) == DI_CYC_CMD);
	//a read where the head is streams
	CHECK(di_op_cycles(DI_OP_READ, 0, 0x8000) == DI_CYC_CMD + 0x8000ull * DI_CYC_BYTE);
	CHECK(d.head == 0x8000);
	CHECK(di_op_cycles(DI_OP_READ, 0x8000, 0x20) == DI_CYC_CMD + 0x20ull * DI_CYC_BYTE);
	//anywhere else seeks , longer the further
	u64 near = di_op_cycles(DI_OP_READ, 0x100000, 0x20);
	u64 far = di_op_cycles(DI_OP_READ, 0x40000000, 0x20);
	CHECK(near > DI_CYC_CMD + DI_CYC_SEEK && near < far);
	CHECK(far < DI_CYC_CMD + DI_CYC_SEEK + DI_CYC_SEEK_FULL + 0x20ull * DI_CYC_BYTE);
	//stopped motor : the next media command spins it up
	di_op_cycles(DI_OP_STOP_MOTOR, 0, 0);
	CHECK(d.motor == 0);
	CHECK(di_op_cycles(DI_OP_SEEK, d.head, 0) == DI_CYC_CMD + DI_CYC_SPINUP);
	CHECK(d.motor == 1);
}

static void t_nodisc()
{
	gc_reset(0x80003100);
	CHECK(!di_disc_present());
	CHECK(ReadMem32(DIR(DI_CVR)) == DI_CVR_OPEN);
	CHECK(ReadMem32(DIR(DI_SR)) == 0);
	//masks read back , status bits can't be written to 1
	WriteMem32(DIR(DI_SR), 0xFF & ~DI_SR_BRK);
	CHECK(ReadMem32(DIR(DI_SR)) == DI_SR_MASKS);
	WriteMem32(DIR(DI_SR), 0);
	//inquiry : dma , takes time , then TCINT , mar/length move
	g_fill(0x10000, 0xEE, 0x40);
	di_cmd(0x12000000, 0, 0x20, 0x80010000, 0x20, DI_CR_DMA | DI_CR_TSTART);
	CHECK(ReadMem32(DIR(DI_CR)) == (DI_CR_DMA | DI_CR_TSTART));
	u64 t0 = sched_now();
	di_wait();
	CHECK(sched_now() - t0 >= DI_CYC_CMD);
	CHECK(ReadMem32(DIR(DI_CR)) == DI_CR_DMA);
	CHECK(ReadMem32(DIR(DI_SR)) == DI_SR_TCINT);
	CHECK(g_r32(0x10000) == ((DI_INQ_REV << 16) | DI_INQ_DEV) && g_r32(0x10004) == DI_INQ_DATE);
	CHECK(g_r32(0x10020) == 0xEEEEEEEE);
	CHECK(ReadMem32(DIR(DI_MAR)) == 0x10020 && ReadMem32(DIR(DI_LENGTH)) == 0);
	//not masked : no pi line , then masked in : line , ack : gone
	CHECK(!(ReadMem32(0xCC003000) & PI_INT_DI));
	WriteMem32(DIR(DI_SR), DI_SR_TCINTMASK);
	CHECK(ReadMem32(0xCC003000) & PI_INT_DI);
	WriteMem32(DIR(DI_SR), DI_SR_TCINTMASK | DI_SR_TCINT);
	CHECK(!(ReadMem32(0xCC003000) & PI_INT_DI));
	WriteMem32(DIR(DI_SR), 0);
	//media commands fail , request error : cover open / no medium
	di_cmd(0xA8000000, 0, 0x20, 0x10000, 0x20, DI_CR_DMA | DI_CR_TSTART);
	di_wait();
	CHECK(ReadMem32(DIR(DI_SR)) == DI_SR_DEINT);
	di_cmd(0xE0000000, 0, 0, 0, 0, DI_CR_TSTART);
	di_wait();
	CHECK(ReadMem32(DIR(DI_IMMBUF)) == ((DI_STAT_COVER_OPEN << 24) | DI_ERR_NO_MEDIA));
	WriteMem32(DIR(DI_SR), DI_SR_INTS);
	//writes to DICR while busy are dropped , break stops the command
	di_cmd(0x12000000, 0, 0x20, 0x10000, 0x20, DI_CR_DMA | DI_CR_TSTART);
	WriteMem32(DIR(DI_CR), 0);
	CHECK(ReadMem32(DIR(DI_CR)) == (DI_CR_DMA | DI_CR_TSTART));
	WriteMem32(DIR(DI_SR), DI_SR_BRK);
	CHECK(gc_ctx()->di.ev == 0 && ReadMem32(DIR(DI_CR)) == DI_CR_DMA);
	CHECK(ReadMem32(DIR(DI_SR)) == DI_SR_BRKINT);
	WriteMem32(DIR(DI_SR), DI_SR_BRKINT);
	//drive held in reset (pi reset reg bit 2 low) : no answer
	gc_ctx()->pi.reset &= ~PI_RESET_DI;
	di_cmd(0x12000000, 0, 0x20, 0x10000, 0x20, DI_CR_DMA | DI_CR_TSTART);
	CHECK(gc_ctx()->di.ev == 0 && (ReadMem32(DIR(DI_CR)) & DI_CR_TSTART));
	gc_ctx()->pi.reset |= PI_RESET_DI;
	//narrow accesses : lanes of the 32 bit regs
	WriteMem32(DIR(DI_IMMBUF), 0x11223344);
	CHECK(ReadMem16(DIR(DI_IMMBUF)) == 0x1122 && ReadMem8(DIR(DI_IMMBUF + 3)) == 0x44);
}

//test image : header , bi2 (europe) , a 0x40 byte apploader , a dol header , a 0x20 byte fst , data
#define TI_DOL 0x3000
#define TI_FST 0x3200
#define TI_DATA 0x3400
static void be32w(u8* p, u32 v)
{
	p[0] = (u8)(v >> 24);
	p[1] = (u8)(v >> 16);
	p[2] = (u8)(v >> 8);
	p[3] = (u8)v;
}

static bool make_image(char* path)
{
	static u8 img[0x3500];
	memset(img, 0, sizeof(img));
	memcpy(img, "NTST01", 6);
	be32w(&img[OSG_DISC_MAGIC], GCM_MAGIC);
	be32w(&img[GCM_DOL_OFS], TI_DOL);
	be32w(&img[GCM_FST_OFS], TI_FST);
	be32w(&img[GCM_FST_SIZE], 0x20);
	be32w(&img[GCM_FST_MAX], 0x40);
	be32w(&img[GCM_BI2 + GCM_BI2_REGION], 2);
	memcpy(&img[GCM_APPLOADER], "2026/01/01", 10);
	be32w(&img[GCM_APPLOADER + GCM_APP_ENTRY], BOOT_APPLOADER + 8);
	be32w(&img[GCM_APPLOADER + GCM_APP_SIZE], 0x40);
	for (u32 i = 0; i < 0x40; i++)
		img[GCM_APPLOADER + GCM_APP_HDR_SIZE + i] = (u8)(0x80 + i);
	be32w(&img[TI_DOL + DOL_ADDR], 0x80003100);
	be32w(&img[TI_DOL + DOL_SIZE], 0x100);
	be32w(&img[TI_DOL + DOL_BSS], 0x80010000);
	be32w(&img[TI_DOL + DOL_BSS_SIZE], 0x1004);
	for (u32 i = 0; i < 0x20; i++)
		img[TI_FST + i] = (u8)(0x40 + i);
	for (u32 i = 0; i < 0x100; i++)
		img[TI_DATA + i] = (u8)i;

	int fd = mkstemp(path);
	if (fd < 0)
		return false;
	bool ok = write(fd, img, sizeof(img)) == (ssize_t)sizeof(img);
	close(fd);
	return ok;
}

static void t_disc()
{
	char path[] = "/tmp/ngc_unit_gcmXXXXXX";
	CHECK(make_image(path));
	gc_reset(0x80003100);
	CHECK(di_insert(path));
	CHECK(di_disc_present());
	//cover closed , the change is an interrupt source
	CHECK(ReadMem32(DIR(DI_CVR)) == DI_CVR_INT);
	WriteMem32(DIR(DI_CVR), DI_CVR_INTMASK);
	CHECK(ReadMem32(0xCC003000) & PI_INT_DI);
	WriteMem32(DIR(DI_CVR), DI_CVR_INT);
	CHECK(ReadMem32(DIR(DI_CVR)) == 0 && !(ReadMem32(0xCC003000) & PI_INT_DI));

	//disc id , dma read , immediate read , past the file , past the disc
	di_cmd(0xA8000040, 0, 0x20, 0x20000, 0x20, DI_CR_DMA | DI_CR_TSTART);
	di_wait();
	CHECK(ReadMem32(DIR(DI_SR)) == DI_SR_TCINT);
	CHECK(g_r32(0x20000) == 0x4E545354 && g_r32(0x2001C) == GCM_MAGIC);
	WriteMem32(DIR(DI_SR), DI_SR_TCINT);
	di_cmd(0xA8000000, TI_DATA >> 2, 0x40, 0x20000, 0x40, DI_CR_DMA | DI_CR_TSTART);
	di_wait();
	CHECK(g_r32(0x20000) == 0x00010203 && g_r32(0x2003C) == 0x3C3D3E3F);
	di_cmd(0xA8000000, (TI_DATA + 0x10) >> 2, 4, 0, 4, DI_CR_TSTART);
	di_wait();
	CHECK(ReadMem32(DIR(DI_IMMBUF)) == 0x10111213);
	g_fill(0x20000, 0xEE, 0x20);
	di_cmd(0xA8000000, 0x1000000 >> 2, 0x20, 0x20000, 0x20, DI_CR_DMA | DI_CR_TSTART);
	di_wait();
	CHECK(ReadMem32(DIR(DI_SR)) == DI_SR_TCINT && g_r32(0x20000) == 0 && g_r32(0x2001C) == 0);
	WriteMem32(DIR(DI_SR), DI_SR_TCINT);
	di_cmd(0xA8000000, (u32)(DI_DISC_SIZE >> 2), 0x20, 0x20000, 0x20, DI_CR_DMA | DI_CR_TSTART);
	di_wait();
	CHECK(ReadMem32(DIR(DI_SR)) == DI_SR_DEINT);
	di_cmd(0xE0000000, 0, 0, 0, 0, DI_CR_TSTART);
	di_wait();
	CHECK(ReadMem32(DIR(DI_IMMBUF)) == DI_ERR_LBA);
	di_cmd(0xE0000000, 0, 0, 0, 0, DI_CR_TSTART);
	di_wait();
	CHECK(ReadMem32(DIR(DI_IMMBUF)) == 0);
	//stop motor : request error shows it
	di_cmd(0xE3000000, 0, 0, 0, 0, DI_CR_TSTART);
	di_wait();
	di_cmd(0xE0000000, 0, 0, 0, 0, DI_CR_TSTART);
	di_wait();
	CHECK(ReadMem32(DIR(DI_IMMBUF)) == (DI_STAT_MOTOR_STOPPED << 24));
	WriteMem32(DIR(DI_SR), DI_SR_INTS);

	//hle disc boot (no dol)
	gc_reset(0x80003100);
	const char* dol = gc_cfg.dol_file;
	gc_cfg.dol_file = 0;
	CHECK(bootrom_boot());
	gc_cfg.dol_file = dol;
	CHECK(g_r32(OSG_DISC_ID) == 0x4E545354 && g_r32(OSG_DISC_MAGIC) == GCM_MAGIC);
	CHECK(g_r32(OSG_BOOT_MAGIC) == BOOT_MAGIC_NORMAL && g_r32(OSG_MEM_SIZE) == BOOT_MEM_SIZE);
	CHECK(g_r32(OSG_BI2) == BOOT_BI2_ADDR && g_r32(BOOT_BI2_ADDR & 0x01FFFFFF) == 0);
	CHECK(g_r32((BOOT_BI2_ADDR & 0x01FFFFFF) + GCM_BI2_REGION) == 2);
	CHECK(g_r32(OSG_TV_MODE) == BOOT_TV_PAL);
	//fst : max size below bi2 , 32 aligned , arena hi there
	u32 fst = (BOOT_BI2_ADDR - 0x40) & ~31u;
	CHECK(g_r32(OSG_FST) == fst && g_r32(OSG_FST_MAX) == 0x40 && g_r32(OSG_ARENA_HI) == fst);
	CHECK(g_r32(fst & 0x01FFFFFF) == 0x40414243 && g_r32((fst & 0x01FFFFFF) + 0x1C) == 0x5C5D5E5F);
	//arena lo : 0 , the title's own (sdk stacks sit above the bss end)
	CHECK(g_r32(OSG_ARENA_LO) == 0);
	//apploader at 0x81200000 , runner at 0x81300000 w/ the apploader entry
	CHECK(g_r32(0x01200000) == 0x80818283 && g_r32(0x0120003C) == 0xBCBDBEBF);
	CHECK(gc_ctx()->pc == BOOT_STUB);
	CHECK(g_r32(0x01300000) == 0x3C208138);
	CHECK(g_r32((BOOT_STUB_DATA & 0x01FFFFFF) + BSD_ENTRY) == BOOT_APPLOADER + 8);
	CHECK(gc_ctx()->spr[528] == 0x80001FFF && gc_ctx()->spr[539] == 0x0000002A);

	//runner encodings vs the assembler (stwu r0,-32(r1) , cmpwi r3,0 , beq done , srwi , clrrwi , bne wait , beq inv , dcbi 0,r5)
	u32 code[80];
	CHECK(boot_stub_build(code, 80) == 70);
	CHECK(code[3] == 0x9401FFE0 && code[24] == 0x2C030000 && code[25] == 0x41820098);
	CHECK(code[32] == 0x54840034 && code[34] == 0x3CE0A800 && code[36] == 0x54C6F0BE);
	CHECK(code[45] == 0x4082FFF8 && code[51] == 0x41820010 && code[57] == 0x7C002BAC && code[69] == 0x4E800020);
	CHECK(boot_stub_build(code, 8) == 0);

	//eject : cover open again
	di_eject();
	CHECK(!di_disc_present() && (ReadMem32(DIR(DI_CVR)) & DI_CVR_OPEN));
	remove(path);
	gc_reset(0x80003100);
}

static void t_bad_image()
{
	char path[] = "/tmp/ngc_unit_gcmXXXXXX";
	int fd = mkstemp(path);
	CHECK(fd >= 0);
	if (fd < 0)
		return;
	u8 junk[0x100];
	memset(junk, 0x5A, sizeof(junk));
	CHECK(write(fd, junk, sizeof(junk)) == (ssize_t)sizeof(junk));
	close(fd);
	gc_reset(0x80003100);
	CHECK(di_insert(path));
	const char* dol = gc_cfg.dol_file;
	gc_cfg.dol_file = 0;
	CHECK(!bootrom_boot());
	di_eject();
	CHECK(!bootrom_boot());
	gc_cfg.dol_file = dol;
	CHECK(!di_insert("/nonexistent/ngc.gcm"));
	remove(path);
	gc_reset(0x80003100);
}

static int di_tests()
{
	fails = 0;
	t_decode();
	t_timing();
	t_nodisc();
	t_disc();
	t_bad_image();
	return fails;
}
UNIT_TEST(di, di_tests);
