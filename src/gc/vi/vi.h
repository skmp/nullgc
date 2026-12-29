#pragma once
#include "types.h"
#include "vi_state.h"

//vi : video interface , 0xCC002000 , 16 bit regs
//interrupt : PI_INT_VI (level , any DIn w/ status & enable)

//register offsets (16 bit units , 32 bit regs : hi half here , lo at +2)
#define VI_VTR 0x00//vertical timing : equ 3:0 , acv 13:4 (active lines per field)
#define VI_DCR 0x02//display config : enb 0 , rst 1 , nin 2 (progressive) , dlr 3 , le0/le1 , fmt 9:8
#define VI_HTR0 0x04//hlw 8:0 (samples per half line) , hce 22:16 , hcs 30:24
#define VI_HTR1 0x08//hsy , hbe640 , hbs640
#define VI_VTO 0x0C//odd field : prb 9:0 , psb 25:16 (half lines before/after active video)
#define VI_VTE 0x10//even field , same
#define VI_BBOI 0x14
#define VI_BBEI 0x18
#define VI_TFBL 0x1C//top field xfb : fbb 23:0 , xof 27:24 , poff 28 (fbb is addr>>5) , xof and poff for both fields
#define VI_TFBR 0x20
#define VI_BFBL 0x24//bottom field xfb : fbb 23:0
#define VI_BFBR 0x28
#define VI_VCT 0x2C//beam line , 1 based , counts over the frame (both fields when interlaced)
#define VI_HCT 0x2E//beam sample in the line , 1 based
#define VI_DI0 0x30//display interrupts : hct 9:0 , vct 25:16 , enb 28 , status 31 (write 0 clears)
#define VI_DI1 0x34
#define VI_DI2 0x38
#define VI_DI3 0x3C
#define VI_DL0 0x40
#define VI_DL1 0x44
#define VI_HSW 0x48//picture config : std 7:0 (stride , 32 byte units) , wpl 14:8 (16 pixel units)
#define VI_HSR 0x4A//horizontal scale
#define VI_CLK 0x6C//bit 0 : 54 mhz sample clock (progressive) , else 27
#define VI_SEL 0x6E//cable / dtv status , 0 : composite

#define VI_DCR_ENB 0x0001
#define VI_DCR_RST 0x0002
#define VI_DCR_NIN 0x0004
#define VI_DI_ENB 0x1000//in the hi half
#define VI_DI_INT 0x8000

//gekko cycles per 27 mhz tick (486 / 27)
#define VI_CYC_27 18
//blank field rate while the vi is off (ntsc field , 525 half lines of 429 samples at 13.5 mhz)
#define VI_IDLE_FIELD_CYC (525 * 429 * 2 * VI_CYC_27)

//off relative to 0xCC002000 , sz 1/2/4 (see gc/mmio.h)
u32 vi_read(u32 off, u32 sz);
void vi_write(u32 off, u32 v, u32 sz);

//beam position as the regs read it (1 based) , frozen while the vi is off
u32 vi_vct();
u32 vi_hct();
//gekko cycles per line (2 half lines) , 0 while the vi is off (si poll timing)
u32 vi_line_cycles();
//lines (rounded up) of the field the beam is in , 0 while off
u32 vi_field_lines();
//called at every field start (also the blank ones while off) on the emulation thread , one hook
void vi_set_field_hook(void (*fn)(u32 field));

//the video timing , pure (unit tests) : from the reg store , false if the vi is off / the timing is unusable
struct vi_timing
{
	u32 hlw, spc, hl_cyc, hl_odd, hl_even;
	u64 frame_cyc;
};
bool vi_calc_timing(const u16* reg, vi_timing* t);
//a field of it as a progressive picture at 27 mhz , pure : its pixels a line and its lines , together exactly the field's
//time (two fields that differ : their mean) . 525i / 480p : 858 x 525 , 240p : 858 x 526 , 625i : 864 x 625 , 288p : 864 x 624 .
//vt 0 : no whole number of lines
void vi_raster(const vi_timing* t, u32* ht, u32* vt);

//gc_init / gc_reset (state is zeroed before vi_reset) / gc_term
bool vi_init();
void vi_reset();
void vi_term();
