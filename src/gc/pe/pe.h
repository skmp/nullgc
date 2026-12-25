#pragma once
#include "types.h"
#include "pe_state.h"

//pe : pixel engine regs , 0xCC001000 , 16 bit regs
//config regs read back masked (the gx backend reads them for efb peek/poke) , token/finish interrupts come from the
//gx command stream through the hooks below , the bounding box from the gx (gx_bbox.h) , perf counters read 0

#define PE_CFG 0x00
#define PE_ISR 0x0A
#define PE_R0C 0x0C//read only (writes not probed) , pe_state.r0c
#define PE_TOKEN 0x0E
#define PE_BBOX 0x10//0x10-0x16 : left right top bottom
#define PE_PERF 0x18
#define PE_PERF_END 0x30

//PE_CFG + 8 (alpha read) : bits 0-1 the alpha a color peek returns (0 : 0x00 , 1 : 0xFF , 2/3 : the pixel's) , bit 2 :
//a z peek returns the raw 24 bit z , else 0x3F800000 | z >> 1 (measured on a wii , gx_efb_read)
#define PE_AR_ZRAW 4

//isr bits
#define PE_ISR_TOKEN_EN 1
#define PE_ISR_FINISH_EN 2
//status , write 1 to ack that one . they read 0 (measured on a wii) : a pending one is seen on its pi line , which
//is up while it is pending and enabled , it stays pending while disabled . so an ack that writes back what it read |
//its own bit can't lose the other one
#define PE_ISR_TOKEN 4
#define PE_ISR_FINISH 8

//bp token (0x47 : PE_TOKEN = its value , 0x48 : the token interrupt , PE_TOKEN not changed , measured) / draw
//done (0x45) reached , the gx consumer calls these (its thread : pi_irq_thread_async there) , atomic on the pe state
void pe_raise_token();
void pe_set_token(u16 token);
void pe_draw_done();
//finish latency : the hw signals a draw done only after it went down the whole pipe (cp , xf , su , ras ,
//tev , pe) behind all the drawing before it , microseconds . the gx here takes no emulated time
//it came in for a retail game whose intro softlocked on a lost finish . the likely cause of that was PE_ISR giving
//the status bits back here (a handler that writes back what it read acked both) , which the hw doesn't do . the game
//wasn't tried again since , so the latency stays
//the draw dones the gx did are taken at the cpu side sync points (gx_poll / gx_sync , the same point in
//both gx modes) and their pi line goes up gc_cfg.pe_finish_delay cycles later , in order ,
//0 : right there . tokens stay w/o latency (one behind a pending finish goes ahead of it)
//2048 is an empirical stand-in , not measured : fixed from the cpu sync , not scaled w/ the gp work queued before
//the draw done
//--fpga-irq async : none , pe_raise_finish when the draw done's fence has retired in the fpga (gx_fifo.cpp) . that is the time
//this stands for , and the cpu waits at idle w/ its time stopped : a finish still in its latency would wait there for
//the next fence , and a token behind it would go ahead
#define PE_FINISH_DELAY 2048//~4 us
void pe_sync();
//finish pending + pi line now (pe_sync / tests)
void pe_raise_finish();

//observer (the sw renderer trace , --gx-trace) : the raises above and the cpu's reads / acks of PE_ISR and
//PE_TOKEN , 0 : none . ev PE_OBS_* , v : the token | isr enables << 16 (raises) , the reg (reads) , the value
//(isr writes)
enum
{
	PE_OBS_FINISH,
	PE_OBS_TOKEN,
	PE_OBS_TOKEN_INT,
	PE_OBS_RD,
	PE_OBS_WR_ISR,
};
extern void (*pe_obs)(u32 ev, u32 v);

//pi fifo reset (measured , wii) : PE_ISR enables -> finish only (reads 2) , status and both pi lines clear (finishes
//still in their latency are dropped) , token 0 , 0x0C 4 , bounding box 0x3FE / 0 ; the config regs and the efb stay
void pe_fifo_reset();

u32 pe_read(u32 off, u32 sz);
void pe_write(u32 off, u32 v, u32 sz);

bool pe_init();
void pe_reset();
void pe_term();
