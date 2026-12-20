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
#define CLIPPER_VI_CTRL 0x100//bit 0 scan out , bit 1 line double
#define CLIPPER_VI_DOUBLE_MAX 270//line double up to this many lines : 1080p shows 540 source lines , 4 x 270 (RTL.md 6.14)
#define CLIPPER_VI_XFB 0x104//guest address
#define CLIPPER_VI_SIZE 0x108//width bits 0-9 , lines bits 16-25
#define CLIPPER_VI_STRIDE 0x10C
#define CLIPPER_AUDIO_DATA 0x110
#define CLIPPER_VI_STATUS 0x114
#define CLIPPER_BOARD_REV 0x11C

//f2h_irq[1] , GIC 73 (SPI 41) : crl_core's irq (a level : IRQ_STATUS & IRQ_MASK , CTRL.IRQ_EN)
#define CLIPPER_GIC_IRQ 73

//ddr3 (the core's 256 MB at 0x30000000 , memory linux must not use) : what the vectors and the core need
#define CLIPPER_DDR_BASE 0x30000000u
#define CLIPPER_DDR_SPAN 0x06000000u//up to 0x36000000 : the ring , the arenas , the efb , guest ram
#define CLIPPER_RING 0x30000000u
#define CLIPPER_RING_SZ 0x40000u
#define CLIPPER_FENCE 0x30040000u
#define CLIPPER_TMEM 0x30100000u
#define CLIPPER_EFB 0x32C00000u//colour tiles , z at +0x200000 , the copy's staging at +0x380000
#define CLIPPER_GTOP 0x35800000u//GUEST_FWD 0 : guest ram reversed below it
#define CLIPPER_GBASE 0x34000000u//GUEST_FWD 1 : forward from it
#define CLIPPER_GSIZE 0x1800000u
