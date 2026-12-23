//dsp probe kernel : boots a ucode of ours through the rom loader's mails , then runs a script on the dsp interface
//freestanding , the same image runs under the wii monitor and nullgc (dsp.py)
//touches the dsp interface only (0xCC005000) , polls w/ timeouts , leaves the dsp halted and in reset

typedef unsigned short u16;
typedef unsigned int u32;

#define R16(a) (*(volatile u16*)(a))
#define R32(a) (*(volatile u32*)(a))
#define DSP 0xCC005000
#define CSR 0xCC00500A
#define C_RES 1
#define C_HALT 4
#define C_W1C 0xA8
#define C_BOOTROM 0x800

enum
{
	S_END,
	S_WAIT,//a mail from the dsp -> its value , 0 = none in time
	S_SEND,//arg to the dsp once the mailbox is free
	S_CSR,//csr <- (csr w/o the w1c bits) | arg
	S_DELAY,//arg us
	S_R16,
	S_W16,//arg : offset << 16 | value
	S_R32,//any address , -> its value
	S_POST,//arg to the dsp , doesn't look if the mailbox is free
	S_CLR,//csr <- csr w/o the w1c bits and arg
	S_MEM,//arg : address , takes the next entry's arg as the value to store there
};

struct req
{
	u32 ucode, bytes, iaddr, entry;//ucode 0 : no boot
	u32 us;//timeout of each wait
	u32 n;
	u32 script[128][2];
	//out
	u32 boot;//1 : booted , 2.. : the step that timed out
	u32 out[128][2];//value , time base
};

static u32 tb()
{
	u32 v;
	asm volatile("mftb %0" : "=r"(v));
	return v;
}
static u32 tick_us(u32 us)
{
	return us * 61;
}
static u32 csr_keep()
{
	return R16(CSR) & ~(C_W1C | C_RES | 2);
}
static u32 wait_free(u32 us)
{
	u32 t = tb();
	while (R16(DSP) & 0x8000)
		if (tb() - t > tick_us(us))
			return 0;
	return 1;
}
static void send(u32 m)
{
	R16(DSP) = (u16)(m >> 16);
	R16(DSP + 2) = (u16)m;
}
static u32 recv(u32 us)
{
	u32 t = tb();
	while (!(R16(DSP + 4) & 0x8000))
		if (tb() - t > tick_us(us))
			return 0;
	u32 h = R16(DSP + 4);
	return h << 16 | R16(DSP + 6);
}
static void dsp_off()
{
	u32 t = tb();
	R16(CSR) = (u16)(C_BOOTROM | C_HALT | C_RES | C_W1C);
	while ((R16(CSR) & C_RES) && tb() - t < tick_us(1000))
		;
}

static u32 boot(volatile struct req* q)
{
	dsp_off();
	R16(CSR) = (u16)(csr_keep() & ~C_HALT);
	u32 m = recv(100000);
	q->out[127][0] = m;
	if (m != 0x8071FEED)
		return 2;
	u32 b[10] = { 0x80F3A001, q->ucode, 0x80F3C002, q->iaddr, 0x80F3A002, q->bytes, 0x80F3B002, 0, 0x80F3D001, q->entry };
	for (u32 i = 0; i < 10; i++)
	{
		send(b[i]);
		if (!wait_free(10000))
			return 3 + i;
	}
	return 1;
}

u32 dspk(volatile struct req* q) __attribute__((section(".init")));
u32 dspk(volatile struct req* q)
{
	//no interrupt goes to the cpu
	R32(0xCC003004) = 0;
	q->boot = 1;
	if (q->ucode)
		q->boot = boot(q);
	for (u32 i = 0; i < q->n && q->boot == 1; i++)
	{
		u32 a = q->script[i][1], v = 0;
		switch (q->script[i][0])
		{
		case S_WAIT:
			v = recv(q->us);
			break;
		case S_SEND:
			v = wait_free(q->us);
			send(a);
			break;
		case S_POST:
			send(a);
			break;
		case S_CSR:
			R16(CSR) = (u16)(csr_keep() | a);
			break;
		case S_CLR:
			R16(CSR) = (u16)(csr_keep() & ~a);
			break;
		case S_DELAY:
			v = tb();
			while (tb() - v < tick_us(a))
				;
			break;
		case S_R16:
			v = R16(DSP + a);
			break;
		case S_W16:
			R16(DSP + (a >> 16)) = (u16)a;
			break;
		case S_R32:
			v = R32(a);
			break;
		case S_MEM:
			i++;
			R32(a) = q->script[i][1];
			break;
		}
		q->out[i][0] = v;
		q->out[i][1] = tb();
	}
	dsp_off();
	return q->boot;
}
