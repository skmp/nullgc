#pragma once
//clipper-rtl-lite as the ARM sees it : the lightweight bridge window (COMMANDS.md 2 , RTL.md 4.10 , 6.12 , 6.14) and the
//ddr3 layout core_sim and clipper-dumpload use (COMMANDS.md 3.2 , RTL.md 4.10 , 7.5) . byte offsets , plain c

//the window : 0x000-0x0FC crl_core , 0x100-0x1FC crl_board
#define CLIPPER_LW_BASE 0xFF200000u
#define CLIPPER_LW_SPAN 0x1000u

//crl_core (COMMANDS.md 2 , r0's debug registers RTL.md 4.10)
#define CLIPPER_ID 0x000//0x4E475831 "NGX1"
#define CLIPPER_VERSION 0x004
#define CLIPPER_CTRL 0x008
#define CLIPPER_STATUS 0x00C
#define CLIPPER_RING_BASE 0x010
#define CLIPPER_RING_SIZE 0x014
#define CLIPPER_RING_WPTR 0x018
#define CLIPPER_RING_RPTR 0x01C
#define CLIPPER_FENCE_DONE 0x020
#define CLIPPER_FENCE_ADDR 0x024
#define CLIPPER_IRQ_STATUS 0x028
#define CLIPPER_IRQ_MASK 0x02C
#define CLIPPER_GUEST_TOP 0x030
#define CLIPPER_GUEST_SIZE 0x034
#define CLIPPER_TMEM_BASE 0x038
#define CLIPPER_EFB_BASE 0x03C
#define CLIPPER_ERR_INFO 0x040
#define CLIPPER_ERR_DATA 0x044
#define CLIPPER_APER_ADDR 0x050
#define CLIPPER_APER_DATA 0x054
#define CLIPPER_DBG_ADDR 0x058
#define CLIPPER_DBG_DATA 0x05C
#define CLIPPER_PERF_CTRL 0x07C
#define CLIPPER_PERF(k) (0x080 + (k) * 4)

#define CLIPPER_ID_VAL 0x4E475831u
#define CLIPPER_CTRL_RUN 0x01u
#define CLIPPER_CTRL_SOFT_RESET 0x02u
#define CLIPPER_CTRL_FWD 0x04u
#define CLIPPER_CTRL_IRQ_EN 0x10u
#define CLIPPER_ST_BUSY 0x01u
#define CLIPPER_ST_IDLE 0x02u
#define CLIPPER_ST_ERROR 0x04u
#define CLIPPER_DBG_RING 0x00000000u//the copy ring
#define CLIPPER_DBG_TLUT 0x10000000u
#define CLIPPER_DBG_TST 0x20000000u//the per tile state , word 4 t + k

//crl_board (RTL.md 6.14)
#define CLIPPER_VI_CTRL 0x100//bit 0 scan out , bit 1 line double , bit 2 the stats band
#define CLIPPER_VI_CTRL_BAND 0x04u
#define CLIPPER_VI_DOUBLE_MAX 270//line double up to this many lines : 1080p shows 540 source lines , 4 x 270 (RTL.md 6.14)
#define CLIPPER_VI_DOUBLE_27 288//in 480p and 576p : any field (480p shows 240 of its lines : clipper_vi_fit)
#define CLIPPER_VI_XFB 0x104//guest address , w/ CAPS_FIELDS bit 0 alternating fields , bit 1 the lower one (VO_LIT_*) ; w/ CAPS_15K bit 2 : the lower field's address (15 kHz) , in a register of its own
#define CLIPPER_VI_XFB_LOW 0x04u
#define CLIPPER_VI_SIZE 0x108//width bits 0-9 , lines bits 16-25 ; w/ CAPS_15K bits 10-15 : pixels right of the middle , -32 .. 31
#define CLIPPER_VI_DX 10
#define CLIPPER_VI_STRIDE 0x10C
#define CLIPPER_AUDIO_DATA 0x110
#define CLIPPER_VI_STATUS 0x114//bits 0-10 the raster's line , bit 16 underrun (a read clears it) ; w/ CAPS_15K bit 12 : the field from the last picture's end on
#define CLIPPER_CLK 0x118//bit 0 the core clock asked (0 base , 1 overclock) ; reads bit 1 switching , bit 4 the one running
#define CLIPPER_CLK_SW 0x02u
#define CLIPPER_CLK_CUR 0x10u
#define CLIPPER_BOARD_REV 0x11C//2 : CLK , CLK_KHZ0 / 1 , VI_BAND ; 3 : CAPS , DSP_KHZ , the dsp's registers
#define CLIPPER_CLK_KHZ0 0x120//the base clock in kHz
#define CLIPPER_CLK_KHZ1 0x124//the overclock in kHz
#define CLIPPER_VI_BAND 0x128//the stats band's phys (32 byte aligned) : 640 x 30 yuyv over the output's lines 0-59
#define CLIPPER_CAPS 0x12C//0 up to BOARD_REV 2
#define CLIPPER_CAPS_DSP 0x01u//the audio dsp is there
#define CLIPPER_CAPS_FIELDS 0x02u//VI_XFB's bits 0-1
#define CLIPPER_CAPS_HDMI 0x0Cu//HDMI_MODE (bit 2) w/ 576p and the totals (bit 3) : one bitstream has both or none
#define CLIPPER_CAPS_AUD_CNT 0x10u//AUD_CNT , AUD_VS
#define CLIPPER_CAPS_15K 0x20u//HDMI_MODE's 15 kHz (bits 3 , 7 , 11) and no signal (bit 15) , VI_XFB bit 2 , VI_SIZE bits 10-15 , VI_STATUS bit 12
#define CLIPPER_DSP_KHZ 0x130//its clock in kHz
#define CLIPPER_HDMI_MODE 0x134//w/ CAPS_HDMI , bits 0 and 2 the output asked (0 1080p , 1 480p , 5 576p) ; reads bit 1 switching , bits 4 and 6 the one running
#define CLIPPER_HDMI_27 0x01u//480p or 576p
#define CLIPPER_HDMI_576 0x04u//w/ it : 576p
#define CLIPPER_HDMI_15K 0x08u//w/ HDMI_27 : 480i / 240p , w/ HDMI_576 too : 576i / 288p
#define CLIPPER_HDMI_CSYNC 0x800u//15 kHz : composite sync on hsync's pin
#define CLIPPER_HDMI_OFF 0x8000u//no signal (the ADV7513 powered down) : so from the board's reset to the first mode set (or VI_CTRL's first bits)
#define CLIPPER_HDMI_SW 0x02u
#define CLIPPER_HDMI_CUR 4//the running one's bits : the asked one's << 4
#define CLIPPER_HDMI_HT 8//bits 8-10 : pixels a line more than the standard's , -4 .. 3
#define CLIPPER_HDMI_VT 12//bits 12-14 : lines a frame , as well (15 kHz : half lines a field)
#define CLIPPER_AUD_CNT 0x138//w/ CAPS_AUD_CNT , ro : the 48 khz frames sent out so far (goes on when AUDIO_DATA's queue is empty)
#define CLIPPER_AUD_VS 0x13C//ro : AUD_CNT at the last vertical sync's start

//the audio dsp (docs/fpga/DSP.md 9) , w/ CAPS_DSP
#define CLIPPER_DSP_CMBH 0x140//the cpu's mail (bit 15 : not taken yet) , low : sent
#define CLIPPER_DSP_CMBL 0x144
#define CLIPPER_DSP_DMBH 0x148//the dsp's (bit 15 : there) , low : a read takes it , a write takes its interrupt back
#define CLIPPER_DSP_DMBL 0x14C
#define CLIPPER_DSP_STAT 0x150//CLIPPER_DS_*
#define CLIPPER_DSP_CSR 0x154//as 0xCC00500A : RES HALT PIINT , DSPINT its mask , bit 11 the boot rom
#define CLIPPER_DSP_DEADLINE 0x158//the counters' , in 1024 clocks
#define CLIPPER_DSP_ROM 0x160//a word into its roms : bit 28 the coefficients , 27:16 where , 15:0 the word
#define CLIPPER_DSP_ARAM 0x164//aram written : 64 byte lines out of its cache : 17:0 the first , 31:24 how many , 0 all
#define CLIPPER_DSP_PEEKH 0x168//DMBH / L , not taken
#define CLIPPER_DSP_PEEKL 0x16C
#define CLIPPER_DSP_CNT(n) (0x180 + 4 * (n))//32 counters , a write clears them all
#define CLIPPER_DS_CMB 0x01u//a mail to it waits
#define CLIPPER_DS_DMB 0x02u//one from it
#define CLIPPER_DS_HALT 0x04u
#define CLIPPER_DS_INT 0x08u//its interrupt
#define CLIPPER_DS_RES 0x10u//in reset or booting
#define CLIPPER_DS_DMA 0x20u
#define CLIPPER_DS_IDLE 0x40u//waits for a mail , or doesn't run
#define CLIPPER_DS_RUN 0x80u
#define CLIPPER_ARAM 0x33000000u//its 16 MB
#define CLIPPER_ARAM_SPAN 0x01000000u

#define CLIPPER_BAND_W 640
#define CLIPPER_BAND_H 30

//f2h_irq[1] , GIC 73 (SPI 41) : crl_core's irq (a level : IRQ_STATUS & IRQ_MASK , CTRL.IRQ_EN)
#define CLIPPER_GIC_IRQ 73
//f2h_irq[2] , GIC 74 : the audio dsp's (a level , CLIPPER_DS_INT ; a write of DSP_DMBL takes it back)

//ddr3 (the core's 256 MB at 0x30000000 , memory linux must not use) : what the vectors and the core need
#define CLIPPER_DDR_BASE 0x30000000u
#define CLIPPER_DDR_SPAN 0x06000000u//up to 0x36000000 : the ring , the arenas , the efb , guest ram
#define CLIPPER_RING 0x30000000u
#define CLIPPER_RING_SZ 0x40000u
#define CLIPPER_FENCE 0x30040000u
#define CLIPPER_BAND 0x30080000u//the stats band , 38400 bytes
#define CLIPPER_TMEM 0x30100000u
#define CLIPPER_EFB 0x32C00000u//colour tiles , z at +0x200000 , the copy's staging at +0x380000
#define CLIPPER_GTOP 0x35800000u//GUEST_FWD 0 : guest ram reversed below it
#define CLIPPER_GBASE 0x34000000u//GUEST_FWD 1 : forward from it
#define CLIPPER_GSIZE 0x1800000u
