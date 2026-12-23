#pragma once
#include "types.h"

//dsp state , in gc_context (gc_ctx()->dsp)
//keep it small (no big buffers , they go outside the context) and host endian

//the f355 ucode's hle (dsp_f355.cpp) : its protocol state , the ram pointers are physical
struct dsp_f355_state
{
	u32 rx_want;//words still to come of the command being received , 0 : a count comes next
	u32 rx_go;//they are the two words of a go
	u32 q_n;//u32s in q
	u32 q[32];//commands waiting , each its count , then its words
	u32 vox, vox_n;//voice blocks , how many
	u32 mask[2];//voices the go lets play , voice 0 = bit 31 of [0]
	u32 go;//the cpu let the next subframe start
	u32 out[2];//l , r , where the next subframe goes
	u32 sub, sub_n;//subframes done , asked for , of the frame being mixed
	u32 mixing;//a subframe is being mixed , done when the work ends
	u32 yield;//said it yields , the cpu's answer comes next
};

//hle core (dsp_hle.cpp) , see dsp_core.h
struct dsp_hle_state
{
	u32 st;//HLE_* in dsp_hle.cpp
	u32 boot[8];//irom boot parameters , 0x80F3x00y commands
	u32 cmd;//irom : command mail waiting for its value , 0 = none
	u32 hash;//crc32 of the running ucode image
	s32 ucode;//index in the ucode table , -1 = generic
	u32 outq[8];//dsp -> cpu mails waiting for the mailbox
	u32 outq_n;
	u32 outq_irq;//bit i : outq[i] comes w/ DSPINT
	u64 ev;//pending core event
	u32 ev_what;
	u64 work;//cycle the ucode's current work is done , 0 = none , see hle_work
	u32 polled;//generic ucode : the cpu polled the dsp mailbox since the ucode started
	u32 taken;//generic ucode : mails taken since its last answer
	dsp_f355_state f355;
};

//lle core (dsp_lle.cpp , dsp_exec.cpp) , the memories are outside
//accumulators are kept sign extended (40 bit values) , ax as h << 16 | l
struct dsp_lle_state
{
	alignas(8) s64 ac[2];
	u32 ax[2];
	u16 ar[4], ix[4], wr[4];
	u16 pl, pm1, ph, pm2;//product , (ph << 32) + ((pm1 + pm2) << 16) + pl
	u16 cr, sr, pc;
	u16 st[4];//st0 call , st1 data , st2 loop end , st3 loop count : the top of each stack
	u16 stk[4][8];//rings , what is under it
	u8 pt[4], sp[4];//the top's place , values in use
	u16 rep;//loop / loopi : runs of the next instruction left , 0 = no loop
	u16 exc;//pending exceptions , bit n = vector n
	u8 exc_wait;//instructions the stack exception waits
	u8 lp_new;//just after a bloop

	//everything above is what an instruction sees , the idle loop check compares it
	u16 ifx[0x100];//0xFF00.. as written
	u16 acc_val;//the next ACDSAMP , if acc_ready
	u32 acc_ready;
	u32 acc_stop;//ACDSAMP ran past the end , till YN2 is written
	u32 stall;//cycles over one per word of the last instruction
	u32 st_run;//LLE_* in dsp_lle.cpp
	u32 rom_st;//native boot loader : where it is
	u32 rom_cmd;
	u32 boot[8];
	alignas(8) u64 cyc;//dsp cycles run since the last reset
	alignas(8) u64 t0;//gekko cycle of dsp cycle 0 , moves when the dsp was halted
	alignas(8) u64 dma_end;//dsp cycle the running dma is done
	alignas(8) u64 acc_at;//dsp cycle the next ACDSAMP is ready
	alignas(8) u64 ev;
};

struct dsp_state
{
	//mailboxes , bit 31 of the stored value is data , the valid flags are separate
	u32 cmb;//cpu -> dsp , hi half latched until lo is written
	u32 cmb_hi;
	u32 cmb_valid;//cpu wrote lo , dsp has not read it
	u32 dmb;//dsp -> cpu
	u32 dmb_valid;//dsp wrote it , cpu has not read lo

	u32 csr;//stored DSP_CSR_* bits (RES/DMA/INIT busy are computed)
	u32 booted;//the core left reset (unhalted once after RES)
	u64 res_end;//cycle RES reads back 0
	u64 init_end;//cycle the init code copy (csr bit 10) is done

	//aram
	u16 ar_size;//0x12
	u16 ar_mode;//0x16
	u16 ar_refresh;//0x1A
	u32 ar_mm;//0x20/0x22 main memory address
	u32 ar_ar;//0x24/0x26 aram address
	u32 ar_cnt;//0x28/0x2A , bit 31 direction (1 = aram -> main memory) , length
	u32 ar_busy;
	u32 ar_job_mm, ar_job_ar, ar_job_cnt;//the running dma
	u64 ar_ev;

	//ai dma
	u32 aid_start;//0x30/0x32
	u16 aid_ctl;//0x36 , bit 15 enable , blocks
	u16 aid_left;//0x3A blocks left of the current buffer
	u32 aid_addr;//current read address
	u32 aid_run;
	u64 aid_ev;

	dsp_hle_state hle;
	dsp_lle_state lle;
};
