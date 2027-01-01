//dsp interface : csr reset/halt/init busy , mailboxes , hle rom boot + ucode handshake ,
//aram dma round trip + ARINT , no expansion , ai dma blocks/AIDINT/samples to the sink
#include "unit.h"
#include "gc/gc.h"
#include "gc/gc_context.h"
#include "gc/sched.h"
#include "gc/pi/pi.h"
#include "gc/dsp/dsp.h"
#include "gc/ai/ai.h"
#include "gc/host/audio_out.h"
#include "gc/host/video_out.h"
#include "gc/mem/mem.h"
#include <algorithm>
#include <vector>

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d : %s\n",__FILE__,__LINE__,#c); } } while(0)

#define DSPR(o) (0xCC005000 + (o))

//runs the events up to now+n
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

static u16 csr()
{
	return ReadMem16(DSPR(DSP_CSR));
}

static void mail_to(u32 m)
{
	WriteMem16(DSPR(DSP_CMB_HI), (u16)(m >> 16));
	WriteMem16(DSPR(DSP_CMB_LO), (u16)m);
}

static bool mail_from(u32* m)
{
	if (!(ReadMem16(DSPR(DSP_DMB_HI)) & 0x8000))
		return false;
	u32 v = ReadMem32(DSPR(DSP_DMB_HI));
	*m = v;
	return true;
}

static void t_csr()
{
	gc_reset(0x80003100);
	//power on : halted , rom boot selected
	CHECK(csr() == (DSP_CSR_HALT | DSP_CSR_BOOTROM));
	//reset reads back until it is done , w1c bits in the same write don't stick
	WriteMem16(DSPR(DSP_CSR), DSP_CSR_BOOTROM | DSP_CSR_HALT | DSP_CSR_RES | DSP_CSR_ARINT | DSP_CSR_DSPINT | DSP_CSR_AIDINT);
	CHECK(csr() == (DSP_CSR_BOOTROM | DSP_CSR_HALT | DSP_CSR_RES));
	run(DSP_RES_CYC);
	CHECK(csr() == (DSP_CSR_BOOTROM | DSP_CSR_HALT));
	//masks are r/w , dma/init busy are read only
	WriteMem16(DSPR(DSP_CSR), DSP_CSR_BOOTROM | DSP_CSR_HALT | DSP_CSR_ARMSK | DSP_CSR_AIDMSK | DSP_CSR_DSPMSK | DSP_CSR_DMA | DSP_CSR_INIT);
	CHECK(csr() == (DSP_CSR_BOOTROM | DSP_CSR_HALT | DSP_CSR_ARMSK | DSP_CSR_AIDMSK | DSP_CSR_DSPMSK));
	//dropping the rom boot select copies the init code (busy a while)
	WriteMem16(DSPR(DSP_CSR), DSP_CSR_HALT);
	CHECK(csr() == (DSP_CSR_HALT | DSP_CSR_INIT));
	run(DSP_INIT_CYC);
	CHECK(csr() == DSP_CSR_HALT);
	//byte write to the csr lo lane : no reset , the hi lane kept
	WriteMem8(DSPR(DSP_CSR + 1), DSP_CSR_HALT | DSP_CSR_ARMSK);
	CHECK(csr() == (DSP_CSR_HALT | DSP_CSR_ARMSK));
	//the 32 bit pair 0x08/0x0A (swiss writes it like that)
	WriteMem32(DSPR(0x08), DSP_CSR_BOOTROM | DSP_CSR_HALT);
	CHECK(ReadMem32(DSPR(0x08)) == (DSP_CSR_BOOTROM | DSP_CSR_HALT));
}

static void t_rom_boot()
{
	gc_reset(0x80003100);
	u32 m = 0;
	//halted : the dsp does not take mails
	mail_to(0x12345678);
	CHECK(ReadMem16(DSPR(DSP_CMB_HI)) == 0x9234);
	CHECK(ReadMem16(DSPR(DSP_CMB_LO)) == 0x5678);
	run(100000);
	CHECK(ReadMem16(DSPR(DSP_CMB_HI)) & 0x8000);
	//reset drops pending mails
	WriteMem16(DSPR(DSP_CSR), DSP_CSR_BOOTROM | DSP_CSR_HALT | DSP_CSR_RES);
	CHECK(!(ReadMem16(DSPR(DSP_CMB_HI)) & 0x8000));
	run(DSP_RES_CYC);
	CHECK(!mail_from(&m));
	//unhalt w/ rom boot : the loader says it is ready
	WriteMem16(DSPR(DSP_CSR), DSP_CSR_BOOTROM | DSP_CSR_DSPMSK);
	run(1000);
	CHECK(!mail_from(&m));
	run(10000);
	CHECK(mail_from(&m) && m == 0x8071FEED);
	//reading lo freed the mailbox
	CHECK(!(ReadMem16(DSPR(DSP_DMB_HI)) & 0x8000));
	CHECK(!(csr() & DSP_CSR_DSPINT));

	//a 256 byte iram image at 0x1000
	u8 img[256];
	for (u32 i = 0; i < 256; i++)
		img[i] = (u8)(i * 7 + 3);
	g_copy_in(0x1000, img, 256);
	static const u32 boot[] = {
		0x80F3A001, 0x80001000,
		0x80F3C002, 0x0000,
		0x80F3A002, 256,
		0x80F3B002, 0,
		0x80F3D001, 0x10
	};
	for (u32 i = 0; i < 10; i++)
	{
		mail_to(boot[i]);
		CHECK(ReadMem16(DSPR(DSP_CMB_HI)) & 0x8000);
		u32 n = 0;
		while ((ReadMem16(DSPR(DSP_CMB_HI)) & 0x8000) && n++ < 100)
			run(100);
		CHECK(n < 100);
	}
	CHECK(gc_ctx()->dsp.hle.hash == vo_crc32(0, img, 256));
	//the (generic hle) ucode comes up : task init mail + DSPINT
	CHECK(pi_irq_active() == 0);
	WriteMem32(0xCC003004, PI_INT_DSP);
	run(20000);
	CHECK(mail_from(&m) && m == 0xDCD10000);
	CHECK(csr() & DSP_CSR_DSPINT);
	CHECK(pi_irq_active() == PI_INT_DSP);
	WriteMem16(DSPR(DSP_CSR), (u16)(csr() & ~DSP_CSR_RES));
	CHECK(!(csr() & DSP_CSR_DSPINT));
	CHECK(pi_irq_active() == 0);
	//the generic ucode takes mails
	mail_to(0xCAFE0001);
	run(2000);
	CHECK(!(ReadMem16(DSPR(DSP_CMB_HI)) & 0x8000));
	//halted it stops taking them , unhalted it goes on
	WriteMem16(DSPR(DSP_CSR), DSP_CSR_BOOTROM | DSP_CSR_HALT);
	mail_to(0xCAFE0002);
	run(20000);
	CHECK(ReadMem16(DSPR(DSP_CMB_HI)) & 0x8000);
	WriteMem16(DSPR(DSP_CSR), DSP_CSR_BOOTROM);
	run(2000);
	CHECK(!(ReadMem16(DSPR(DSP_CMB_HI)) & 0x8000));
	WriteMem32(0xCC003004, 0);
}

static void t_init_boot()
{
	gc_reset(0x80003100);
	u32 m = 0;
	//the libogc/sdk audio system init : reset , init code via aram , unhalt , one mail , halt + reset
	WriteMem16(DSPR(DSP_CSR), DSP_CSR_BOOTROM | DSP_CSR_HALT | DSP_CSR_RES);
	run(DSP_RES_CYC);
	WriteMem16(DSPR(DSP_CSR), DSP_CSR_HALT);
	run(DSP_INIT_CYC);
	WriteMem16(DSPR(DSP_CSR), 0);
	run(20000);
	CHECK(mail_from(&m));
	WriteMem16(DSPR(DSP_CSR), DSP_CSR_BOOTROM | DSP_CSR_HALT | DSP_CSR_RES);
	run(DSP_RES_CYC);
	CHECK(csr() == (DSP_CSR_BOOTROM | DSP_CSR_HALT));
	CHECK(!mail_from(&m));
}

//rom boot of the ucode image at 0x1000 up to D001
static void boot_image(u32 len)
{
	WriteMem16(DSPR(DSP_CSR), DSP_CSR_BOOTROM | DSP_CSR_HALT | DSP_CSR_RES);
	run(DSP_RES_CYC);
	WriteMem16(DSPR(DSP_CSR), DSP_CSR_BOOTROM | DSP_CSR_DSPMSK);
	run(20000);
	u32 m = 0;
	CHECK(mail_from(&m) && m == 0x8071FEED);
	const u32 boot[] = {
		0x80F3A001, 0x80001000,
		0x80F3A002, len,
		0x80F3C002, 0,
		0x80F3B002, 0,
		0x80F3D001, 0
	};
	for (u32 i = 0; i < 10; i++)
	{
		mail_to(boot[i]);
		u32 n = 0;
		while ((ReadMem16(DSPR(DSP_CMB_HI)) & 0x8000) && n++ < 100)
			run(100);
	}
}

//a ucode nobody knows (generic hle)
static void boot_ucode()
{
	g_fill(0x1000, 0x5A, 256);
	boot_image(256);
}

//a driver that polls : boots the ucode and spins on the dsp mailbox w/ no dsp handler yet ,
//then sends a command and spins for the answer
//the up mail comes w/o DSPINT (else an interrupt nobody acks) , the answer too
static void t_poll_boot()
{
	gc_reset(0x80003100);
	u32 m = 0;
	boot_ucode();
	WriteMem32(0xCC003004, PI_INT_DSP);
	u32 n = 0;
	while (!mail_from(&m) && n++ < 1000)
		run(50);
	CHECK(n < 1000 && m == 0xDCD10000);
	CHECK(!(csr() & DSP_CSR_DSPINT));
	CHECK(pi_irq_active() == 0);
	//nothing sent , polling gets nothing
	for (n = 0; n < 50; n++)
	{
		CHECK(!mail_from(&m));
		run(100);
	}
	//a 3 word command (each taken before the next , like the drivers do) , then the poll
	mail_to(0x81000002);
	run(2000);
	CHECK(!(ReadMem16(DSPR(DSP_CMB_HI)) & 0x8000));
	mail_to(0x80001000);
	run(2000);
	mail_to(0x00000020);
	run(2000);
	CHECK(!(ReadMem16(DSPR(DSP_CMB_HI)) & 0x8000));
	n = 0;
	while (!mail_from(&m) && n++ < 1000)
		run(50);
	CHECK(n < 1000 && (m >> 31));
	CHECK(!(csr() & DSP_CSR_DSPINT));
	CHECK(pi_irq_active() == 0);
	//one answer per batch
	run(20000);
	CHECK(!mail_from(&m));
	run(20000);
	CHECK(!mail_from(&m));
	WriteMem32(0xCC003004, 0);

	//not polled while it boots (an interrupt driven driver) : DSPINT w/ the up mail , no answers
	gc_reset(0x80003100);
	boot_ucode();
	run(20000);
	CHECK(csr() & DSP_CSR_DSPINT);
	CHECK(mail_from(&m) && m == 0xDCD10000);
	WriteMem16(DSPR(DSP_CSR), (u16)(csr() & ~DSP_CSR_RES));
	CHECK(!(csr() & DSP_CSR_DSPINT));
	mail_to(0x81000002);
	run(2000);
	CHECK(!(ReadMem16(DSPR(DSP_CMB_HI)) & 0x8000));
	for (n = 0; n < 50; n++)
	{
		CHECK(!mail_from(&m));
		run(100);
	}
}

//the f355 ucode's hle (dsp_f355.cpp) , driven like a game does : DSPINT , then the pair of mails
#define F355_CRC 0xAFBD7E95
#define F355_VOX 0x10000//voice blocks
#define F355_OUT_L 0x20000
#define F355_OUT_R 0x21000

//4 bytes at pa that give the len bytes at mm (pa the last 4) the crc32 we want
static void crc_force(u32 mm, u32 len, u32 want)
{
	u8 b[256];
	g_copy_out(b, mm, len);
	//the register before the last 4 bytes , and back from the wanted end over 4 zero bytes
	u32 c = ~vo_crc32(0, b, len - 4);
	u32 e = ~want;
	for (u32 i = 0; i < 32; i++)
		e = (e >> 31) ? ((e ^ 0xEDB88320) << 1) | 1 : e << 1;
	u32 x = c ^ e;
	u8 t[4] = { (u8)x, (u8)(x >> 8), (u8)(x >> 16), (u8)(x >> 24) };
	g_copy_in(mm + len - 4, t, 4);
}

//waits for DSPINT and acks it , then takes a mail , false after ~4 ms
static bool f355_int(u32* m)
{
	for (u32 n = 0; n < 4000; n++)
	{
		if (csr() & DSP_CSR_DSPINT)
		{
			WriteMem16(DSPR(DSP_CSR), (u16)((csr() & ~(DSP_CSR_W1C | DSP_CSR_RES)) | DSP_CSR_DSPINT));
			return mail_from(m);
		}
		run(500);
	}
	return false;
}

//the second mail of a pair , no DSPINT
static u32 f355_second()
{
	u32 m = 0;
	for (u32 n = 0; n < 100 && !mail_from(&m); n++)
		run(100);
	CHECK(!(csr() & DSP_CSR_DSPINT));
	return m;
}

static bool f355_pair(u32 task, u32 second)
{
	u32 m = 0;
	return f355_int(&m) && m == task && f355_second() == second;
}

//count , words , each taken soon , w/ a subframe mixed or not
static void f355_send(u32 count, const u32* w, u32 n)
{
	for (u32 i = 0; i <= n; i++)
	{
		mail_to(i ? w[i - 1] : count);
		run(2000);
		CHECK(!(ReadMem16(DSPR(DSP_CMB_HI)) & 0x8000));
	}
}

static void f355_go(u32 hi, u32 lo)
{
	const u32 w[2] = { hi, lo };
	f355_send(0, w, 2);
}

static u32 vox(u32 v, u32 o)
{
	return ReadMem16(0x80000000 | (F355_VOX + v * 0x180 + o));
}

static void vox_set(u32 v, u32 o, u32 d)
{
	WriteMem16(0x80000000 | (F355_VOX + v * 0x180 + o), (u16)d);
}

static void t_f355()
{
	gc_reset(0x80003100);
	g_fill(0x1000, 0x5A, 256);
	crc_force(0x1000, 256, F355_CRC);
	boot_image(256);
	u32 m = 0;
	CHECK(f355_pair(0xDCD10000, 0xF3551111));

	//setup : 64 voices , answered w/ its word 0
	g_fill(F355_VOX, 0, 64 * 0x180);
	const u32 setup[5] = { 0x81000040, 0x80000000 | F355_VOX, 0x80030000, 0x80031000, 0x80032000 };
	f355_send(5, setup, 5);
	CHECK(f355_pair(0xDCD10004, 0xF3558100));

	//voice 0 : pcm , 200 samples at 1:1 , once ; 1 : the same , looped from 100 ; 63 : 2:1 , not in the go ;
	//2 : a stop , volume 5 to a bus ; 3 : paused ; 4 : a stream , 100 samples left in a ring of 96 ;
	//5 : a stop w/ the one volume set , it counts down over two subframes
	static const u32 on[] = { 0, 1, 2, 3, 4, 5, 63 };
	for (u32 i = 0; i < 7; i++)
	{
		vox_set(on[i], 0x00, 1);
		vox_set(on[i], 0x04, 0x1000);
		vox_set(on[i], 0x08, 1);
		vox_set(on[i], 0x100, 16);
		vox_set(on[i], 0x116, 200);
	}
	vox_set(1, 0x102, 1);
	vox_set(1, 0x112, 100);
	vox_set(2, 0x10A, 1);
	vox_set(2, 0x10, 0xD00);
	vox_set(2, 0x14, 5);
	vox_set(3, 0x0C, 1);
	vox_set(4, 0x100, 32);
	vox_set(4, 0x114, 96);
	vox_set(4, 0x76, 100);
	vox_set(5, 0x10A, 1);
	vox_set(5, 0x58, 1);
	vox_set(5, 0x54, 3);
	g_fill(F355_OUT_L, 0x55, 0x1000);
	g_fill(F355_OUT_R, 0x55, 0x1000);

	//a frame of 4 subframes , nothing happens before the go
	const u32 mix[3] = { 0x82044000, 0x80000000 | F355_OUT_L, 0x80000000 | F355_OUT_R };
	f355_send(3, mix, 3);
	CHECK(!f355_int(&m));
	f355_go(0xFC000000, 0);
	//not done yet , the voices as they were , mails taken meanwhile (f355_send checks)
	CHECK(!(csr() & DSP_CSR_DSPINT) && vox(0, 0x08) == 1);
	CHECK(f355_pair(0xDCD10004, 0xF355FF01));
	CHECK(vox(0, 0x08) == 0 && vox(0, 0x6A) == 80 && vox(0, 0x02) == 0);
	CHECK(vox(63, 0x08) == 1);
	CHECK(vox(3, 0x08) == 1 && vox(3, 0x6A) == 0);
	CHECK(vox(2, 0x14) == 2 && vox(2, 0x02) == 0);
	CHECK(vox(5, 0x54) == 1 && vox(5, 0x02) == 0);
	CHECK(vox(4, 0x68) == 80 && vox(4, 0x76) == 20);
	//80 samples of silence , not one more
	CHECK(ReadMem16(0x80000000 | (F355_OUT_L + 158)) == 0 && ReadMem16(0x80000000 | (F355_OUT_L + 160)) == 0x5555);
	CHECK(ReadMem16(0x80000000 | (F355_OUT_R + 158)) == 0 && ReadMem16(0x80000000 | (F355_OUT_R + 160)) == 0x5555);
	//waits for the next go
	CHECK(!f355_int(&m));
	f355_go(0xFC000000, 0);
	CHECK(f355_pair(0xDCD10004, 0xF355FF02));
	CHECK(vox(2, 0x14) == 1 && vox(2, 0x02) == 0);
	CHECK(vox(5, 0x02) == 1);
	CHECK(vox(4, 0x02) == 1);
	f355_go(0xFC000000, 1);
	CHECK(f355_pair(0xDCD10004, 0xF355FF03));
	//the 200 samples are over , the loop is at 100 + 40
	CHECK(vox(0, 0x02) == 1);
	CHECK(vox(1, 0x02) == 0 && vox(1, 0x6A) == 140);
	CHECK(vox(2, 0x02) == 1);
	CHECK(vox(63, 0x08) == 0 && vox(63, 0x6A) == 80);

	//a command while the last subframe is mixed waits for the frame's end
	mail_to(0);
	run(2000);
	mail_to(0);
	run(2000);
	mail_to(0);
	run(2000);
	f355_send(3, mix, 3);
	CHECK(f355_pair(0xDCD10004, 0xF355FF04));
	CHECK(ReadMem16(0x80000000 | (F355_OUT_L + 638)) == 0 && ReadMem16(0x80000000 | (F355_OUT_L + 640)) == 0x5555);
	//the yield , alone , nothing goes on before its answer
	CHECK(f355_int(&m) && m == 0xDCD10005);
	f355_go(0, 0);
	CHECK(!f355_int(&m));
	mail_to(0xCDD10003);
	CHECK(f355_pair(0xDCD10004, 0xF355FF01));

	//a loop w/ nothing in it ends the voice
	vox_set(1, 0x112, 200);
	f355_go(0xC0000000, 0);
	CHECK(f355_pair(0xDCD10004, 0xF355FF02));
	CHECK(vox(1, 0x02) == 1);
}

static void ar_dma(u32 mm, u32 ar, u32 len, bool to_mram)
{
	WriteMem32(DSPR(DSP_AR_MM_HI), mm);
	WriteMem32(DSPR(DSP_AR_AR_HI), ar);
	WriteMem32(DSPR(DSP_AR_CNT_HI), (to_mram ? 0x80000000 : 0) | len);
}

static void t_aram()
{
	gc_reset(0x80003100);
	CHECK(ReadMem16(DSPR(DSP_AR_MODE)) & 1);
	CHECK(ReadMem16(DSPR(DSP_AR_REFRESH)) == 156);
	for (u32 i = 0; i < 64; i += 4)
		g_w32(0x2000 + i, 0xA5000000 + i);
	g_fill(0x3000, 0, 64);
	//address regs keep only their valid bits
	WriteMem32(DSPR(DSP_AR_MM_HI), 0xFFFFFFFF);
	CHECK(ReadMem32(DSPR(DSP_AR_MM_HI)) == 0x03FFFFE0);
	WriteMem32(DSPR(DSP_AR_AR_HI), 0xFFFFFFFF);
	CHECK(ReadMem32(DSPR(DSP_AR_AR_HI)) == 0x03FFFFE0);
	ar_dma(0x80002000, 0x100, 64, false);
	CHECK(csr() & DSP_CSR_DMA);
	CHECK(ReadMem32(DSPR(DSP_AR_CNT_HI)) == 64);
	run(ARAM_DMA_SETUP + 64 * ARAM_DMA_CYC_B - 1);
	CHECK(csr() & DSP_CSR_DMA);
	run(1);
	CHECK(!(csr() & DSP_CSR_DMA));
	CHECK(csr() & DSP_CSR_ARINT);
	CHECK(ReadMem32(DSPR(DSP_AR_CNT_HI)) == 0);
	//masked : no line , unmasked : line , ack drops it
	WriteMem32(0xCC003004, PI_INT_DSP);
	CHECK(pi_irq_active() == 0);
	WriteMem16(DSPR(DSP_CSR), DSP_CSR_BOOTROM | DSP_CSR_HALT | DSP_CSR_ARMSK);
	CHECK(pi_irq_active() == PI_INT_DSP);
	WriteMem16(DSPR(DSP_CSR), DSP_CSR_BOOTROM | DSP_CSR_HALT | DSP_CSR_ARMSK | DSP_CSR_ARINT);
	CHECK(!(csr() & DSP_CSR_ARINT));
	CHECK(pi_irq_active() == 0);
	//back to main memory
	ar_dma(0x3000, 0x100, 64, true);
	CHECK(ReadMem32(DSPR(DSP_AR_CNT_HI)) == (0x80000000 | 64));
	run(10000);
	CHECK(ReadMem32(DSPR(DSP_AR_CNT_HI)) == 0x80000000);
	CHECK(pi_irq_active() == PI_INT_DSP);
	bool same = true;
	for (u32 i = 0; i < 64; i += 4)
		same &= g_r32(0x3000 + i) == 0xA5000000 + i;
	CHECK(same);
	WriteMem16(DSPR(DSP_CSR), DSP_CSR_BOOTROM | DSP_CSR_HALT | DSP_CSR_ARINT);
	//no expansion : writes past 16 mb are lost , reads give 0
	ar_dma(0x2000, 0x1000000, 32, false);
	run(10000);
	g_fill(0x3000, 0xFF, 32);
	ar_dma(0x3000, 0x1000000, 32, true);
	run(10000);
	CHECK(g_r32(0x3000) == 0 && g_r32(0x301C) == 0);
	//a dma started while one runs : the first one completes first
	ar_dma(0x2000, 0x200, 32, false);
	ar_dma(0x3000, 0x200, 32, true);
	run(10000);
	CHECK(g_r32(0x3000) == 0xA5000000 && g_r32(0x301C) == 0xA500001C);
	WriteMem32(0xCC003004, 0);
}

//audio sink capture
static s16 cap[4096];
static u32 cap_n, cap_rate, cap_calls;
static void cap_sink(const s16* lr, u32 frames, u32 rate)
{
	for (u32 i = 0; i < frames * 2 && cap_n < 4096; i++)
		cap[cap_n++] = lr[i];
	cap_rate = rate;
	cap_calls++;
}

static void t_aid()
{
	gc_reset(0x80003100);
	audio_sink_set(cap_sink);
	cap_n = cap_calls = 0;
	//2 blocks (16 frames) : l = 100 + i , r = -i , r first in ram
	for (u32 i = 0; i < 16; i++)
	{
		g_w16(0x4000 + i * 4 + 2, (u16)(100 + i));
		g_w16(0x4000 + i * 4, (u16)(0u - i));
	}
	WriteMem32(DSPR(DSP_AID_HI), 0x80004000);
	CHECK(ReadMem32(DSPR(DSP_AID_HI)) == 0x4000);
	WriteMem16(DSPR(DSP_AID_CTL), 2);
	CHECK(!(csr() & DSP_CSR_AIDINT));
	//enable : the buffer is latched right away , AIDINT
	WriteMem32(0xCC003004, PI_INT_DSP);
	WriteMem16(DSPR(DSP_CSR), DSP_CSR_BOOTROM | DSP_CSR_HALT | DSP_CSR_AIDMSK);
	WriteMem16(DSPR(DSP_AID_CTL), 0x8002);
	CHECK(csr() & DSP_CSR_AIDINT);
	CHECK(pi_irq_active() == PI_INT_DSP);
	CHECK(ReadMem16(DSPR(DSP_AID_LEFT)) == 2);
	WriteMem16(DSPR(DSP_CSR), DSP_CSR_BOOTROM | DSP_CSR_HALT | DSP_CSR_AIDMSK | DSP_CSR_AIDINT);
	CHECK(pi_irq_active() == 0);
	//48 khz : a block is 8 frames = 81000 cycles
	CHECK(ai_dma_rate() == 48000);
	run(80999);
	CHECK(ReadMem16(DSPR(DSP_AID_LEFT)) == 2);
	run(1);
	CHECK(ReadMem16(DSPR(DSP_AID_LEFT)) == 1);
	CHECK(!(csr() & DSP_CSR_AIDINT));
	//end of the buffer : relatched (a new start address) , AIDINT again
	WriteMem32(DSPR(DSP_AID_HI), 0x4000 + 32);
	run(81000);
	CHECK(csr() & DSP_CSR_AIDINT);
	CHECK(ReadMem16(DSPR(DSP_AID_LEFT)) == 2);
	run(81000);
	//stop : the queued frames go to the sink
	WriteMem16(DSPR(DSP_AID_CTL), 2);
	CHECK(cap_n == 3 * 16 && cap_rate == 48000);
	CHECK(cap[0] == 100 && cap[1] == 0 && cap[2] == 101 && cap[3] == -1);
	CHECK(cap[30] == 115 && cap[31] == -15);
	//third block is the second half again (the relatched start)
	CHECK(cap[32] == 108 && cap[33] == -8);
	run(1000000);
	CHECK(cap_n == 3 * 16);
	//32 khz dma : 121500 cycles a block
	WriteMem32(0xCC006C00, AI_CR_AFR);
	CHECK(ai_dma_rate() == 32000);
	cap_n = 0;
	WriteMem16(DSPR(DSP_AID_CTL), 0x8001);
	run(121499);
	WriteMem16(DSPR(DSP_AID_CTL), 1);
	CHECK(cap_n == 0);
	WriteMem16(DSPR(DSP_AID_CTL), 0x8001);
	run(121500);
	WriteMem16(DSPR(DSP_AID_CTL), 1);
	//(3 frames for 2 at the sink)
	CHECK(cap_n == 24 && cap_rate == 48000);
	audio_sink_set(0);
	WriteMem32(0xCC003004, 0);
}

//the ai dma block by block , an event each (what it is on hw , and was here) , beside the one that catches up : the same samples to the
//sink at the same cycles , the same interrupts , the same position whenever it's read
struct aid_ref
{
	u32 start, ctl, addr, left, rate;
	bool run;
	u64 next;
	std::vector<s16> q;
	std::vector<s16> out;//at 48 khz
	std::vector<u64> at, irq;//cycle of each push and its frames , of each interrupt
	s32 l, r;
	u32 pos;
};
static aid_ref rf;
static std::vector<s16> a_out;
static std::vector<u64> a_at, a_irq;
static void aid_sink(const s16* lr, u32 frames, u32 rate)
{
	a_out.insert(a_out.end(), lr, lr + frames * 2);
	a_at.push_back(sched_now());
	a_at.push_back(frames);
}
static u64 ref_cyc()
{
	return rf.rate == 48000 ? 81000 : 121500;
}
static void ref_flush(u32 rate)
{
	const size_t n = rf.out.size();
	for (size_t i = 0; i < rf.q.size(); i += 2)
	{
		const s16 *x = &rf.q[i], v[2] = { x[0], x[1] };
		if (rate == 48000)
		{
			rf.out.insert(rf.out.end(), v, v + 2);
			rf.pos = 0;
		}
		else
		{
			for (; rf.pos < 3; rf.pos += 2)
			{
				rf.out.push_back((s16)(rf.l + (v[0] - rf.l) * (s32)rf.pos / 3));
				rf.out.push_back((s16)(rf.r + (v[1] - rf.r) * (s32)rf.pos / 3));
			}
			rf.pos -= 3;
		}
		rf.l = v[0];
		rf.r = v[1];
	}
	if (rf.q.size())
	{
		rf.at.push_back(sched_now());
		rf.at.push_back((rf.out.size() - n) / 2);
	}
	rf.q.clear();
}
static void ref_latch()
{
	rf.addr = rf.start & 0x03FFFFE0;
	rf.left = rf.ctl & 0x7FFF;
	rf.irq.push_back(sched_now());
}
static void ref_stop()
{
	rf.run = false;
	rf.next = ~0ull;
	ref_flush(rf.rate);
}
static void ref_tick()
{
	for (u32 i = 0; i < 8; i++)
	{
		const bool ram = rf.addr + 32 <= RAM_SIZE;
		rf.q.push_back(ram ? (s16)g_r16(rf.addr + i * 4 + 2) : 0);
		rf.q.push_back(ram ? (s16)g_r16(rf.addr + i * 4) : 0);
	}
	if (rf.q.size() == 512)
		ref_flush(rf.rate);
	rf.addr = (rf.addr + 32) & 0x03FFFFE0;
	rf.next += ref_cyc();
	if (!--rf.left)
	{
		ref_latch();
		if (!rf.left)
			ref_stop();
	}
}
static u32 aid_evs;
static void aid_seen()//the interrupt , taken back at once
{
	if (!(csr() & DSP_CSR_AIDINT))
		return;
	a_irq.push_back(sched_now());
	WriteMem16(DSPR(DSP_CSR), DSP_CSR_BOOTROM | DSP_CSR_HALT | DSP_CSR_AIDINT);
}
static void aid_to(u64 t)
{
	for (;;)
	{
		const u64 k = std::min(sched_first(), rf.next);
		if (k > t)
			break;
		const u64 id = gc_ctx()->dsp.aid_ev;
		sched_cyc = std::max(sched_cyc, k);
		sched_run_due();
		aid_evs += gc_ctx()->dsp.aid_ev != id;
		if (rf.next <= sched_cyc)
			ref_tick();
		aid_seen();
	}
	sched_cyc = t;
	sched_run_due();
}
static bool aid_same()
{
	const bool ok = a_out == rf.out && a_at == rf.at && a_irq == rf.irq;
	if (!ok)
		printf("  ai dma : %zu %zu samples (%s) , %zu %zu pushes (%s) , %zu %zu interrupts (%s)\n", a_out.size(), rf.out.size(), a_out == rf.out ? "same" : "differ", a_at.size() / 2, rf.at.size() / 2, a_at == rf.at ? "same" : "differ", a_irq.size(), rf.irq.size(), a_irq == rf.irq ? "same" : "differ");
	return ok;
}
static u32 aid_seed;
static u32 aid_rnd(u32 n)
{
	aid_seed = aid_seed * 1103515245 + 12345;
	return (aid_seed >> 8) % n;
}
static void aid_w(u32 off, u32 v)
{
	if (off == DSP_AID_HI)
	{
		rf.start = v & 0x03FFFFE0;
		WriteMem32(DSPR(off), v);
		return;
	}
	const bool on = (v & 0x8000) != 0;
	rf.ctl = v;
	WriteMem16(DSPR(off), (u16)v);
	if (on && !rf.run)
	{
		ref_latch();
		rf.run = rf.left != 0;
		rf.next = rf.run ? sched_now() + ref_cyc() : ~0ull;
	}
	else if (!on && rf.run)
		ref_stop();
	aid_seen();
}
static void aid_rate(u32 rate)
{
	//(the block that plays keeps its end)
	if (rate != rf.rate)
		ref_flush(rf.rate);
	rf.rate = rate;
	WriteMem32(0xCC006C00, rate == 32000 ? AI_CR_AFR : 0);
}
static void aid_begin()
{
	gc_reset(0x80003100);
	for (u32 i = 0; i < 0x20000; i += 4)
		g_w32(0x10000 + i, i * 0x9E3779B1u);
	for (u32 i = 0; i < 0x200; i += 4)
		g_w32(RAM_SIZE - 0x200 + i, i * 0x85EBCA6Bu + 1);
	audio_sink_set(aid_sink);
	WriteMem16(DSPR(DSP_CSR), DSP_CSR_BOOTROM | DSP_CSR_HALT | DSP_CSR_AIDINT);
	rf = {};
	rf.next = ~0ull;
	rf.rate = 48000;
	aid_rate(48000);
	a_out.clear();
	a_at.clear();
	a_irq.clear();
	aid_evs = 0;
}
static void t_aid_lazy()
{
	static const u16 len[] = { 1, 20, 31, 32, 33, 100, 700 };
	for (const u32 rate : { 48000u, 32000u })
		for (const u32 n : len)
		{
			aid_begin();
			aid_rate(rate);
			aid_w(DSP_AID_HI, 0x10000);
			aid_w(DSP_AID_CTL, 0x8000 | n);
			const u64 t0 = sched_now(), c = ref_cyc();
			aid_to(t0 + n * c - 1);
			CHECK(ReadMem16(DSPR(DSP_AID_LEFT)) == 1 && a_irq.size() == 1);
			aid_to(t0 + n * c);
			CHECK(ReadMem16(DSPR(DSP_AID_LEFT)) == n && a_irq.size() == 2 && a_irq[1] == t0 + n * c);
			//(nobody asks for the position : an event each 32 blocks or a buffer)
			aid_evs = 0;
			aid_to(t0 + 5 * n * c + c / 2);
			CHECK(aid_evs <= 4 * (n / 32 + 2));
			CHECK(ReadMem16(DSPR(DSP_AID_LEFT)) == rf.left && aid_same());
			//(a buffer of no length : it ends behind this one)
			aid_w(DSP_AID_CTL, 0x8000);
			aid_to(t0 + 8 * n * c);
			CHECK(!rf.run && !dsp_aid_runs() && ReadMem16(DSPR(DSP_AID_LEFT)) == 0 && aid_same());
		}
	u32 bad = 0;
	for (u32 k = 0; k < 200; k++)
	{
		aid_seed = k * 7919 + 1;
		aid_begin();
		bool left = true;
		for (u32 i = 0; i < 120; i++)
		{
			const u64 now = sched_now();
			//(sometimes right at a block's end , or beside it)
			const u64 b = rf.run && aid_rnd(3) == 0 ? rf.next + aid_rnd(4) * ref_cyc() + aid_rnd(3) - 1 : now + aid_rnd(aid_rnd(2) ? 200000 : 6000000);
			aid_to(std::max(b, now));
			switch (aid_rnd(10))
			{
			case 0:
				aid_w(DSP_AID_HI, aid_rnd(8) ? 0x10000 + aid_rnd(0x800) * 32 : aid_rnd(2) ? RAM_SIZE - 0x200 + aid_rnd(18) * 32
				                                                                          : 0x03FFFF00 + aid_rnd(8) * 32);
				break;
			case 1:
				aid_w(DSP_AID_CTL, 0x8000 | (aid_rnd(6) ? len[aid_rnd(7)] : aid_rnd(3)));
				break;
			case 2:
				aid_w(DSP_AID_CTL, aid_rnd(2) ? 0 : rf.ctl | 0x8000);
				break;
			case 3:
				aid_rate(aid_rnd(2) ? 48000 : 32000);
				break;
			case 4:
			case 5:
			case 6:
				left = left && ReadMem16(DSPR(DSP_AID_LEFT)) == rf.left;
			}
		}
		aid_w(DSP_AID_CTL, 0);
		if (!aid_same() || !left)
		{
			printf("  ai dma : %u , the position %s\n", k, left ? "same" : "differs");
			bad++;
		}
	}
	CHECK(!bad);
	audio_sink_set(0);
}

static int dsp_tests()
{
	fails = 0;
	t_csr();
	t_rom_boot();
	t_init_boot();
	t_poll_boot();
	t_f355();
	t_aram();
	t_aid();
	t_aid_lazy();
	gc_reset(0x80003100);
	return fails;
}
UNIT_TEST(dsp, dsp_tests);
