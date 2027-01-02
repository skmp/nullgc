//dsp core , hle : no dsp code runs
//models what the dsp side does at boot (the rom loader handshake , the init code started from aram) ,
//identifies an uploaded ucode by the crc32 of its iram image and hands it to a per ucode hle ,
//unknown ucodes get a generic one that keeps the mailbox handshakes going , for both kinds of driver :
//interrupt driven (the libogc/sdk task model : DSPINT w/ the mails) and polled (the driver boots the
//ucode and spins on the dsp mailbox w/ no dsp handler installed yet , then sends commands and spins
//for an answer)
#include "dsp.h"
#include "dsp_core.h"
#include "dsp_hle.h"
#include "gc/gc_context.h"
#include "gc/sched.h"
#include "gc/host/video_out.h"

#define hle (gc_ctx()->dsp.hle)

//core states , a *_BOOT state is waiting for its boot event
enum
{
	HLE_OFF,//reset , not started
	HLE_ROM_BOOT,
	HLE_ROM,//rom loader : takes the 0x80F3xxxx boot mails
	HLE_INIT_BOOT,
	HLE_INIT,//init code from aram ran , idle
	HLE_UCODE_BOOT,
	HLE_UCODE,//a ucode runs
};

//events
enum
{
	EV_BOOT,
	EV_POST,
	EV_TAKE,
	EV_WORK,
};

//timing , gekko core cycles
#define DSP_BOOT_CYC 4860//~10 us from start to the first mail
#define DSP_MAIL_CYC 486//~1 us to react to a mail

//rom loader : first mail after it starts , then it takes (command , value) pairs ,
//0x80F3 in the hi half , lo : A = iram image , B = dram image , C = dsp side addresses ,
//x001 = main memory address (C : dram) , x002 = length (C : iram) , D001 = entry point , boots
#define ROM_READY 0x8071FEED
#define ROM_CMD DSP_BOOT_MAIL
#define ROM_IRAM_MM 0
#define ROM_IRAM_LEN 1
#define ROM_DRAM_MM 2
#define ROM_DRAM_LEN 3
#define ROM_DRAM_ADDR 4
#define ROM_IRAM_ADDR 5
#define ROM_ENTRY 6
//generic ucode : its answer to a polled command (any mail , the drivers that poll only wait for one)
#define GEN_ACK 0x80000001

#define IRAM_SIZE 0x2000
//init code boot : the bytes hashed from aram 0 , the size of the bootstrap dma libogc/sdk do there
#define INIT_CODE_LEN 0x20

static void gen_init();
static void gen_mail(u32 m);
static void gen_cpu_int();
static void gen_poll();

static const hle_ucode* const hle_ucodes[] = {
	&hle_f355,
};
#define HLE_UCODES (sizeof(hle_ucodes) / sizeof(hle_ucodes[0]))
static const hle_ucode hle_generic = { 0, "generic", gen_init, gen_mail, gen_cpu_int, gen_poll, 0 };

static const hle_ucode* hle_cur()
{
	return hle.ucode >= 0 ? hle_ucodes[hle.ucode] : &hle_generic;
}

//unknown images are logged once each
static u32 hle_seen[32];
static u32 hle_seen_n;
static void hle_log_once(const char* what, u32 crc, u32 len, u32 mm, const char* how)
{
	for (u32 i = 0; i < hle_seen_n; i++)
	{
		if (hle_seen[i] == crc)
			return;
	}
	if (hle_seen_n < 32)
		hle_seen[hle_seen_n++] = crc;
	printf("dsp: %s crc 0x%08X (0x%X bytes @ 0x%08X) , %s\n", what, crc, len, mm, how);
}

static void hle_event(u32 what, u32 late);

static void hle_sched(u32 what, u64 cyc)
{
	hle.ev_what = what;
	hle.ev = sched_in(cyc, hle_event, what);
}

//queue a mail to the cpu
void hle_send(u32 mail, bool irq)
{
	if (hle.outq_n == 8)
	{
		printf("dsp: hle mail queue full , 0x%08X dropped\n", mail);
		return;
	}
	if (irq)
		hle.outq_irq |= 1 << hle.outq_n;
	hle.outq[hle.outq_n++] = mail;
}

void hle_work(u32 cyc)
{
	hle.work = sched_now() + cyc;
}

//what the core does next , if it runs and nothing is pending
static void hle_kick()
{
	//mails don't wait for the work , a ucode takes them in its interrupt handler
	if (hle.ev && hle.ev_what == EV_WORK)
	{
		sched_cancel(hle.ev);
		hle.ev = 0;
	}
	if (hle.ev || hle.st == HLE_OFF || !dspif_running())
		return;
	if (hle.st == HLE_ROM_BOOT || hle.st == HLE_INIT_BOOT || hle.st == HLE_UCODE_BOOT)
		hle_sched(EV_BOOT, DSP_BOOT_CYC);
	else if (hle.outq_n && !dspif_mail_busy())
		hle_sched(EV_POST, DSP_MAIL_CYC);
	else if (dspif_cpu_mail_valid())
		hle_sched(EV_TAKE, DSP_MAIL_CYC);
	else if (hle.work)
	{
		u64 now = sched_now();
		hle_sched(EV_WORK, hle.work > now ? hle.work - now : 1);
	}
}

static void rom_launch()
{
	u32 mm = hle.boot[ROM_IRAM_MM] & RAM_MASK;
	u32 len = hle.boot[ROM_IRAM_LEN];
	if (len > IRAM_SIZE)
		len = IRAM_SIZE;
	if (mm >= RAM_SIZE)
		len = 0;
	else if (mm + len > RAM_SIZE)
		len = RAM_SIZE - mm;
	u8 img[IRAM_SIZE];
	g_copy_out(img, mm, len);
	hle.hash = vo_crc32(0, img, len);
	hle.ucode = -1;
	for (u32 i = 0; i < HLE_UCODES; i++)
	{
		if (hle_ucodes[i]->crc == hle.hash)
			hle.ucode = (s32)i;
	}
	if (hle.ucode < 0)
		hle_log_once("ucode", hle.hash, len, hle.boot[ROM_IRAM_MM], "no hle for it , generic");
	else
		hle_log_once("ucode", hle.hash, len, hle.boot[ROM_IRAM_MM], hle_ucodes[hle.ucode]->name);
	hle.st = HLE_UCODE_BOOT;
	hle.polled = 0;
	hle.taken = 0;
}

static void rom_mail(u32 m)
{
	if (hle.cmd == 0)
	{
		if ((m & 0xFFFF0000) == ROM_CMD)
			hle.cmd = m;
		else
			printf("dsp: rom loader : unexpected mail 0x%08X\n", m);
		return;
	}
	u32 c = hle.cmd;
	hle.cmd = 0;
	switch (c & 0xFFFF)
	{
	case 0xA001:
		hle.boot[ROM_IRAM_MM] = m;
		return;
	case 0xA002:
		hle.boot[ROM_IRAM_LEN] = m;
		return;
	case 0xB001:
		hle.boot[ROM_DRAM_MM] = m;
		return;
	case 0xB002:
		hle.boot[ROM_DRAM_LEN] = m;
		return;
	case 0xC001:
		hle.boot[ROM_DRAM_ADDR] = m;
		return;
	case 0xC002:
		hle.boot[ROM_IRAM_ADDR] = m;
		return;
	case 0xD001:
		hle.boot[ROM_ENTRY] = m;
		rom_launch();
		return;
	}
	printf("dsp: rom loader : unknown command 0x%08X = 0x%08X\n", c, m);
}

static void hle_event(u32 what, u32 late)
{
	hle.ev = 0;
	//halted/reset meanwhile , hle_kick picks it up again
	if (!dspif_running())
		return;
	switch (what)
	{
	case EV_BOOT:
		if (hle.st == HLE_ROM_BOOT)
		{
			hle.st = HLE_ROM;
			hle_send(ROM_READY, false);
		}
		else if (hle.st == HLE_INIT_BOOT)
		{
			//the init code from aram : posts one mail and idles
			hle.st = HLE_INIT;
			hle.hash = vo_crc32(0, dspif_aram(), INIT_CODE_LEN);
			hle_log_once("init code", hle.hash, INIT_CODE_LEN, 0, "posts one mail , idles");
			hle_send(0x80000000, false);
		}
		else if (hle.st == HLE_UCODE_BOOT)
		{
			hle.st = HLE_UCODE;
			hle_cur()->init();
		}
		break;
	case EV_POST:
		if (hle.outq_n && dspif_mail_post(hle.outq[0]))
		{
			bool irq = hle.outq_irq & 1;
			hle.outq_n--;
			memmove(hle.outq, hle.outq + 1, hle.outq_n * sizeof(u32));
			hle.outq_irq >>= 1;
			if (irq)
				dspif_raise_int();
		}
		break;
	case EV_TAKE:
		if (dspif_cpu_mail_valid())
		{
			u32 m = dspif_cpu_mail_take();
			if (hle.st == HLE_ROM)
				rom_mail(m);
			else if (hle.st == HLE_UCODE)
				hle_cur()->mail(m);
			//the init code ignores mails
		}
		break;
	case EV_WORK:
		hle.work = 0;
		hle_cur()->work();
		break;
	}
	hle_kick();
}

//generic ucode : says it is up , takes every mail , ignores cpu interrupts
//the up mail comes w/ DSPINT unless the cpu is polling for it : a driver that polls has no dsp
//handler yet , DSPINT would be an interrupt nobody acks (external exceptions forever)
//a polled driver gets an answer once it polls after sending mails (gen_poll) , an interrupt driven one
//none (as before)
//not hw behaviour : a real dsp raises DSPINT at boot or not depending only on its ucode , never on what the
//cpu reads , the poll check stands in for per ucode knowledge (ucodes of the polled family don't raise it)
//an interrupt driven driver that reads DMB_HI in the boot window would lose its DSPINT , none seen so far
//once the polled family gets its own hle (picked by protocol behaviour , no hash of game bytes) drop this
//or narrow it (polls after the last boot mail only , several polls in a row)
static void gen_init()
{
	hle_send(TASK_INIT, !hle.polled);
}

static void gen_mail(u32 m)
{
	hle.taken++;
}

static void gen_poll()
{
	if (hle.polled && hle.taken && !hle.outq_n)
	{
		hle.taken = 0;
		hle_send(GEN_ACK, false);
		hle_kick();
	}
}

static void gen_cpu_int()
{
	static bool warned;
	if (!warned)
		printf("dsp: generic hle : cpu interrupt ignored\n");
	warned = true;
}

//dsp_core
static void hle_reset()
{
	sched_cancel(hle.ev);
	memset(&hle, 0, sizeof(hle));
	hle.ucode = -1;
}

static void hle_start(bool boot_rom)
{
	hle_reset();
	hle.st = boot_rom ? HLE_ROM_BOOT : HLE_INIT_BOOT;
	hle_kick();
}

static void hle_halt(bool halted)
{
	if (!halted)
		hle_kick();
}

static void hle_cpu_mail()
{
	hle_kick();
}

static void hle_dsp_mail_read()
{
	hle_kick();
}

static void hle_dsp_mail_poll()
{
	if (hle.st == HLE_UCODE_BOOT)
		hle.polled = 1;
	else if (hle.st == HLE_UCODE)
		hle_cur()->poll();
}

static void hle_cpu_int()
{
	if (hle.st == HLE_UCODE)
		hle_cur()->cpu_int();
}

const dsp_core dsp_core_hle = {
	"hle",
	hle_reset,
	hle_start,
	hle_halt,
	hle_cpu_mail,
	hle_dsp_mail_read,
	hle_dsp_mail_poll,
	hle_cpu_int,
	0,
	0,
	0,
};
