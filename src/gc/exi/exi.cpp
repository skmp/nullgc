#include "exi.h"
#include "exi_dev.h"
#include "gc/gc_config.h"
#include "gc/gc_context.h"
#include "gc/mmio.h"
#include "gc/sched.h"
#include "gc/cpu_if.h"
#include "gc/pi/pi.h"

#define exi (gc_ctx()->exi)

static void con_stdout(u8 c)
{
	fputc(c, stdout);
	if (c == '\n')
		fflush(stdout);
}
exi_con_fn* exi_con_out = con_stdout;

static const exi_dev_ops* const dev_ops[EXI_DEV_KINDS] = { 0, &exi_ipl_ops, &exi_ad16_ops, &exi_gecko_ops, &exi_memcard_ops };

static const exi_dev_ops* ops(u32 ch, u32 dev)
{
	return dev_ops[exi.kind[ch][dev]];
}

//bit serial , 8 clocks a byte , clock 1 mhz << clk (6/7 undefined , taken as 32 mhz)
u64 exi_xfer_cycles(u32 n, u32 clk)
{
	if (clk > 5)
		clk = 5;
	u64 c = ((u64)n * 8 * (GEKKO_CLOCK / 1000000) + (1u << clk) - 1) >> clk;
	return c ? c : 1;
}

static void update_irq()
{
	bool on = false;
	for (u32 i = 0; i < 3; i++)
	{
		u32 s = exi.ch[i].csr;
		//enable bits sit one below their status bits
		if ((s >> 1) & s & (EXI_CSR_EXIMSK | EXI_CSR_TCMSK | EXI_CSR_EXTMSK))
			on = true;
	}
	pi_irq_set(PI_INT_EXI, on);
}

void exi_dev_irq(u32 ch)
{
	exi.ch[ch].csr |= EXI_CSR_EXIINT;
	update_irq();
}

void exi_set_attached(u32 ch, bool on)
{
	if (ch > 1 || exi.ch[ch].ext == (u32)on)
		return;
	exi.ch[ch].ext = on;
	exi.ch[ch].csr |= EXI_CSR_EXTINT;
	update_irq();
}

//selected device from the cs bits , the lowest one if several (nullGC's choice)
static u32 cs_dev(u32 csr)
{
	u32 cs = (csr & EXI_CSR_CS) >> EXI_CSR_CS_SH;
	if (!cs)
		return EXI_NOSEL;
	return cs & 1 ? 0 : cs & 2 ? 1
	                           : 2;
}

static void dev_xfer(u32 ch, u8* buf, u32 len, u32 mode)
{
	exi_chan& c = exi.ch[ch];
	const exi_dev_ops* o = c.sel == EXI_NOSEL ? 0 : ops(ch, c.sel);
	if (o)
		o->xfer(ch, c.sel, buf, len, mode);
	else if (mode != EXI_WRITE)
		memset(buf, 0, len);
}

static void xfer_done(u32 ch, u32 late)
{
	exi_chan& c = exi.ch[ch];
	c.done_ev = 0;
	if (!(c.cr & EXI_CR_DMA))
		c.data = c.data_in;
	c.cr &= ~EXI_CR_TSTART;
	c.csr |= EXI_CSR_TCINT;
	update_irq();
}

//the device exchange happens at the start , the cpu sees the result (data , tstart , tcint) at
//the end , after the time the bytes take on the wire
static void xfer_start(u32 ch)
{
	exi_chan& c = exi.ch[ch];
	u32 mode = (c.cr & EXI_CR_RW) >> EXI_CR_RW_SH;
	u32 n;
	if (!(c.cr & EXI_CR_DMA))
	{
		n = ((c.cr & EXI_CR_TLEN) >> EXI_CR_TLEN_SH) + 1;
		u8 b[4];
		for (u32 i = 0; i < 4; i++)
			b[i] = (u8)(c.data >> (24 - i * 8));
		c.data_in = c.data;
		if (mode != 3)
		{
			dev_xfer(ch, b, n, mode);
			if (mode != EXI_WRITE)
			{
				//bytes shifted in replace the first n , the rest keep their value
				u32 v = 0;
				for (u32 i = 0; i < 4; i++)
					v = (v << 8) | b[i];
				c.data_in = v;
			}
		}
		else
			mmio_unknown(MMIO_EXI, ch * EXI_CHAN_SIZE + EXI_CR, 4, true, c.cr);
	}
	else
	{
		n = c.len;
		u32 pa = c.mar;
		if (pa >= RAM_SIZE || n > RAM_SIZE - pa)
		{
			static bool warned;
			if (!warned)
				printf("exi: ch%u dma 0x%08X+0x%X outside ram , clipped (warned once)\n", ch, pa, n);
			warned = true;
			n = pa >= RAM_SIZE ? 0 : RAM_SIZE - pa;
		}
		if (mode == EXI_READ || mode == EXI_WRITE)
		{
			u8 b[512];
			if (mode == EXI_READ)
				gmem_dma_pre(pa, n);
			for (u32 o = 0; o < n; o += sizeof(b))
			{
				u32 k = n - o < sizeof(b) ? n - o : (u32)sizeof(b);
				if (mode == EXI_WRITE)
					g_copy_out(b, pa + o, k);
				dev_xfer(ch, b, k, mode);
				if (mode == EXI_READ)
					g_copy_in(pa + o, b, k);
			}
			if (mode == EXI_READ)
				gmem_dma_post(pa, n);
		}
		else
			mmio_unknown(MMIO_EXI, ch * EXI_CHAN_SIZE + EXI_CR, 4, true, c.cr);
		n = c.len;
	}
	c.done_ev = sched_in(exi_xfer_cycles(n, (c.csr & EXI_CSR_CLK) >> EXI_CSR_CLK_SH), xfer_done, ch);
}

static void csr_write(u32 ch, u32 v)
{
	exi_chan& c = exi.ch[ch];
	u32 s = (c.csr & ~EXI_CSR_RW & ~(v & EXI_CSR_W1C)) | (v & EXI_CSR_RW);
	if (ch == 0)
		s |= v & EXI_CSR_ROMDIS;
	c.csr = s;
	u32 d = cs_dev(s);
	if (d != c.sel)
	{
		if (c.sel != EXI_NOSEL && ops(ch, c.sel))
			ops(ch, c.sel)->deselect(ch, c.sel);
		c.sel = d;
		if (d != EXI_NOSEL && ops(ch, d))
			ops(ch, d)->select(ch, d);
	}
	update_irq();
}

static u32 exi_r32(u32 off)
{
	u32 ch = off / EXI_CHAN_SIZE;
	if (ch < 3)
	{
		exi_chan& c = exi.ch[ch];
		switch (off % EXI_CHAN_SIZE)
		{
		case EXI_CSR:
			return c.csr | (c.ext ? EXI_CSR_EXT : 0);
		case EXI_MAR:
			return c.mar;
		case EXI_LEN:
			return c.len;
		case EXI_CR:
			return c.cr;
		case EXI_DATA:
			return c.data;
		}
	}
	mmio_unknown(MMIO_EXI, off, 4, false, 0);
	return 0;
}

static void exi_w32(u32 off, u32 v)
{
	u32 ch = off / EXI_CHAN_SIZE;
	if (ch < 3)
	{
		exi_chan& c = exi.ch[ch];
		switch (off % EXI_CHAN_SIZE)
		{
		case EXI_CSR:
			csr_write(ch, v);
			return;
		case EXI_MAR:
			c.mar = v & EXI_DMA_MASK;
			return;
		case EXI_LEN:
			c.len = v & EXI_DMA_MASK;
			return;
		case EXI_CR:
			//a write while busy is dropped
			if (c.cr & EXI_CR_TSTART)
				return;
			c.cr = v & EXI_CR_MASK;
			if (c.cr & EXI_CR_TSTART)
				xfer_start(ch);
			return;
		case EXI_DATA:
			c.data = v;
			return;
		}
	}
	mmio_unknown(MMIO_EXI, off, 4, true, v);
}

//the regs repeat every EXI_MIRROR bytes over the block (libogc2's EXI_Sync polls cr through 0x8C+)
u32 exi_read(u32 off, u32 sz)
{
	off &= EXI_MIRROR - 1;
	return mmio_rd32(off, sz, exi_r32);
}

//narrow writes merge w/ the current value , w/o the write 1 to clear bits (they would ack)
static u32 exi_r32_merge(u32 off)
{
	u32 v = exi_r32(off);
	return off % EXI_CHAN_SIZE == EXI_CSR ? v & ~EXI_CSR_W1C : v;
}

void exi_write(u32 off, u32 v, u32 sz)
{
	off &= EXI_MIRROR - 1;
	mmio_wr32(off, v, sz, exi_r32_merge, exi_w32);
}

bool exi_init()
{
	return exi_ipl_init();
}

void exi_reset()
{
	for (u32 i = 0; i < 3; i++)
		exi.ch[i].sel = EXI_NOSEL;
	//slot a : no card , slot b : no card or the usb gecko
	exi.kind[0][0] = EXI_DEV_NONE;
	exi.kind[0][1] = EXI_DEV_IPL;
	exi.kind[0][2] = EXI_DEV_AD16;
	exi.kind[1][0] = gc_cfg.usbgecko ? EXI_DEV_GECKO : EXI_DEV_NONE;
	exi.kind[2][0] = EXI_DEV_AD16;
	//the gecko occupies the slot , present from power on (no EXTINT)
	exi.ch[1].ext = gc_cfg.usbgecko;
	exi_ipl_reset();
}

void exi_term()
{
	exi_ipl_term();
}
