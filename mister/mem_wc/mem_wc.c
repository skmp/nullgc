// SPDX-License-Identifier: MIT OR GPL-2.0
/*
 * mem_wc - "/dev/mem" for fpga-shared ddr , write combining and cached , w/ cache maintenance from user space ; the
 * fpga's interrupts as signals or flags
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
 *   /dev/mem_dev (abi 3) mmap the fpga's registers (the lightweight bridge , nothing else) as device memory : writes posted ,
 *                all made , in order (mem_wc_abi.h says what they aren't ordered with)
 *   MEM_WC_IOC_ABI    the abi (MEM_WC_ABI) , also /sys/module/mem_wc/parameters/abi
 *   MEM_WC_IOC_MAINT  the ranges (user va in a /dev/mem_wb mapping of the caller , MEM_WC_MAX_LEN bytes a batch at
 *                     most) in order : l1 by va (mcr , 32 byte lines , the ctr's) then the pl310 by phys
 *                     (outer_*_range) ; inv and flush drop l1's lines again after the pl310 (a prefetch in between) .
 *                     l1 by the mapping's kernel alias (memremap , write-back ; the a9's d cache is pipt) , never by
 *                     the caller's va (a PROT_NONE page there would fault in the kernel)
 *   a /dev/mem_wb mapping going away (munmap , exit) flushes its range : no dirty line lands in the ddr3 later (the
 *   next core's)
 *
 *   MEM_WC_IOC_IRQ_*  (abi 2) f2h_irq lines to signals of a thread : the cause is taken back here , in the interrupt , so
 *                     a frame's interrupts cost no ioctl . from the owner's polly2 driver (MIT here) , a level instead of
 *                     its edge , asked for by line and only while someone does
 *   MEM_WC_IOC_IRQ_MEM  (abi 4) the same w/o the signal : a flag in a word of the process , or'ed in here , and a word
 *                     that is cleared . the thread that looks at them isn't interrupted
 *
 * like /dev/mem it maps any phys : root only (the node's mode) . phys_base / phys_size limit all nodes , wb_base /
 * wb_size /dev/mem_wb (the clipper window by default ; 0 : no cached mappings) :
 *   insmod mem_wc.ko phys_base=0x30000000 phys_size=0x06000000 wb_base=0x30000000 wb_size=0x06000000
 * build (the parameter , the .ko's "build=" modinfo) : the sources' hash , the launcher swaps a different one
 */

#include <linux/module.h>
#include <linux/miscdevice.h>
#include <linux/fs.h>
#include <linux/mm.h>
#include <linux/highmem.h>
#include <linux/io.h>
#include <linux/sched.h>
#include <linux/slab.h>
#include <linux/kref.h>
#include <linux/uaccess.h>
#include <linux/interrupt.h>
#include <linux/irq.h>
#include <linux/irqdomain.h>
#include <linux/of.h>
#include <linux/pid.h>
#include <linux/sched/signal.h>
#include <linux/mutex.h>
#include <linux/spinlock.h>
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
static unsigned long wb_base = 0x30000000;
static unsigned long wb_size = 0x06000000;
module_param(wb_base, ulong, 0444);
MODULE_PARM_DESC(wb_base, "lowest physical address /dev/mem_wb may map");
module_param(wb_size, ulong, 0444);
MODULE_PARM_DESC(wb_size, "size of the range /dev/mem_wb may map (bytes, 0: none)");
static int abi = MEM_WC_ABI;
module_param(abi, int, 0444);
MODULE_PARM_DESC(abi, "the ioctl abi (mem_wc_abi.h), read only");
#ifndef MEM_WC_BUILD
#define MEM_WC_BUILD "dev"
#endif
static char *build = MEM_WC_BUILD;
module_param(build, charp, 0444);
MODULE_PARM_DESC(build, "the sources' hash, read only");
MODULE_INFO(build, MEM_WC_BUILD);

/* the l1's line (ctr dminline) */
static unsigned long line = 32;

/* a /dev/mem_wb mapping's kernel alias , split / forked vmas share it (vm_private_data) */
struct wb_map
{
	struct kref ref;
	phys_addr_t pa;
	size_t size;
	u8 *kva;
};

static void wb_release(struct kref *k)
{
	struct wb_map *m = container_of(k, struct wb_map, ref);

	memunmap(m->kva);
	kfree(m);
}

/* l1 by the alias' va */
static void l1_op(unsigned long a, unsigned long e, u32 op)
{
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
}

/* op on [pa , pa + n) (lines , inside m) , l1 then the pl310 , 1 mb at a time (a reschedule in between) */
static void wb_op(struct wb_map *m, phys_addr_t pa, unsigned long n, u32 op)
{
	while (n)
	{
		unsigned long k = n > SZ_1M ? SZ_1M : n;
		unsigned long a = (unsigned long)m->kva + (unsigned long)(pa - m->pa), e = a + k;

		if (op == MEM_WC_CLEAN)
		{
			l1_op(a, e, MEM_WC_CLEAN);
			outer_clean_range(pa, pa + k);
		}
		else if (op == MEM_WC_INV)
		{
			/* l1 first (a dirty line dropped can't be evicted into the l2 after it's invalidated) , the l2 , l1
			 * again (a prefetch may have filled a line from the l2 in between) */
			l1_op(a, e, MEM_WC_INV);
			outer_inv_range(pa, pa + k);
			l1_op(a, e, MEM_WC_INV);
		}
		else
		{
			l1_op(a, e, MEM_WC_FLUSH);
			outer_flush_range(pa, pa + k);
			l1_op(a, e, MEM_WC_INV);
		}
		pa += k;
		n -= k;
		if (n)
			cond_resched();
	}
}

static void wb_vm_open(struct vm_area_struct *vma)
{
	struct wb_map *m = vma->vm_private_data;

	kref_get(&m->ref);
}

/* this vma's range flushed (the caller's dirty lines , before the ddr3 is someone else's) */
static void wb_vm_close(struct vm_area_struct *vma)
{
	struct wb_map *m = vma->vm_private_data;

	wb_op(m, (phys_addr_t)vma->vm_pgoff << PAGE_SHIFT, vma->vm_end - vma->vm_start, MEM_WC_FLUSH);
	kref_put(&m->ref, wb_release);
}

static const struct vm_operations_struct wb_vm_ops = {
	.open = wb_vm_open,
	.close = wb_vm_close,
};

enum phys_kind
{
	PHYS_WC,
	PHYS_WB,
	PHYS_DEV,
};

static int phys_map(struct vm_area_struct *vma, enum phys_kind kind)
{
	size_t size = vma->vm_end - vma->vm_start;
	phys_addr_t offset = (phys_addr_t)vma->vm_pgoff << PAGE_SHIFT;
	struct wb_map *m;

	if (offset + size < offset)
		return -EINVAL;
	if (phys_size && (offset < phys_base || offset + size > (phys_addr_t)phys_base + phys_size))
		return -EPERM;
	/* shared only : a private (cow) mapping would lose vm_pgoff (the phys the ioctls use) */
	if (!(vma->vm_flags & VM_SHARED))
		return -EINVAL;
	if (kind == PHYS_DEV)
	{
		/* registers only : memory mapped so would be another view of somebody's normal one */
		if (offset < MEM_WC_IRQ_LW || offset + size > (phys_addr_t)MEM_WC_IRQ_LW + MEM_WC_IRQ_LW_SPAN)
			return -EPERM;
		vma->vm_page_prot = pgprot_device(vma->vm_page_prot);
		if (remap_pfn_range(vma, vma->vm_start, vma->vm_pgoff, size, vma->vm_page_prot))
			return -EAGAIN;
		return 0;
	}
	if (kind == PHYS_WC)
	{
		vma->vm_page_prot = pgprot_writecombine(vma->vm_page_prot);
		if (remap_pfn_range(vma, vma->vm_start, vma->vm_pgoff, size, vma->vm_page_prot))
			return -EAGAIN;
		return 0;
	}
	/* cached : the window only (normal memory , not some device's registers) */
	if (offset < wb_base || offset + size > (phys_addr_t)wb_base + wb_size)
		return -EPERM;
	m = kzalloc(sizeof(*m), GFP_KERNEL);
	if (!m)
		return -ENOMEM;
	m->kva = memremap(offset, size, MEMREMAP_WB);
	if (!m->kva)
	{
		kfree(m);
		return -ENOMEM;
	}
	kref_init(&m->ref);
	m->pa = offset;
	m->size = size;
	if (remap_pfn_range(vma, vma->vm_start, vma->vm_pgoff, size, vma->vm_page_prot))
	{
		wb_release(&m->ref);
		return -EAGAIN;
	}
	vma->vm_private_data = m;
	vma->vm_ops = &wb_vm_ops;
	return 0;
}

static int mem_wc_mmap(struct file *file, struct vm_area_struct *vma)
{
	return phys_map(vma, PHYS_WC);
}

static int mem_wb_mmap(struct file *file, struct vm_area_struct *vma)
{
	return phys_map(vma, PHYS_WB);
}

static int mem_dev_mmap(struct file *file, struct vm_area_struct *vma)
{
	return phys_map(vma, PHYS_DEV);
}

/* one range , the mmap lock held (the vma stays) ; *v the last vma , *left the batch's bytes still allowed */
static int maint_one(struct mm_struct *mm, struct vm_area_struct **v, const struct mem_wc_range *r, u32 *left)
{
	unsigned long a, e;
	phys_addr_t pa;
	struct wb_map *m;
	struct vm_area_struct *vma = *v;

	if (r->op < MEM_WC_CLEAN || r->op > MEM_WC_FLUSH || r->va > ULONG_MAX || !r->len)
		return -EINVAL;
	a = (unsigned long)r->va & ~(line - 1);
	e = ((unsigned long)r->va + r->len + line - 1) & ~(line - 1);
	if (e <= a)
		return -EINVAL;
	if (e - a > *left)
		return -E2BIG;
	if (!vma || a < vma->vm_start || e > vma->vm_end)
	{
		vma = vma_lookup(mm, a);
		if (!vma || e > vma->vm_end || vma->vm_ops != &wb_vm_ops)
			return -EFAULT;
		*v = vma;
	}
	m = vma->vm_private_data;
	pa = ((phys_addr_t)vma->vm_pgoff << PAGE_SHIFT) + (a - vma->vm_start);
	if (pa < m->pa || pa + (e - a) > m->pa + m->size)
		return -EFAULT;
	wb_op(m, pa, e - a, r->op);
	*left -= e - a;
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
	u32 i = 0, k, n, left = MEM_WC_MAX_LEN;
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
			err = maint_one(mm, &vma, &r[k], &left);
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

/* ---- the interrupts */
/* a word of the process : its page pinned , mapped here (write-back as there , the a9's d cache is pipt : no aliases ,
 * ldrex / strex on both sides see each other) */
struct irq_word
{
	struct page *page;
	void *map;
	u32 *p; /* 0 : none */
};

struct irq_line
{
	struct file *owner;
	int virq;
	void __iomem *st, *ack;
	u32 st_mask, ack_val;
	char name[16];
	spinlock_t lock; /* the rest : the interrupt's and the ioctls' */
	struct pid *pid; /* 0 : the words */
	int sig;
	struct irq_word flag, zero;
	u32 bits;
	bool armed;
	u32 run; /* for nothing , in a row */
	u64 n_irq, n_sig, n_none, n_mask;
};
/* irq_mx : the table , each line's life */
static struct irq_line *irqs[MEM_WC_IRQ_LINES];
static DEFINE_MUTEX(irq_mx);

/* l->lock held , in the interrupt (the irq core unmasks a level when the handler is done : not one that's disabled) */
static void irq_hold(struct irq_line *l)
{
	l->armed = false;
	l->n_mask++;
	disable_irq_nosync(l->virq);
}

static irqreturn_t irq_take(int irq, void *p)
{
	struct irq_line *l = p;
	struct task_struct *t;
	bool hold = !l->ack;
	u32 k;

	spin_lock(&l->lock);
	if (l->st && !(readl(l->st) & l->st_mask))
	{
		l->n_none++;
		if (++l->run >= MEM_WC_IRQ_RUN)
			irq_hold(l);
		spin_unlock(&l->lock);
		return IRQ_HANDLED;
	}
	l->n_irq++;
	if (l->ack)
	{
		/* the read : the write got there , the level is down before the gic looks again */
		writel(l->ack_val, l->ack);
		for (k = 0; k < 16 && (readl(l->st) & l->st_mask); k++)
			;
		l->run = k < 16 ? 0 : l->run + 1;
		hold = l->run >= MEM_WC_IRQ_RUN;
	}
	else
		l->run = 0;
	/* the thread may be at it (the other cpu) before it's masked below : its IRQ_ARM waits for the lock */
	if (l->flag.p)
	{
		/* what the fpga did first (the read above) , the flag , then the other word : an_busy in nullGC's aot_run.cpp .
		 * its thread does it the other way around : 1 there , a barrier , the flag */
		smp_mb__before_atomic();
		atomic_or(l->bits, (atomic_t *)l->flag.p);
		smp_mb__after_atomic();
		if (l->zero.p)
			WRITE_ONCE(*l->zero.p, 0);
		l->n_sig++;
	}
	else
	{
		rcu_read_lock();
		t = pid_task(l->pid, PIDTYPE_PID);
		if (t && !send_sig_info(l->sig, SEND_SIG_PRIV, t))
			l->n_sig++;
		else
			hold = true;
		rcu_read_unlock();
	}
	if (hold)
		irq_hold(l);
	spin_unlock(&l->lock);
	return IRQ_HANDLED;
}

/* f2h_irq[n] : GIC 72 + n , SPI 40 + n . no device tree node for it : mapped here */
static int irq_map(u32 n)
{
	struct device_node *gic = of_find_compatible_node(NULL, NULL, "arm,cortex-a9-gic");
	struct irq_fwspec f = {};
	int v;

	if (!gic)
		return -ENODEV;
	f.fwnode = of_fwnode_handle(gic);
	f.param_count = 3;
	f.param[0] = 0; /* an SPI */
	f.param[1] = 40 + n;
	f.param[2] = IRQ_TYPE_LEVEL_HIGH;
	v = irq_create_fwspec_mapping(&f);
	of_node_put(gic);
	/* 0 : also when another driver has it as an edge */
	return v > 0 ? v : -EBUSY;
}

static int word_pin(u64 va, struct irq_word *w)
{
	int n;

	if (!va || va > ULONG_MAX || (va & 3))
		return -EINVAL;
	/* (its own page from here on , not one a fork or a file shares) */
	n = pin_user_pages_fast((unsigned long)va & PAGE_MASK, 1, FOLL_WRITE | FOLL_LONGTERM, &w->page);
	if (n != 1)
		return n < 0 ? n : -EFAULT;
	w->map = kmap(w->page);
	w->p = (u32 *)((u8 *)w->map + offset_in_page((unsigned long)va));
	return 0;
}

/* no interrupt looks at it any more */
static void word_unpin(struct irq_word *w)
{
	if (!w->p)
		return;
	kunmap(w->page);
	unpin_user_pages_dirty_lock(&w->page, 1, true);
	w->p = NULL;
}

/* irq_mx held */
static void irq_free_line(struct irq_line *l)
{
	if (l->st)
		iounmap(l->st);
	if (l->ack)
		iounmap(l->ack);
	put_pid(l->pid);
	word_unpin(&l->flag);
	word_unpin(&l->zero);
	kfree(l);
}

static void irq_off(u32 n)
{
	struct irq_line *l = irqs[n];

	irqs[n] = NULL;
	/* masks it , waits for a handler that runs */
	free_irq(l->virq, l);
	irq_dispose_mapping(l->virq);
	irq_free_line(l);
}

static void irq_arm(struct irq_line *l)
{
	unsigned long f;

	spin_lock_irqsave(&l->lock, f);
	l->run = 0;
	if (!l->armed)
	{
		l->armed = true;
		enable_irq(l->virq);
	}
	spin_unlock_irqrestore(&l->lock, f);
}

/* a thread of the caller's process */
static struct pid *irq_target(s32 tid)
{
	struct task_struct *t;
	struct pid *p;

	if (!tid)
		return get_task_pid(current, PIDTYPE_PID);
	rcu_read_lock();
	p = find_vpid(tid);
	t = p ? pid_task(p, PIDTYPE_PID) : NULL;
	p = t && same_thread_group(t, current) ? get_pid(p) : NULL;
	rcu_read_unlock();
	return p;
}

static bool irq_reg_ok(u32 off)
{
	return off < MEM_WC_IRQ_LW_SPAN && !(off & 3);
}

/* who is told : a thread , or the words */
struct irq_to
{
	struct pid *pid;
	int sig;
	struct irq_word flag, zero;
	u32 bits;
};

static void irq_to_free(struct irq_to *t)
{
	put_pid(t->pid);
	word_unpin(&t->flag);
	word_unpin(&t->zero);
}

/* t is the line's , or freed */
static int irq_new(struct file *file, const struct mem_wc_irq *a, struct irq_to *t)
{
	struct irq_line *l = kzalloc(sizeof(*l), GFP_KERNEL);
	int err = -ENOMEM;

	if (!l)
	{
		irq_to_free(t);
		return err;
	}
	spin_lock_init(&l->lock);
	l->owner = file;
	l->pid = t->pid;
	l->sig = t->sig;
	l->flag = t->flag;
	l->zero = t->zero;
	l->bits = t->bits;
	l->st_mask = a->st_mask;
	l->ack_val = a->ack_val;
	l->armed = true;
	snprintf(l->name, sizeof(l->name), "mem_wc f2h%u", a->line);
	if (a->flags & MEM_WC_IRQ_ST)
	{
		l->st = ioremap(MEM_WC_IRQ_LW + a->st, 4);
		if (!l->st)
			goto bad;
	}
	if (a->flags & MEM_WC_IRQ_ACK)
	{
		l->ack = ioremap(MEM_WC_IRQ_LW + a->ack, 4);
		if (!l->ack)
			goto bad;
	}
	err = irq_map(a->line);
	if (err < 0)
		goto bad;
	l->virq = err;
	/* it may come before this returns : l is whole */
	err = request_irq(l->virq, irq_take, 0, l->name, l);
	if (err)
	{
		/* busy : the mapping is the other driver's too */
		if (err != -EBUSY)
			irq_dispose_mapping(l->virq);
		goto bad;
	}
	irqs[a->line] = l;
	return 0;
bad:
	irq_free_line(l);
	return err;
}

/* mem : a mem_wc_irq_mem , else its first part alone */
static int irq_on(struct file *file, const void __user *u, bool mem)
{
	struct mem_wc_irq_mem m = {};
	struct mem_wc_irq a;
	struct irq_line *l;
	struct irq_to t = {};
	unsigned long f;
	int err = 0;

	if (copy_from_user(&m, u, mem ? sizeof(m) : sizeof(m.irq)))
		return -EFAULT;
	a = m.irq;
	if (a.line >= MEM_WC_IRQ_LINES || (a.flags & ~(MEM_WC_IRQ_ST | MEM_WC_IRQ_ACK)) || a.flags == MEM_WC_IRQ_ACK)
		return -EINVAL;
	if (((a.flags & MEM_WC_IRQ_ST) && (!irq_reg_ok(a.st) || !a.st_mask)) || ((a.flags & MEM_WC_IRQ_ACK) && !irq_reg_ok(a.ack)))
		return -EINVAL;
	if (mem)
	{
		if (a.sig || a.tid || !m.bits || m.pad)
			return -EINVAL;
		t.bits = m.bits;
		err = word_pin(m.flag, &t.flag);
		if (!err && m.zero)
			err = word_pin(m.zero, &t.zero);
		if (err)
		{
			irq_to_free(&t);
			return err;
		}
	}
	else
	{
		if (!a.sig || !valid_signal(a.sig) || sig_kernel_only(a.sig))
			return -EINVAL;
		t.sig = a.sig;
		t.pid = irq_target(a.tid);
		if (!t.pid)
			return -ESRCH;
	}
	mutex_lock(&irq_mx);
	l = irqs[a.line];
	if (!l)
		err = irq_new(file, &a, &t);
	else if (l->owner != file)
	{
		irq_to_free(&t);
		err = -EBUSY;
	}
	else
	{
		spin_lock_irqsave(&l->lock, f);
		swap(l->pid, t.pid);
		swap(l->sig, t.sig);
		swap(l->flag, t.flag);
		swap(l->zero, t.zero);
		swap(l->bits, t.bits);
		spin_unlock_irqrestore(&l->lock, f);
		irq_to_free(&t);
		irq_arm(l);
	}
	mutex_unlock(&irq_mx);
	return err;
}

/* the ioctls on a line that is there */
static int irq_ioctl(struct file *file, unsigned int cmd, void __user *u)
{
	struct mem_wc_irq_stat s = {};
	struct irq_line *l;
	unsigned long f;
	int err = 0;
	u32 n;

	if (get_user(n, (u32 __user *)u))
		return -EFAULT;
	if (n >= MEM_WC_IRQ_LINES)
		return -EINVAL;
	mutex_lock(&irq_mx);
	l = irqs[n];
	if (!l || l->owner != file)
		err = -ENOENT;
	else if (cmd == MEM_WC_IOC_IRQ_OFF)
		irq_off(n);
	else if (cmd == MEM_WC_IOC_IRQ_ARM)
		irq_arm(l);
	else
	{
		spin_lock_irqsave(&l->lock, f);
		s.line = n;
		s.armed = l->armed;
		s.n_irq = l->n_irq;
		s.n_sig = l->n_sig;
		s.n_none = l->n_none;
		s.n_mask = l->n_mask;
		spin_unlock_irqrestore(&l->lock, f);
	}
	mutex_unlock(&irq_mx);
	if (!err && cmd == MEM_WC_IOC_IRQ_STAT && copy_to_user(u, &s, sizeof(s)))
		return -EFAULT;
	return err;
}

static int mem_release(struct inode *inode, struct file *file)
{
	u32 i;

	mutex_lock(&irq_mx);
	for (i = 0; i < MEM_WC_IRQ_LINES; i++)
		if (irqs[i] && irqs[i]->owner == file)
			irq_off(i);
	mutex_unlock(&irq_mx);
	return 0;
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
	case MEM_WC_IOC_IRQ_ON:
		return irq_on(file, (const void __user *)arg, false);
	case MEM_WC_IOC_IRQ_MEM:
		return irq_on(file, (const void __user *)arg, true);
	case MEM_WC_IOC_IRQ_OFF:
	case MEM_WC_IOC_IRQ_ARM:
	case MEM_WC_IOC_IRQ_STAT:
		return irq_ioctl(file, cmd, (void __user *)arg);
	}
	return -ENOTTY;
}

static const struct file_operations mem_wc_fops = {
	.owner = THIS_MODULE,
	.mmap = mem_wc_mmap,
	.unlocked_ioctl = mem_ioctl,
	.release = mem_release,
	.llseek = noop_llseek,
};

static const struct file_operations mem_wb_fops = {
	.owner = THIS_MODULE,
	.mmap = mem_wb_mmap,
	.unlocked_ioctl = mem_ioctl,
	.release = mem_release,
	.llseek = noop_llseek,
};

static const struct file_operations mem_dev_fops = {
	.owner = THIS_MODULE,
	.mmap = mem_dev_mmap,
	.unlocked_ioctl = mem_ioctl,
	.release = mem_release,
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

static struct miscdevice mem_dev_dev = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = "mem_dev",
	.fops = &mem_dev_fops,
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
	ret = misc_register(&mem_dev_dev);
	if (ret)
	{
		pr_err("mem_wc: misc_register mem_dev failed: %d\n", ret);
		misc_deregister(&mem_wb_dev);
		misc_deregister(&mem_wc_dev);
		return ret;
	}
	if (phys_size)
		pr_info("mem_wc: abi %d build %s , /dev/mem_wc + /dev/mem_wb + /dev/mem_dev , %lu byte lines , [0x%lx, 0x%lx) , cached [0x%lx, 0x%lx)\n",
		        abi, build, line, phys_base, phys_base + phys_size, wb_base, wb_base + wb_size);
	else
		pr_info("mem_wc: abi %d build %s , /dev/mem_wc + /dev/mem_wb + /dev/mem_dev , %lu byte lines , unrestricted , cached [0x%lx, 0x%lx)\n",
		        abi, build, line, wb_base, wb_base + wb_size);
	return 0;
}

static void __exit mem_wc_exit(void)
{
	misc_deregister(&mem_dev_dev);
	misc_deregister(&mem_wb_dev);
	misc_deregister(&mem_wc_dev);
}

module_init(mem_wc_init);
module_exit(mem_wc_exit);

MODULE_LICENSE("Dual MIT/GPL");
MODULE_AUTHOR("skmp");
MODULE_DESCRIPTION("/dev/mem for fpga-shared ddr: write combining, cached, cache maintenance; fpga registers as device memory; fpga interrupts to signals or flags");
