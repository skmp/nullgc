/* SPDX-License-Identifier: MIT */
//mem_wc's user abi (mem_wc.c , nullGC's clipper backend , docs/de10/DE10.md 3.1) , the module and user space share
//this file
//  /dev/mem_wc  mmap : phys (the offset) write combining (normal non-cacheable) , as mister-utils' mem_wc
//  /dev/mem_wb  mmap : phys (the offset) cached (normal write-back) , the same bytes as a mem_wc mapping of them
//  /dev/mem_dev abi 3 , mmap : phys (the offset) device , the fpga's registers only (MEM_WC_IRQ_LW .. + MEM_WC_IRQ_LW_SPAN) : a
//               write is posted (the cpu doesn't wait for its answer) , each one is made , none merged , in their order . NOT
//               ordered : against writes to normal or write combining memory , they can be in the cpu's or the pl310's store
//               buffer still when a later one of these is at the fpga (a doorbell wants the strongly ordered /dev/mem : it
//               drains both) ; a read right after may be there before it
//  ioctls (any node) : MEM_WC_IOC_ABI , MEM_WC_IOC_MAINT , abi 2 : MEM_WC_IOC_IRQ_* , abi 4 : MEM_WC_IOC_IRQ_MEM
//a range is a user va inside a /dev/mem_wb mapping of the caller (any protection) , 32 byte lines (the a9's l1 and the pl310's) . ops
//run in order , each on l1 (by va) and the pl310 (by phys) : clean writes dirty lines back , inv drops lines (dirty
//ones too) , flush both
#ifndef MEM_WC_ABI_H
#define MEM_WC_ABI_H
#include <linux/ioctl.h>
#include <linux/types.h>

//2 : 1 and the interrupts , 3 : 2 and /dev/mem_dev (the ioctls are what they were) , 4 : 3 and the interrupts w/o a signal (IRQ_MEM)
#define MEM_WC_ABI 4

#define MEM_WC_CLEAN 1
#define MEM_WC_INV 2
#define MEM_WC_FLUSH 3

//ranges an ioctl at most , their bytes (whole lines) at most
#define MEM_WC_MAX 1024
#define MEM_WC_MAX_LEN (64u << 20)

struct mem_wc_range
{
	__u64 va;
	__u32 len;
	__u32 op;
};

//r : a user pointer to n ranges ; done : the ranges run (an error stops there)
struct mem_wc_batch
{
	__u64 r;
	__u32 n;
	__u32 done;
};

#define MEM_WC_IOC_ABI _IOR('W', 0x40, __u32)
#define MEM_WC_IOC_MAINT _IOWR('W', 0x41, struct mem_wc_batch)

//the fpga's interrupts (f2h_irq[line] , GIC 72 + line , a level , high) as signals to a thread . a line belongs to the open
//file that asked for it , till its last close (exit too) : the interrupt is given back , the line masked (the next core
//drives it as it likes) . a mapping keeps its file open : take an fd of its own for these
//  IRQ_ON    the line to signal sig of thread tid (of the caller's process , 0 : the caller) , unmasked . on the line's own
//            file again : the new signal and thread , unmasked , the rest as it was
//  each interrupt , w/ MEM_WC_IRQ_ACK : st & st_mask is 0 : not one (counted , no signal) ; else ack_val is written to ack ,
//            st read till it's seen gone , then the signal . so : one signal after each time the cause was taken back , and
//            what the fpga did before the interrupt is there to be read . a cause that comes back in between is the next one
//            w/o it : the line is masked , then the signal . the caller takes the cause back , then IRQ_ARM
//            the line is masked too when the thread is gone , or after MEM_WC_IRQ_RUN times in a row for nothing
//            signals of one number don't queue (sigaction(2)) : a line a number
//  IRQ_MEM   as IRQ_ON (on the line's own file again too : either replaces the other) , no signal : in the interrupt , where
//            the signal would go out , bits are or'ed into the word at flag , atomically , then 0 is stored to the word at zero
//            (0 : none) . a full barrier before each : who stores 1 there , has a barrier and then finds no flag sees the 0
//            later . words of the caller , aligned , ordinary memory (not one of these nodes' mappings) : their pages are
//            pinned till the line is off or gets others . irq.sig and irq.tid are 0 , no thread is looked for
//  IRQ_ARM   unmasked again (it was : nothing happens) . a level that is up comes at once
//  IRQ_OFF   as the last close , this line
//st and ack are offsets into the lightweight bridge (0xFF200000 , 2 MB) , words . the module touches it in an interrupt only ,
//and only when it was given these
#define MEM_WC_IRQ_LINES 64
#define MEM_WC_IRQ_LW 0xFF200000u
#define MEM_WC_IRQ_LW_SPAN 0x200000u
#define MEM_WC_IRQ_RUN 1000

#define MEM_WC_IRQ_ST 1
#define MEM_WC_IRQ_ACK 2//w/ ST only

struct mem_wc_irq
{
	__u32 line;
	__u32 sig;
	__s32 tid;
	__u32 flags;
	__u32 st, st_mask;
	__u32 ack, ack_val;
};

struct mem_wc_irq_mem
{
	struct mem_wc_irq irq;
	__u64 flag, zero;
	__u32 bits, pad;
};

//since IRQ_ON (the file's first) : interrupts taken , signals sent (or words written) , interrupts for nothing , times it was masked
struct mem_wc_irq_stat
{
	__u32 line;
	__u32 armed;
	__u64 n_irq, n_sig, n_none, n_mask;
};

#define MEM_WC_IOC_IRQ_ON _IOW('W', 0x42, struct mem_wc_irq)
#define MEM_WC_IOC_IRQ_OFF _IOW('W', 0x43, __u32)
#define MEM_WC_IOC_IRQ_ARM _IOW('W', 0x44, __u32)
#define MEM_WC_IOC_IRQ_STAT _IOWR('W', 0x45, struct mem_wc_irq_stat)
#define MEM_WC_IOC_IRQ_MEM _IOW('W', 0x46, struct mem_wc_irq_mem)

#endif
