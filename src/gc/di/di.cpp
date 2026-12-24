#include "di.h"
#include "gc/ai/ai_stream.h"
#include "gc/gc_config.h"
#include "gc/gc_context.h"
#include "gc/mmio.h"
#include "gc/sched.h"
#include "gc/pi/pi.h"
#include "platform/plat.h"

#define di (gc_ctx()->di)

//the image , outside the context , kept across resets
static plat_file* di_file;
static u64 di_file_size;
static bool di_warned_reset, di_warned_ram;

//dma bounce buffer , reads go through it in pieces
#define DI_CHUNK 0x10000
static u8 di_buf[DI_CHUNK];

static u32 di_be32(const u8* p)
{
	return ((u32)p[0] << 24) | ((u32)p[1] << 16) | ((u32)p[2] << 8) | p[3];
}

static void di_update_irq()
{
	bool on = (di.sr & (di.sr << 1) & DI_SR_INTS) || (di.cvr & (di.cvr << 1) & DI_CVR_INT);
	pi_irq_set(PI_INT_DI, on);
}

u32 di_decode(u32 cmd0)
{
	switch (cmd0 >> 24)
	{
	case DI_CMD_INQUIRY:
		return DI_OP_INQUIRY;
	case DI_CMD_READ:
		return (cmd0 & 0xFF) == 0x40 ? DI_OP_READ_ID : DI_OP_READ;
	case DI_CMD_SEEK:
		return DI_OP_SEEK;
	case DI_CMD_REQ_ERROR:
		return DI_OP_REQ_ERROR;
	case DI_CMD_AUDIO_STREAM:
		return DI_OP_AUDIO_STREAM;
	case DI_CMD_AUDIO_STATUS:
		return DI_OP_AUDIO_STATUS;
	case DI_CMD_STOP_MOTOR:
		return DI_OP_STOP_MOTOR;
	case DI_CMD_AUDIO_CFG:
		return DI_OP_AUDIO_CFG;
	}
	return DI_OP_BAD;
}

static bool di_media_op(u32 op)
{
	return op == DI_OP_READ || op == DI_OP_READ_ID || op == DI_OP_SEEK;
}

u64 di_op_cycles(u32 op, u64 ofs, u32 len)
{
	u64 c = DI_CYC_CMD;
	if (!di_media_op(op))
	{
		if (op == DI_OP_STOP_MOTOR)
			di.motor = 0;
		return c;
	}
	if (!di.motor)
		c += DI_CYC_SPINUP;
	//a read that goes on where the last one ended streams , anything else seeks (by distance)
	if (ofs != di.head)
	{
		u64 d = ofs > di.head ? ofs - di.head : di.head - ofs;
		if (d > DI_DISC_SIZE)
			d = DI_DISC_SIZE;
		c += DI_CYC_SEEK + d * DI_CYC_SEEK_FULL / DI_DISC_SIZE;
	}
	c += (u64)len * DI_CYC_BYTE;
	di.motor = 1;
	di.head = ofs + len;
	return c;
}

bool di_disc_read(u64 ofs, void* dst, u32 len)
{
	if (ofs + len > DI_DISC_SIZE)
		return false;
	u32 got = 0;
	if (di_file && ofs < di_file_size)
		got = plat_file_read(di_file, ofs, dst, len);
	if (got < len)
		memset((u8*)dst + got, 0, len - got);
	return true;
}

//disc -> ram , physical dst , clipped to ram
static void di_dma_in(u64 ofs, u32 pa, u32 len)
{
	if (pa >= RAM_SIZE || len > RAM_SIZE - pa)
	{
		if (!di_warned_ram)
			printf("di: dma 0x%08X+0x%X past ram , clipped\n", pa, len);
		di_warned_ram = true;
		len = pa >= RAM_SIZE ? 0 : RAM_SIZE - pa;
	}
	u32 pa0 = pa, len0 = len;
	gmem_dma_pre(pa0, len0);
	while (len)
	{
		u32 n = len < DI_CHUNK ? len : DI_CHUNK;
		di_disc_read(ofs, di_buf, n);
		g_copy_in(pa, di_buf, n);
		ofs += n;
		pa += n;
		len -= n;
	}
	gmem_dma_post(pa0, len0);
}

//disc offset / byte count of a read command
static u64 di_rd_ofs()
{
	return di.op == DI_OP_READ_ID ? 0 : (u64)di.cmd[1] << 2;
}
static u32 di_rd_len()
{
	return (di.cr & DI_CR_DMA) ? di.len : 4;
}

static void di_done(u32 param, u32 late)
{
	u32 op = di.op;
	di.ev = 0;
	di.op = DI_OP_NONE;
	di.cr &= ~DI_CR_TSTART;
	bool dma = (di.cr & DI_CR_DMA) != 0;
	u32 pa = di.mar & DI_DMA_MASK;

	switch (op)
	{
	case DI_OP_INQUIRY: {
		u8 r[0x20];
		memset(r, 0, sizeof(r));
		r[0] = DI_INQ_REV >> 8;
		r[1] = DI_INQ_REV & 0xFF;
		r[2] = DI_INQ_DEV >> 8;
		r[3] = DI_INQ_DEV & 0xFF;
		for (u32 i = 0; i < 4; i++)
			r[4 + i] = (u8)(DI_INQ_DATE >> (24 - i * 8));
		if (!dma)
			di.imm = di_be32(r);
		else
		{
			u32 n = di.len < sizeof(r) ? di.len : (u32)sizeof(r);
			if (pa < RAM_SIZE && n <= RAM_SIZE - pa)
			{
				gmem_dma_pre(pa, n);
				g_copy_in(pa, r, n);
				gmem_dma_post(pa, n);
			}
		}
		break;
	}
	case DI_OP_READ:
	case DI_OP_READ_ID: {
		u64 ofs = op == DI_OP_READ_ID ? 0 : (u64)di.cmd[1] << 2;
		if (dma)
			di_dma_in(ofs, pa, di.len);
		else
		{
			u8 w[4];
			di_disc_read(ofs, w, 4);
			di.imm = di_be32(w);
		}
		break;
	}
	case DI_OP_REQ_ERROR:
		if (!di_file)
			di.imm = (DI_STAT_COVER_OPEN << 24) | DI_ERR_NO_MEDIA;
		else
			di.imm = ((di.motor ? DI_STAT_READY : DI_STAT_MOTOR_STOPPED) << 24) | di.err;
		di.err = DI_ERR_NONE;
		break;
	case DI_OP_AUDIO_STATUS:
		di.imm = ais_status(di.cmd[0] >> 16 & 0xFF);
		break;
	case DI_OP_AUDIO_STREAM:
		//0 play (no track : stop at the end of this one) , 1 stop
		if ((di.cmd[0] >> 16 & 0xFF) == 1)
			ais_stop();
		else if (di.cmd[1] || di.cmd[2])
			ais_play(di.cmd[1] << 2, di.cmd[2]);
		else
			ais_stop_at_end();
		break;
	case DI_OP_STOP_MOTOR:
		ais_stop();
		break;
	case DI_OP_SEEK:
	case DI_OP_AUDIO_CFG:
		break;
	default:
		//failed at the start , the error is reported now
		di.sr |= DI_SR_DEINT;
		di_update_irq();
		return;
	}

	//a dma moves mar along and counts length down to 0
	if (dma)
	{
		di.mar = (di.mar + di.len) & DI_DMA_MASK;
		di.len = 0;
	}
	di.sr |= DI_SR_TCINT;
	di_update_irq();
}

static void di_start()
{
	if (di.ev)
		return;
	if (!(gc_ctx()->pi.reset & PI_RESET_DI))
	{
		//drive held in reset (PI reset reg) , it doesn't answer
		if (!di_warned_reset)
			printf("di: command 0x%08X while the drive is in reset , ignored\n", di.cmd[0]);
		di_warned_reset = true;
		return;
	}

	u32 op = di_decode(di.cmd[0]);
	u32 err = DI_ERR_NONE;
	u64 cyc;
	if (di.cr & DI_CR_RW)
		err = DI_ERR_BAD_CMD;//writes are for debug drives only
	else if (op == DI_OP_BAD)
		err = DI_ERR_BAD_CMD;
	else if (di_media_op(op) && !di_file)
		err = DI_ERR_NO_MEDIA;
	else if (op == DI_OP_AUDIO_STREAM)
	{
		u32 sub = di.cmd[0] >> 16 & 0xFF;
		if (sub > 1)
			err = DI_ERR_AUDIO;
		else if (!sub && (di.cmd[1] || di.cmd[2]))
		{
			if (!di_file)
				err = DI_ERR_NO_MEDIA;
			else if (((u64)di.cmd[1] << 2) + di.cmd[2] > DI_DISC_SIZE)
				err = DI_ERR_LBA;
		}
	}
	if (err == DI_ERR_NONE && di_media_op(op))
	{
		di.op = op;
		u64 ofs = di_rd_ofs();
		u32 n = op == DI_OP_SEEK ? 0 : di_rd_len();
		if (ofs + n > DI_DISC_SIZE)
			err = DI_ERR_LBA;
	}

	if (err != DI_ERR_NONE)
	{
		if (err != DI_ERR_NO_MEDIA)
			printf("di: command 0x%08X 0x%08X 0x%08X failed , error 0x%06X\n", di.cmd[0], di.cmd[1], di.cmd[2], err);
		di.err = err;
		di.op = DI_OP_BAD;
		cyc = DI_CYC_CMD;
	}
	else
	{
		di.op = op;
		cyc = di_media_op(op) ? di_op_cycles(op, di_rd_ofs(), op == DI_OP_SEEK ? 0 : di_rd_len()) : di_op_cycles(op, 0, 0);
	}
	if (gc_cfg.disc_speed > 1)
		cyc = cyc / gc_cfg.disc_speed + 1;
	di.ev = sched_in(cyc, di_done, 0);
}

//break : the command in flight is dropped (no data moves) , BRKINT either way
static void di_break()
{
	if (di.ev)
	{
		sched_cancel(di.ev);
		di.ev = 0;
		di.op = DI_OP_NONE;
		di.cr &= ~DI_CR_TSTART;
	}
	di.sr |= DI_SR_BRKINT;
}

static u32 di_r32(u32 off)
{
	switch (off)
	{
	case DI_SR:
		return di.sr;
	case DI_CVR:
		return di.cvr;
	case DI_CMDBUF0:
	case DI_CMDBUF1:
	case DI_CMDBUF2:
		return di.cmd[(off - DI_CMDBUF0) >> 2];
	case DI_MAR:
		return di.mar;
	case DI_LENGTH:
		return di.len;
	case DI_CR:
		return di.cr;
	case DI_IMMBUF:
		return di.imm;
	case DI_CFG:
		//drive config straps , 0 on a retail unit (no debug drive)
		return 0;
	}
	mmio_unknown(MMIO_DI, off, 4, false, 0);
	return 0;
}

static void di_w32(u32 off, u32 v)
{
	switch (off)
	{
	case DI_SR:
		di.sr = (di.sr & ~DI_SR_MASKS) | (v & DI_SR_MASKS);
		di.sr &= ~(v & DI_SR_INTS);
		if (v & DI_SR_BRK)
			di_break();
		di_update_irq();
		return;
	case DI_CVR:
		di.cvr = (di.cvr & ~DI_CVR_INTMASK) | (v & DI_CVR_INTMASK);
		di.cvr &= ~(v & DI_CVR_INT);
		di_update_irq();
		return;
	case DI_CMDBUF0:
	case DI_CMDBUF1:
	case DI_CMDBUF2:
		di.cmd[(off - DI_CMDBUF0) >> 2] = v;
		return;
	case DI_MAR:
		di.mar = v & DI_DMA_MASK;
		return;
	case DI_LENGTH:
		di.len = v & DI_DMA_MASK;
		return;
	case DI_CR:
		//ignored while a command runs , TSTART reads 1 until it completes
		if (di.ev)
			return;
		di.cr = v & (DI_CR_DMA | DI_CR_RW);
		if (v & DI_CR_TSTART)
		{
			di.cr |= DI_CR_TSTART;
			di_start();
		}
		return;
	case DI_IMMBUF:
		di.imm = v;
		return;
	case DI_CFG:
		return;
	}
	mmio_unknown(MMIO_DI, off, 4, true, v);
}

u32 di_read(u32 off, u32 sz)
{
	return mmio_rd32(off, sz, di_r32);
}

//narrow write merge source : w/o the write 1 to clear / break bits (they would ack or break)
static u32 di_peek32(u32 off)
{
	if (off == DI_SR)
		return di.sr & ~(DI_SR_INTS | DI_SR_BRK);
	if (off == DI_CVR)
		return di.cvr & ~DI_CVR_INT;
	return di_r32(off);
}

void di_write(u32 off, u32 v, u32 sz)
{
	mmio_wr32(off, v, sz, di_peek32, di_w32);
}

static void di_cover(bool open)
{
	u32 was = di.cvr & DI_CVR_OPEN;
	di.cvr = (di.cvr & ~DI_CVR_OPEN) | (open ? DI_CVR_OPEN : 0);
	if (was != (di.cvr & DI_CVR_OPEN))
		di.cvr |= DI_CVR_INT;
	di_update_irq();
}

bool di_insert(const char* path)
{
	plat_file* f = plat_file_open(path, PLAT_FILE_READ);
	if (!f)
	{
		printf("di: can't open disc image %s\n", path);
		return false;
	}
	if (di_file)
		plat_file_close(di_file);
	di_file = f;
	di_file_size = plat_file_size(f);
	di.motor = 1;
	di.head = 0;
	di_cover(false);
	return true;
}

void di_eject()
{
	if (di_file)
		plat_file_close(di_file);
	di_file = 0;
	di_file_size = 0;
	di.motor = 0;
	ais_stop();
	di_cover(true);
}

bool di_disc_present()
{
	return di_file != 0;
}

bool di_init()
{
	if (gc_cfg.disc_file)
		return di_insert(gc_cfg.disc_file);
	return true;
}

void di_reset()
{
	//state was zeroed : no command , cover per the disc , motor spinning if there is one
	di.cvr = di_file ? 0 : DI_CVR_OPEN;
	di.motor = di_file ? 1 : 0;
	di_warned_reset = false;
	di_warned_ram = false;
	di_update_irq();
}

void di_term()
{
	if (di_file)
		plat_file_close(di_file);
	di_file = 0;
	di_file_size = 0;
}
