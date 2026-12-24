#pragma once
#include "types.h"
#include "ai_state.h"

//ai : audio interface : sample counter , rate , volume , 0xCC006C00 , 32 bit regs
//interrupt : PI_INT_AI , a level while AIINT & AIINTMSK
//the counter runs at the stream rate , a track playing or not (dvd streaming audio : ai_stream.h)

//register offsets
#define AI_CR 0x00
#define AI_VR 0x04
#define AI_SCNT 0x08
#define AI_IT 0x0C

//AICR bits
#define AI_CR_PSTAT 0x01//play : the sample counter runs
#define AI_CR_AISFR 0x02//stream rate , 0 = 32 khz , 1 = 48 khz
#define AI_CR_AIINTMSK 0x04
#define AI_CR_AIINT 0x08//AISCNT reached AIIT , write 1 to clear
#define AI_CR_AIINTVLD 0x10//1 : AIINT keeps its value , matches are ignored
#define AI_CR_SCRESET 0x20//write 1 : AISCNT = 0
#define AI_CR_AFR 0x40//dsp (ai dma) rate , 0 = 48 khz , 1 = 32 khz
#define AI_CR_RW (AI_CR_PSTAT | AI_CR_AISFR | AI_CR_AIINTMSK | AI_CR_AIINTVLD | AI_CR_AFR)

//off relative to 0xCC006C00 , sz 1/2/4 (see gc/mmio.h)
u32 ai_read(u32 off, u32 sz);
void ai_write(u32 off, u32 v, u32 sz);

//ai dma sample rate (32000/48000) , the dsp block plays the dma at it
u32 ai_dma_rate();
//stream rate (32000/48000) , AISCNT counts at it
u32 ai_stream_rate();
//AICR's PSTAT
bool ai_stream_playing();
//AIVR : left | right << 8
u32 ai_volume();
//AISCNT now
u32 ai_sample_count();

//gc_init / gc_reset (state is zeroed before ai_reset) / gc_term
bool ai_init();
void ai_reset();
void ai_term();
