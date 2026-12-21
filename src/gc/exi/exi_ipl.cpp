#include "exi_dev.h"
#include "gc/mem/gmem.h"
#include "gc/gc_config.h"
#include "gc/gc_context.h"
#include "gc/sched.h"
#include "gc/cpu_if.h"
#include "platform/plat.h"

//ch0 dev1 , the ipl chip : mask rom , rtc , sram , uart
//after select the cpu shifts in a 32 bit command : bit 31 write , bits 6-30 the byte address ,
//then data bytes follow , the address counting up
//  0x000000-0x1FFFFF  rom (2 mb , ipl + fonts) : nullGC carries no rom , reads 0 except the fonts :
//    0x1AFF00 sjis font , 0x1FCF00 ansi font , yay0 , our own (tools/iplfont , rendered from open fonts) ,
//    --ipl-font-off leaves them 0 too
//  0x800000-0x800003  rtc , seconds since 2000-01-01 (local time) , big endian
//  0x800004-0x800043  sram , 64 bytes
//  0x800400-0x8007FF  uart , written bytes are console text , reads 0 (an empty queue)
//anything else reads 0 and drops writes

#define exi (gc_ctx()->exi)
#define ipl (exi.ipl)

#define IPL_ROM_END 0x200000
#define IPL_FONT_SJIS 0x1AFF00
#define IPL_FONT_ANSI 0x1FCF00
#define IPL_RTC 0x800000
#define IPL_SRAM 0x800004
#define IPL_SRAM_END (IPL_SRAM + 64)
#define IPL_UART 0x800400
#define IPL_UART_END 0x800800

//1970-01-01 -> 2000-01-01
#define UNIX_2000 946684800

//battery backed , outside the context , survives resets
static u8 sram[64];

//sram layout (big endian) :
//  0x00 checksum , 0x02 inverse checksum (16 bit sums of the words at 0x0C-0x13 and of their complements)
//  0x04 ead0 , 0x08 ead1 , 0x0C counter bias (rtc + bias = time) , 0x10 display offset h ,
//  0x11 ntd , 0x12 language , 0x13 flags (bits 0-1 video mode , 2 stereo , 7 progressive)
//  0x14 2x12 memcard flash ids , 0x2C wireless keyboard id , 0x30 4x wireless pad id ,
//  0x38 last dvd error , 0x3A flash id checksums , 0x3C gbs mode
void exi_sram_checksum(u8* s)
{
	u32 c = 0, ci = 0;
	for (u32 i = 0x0C; i < 0x14; i += 2)
	{
		u32 w = (s[i] << 8) | s[i + 1];
		c += w;
		ci += w ^ 0xFFFF;
	}
	s[0] = (u8)(c >> 8);
	s[1] = (u8)c;
	s[2] = (u8)(ci >> 8);
	s[3] = (u8)ci;
}

//ntsc , interlaced , english , stereo , everything else 0
void exi_sram_defaults(u8* s)
{
	memset(s, 0, 64);
	s[0x13] = 0x04;
	exi_sram_checksum(s);
}

const u8* exi_sram()
{
	return sram;
}

u32 exi_rtc_now()
{
	mem_io_timed++;
	return ipl.rtc_base + (u32)((sched_now() - ipl.rtc_cyc) / GEKKO_CLOCK);
}

static void rtc_set(u32 v)
{
	ipl.rtc_base = v;
	ipl.rtc_cyc = sched_now();
}

static void sram_save()
{
	if (!gc_cfg.sram_file)
		return;
	plat_file* f = plat_file_open(gc_cfg.sram_file, PLAT_FILE_CREATE);
	if (!f || plat_file_write(f, 0, sram, sizeof(sram)) != sizeof(sram))
		printf("exi: can't write sram file %s\n", gc_cfg.sram_file);
	if (f)
		plat_file_close(f);
}

static u8 rd(u32 a)
{
	if (a < IPL_ROM_END)
	{
		if (gc_cfg.ipl_font_off)
			return 0;
		if (a - IPL_FONT_SJIS < iplfont_sjis_size)
			return iplfont_sjis[a - IPL_FONT_SJIS];
		if (a - IPL_FONT_ANSI < iplfont_ansi_size)
			return iplfont_ansi[a - IPL_FONT_ANSI];
		return 0;
	}
	if (a >= IPL_RTC && a < IPL_SRAM)
		return (u8)(exi_rtc_now() >> ((IPL_SRAM - 1 - a) * 8));
	if (a >= IPL_SRAM && a < IPL_SRAM_END)
		return sram[a - IPL_SRAM];
	return 0;
}

static void wr(u32 a, u8 v)
{
	if (ipl.uart)
	{
		//the sdk pads w/ 0 and sends \r\n
		if (v && v != '\r')
			exi_con_out(v);
	}
	else if (a >= IPL_RTC && a < IPL_SRAM)
	{
		u32 sh = (IPL_SRAM - 1 - a) * 8;
		rtc_set((exi_rtc_now() & ~(0xFFu << sh)) | ((u32)v << sh));
	}
	else if (a >= IPL_SRAM && a < IPL_SRAM_END)
	{
		sram[a - IPL_SRAM] = v;
		ipl.sram_wr = 1;
	}
}

static void ipl_select(u32 ch, u32 dev)
{
	ipl.ncmd = 0;
	ipl.cmd = 0;
}

static void ipl_deselect(u32 ch, u32 dev)
{
	ipl.ncmd = 0;
	if (ipl.sram_wr)
		sram_save();
	ipl.sram_wr = 0;
}

static void ipl_xfer(u32 ch, u32 dev, u8* buf, u32 len, u32 mode)
{
	for (u32 i = 0; i < len; i++)
	{
		if (ipl.ncmd < 4)
		{
			if (mode != EXI_READ)
			{
				ipl.cmd = (ipl.cmd << 8) | buf[i];
				if (++ipl.ncmd == 4)
				{
					ipl.wr = ipl.cmd >> 31;
					ipl.addr = (ipl.cmd >> 6) & 0x1FFFFFF;
					ipl.uart = ipl.addr >= IPL_UART && ipl.addr < IPL_UART_END;
				}
			}
			if (mode != EXI_WRITE)
				buf[i] = 0;
			continue;
		}
		u8 o = buf[i];
		if (mode != EXI_WRITE)
			buf[i] = ipl.wr ? 0 : rd(ipl.addr);
		if (mode != EXI_READ && ipl.wr)
			wr(ipl.addr, o);
		ipl.addr++;
	}
}

const exi_dev_ops exi_ipl_ops = { ipl_select, ipl_deselect, ipl_xfer };

bool exi_ipl_init()
{
	exi_sram_defaults(sram);
	if (!gc_cfg.sram_file)
		return true;
	plat_file* f = plat_file_open(gc_cfg.sram_file, PLAT_FILE_READ);
	if (!f)
		return true;//created on the first save
	u8 s[64];
	if (plat_file_size(f) == sizeof(s) && plat_file_read(f, 0, s, sizeof(s)) == sizeof(s))
		memcpy(sram, s, sizeof(s));
	else
		printf("exi: sram file %s is not 64 bytes , using defaults\n", gc_cfg.sram_file);
	plat_file_close(f);
	return true;
}

void exi_ipl_reset()
{
	if (gc_cfg.rtc_set)
		rtc_set(gc_cfg.rtc);
	else
		rtc_set((u32)(plat_time_unix() - UNIX_2000 + plat_time_utc_ofs()));
}

void exi_ipl_term()
{
	sram_save();
}
