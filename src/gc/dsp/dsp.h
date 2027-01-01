#pragma once
#include "types.h"
#include "dsp_state.h"
#include "gc/host/fpga_irq.h"

//dsp : dsp interface : mailboxes , csr , aram + aram dma , ai dma , 0xCC005000 , 16 bit regs
//interrupt : PI_INT_DSP , a level while any of (AIDINT , ARINT , DSPINT) & its mask is set
//the dsp core itself is behind dsp_core.h (hle in phase 3)

//register offsets
#define DSP_CMB_HI 0x00//cpu -> dsp mailbox , bit 15 reads 1 while the dsp has not taken the mail
#define DSP_CMB_LO 0x02//writing it sends the mail
#define DSP_DMB_HI 0x04//dsp -> cpu mailbox , bit 15 = valid
#define DSP_DMB_LO 0x06//reading it clears valid
#define DSP_CSR 0x0A
#define DSP_AR_SIZE 0x12
#define DSP_AR_MODE 0x16
#define DSP_AR_REFRESH 0x1A
#define DSP_AR_MM_HI 0x20
#define DSP_AR_MM_LO 0x22
#define DSP_AR_AR_HI 0x24
#define DSP_AR_AR_LO 0x26
#define DSP_AR_CNT_HI 0x28//bit 15 direction (1 = aram -> main memory)
#define DSP_AR_CNT_LO 0x2A//writing it starts the dma
#define DSP_AID_HI 0x30
#define DSP_AID_LO 0x32
#define DSP_AID_CTL 0x36//bit 15 enable , 14:0 length in 32 byte blocks
#define DSP_AID_LEFT 0x3A//blocks left , read only

//csr bits
#define DSP_CSR_RES 0x0001//write 1 : reset the dsp , reads 1 until it is done
#define DSP_CSR_PIINT 0x0002//write 1 : interrupt the dsp
#define DSP_CSR_HALT 0x0004
#define DSP_CSR_AIDINT 0x0008//ai dma started a buffer , write 1 to clear
#define DSP_CSR_AIDMSK 0x0010
#define DSP_CSR_ARINT 0x0020//aram dma done , write 1 to clear
#define DSP_CSR_ARMSK 0x0040
#define DSP_CSR_DSPINT 0x0080//the dsp interrupted the cpu , write 1 to clear
#define DSP_CSR_DSPMSK 0x0100
#define DSP_CSR_DMA 0x0200//aram dma busy , read only
#define DSP_CSR_INIT 0x0400//init code copy from aram running , read only
#define DSP_CSR_BOOTROM 0x0800//1 : the dsp boots its rom loader , 0 : the init code from aram 0
#define DSP_CSR_W1C (DSP_CSR_AIDINT | DSP_CSR_ARINT | DSP_CSR_DSPINT)
#define DSP_CSR_RW (DSP_CSR_HALT | DSP_CSR_AIDMSK | DSP_CSR_ARMSK | DSP_CSR_DSPMSK | DSP_CSR_BOOTROM)

//aram : 16 mb internal , no expansion
#define ARAM_SIZE (16 * 1024 * 1024)

//timing , gekko core cycles
#define DSP_RES_CYC 256//RES reads 1 this long
#define DSP_INIT_CYC 2048//init code copy (csr bit 10)
//aram dma : the aram is an 81 mhz sdram w/ an 8 bit path , ~6 core cycles a byte , + setup
#define ARAM_DMA_SETUP 100
#define ARAM_DMA_CYC_B 6

//off relative to 0xCC005000 , sz 1/2/4 (see gc/mmio.h)
u32 dsp_read(u32 off, u32 sz);
void dsp_write(u32 off, u32 v, u32 sz);

//ai dma output : the ai calls it before its dma sample rate changes , what has played goes out first , and dsp_aid_rate behind it
void dsp_aid_flush();
void dsp_aid_rate();
//the ai dma plays
bool dsp_aid_runs();

//--dsp fpga w/ interrupts : its flag up , into the guest's csr . the emulation thread's , where it looks at the guest's
//interrupts (often : no barrier , the take has it)
void dsp_fpga_irq();
static INLINE void dsp_irq_poll()
{
	if (fpga_irq_flags.load(std::memory_order_relaxed) >> FPGA_IRQ_DSP & 1)
		dsp_fpga_irq();
}

//gc_init / gc_reset (state is zeroed before dsp_reset) / gc_term
bool dsp_init();
void dsp_reset();
void dsp_term();
