#pragma once
#include "types.h"
#include "gc/mem/gmem.h"
#include "gc/cp/cp_state.h"
#include "gc/pe/pe_state.h"
#include "gc/vi/vi_state.h"
#include "gc/pi/pi_state.h"
#include "gc/mi/mi_state.h"
#include "gc/dsp/dsp_state.h"
#include "gc/di/di_state.h"
#include "gc/si/si_state.h"
#include "gc/exi/exi_state.h"
#include "gc/ai/ai_state.h"
#include "gc/ai/ai_stream.h"
#include <stddef.h>

//emulator context , lives in the guest memory allocation at mem_base+GC_CTX_OFS
//le : just above guest word 0 (base+4) , be : below base
//hot cpu state first so the dynarec reaches it w/ short [base+imm] forms

//one fpr , a pair of doubles , in guest memory order (like ram , byte reversed on le)
//so a psq pair (ps0 at a , ps1 at a+4) maps lane to field , always use .ps0/.ps1 by name
struct fpr_pair
{
#if HOST_BIG_ENDIAN
	f64 ps0;
	f64 ps1;
#else
	f64 ps1;
	f64 ps0;
#endif
};

struct cr_struct
{
	u8 bit0;
	u8 bit1;
	u8 bit2;
	u8 bit3;
};

struct xer_struct
{
	u8 so;
	u8 ov;
	u8 ca;
	u8 byte_count;
};

//write gather pipe , 32 byte bursts + slack for the store that crosses
#define GP_BURST 32
#define GP_BUF_SIZE 96//< GP_BURST held + GP_RUN_MAX more (a batch of the jit , a32_mem)
#define GP_RUN_MAX 64

//state shared w/ the gx consumer (gc/gx/gx_fifo.cpp) , own cache lines
//atomics : wptr rptr dist status sleeping cpu_waiting park stop xrd busy kick (__atomic , see gx_fifo.cpp)
//config (base .. cr) : the cpu writes it only w/ the consumer parked (gx_park) , the gx thread reads it plain
struct gx_shared
{
	//a cache line of what the cpu writes , one of what the consumer writes : each polls the other's
	u32 wptr;//cp write pointer , the cpu moves it (bursts when linked , CP_F_WPTR writes)
	u32 cpu_waiting;//cpu waits on cpu_cv : 1 room (woken by publishes) , 2 idle (woken once the consumer is idle)
	u32 park;//cpu asks the consumer to stop at a command boundary
	u32 stop;//consumer thread exit
	u32 kick;//+1 at every unpark , ends the consumer's idle spin (the config may let it run , dist unmoved)
	u32 quiet;//the cpu's alone : gx_poll saw the consumer idle w/ nothing it could run (gx_fifo.cpp)
	u32 rsvd0[10];

	u32 rptr;//cp read (fetch) pointer , the consumer publishes it (release) , 32 byte lines
	u32 xrd;//where the consumer executes (<= rptr , a command fetched but not all there yet in between)
	u32 dist;//the rw distance , a plain 29 bit register : + 32 a linked burst , - 32 a line fetched (read masked)
	u32 status;//GXS_* (gx_fifo.cpp)
	u32 sleeping;//consumer waits for the doorbell
	u32 busy;//consumer is in gx_drain (set/cleared under the mutex)
	u32 rsvd2[10];

	//config , masked copies of the cp fifo regs
	u32 base;//ring [base , end+32)
	u32 end;//last 32 byte slot
	u32 size;//end+32-base , 0 if the config is unusable
	u32 bp;//breakpoint address
	u32 hiwm;
	u32 lowm;
	u32 cr;//CP_CR_*
	u32 rsvd1[9];
};

struct gc_context
{
	//cpu
	//32x16 fpr block , in vldr reach
	fpr_pair fpr[32];

	u32 gpr[32];
	cr_struct cr[8];
	xer_struct xer;
	u32 pc;
	u32 npc;//next pc , branches/exceptions write it
	u32 msr;
	u32 fpscr;
	u32 cnt;
	u32 exc_pending;//EXC_PEND_* , async exceptions waiting for msr[ee]

	//lwarx/stwcx. reservation
	u32 resv_addr;
	u32 resv_valid;

	//hot sprs , here instead of spr[] (that is past ldr imm12 reach) , spr_ref() maps their numbers (gekko/spr.h)
	u32 spr_lr;
	u32 spr_ctr;
	u32 spr_srr0;
	u32 spr_srr1;
	u32 spr_gqr[8];
	u32 spr_hid2;
	u32 spr_wpar;

	//dynarec downcount , snext - scyc at the end of the running block (clamped) . the interpreter doesn't use it
	s32 dc;
	//scheduler (gc/sched.h , sched_cyc / sched_next) , the cpu thread owns them . 8 aligned in the struct ,
	//4 at runtime on le hosts (the context is at base+4 , like fpr) , fine for x86 and a32 ldrd/vldr . alignas : the
	//same layout on every host (i686 aligns u64 to 4) , the a32 back end's offsets are the armv7 ones on any of them
	alignas(8) u64 scyc;//current cycle
	alignas(8) u64 snext;//cycle of the earliest event (or sooner , sched_break)
	//mode tag (gekko/mtag.h) , the mode bits translated code depends on
	u16 mtag;
	//an exception was raised (or the cpu halted) , the guest block ends after the op . for the dynarec (it clears it
	//at block start) , the interpreter ends its blocks through ileft
	u8 exc_taken;
	//interpreter , ops left in the running guest block . block ending ops , raise_exception and the halt set 1
	//(the block ends after the op)
	u8 ileft;

	//fpr lanes (ps0 , ps1) holding a marked single denormal , a bit per register (gekko/fpu_hw.h)
	u32 fpden[2];

	//segment registers (mtsr/mfsr) , stored only
	u32 sr[16];

	//tb/dec , see gekko/timer.h
	alignas(8) u64 tb_ofs;//tb = ticks(now) + tb_ofs
	alignas(8) u64 dec_tick;//tick of the last dec write
	u32 dec_base;//value written then

	//write gather pipe , fill + buffer stored like ram (byte reversed on le) so a burst is one memcpy
	u32 gp_fill;
	u32 gp_bursts;
	//gp_fill here or past it : gp_burst . GP_BURST , or in the ring (gpipe.h , relaxed gx sync) , then gp_wptr is the ram
	//address of the first byte the pi / cp haven't heard of
	u32 gp_lim;
	u32 gp_wptr;
	u8 gp_buf[GP_BUF_SIZE];

	//lr , ctr , .. are in here
	u32 spr[1024];

	//mmio blocks , typed host endian state , each block's <blk>_state.h
	//zeroed by gc_reset before the <blk>_reset hooks , big buffers (aram , disc , sram) live outside
	cp_state cp;
	pe_state pe;
	vi_state vi;
	pi_state pi;
	mi_state mi;
	dsp_state dsp;
	di_state di;
	si_state si;
	exi_state exi;
	ai_state ai;
	ais_state ais;

	alignas(64) gx_shared gx;
};

//le : guest word 0 is base..base+3 , context right above it
//be : context ends at base
#if HOST_BIG_ENDIAN
#define GC_CTX_OFS (-(int)sizeof(gc_context))
#else
#define GC_CTX_OFS 4
#endif
static INLINE gc_context* gc_ctx()
{
	return (gc_context*)(mem_base + GC_CTX_OFS);
}

//offset of a field from mem_base
#define CTX_OFS(f) ((int)GC_CTX_OFS+(int)offsetof(gc_context,f))

static_assert(sizeof(gc_context) <= GC_CTX_SIZE, "gc_context grew past GC_CTX_SIZE");
static_assert(sizeof(cr_struct) == 4 && sizeof(fpr_pair) == 16, "cr/fpr layout");
#if HOST_BIG_ENDIAN
//ppc d16 , +-32k
#define CTX_REACH(f, n, lim) static_assert(CTX_OFS(f)>=-32768 && CTX_OFS(f)+(n)<=32767,#f " out of d16 reach")
CTX_REACH(fpr, 512 - 8, 0);
CTX_REACH(spr[1023], 0, 0);
#else
//arm vldr (+-1020) for the fprs , ldr imm12 (+-4095) for the int state
#define CTX_REACH(f, n, lim) static_assert(CTX_OFS(f)>=-(lim) && CTX_OFS(f)+(n)<=(lim),#f " out of arm reach")
CTX_REACH(fpr, 512 - 8, 1020);
#endif
CTX_REACH(gpr, 31 * 4, 4095);
CTX_REACH(cr, 28, 4095);
CTX_REACH(xer, 0, 4095);
CTX_REACH(pc, 0, 4095);
CTX_REACH(npc, 0, 4095);
CTX_REACH(msr, 0, 4095);
CTX_REACH(spr_lr, 0, 4095);
CTX_REACH(spr_ctr, 0, 4095);
CTX_REACH(spr_srr0, 0, 4095);
CTX_REACH(spr_srr1, 0, 4095);
CTX_REACH(spr_gqr, 7 * 4, 4095);
CTX_REACH(spr_hid2, 0, 4095);
CTX_REACH(spr_wpar, 0, 4095);
CTX_REACH(scyc, 4, 4095);
CTX_REACH(snext, 4, 4095);
CTX_REACH(dc, 0, 4095);
CTX_REACH(mtag, 0, 4095);
CTX_REACH(exc_taken, 0, 4095);
CTX_REACH(ileft, 0, 4095);
CTX_REACH(fpden, 4, 4095);
CTX_REACH(fpscr, 0, 4095);
CTX_REACH(resv_addr, 4, 4095);
CTX_REACH(tb_ofs, 4, 4095);
CTX_REACH(dec_tick, 4, 4095);
CTX_REACH(dec_base, 0, 4095);
//two more of the scheduler's (gc/sched.h) , in words of spr[] nobody uses : a new field would move the ones behind it , and the a32 jit's
//code would be another one . (spr[2] - spr[66] : gc/aot/aot_run.h's , aot_regs.h's)
#define CTX_SSLICE 69
#define CTX_SFREE 67
//where a loop of aot code puts its next number for the gx thread (gc/gx/gx_note.h) , 0 : nowhere
#define CTX_NOTE 71
static INLINE u64* ctx_spr64(u32 i)
{
	return (u64*)&gc_ctx()->spr[i];
}
static_assert(offsetof(gc_context, spr[CTX_SSLICE]) % 8 == 0 && offsetof(gc_context, spr[CTX_SFREE]) % 8 == 0, "sched u64s aligned");
static_assert(offsetof(gc_context, scyc) % 8 == 0 && offsetof(gc_context, snext) % 8 == 0, "sched u64s aligned");
static_assert(offsetof(gc_context, tb_ofs) % 8 == 0 && offsetof(gc_context, dec_tick) % 8 == 0, "tb u64s aligned");
CTX_REACH(gp_fill, 0, 4095);
CTX_REACH(gp_lim, 0, 4095);
CTX_REACH(gp_wptr, 0, 4095);
CTX_REACH(gp_buf, GP_BUF_SIZE - 8, 4095);
