// SPDX-License-Identifier: MIT OR GPL-2.0
/*
 * mem_wc - "/dev/mem" for fpga-shared ddr , write combining and cached , w/ cache maintenance from user space
 *
 * Copyright 2026 skmp . MIT (LICENSE in nullGC's root) ; the module says "Dual MIT/GPL" so the kernel lets it use
 * its gpl-only exports , the source stays MIT . from the owner's mister-utils mem_wc (MIT) , extended for nullGC's
 * guest ram in the clipper window (docs/de10/DE10.md 3.1) . the abi is mem_wc_abi.h
 *
 *   /dev/mem_wc  as mister-utils' : mmap phys (the offset) normal non-cacheable (write combining) , not the
 *                strongly ordered / device memory a /dev/mem mmap gets on arm . stores post and merge : a dsb before
 *                telling the other master (the fpga) the data is there
 *   /dev/mem_wb  mmap phys (the offset) normal write-back cached , the a9's l1 and the pl310 l2 . nothing keeps it
 *                coherent w/ the fpga or w/ a mem_wc mapping of the same bytes : MEM_WC_IOC_MAINT does , on the
 *                caller's word (clean , inv , flush a range ; a batch an ioctl)
 *   MEM_WC_IOC_ABI    the abi (MEM_WC_ABI) , also /sys/module/mem_wc/parameters/abi
 *   MEM_WC_IOC_MAINT  the ranges (user va in a /dev/mem_wb mapping of the caller) in order : l1 by va (mcr , 32
 *                     byte lines , the ctr's) then the pl310 by phys (outer_*_range) ; inv and flush drop l1's lines
 *                     again after the pl310 (a prefetch in between)
 *
 * like /dev/mem it maps any phys : root only (the node's mode) , phys_base / phys_size limit it :
 *   insmod mem_wc.ko phys_base=0x30000000 phys_size=0x06000000
 */

#include <linux/module.h>
#include <linux/miscdevice.h>
#include <linux/fs.h>
#include <linux/mm.h>
#include <linux/io.h>
#include <linux/sched.h>
#include <linux/uaccess.h>
#include <asm/barrier.h>
#include <asm/cputype.h>
#include <asm/outercache.h>
#include "mem_wc_abi.h"

static unsigned long phys_base;
static unsigned long phys_size;
module_param(phys_base, ulong, 0444);
MODULE_PARM_DESC(phys_base, "if phys_size!=0, lowest physical address that may be mapped");
module_param(phys_size, ulong, 0444);
MODULE_PARM_DESC(phys_size, "if !=0, size of the single allowed physical window (bytes)");
static int abi = MEM_WC_ABI;
module_param(abi, int, 0444);
MODULE_PARM_DESC(abi, "the ioctl abi (mem_wc_abi.h), read only");

/* the l1's line (ctr dminline) */
static unsigned long line = 32;

static int phys_map(struct vm_area_struct *vma, bool wc)
{
	size_t size = vma->vm_end - vma->vm_start;
	phys_addr_t offset = (phys_addr_t)vma->vm_pgoff << PAGE_SHIFT;

	if (offset + size < offset)
		return -EINVAL;
	if (phys_size && (offset < phys_base || offset + size > (phys_addr_t)phys_base + phys_size))
		return -EPERM;
	/* shared only : a private (cow) mapping would lose vm_pgoff (the phys the ioctls use) */
	if (!(vma->vm_flags & VM_SHARED))
		return -EINVAL;
	if (wc)
		vma->vm_page_prot = pgprot_writecombine(vma->vm_page_prot);
	if (remap_pfn_range(vma, vma->vm_start, vma->vm_pgoff, size, vma->vm_page_prot))
		return -EAGAIN;
	return 0;
}

static int mem_wc_mmap(struct file *file, struct vm_area_struct *vma)
{
	return phys_map(vma, true);
}

static int mem_wb_mmap(struct file *file, struct vm_area_struct *vma)
{
	return phys_map(vma, false);
}

/* l1 by va , the caller's mapping (uaccess on : the domain pan keeps user pages from the kernel otherwise) */
static void l1_op(unsigned long a, unsigned long e, u32 op)
{
	unsigned int ua = uaccess_save_and_enable();

	if (op == MEM_WC_CLEAN)
		for (; a < e; a += line)
			asm volatile("mcr p15, 0, %0, c7, c10, 1" : : "r"(a) : "memory");
	else if (op == MEM_WC_INV)
		for (; a < e; a += line)
			asm volatile("mcr p15, 0, %0, c7, c6, 1" : : "r"(a) : "memory");
	else
		for (; a < e; a += line)
			asm volatile("mcr p15, 0, %0, c7, c14, 1" : : "r"(a) : "memory");
	dsb(sy);
	uaccess_restore(ua);
}

static const struct file_operations mem_wb_fops;

/* one range , the mmap lock held (the vma stays) ; *v the last vma */
static int maint_one(struct mm_struct *mm, struct vm_area_struct **v, const struct mem_wc_range *r)
{
	unsigned long a, e;
	phys_addr_t pa;
	struct vm_area_struct *vma = *v;

	if (r->op < MEM_WC_CLEAN || r->op > MEM_WC_FLUSH || r->va > ULONG_MAX || !r->len)
		return -EINVAL;
	a = (unsigned long)r->va & ~(line - 1);
	e = ((unsigned long)r->va + r->len + line - 1) & ~(line - 1);
	if (e <= a)
		return -EINVAL;
	if (!vma || a < vma->vm_start || e > vma->vm_end)
	{
		vma = vma_lookup(mm, a);
		if (!vma || e > vma->vm_end || !vma->vm_file || vma->vm_file->f_op != &mem_wb_fops)
			return -EFAULT;
		*v = vma;
	}
	pa = ((phys_addr_t)vma->vm_pgoff << PAGE_SHIFT) + (a - vma->vm_start);
	if (r->op == MEM_WC_CLEAN)
	{
		l1_op(a, e, MEM_WC_CLEAN);
		outer_clean_range(pa, pa + (e - a));
	}
	else if (r->op == MEM_WC_INV)
	{
		/* l1 first (a dirty line dropped can't be evicted into the l2 after it's invalidated) , the l2 , l1 again (a
		 * prefetch may have filled a line from the l2 in between) */
		l1_op(a, e, MEM_WC_INV);
		outer_inv_range(pa, pa + (e - a));
		l1_op(a, e, MEM_WC_INV);
	}
	else
	{
		l1_op(a, e, MEM_WC_FLUSH);
		outer_flush_range(pa, pa + (e - a));
		l1_op(a, e, MEM_WC_INV);
	}
	return 0;
}

#define CHUNK 32
static long maint(struct mem_wc_batch __user *ub)
{
	struct mem_wc_batch b;
	struct mem_wc_range r[CHUNK];
	struct mm_struct *mm = current->mm;
	struct vm_area_struct *vma = NULL;
	const struct mem_wc_range __user *ur;
	u32 i = 0, k, n;
	int err = 0;

	if (copy_from_user(&b, ub, sizeof(b)))
		return -EFAULT;
	if (b.n > MEM_WC_MAX)
		return -E2BIG;
	ur = u64_to_user_ptr(b.r);
	while (i < b.n && !err)
	{
		n = b.n - i < CHUNK ? b.n - i : CHUNK;
		if (copy_from_user(r, ur + i, n * sizeof(r[0])))
		{
			err = -EFAULT;
			break;
		}
		mmap_read_lock(mm);
		for (k = 0; k < n && !err; k++)
		{
			err = maint_one(mm, &vma, &r[k]);
			if (!err)
				i++;
		}
		mmap_read_unlock(mm);
		vma = NULL;
		cond_resched();
	}
	b.done = i;
	if (put_user(b.done, &ub->done))
		return -EFAULT;
	return err;
}

static long mem_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	u32 v = MEM_WC_ABI;

	switch (cmd)
	{
	case MEM_WC_IOC_ABI:
		return put_user(v, (u32 __user *)arg);
	case MEM_WC_IOC_MAINT:
		return maint((struct mem_wc_batch __user *)arg);
	}
	return -ENOTTY;
}

static const struct file_operations mem_wc_fops = {
	.owner = THIS_MODULE,
	.mmap = mem_wc_mmap,
	.unlocked_ioctl = mem_ioctl,
	.llseek = noop_llseek,
};

static const struct file_operations mem_wb_fops = {
	.owner = THIS_MODULE,
	.mmap = mem_wb_mmap,
	.unlocked_ioctl = mem_ioctl,
	.llseek = noop_llseek,
};

static struct miscdevice mem_wc_dev = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = "mem_wc",
	.fops = &mem_wc_fops,
	.mode = 0600,
};

static struct miscdevice mem_wb_dev = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = "mem_wb",
	.fops = &mem_wb_fops,
	.mode = 0600,
};

static int __init mem_wc_init(void)
{
	int ret;

	line = 4UL << ((read_cpuid_cachetype() >> 16) & 0xF);
	ret = misc_register(&mem_wc_dev);
	if (ret)
	{
		pr_err("mem_wc: misc_register mem_wc failed: %d\n", ret);
		return ret;
	}
	ret = misc_register(&mem_wb_dev);
	if (ret)
	{
		pr_err("mem_wc: misc_register mem_wb failed: %d\n", ret);
		misc_deregister(&mem_wc_dev);
		return ret;
	}
	if (phys_size)
		pr_info("mem_wc: abi %d , /dev/mem_wc + /dev/mem_wb , %lu byte lines , [0x%lx, 0x%lx)\n", abi, line,
		        phys_base, phys_base + phys_size);
	else
		pr_info("mem_wc: abi %d , /dev/mem_wc + /dev/mem_wb , %lu byte lines , unrestricted\n", abi, line);
	return 0;
}

static void __exit mem_wc_exit(void)
{
	misc_deregister(&mem_wb_dev);
	misc_deregister(&mem_wc_dev);
}

module_init(mem_wc_init);
module_exit(mem_wc_exit);

MODULE_LICENSE("Dual MIT/GPL");
MODULE_AUTHOR("skmp");
MODULE_DESCRIPTION("/dev/mem for fpga-shared ddr: write combining, cached, cache maintenance");
