/* SPDX-License-Identifier: MIT */
//mem_wc's user abi (mem_wc.c , nullGC's clipper backend , docs/de10/DE10.md 3.1) , the module and user space share
//this file
//  /dev/mem_wc  mmap : phys (the offset) write combining (normal non-cacheable) , as mister-utils' mem_wc
//  /dev/mem_wb  mmap : phys (the offset) cached (normal write-back) , the same bytes as a mem_wc mapping of them
//  ioctls (either node) : MEM_WC_IOC_ABI , MEM_WC_IOC_MAINT
//a range is a user va inside a /dev/mem_wb mapping of the caller (any protection) , 32 byte lines (the a9's l1 and the pl310's) . ops
//run in order , each on l1 (by va) and the pl310 (by phys) : clean writes dirty lines back , inv drops lines (dirty
//ones too) , flush both
#ifndef MEM_WC_ABI_H
#define MEM_WC_ABI_H
#include <linux/ioctl.h>
#include <linux/types.h>

#define MEM_WC_ABI 1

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

#endif
