//the board's io (clipper_drv.h) : crl_board's lightweight bridge window and the core's ddr3 window mapped from /dev/mem w/
//O_SYNC , i.e. uncached : strongly ordered when the range isn't linux ram (README : /proc/iomem , mem=) , else normal
//non-cacheable , where loads may pass each other : a dsb before each register write (COMMANDS.md 4.1) and after each
//register read (STATUS.IDLE before the ddr3 reads it allows) . the window is device memory : no memcpy (unaligned accesses fault) ,
//words when aligned , bytes else . /dev/mem_wc (mister-utils' mem_wc.ko , loaded) maps the ddr3 window write combining
//(normal non-cacheable , stores posted) : the dsb before each register write is the one the doorbell needs (minicast
//maps its vram the same way) . after polly2-rtl driver/polly2_dumpload.c and driver/polly2_mmio.h (the mappings) ,
//driver/polly2/README.md (the irq as SIGUSR1) . nullGC's window mode (gram , cm) : nullGC's mem_wc.ko (mister/mem_wc ,
//abi 1) maps guest ram's part of the window twice , /dev/mem_wb (cached) over the process' guest ram , /dev/mem_wc
//(write combining) , and cleans / invalidates the cached one's lines (MEM_WC_IOC_MAINT , l1 and the pl310) ; the interrupts as signals
//(irq_on) are its too , abi 2 , or as flags (irq_on_mem) , abi 4
//abi 3's /dev/mem_dev is a second mapping of the registers , device memory : a write there (wr_post) is posted , one
//through /dev/mem (wr) waits for the fpga's answer . the doorbells stay w/ the second : the pl310 drains its store buffer
//(the ring's last lines , from the write combining view) at a strongly ordered access , not at a device one , and a dsb is
//the cpu's own only (L2C-310 TRM 2.5.2 ; its cache sync isn't to be had here) . device writes are in order among
//themselves and before the next strongly ordered one , the dsb in wr is the barrier between the two mappings
#include "clipper_drv.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#ifdef __ARM_NEON
#include <arm_neon.h>
#endif

const char* clipper_hw_who = "clipper-dumpload";

static void dmb()
{
#if defined(__arm__) || defined(__aarch64__)
	__asm__ volatile("dmb sy" ::: "memory");
#else
	__sync_synchronize();
#endif
}

static void dsb()
{
#if defined(__arm__) || defined(__aarch64__)
	__asm__ volatile("dsb sy" ::: "memory");
#else
	__sync_synchronize();
#endif
}

struct clipper_hw : clipper_io
{
	volatile u32* lw;
	volatile u32* lp = 0;//the same , device memory (/dev/mem_dev)
	volatile u8* m;
	u64 t0, c0 = 0;
	double mhz;
	int fd = -1;//the irq's
	int fwb = -1;//window mode : /dev/mem_wb (the ioctls)
	bool cm_err = false;
	bool uio = false, mwc = false, armed = false;
	u32 fi_abi = 0;
	int fi = -1;//the interrupts' (irq_on) , of its own : a mapping would keep its file , and w/ it the lines , open
	bool ion[CLIPPER_IRQ_N] = {};
	sigset_t ss;

	volatile u8* at(u32 pa, u32 n)
	{
		if (pa < CLIPPER_DDR_BASE || n > CLIPPER_DDR_SPAN || pa - CLIPPER_DDR_BASE > CLIPPER_DDR_SPAN - n)
		{
			fprintf(stderr, "%s: ddr3 0x%08X (%u bytes) is outside the window 0x%08X-0x%08X\n", clipper_hw_who, pa, n,
			        CLIPPER_DDR_BASE, CLIPPER_DDR_BASE + CLIPPER_DDR_SPAN - 1);
			exit(3);
		}
		return m + (pa - CLIPPER_DDR_BASE);
	}
	u32 rd(u32 r) override
	{
		//(AUDIO_DATA is written through the other mapping)
		if (lp)
			dmb();
		u32 v = lw[r >> 2];
		dsb();
		return v;
	}
	void wr(u32 r, u32 v) override
	{
		dsb();
		lw[r >> 2] = v;
	}
	void wr_post(u32 r, u32 v) override
	{
		if (lp)
			lp[r >> 2] = v;
		else
			wr(r, v);
	}
	void mwr(u32 pa, const void* s, u32 n) override
	{
		volatile u8* d = at(pa, n);
		const u8* b = (const u8*)s;
		u32 i = 0;
		for (; i < n && ((pa + i) & 3); i++)
			d[i] = b[i];
#ifdef __ARM_NEON
		//whole lines , 16 aligned bytes a store
		for (; i < n && n - i >= 32 && ((pa + i) & 31); i += 4)
		{
			u32 v;
			memcpy(&v, b + i, 4);
			*(volatile u32*)(d + i) = v;
		}
		for (; i + 32 <= n; i += 32)
		{
			uint8x16_t v0 = vld1q_u8(b + i), v1 = vld1q_u8(b + i + 16);
			vst1q_u32((u32*)__builtin_assume_aligned((u8*)d + i, 16), vreinterpretq_u32_u8(v0));
			vst1q_u32((u32*)__builtin_assume_aligned((u8*)d + i + 16, 16), vreinterpretq_u32_u8(v1));
		}
#endif
		for (; i + 4 <= n; i += 4)
		{
			u32 v;
			memcpy(&v, b + i, 4);
			*(volatile u32*)(d + i) = v;
		}
		for (; i < n; i++)
			d[i] = b[i];
	}
	void* map(u32 pa, u32 n) override
	{
		return (void*)at(pa, n);
	}
	void mrd(u32 pa, void* s, u32 n) override
	{
		volatile u8* d = at(pa, n);
		u8* b = (u8*)s;
		u32 i = 0;
		for (; i < n && ((pa + i) & 3); i++)
			b[i] = d[i];
		for (; i + 4 <= n; i += 4)
		{
			u32 v = *(volatile u32*)(d + i);
			memcpy(b + i, &v, 4);
		}
		for (; i < n; i++)
			b[i] = d[i];
	}
	u64 clk() override
	{
		return c0 + (u64)((clipper_ns() - t0) * mhz / 1000);
	}
	void set_mhz(double m) override
	{
		c0 = clk();
		t0 = clipper_ns();
		mhz = m;
	}
	void wait(u32 n) override
	{
		u64 ns = (u64)(n * 1000.0 / mhz), t = clipper_ns() + ns;
		if (ns >= 200000)
		{
			struct timespec s = { (time_t)(ns / 1000000000), (long)(ns % 1000000000) };
			while (nanosleep(&s, &s) < 0 && errno == EINTR)
				;
			return;
		}
		while (clipper_ns() < t)
			;
	}
	bool irq_wait(u32 n) override
	{
		u64 ns = (u64)(n * 1000.0 / mhz);
		if (fd < 0)
		{
			//no driver : the line's terms polled
			u64 t = clipper_ns() + ns;
			do
			{
				if ((rd(CLIPPER_IRQ_STATUS) & rd(CLIPPER_IRQ_MASK)) && (rd(CLIPPER_CTRL) & CLIPPER_CTRL_IRQ_EN))
				{
					n_irq++;
					return true;
				}
			}
			while (clipper_ns() < t);
			return false;
		}
		if (uio)
		{
			//uio_pdrv_genirq masks the line when it fires : unmasked again here , the source cleared by now
			if (!armed)
			{
				u32 one = 1;
				if (write(fd, &one, 4) != 4)
					return false;
				armed = true;
			}
			struct pollfd p = { fd, POLLIN, 0 };
			if (poll(&p, 1, (int)((ns + 999999) / 1000000)) <= 0)
				return false;
			u32 c;
			if (read(fd, &c, 4) != 4)
				return false;
			armed = false;
			n_irq++;
			return true;
		}
		//mem_wc.ko w/o an ack (the caller looks at IRQ_STATUS) : the line masked when it fires , as uio
		if (mwc && !armed)
		{
			u32 l = clipper_irq_def[CLIPPER_IRQ_GX].line;
			if (ioctl(fd, MEM_WC_IOC_IRQ_ARM, &l) < 0)
				return false;
			armed = true;
		}
		struct timespec s = { (time_t)(ns / 1000000000), (long)(ns % 1000000000) };
		if (sigtimedwait(&ss, 0, &s) < 0)
			return false;
		armed = false;
		n_irq++;
		return true;
	}
	//the interrupts' fd , a module w/ abi lo at least
	bool irq_open(u32 n, u32 lo, char* why, u32 nwhy)
	{
		if (n >= CLIPPER_IRQ_N || fd >= 0)
		{
			snprintf(why, nwhy, "no such interrupt , or --irq has it");
			return false;
		}
		if (fi < 0)
		{
			fi = open("/dev/mem_wc", O_RDWR | O_CLOEXEC);
			if (fi < 0)
			{
				snprintf(why, nwhy, "/dev/mem_wc : %s (nullGC's mem_wc.ko not loaded ?)", strerror(errno));
				return false;
			}
			u32 abi = 0;
			if (ioctl(fi, MEM_WC_IOC_ABI, &abi) < 0)
				abi = 0;
			if (abi < 2 || abi > MEM_WC_ABI)
			{
				if (abi < 2)
					snprintf(why, nwhy, "the mem_wc.ko that is loaded is too old for interrupts (abi %u , 2 has them)", abi);
				else
					snprintf(why, nwhy, "the mem_wc.ko that is loaded is newer than this nullGC (abi %u , not 2 to %u)", abi, MEM_WC_ABI);
				close(fi);
				fi = -1;
				return false;
			}
			fi_abi = abi;
		}
		if (fi_abi < lo)
		{
			snprintf(why, nwhy, "the mem_wc.ko that is loaded has signals only (abi %u , %u sets the flag by itself)", fi_abi, lo);
			irq_close();
			return false;
		}
		return true;
	}
	bool irq_on(u32 n, int sig, char* why, u32 nwhy) override
	{
		if (!irq_open(n, 2, why, nwhy))
			return false;
		mem_wc_irq a = clipper_irq_def[n];
		a.sig = sig;
		if (ioctl(fi, MEM_WC_IOC_IRQ_ON, &a) < 0)
		{
			snprintf(why, nwhy, "MEM_WC_IOC_IRQ_ON , f2h_irq[%u] : %s", a.line, strerror(errno));
			irq_close();
			return false;
		}
		ion[n] = true;
		return true;
	}
	bool irq_on_mem(u32 n, u32* flag, u32 bits, u32* zero, char* why, u32 nwhy) override
	{
		if (!irq_open(n, 4, why, nwhy))
			return false;
		mem_wc_irq_mem m = {};
		m.irq = clipper_irq_def[n];
		m.flag = (u64)(uintptr_t)flag;
		m.zero = (u64)(uintptr_t)zero;
		m.bits = bits;
		if (ioctl(fi, MEM_WC_IOC_IRQ_MEM, &m) < 0)
		{
			snprintf(why, nwhy, "MEM_WC_IOC_IRQ_MEM , f2h_irq[%u] : %s", m.irq.line, strerror(errno));
			irq_close();
			return false;
		}
		ion[n] = true;
		return true;
	}
	void irq_close()
	{
		for (bool b : ion)
			if (b)
				return;
		if (fi >= 0)
			close(fi);
		fi = -1;
	}
	bool irq_ctl(u32 n, unsigned long c, void* p)
	{
		return n < CLIPPER_IRQ_N && ion[n] && ioctl(fi, c, p) == 0;
	}
	void irq_off(u32 n) override
	{
		if (n >= CLIPPER_IRQ_N || !ion[n])
			return;
		u32 l = clipper_irq_def[n].line;
		irq_ctl(n, MEM_WC_IOC_IRQ_OFF, &l);
		ion[n] = false;
		irq_close();
	}
	bool irq_arm(u32 n) override
	{
		u32 l = n < CLIPPER_IRQ_N ? clipper_irq_def[n].line : 0;
		return irq_ctl(n, MEM_WC_IOC_IRQ_ARM, &l);
	}
	bool irq_stat(u32 n, mem_wc_irq_stat* s) override
	{
		s->line = n < CLIPPER_IRQ_N ? clipper_irq_def[n].line : 0;
		return irq_ctl(n, MEM_WC_IOC_IRQ_STAT, s);
	}
	bool maint(const mem_wc_range* r, u32 n)
	{
		while (n)
		{
			u32 k = n > MEM_WC_MAX ? MEM_WC_MAX : n;
			mem_wc_batch b = { (u64)(uintptr_t)r, k, 0 };
			if (ioctl(fwb, MEM_WC_IOC_MAINT, &b) < 0)
			{
				if (!cm_err)
					fprintf(stderr, "%s: MEM_WC_IOC_MAINT : %s (range %u of %u , va %llx + %u op %u)\n", clipper_hw_who,
					        strerror(errno), b.done, k, (unsigned long long)r[b.done < k ? b.done : 0].va,
					        r[b.done < k ? b.done : 0].len, r[b.done < k ? b.done : 0].op);
				cm_err = true;
				return false;
			}
			r += k;
			n -= k;
		}
		return true;
	}
	bool cm(const mem_wc_range* r, u32 n) override
	{
		return fwb < 0 || maint(r, n);
	}
	//the cached view over lo (MAP_FIXED : tried at another address first , so that one doesn't fail) , its old lines
	//flushed (a process before may have left some) , lo's bytes into it through the write combining view
	u8* gram(u8* lo, u32 pa, u32 n, char* why, u32 nwhy) override
	{
		int b = open("/dev/mem_wb", O_RDWR | O_CLOEXEC);
		if (b < 0)
		{
			snprintf(why, nwhy, "/dev/mem_wb : %s (nullGC's mem_wc.ko not loaded , an older one is ?)", strerror(errno));
			return 0;
		}
		u32 abi = 0;
		//(1 has all this needs)
		if (ioctl(b, MEM_WC_IOC_ABI, &abi) < 0 || !abi || abi > MEM_WC_ABI)
		{
			snprintf(why, nwhy, "mem_wc.ko's abi %u , not 1 to %u", abi, MEM_WC_ABI);
			close(b);
			return 0;
		}
		int w = open("/dev/mem_wc", O_RDWR | O_CLOEXEC);
		void* uc = w < 0 ? MAP_FAILED : mmap(0, n, PROT_READ | PROT_WRITE, MAP_SHARED, w, pa);
		void* t = mmap(0, n, PROT_READ | PROT_WRITE, MAP_SHARED, b, pa);
		if (w >= 0)
			close(w);
		u8* keep = (u8*)malloc(n);
		if (uc == MAP_FAILED || t == MAP_FAILED || !keep)
		{
			snprintf(why, nwhy, "the views' mmap : %s", strerror(errno));
			if (uc != MAP_FAILED)
				munmap(uc, n);
			if (t != MAP_FAILED)
				munmap(t, n);
			free(keep);
			close(b);
			return 0;
		}
		munmap(t, n);
		memcpy(keep, lo, n);
		const char* bad = 0;
		if (mmap(lo, n, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, b, pa) != lo)
			bad = "the cached view over guest ram";
		else
		{
			fwb = b;
			mem_wc_range r = { (u64)(uintptr_t)lo, n, MEM_WC_FLUSH };
			if (!maint(&r, 1))
				bad = "the cached view's first flush";
		}
		if (bad)
		{
			//lo may be gone : anonymous memory there again , the bytes back
			snprintf(why, nwhy, "%s : %s", bad, strerror(errno));
			if (mmap(lo, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) != lo)
			{
				fprintf(stderr, "%s: guest ram lost (%s)\n", clipper_hw_who, strerror(errno));
				exit(3);
			}
			memcpy(lo, keep, n);
			free(keep);
			munmap(uc, n);
			close(b);
			fwb = -1;
			return 0;
		}
		memcpy(uc, keep, n);
		dsb();
		free(keep);
		return (u8*)uc;
	}
};

//the registers as device memory , 0 : not (why)
static volatile u32* hw_posted(char* why, u32 n)
{
	int f = open("/dev/mem_dev", O_RDWR | O_CLOEXEC);
	if (f < 0)
	{
		snprintf(why, n, "/dev/mem_dev : %s , it's nullGC's mem_wc.ko's , abi 3", strerror(errno));
		return 0;
	}
	u32 abi = 0;
	void* p = MAP_FAILED;
	if (ioctl(f, MEM_WC_IOC_ABI, &abi) < 0 || abi < 3)
		snprintf(why, n, "/dev/mem_dev : not nullGC's mem_wc.ko's , abi 3");
	else if ((p = mmap(0, CLIPPER_LW_SPAN, PROT_READ | PROT_WRITE, MAP_SHARED, f, CLIPPER_LW_BASE)) == MAP_FAILED)
		snprintf(why, n, "/dev/mem_dev : mmap : %s", strerror(errno));
	close(f);
	return p == MAP_FAILED ? 0 : (volatile u32*)p;
}

clipper_io* clipper_hw_open(const char* irq, double mhz)
{
	int f = open("/dev/mem", O_RDWR | O_SYNC | O_CLOEXEC);
	if (f < 0)
	{
		fprintf(stderr, "%s: /dev/mem : %s (root?)\n", clipper_hw_who, strerror(errno));
		return 0;
	}
	void* lw = mmap(0, CLIPPER_LW_SPAN, PROT_READ | PROT_WRITE, MAP_SHARED, f, CLIPPER_LW_BASE);
	//the ddr3 window write combining when mem_wc.ko is loaded , else uncached
	void* m = MAP_FAILED;
	int fw = open("/dev/mem_wc", O_RDWR | O_CLOEXEC);
	if (fw >= 0)
	{
		m = mmap(0, CLIPPER_DDR_SPAN, PROT_READ | PROT_WRITE, MAP_SHARED, fw, CLIPPER_DDR_BASE);
		close(fw);
	}
	if (m == MAP_FAILED)
		m = mmap(0, CLIPPER_DDR_SPAN, PROT_READ | PROT_WRITE, MAP_SHARED, f, CLIPPER_DDR_BASE);
	close(f);
	if (lw == MAP_FAILED || m == MAP_FAILED)
	{
		fprintf(stderr, "%s: mmap : %s\n", clipper_hw_who, strerror(errno));
		return 0;
	}
	clipper_hw* h = new clipper_hw;
	h->lw = (volatile u32*)lw;
	char why[160];
	h->lp = hw_posted(why, sizeof(why));
	if (h->lp)
		printf("%s: registers : writes posted (/dev/mem_dev) , the doorbells' waited for\n", clipper_hw_who);
	else
		printf("%s: registers : every write waited for (%s)\n", clipper_hw_who, why);
	h->m = (volatile u8*)m;
	h->mhz = mhz;
	h->t0 = clipper_ns();
	h->board = true;
	if (irq)
	{
		h->uio = strstr(irq, "uio") != 0;
		h->mwc = strstr(irq, "mem_wc") != 0;
		if (!h->uio)
		{
			//polly2.ko signals every process that holds the node open , mem_wc.ko the thread that asks : SIGUSR1 blocked ,
			//taken by sigtimedwait
			sigemptyset(&h->ss);
			sigaddset(&h->ss, SIGUSR1);
			sigprocmask(SIG_BLOCK, &h->ss, 0);
		}
		h->fd = open(irq, (h->uio ? O_RDWR : O_RDONLY) | O_CLOEXEC);
		if (h->fd < 0)
		{
			fprintf(stderr, "%s: %s : %s\n", clipper_hw_who, irq, strerror(errno));
			delete h;
			return 0;
		}
		if (h->mwc)
		{
			mem_wc_irq a = clipper_irq_def[CLIPPER_IRQ_GX];
			a.flags = MEM_WC_IRQ_ST;
			a.ack = a.ack_val = 0;
			a.sig = SIGUSR1;
			if (ioctl(h->fd, MEM_WC_IOC_IRQ_ON, &a) < 0)
			{
				fprintf(stderr, "%s: %s : MEM_WC_IOC_IRQ_ON : %s (nullGC's mem_wc.ko , abi 2 ?)\n", clipper_hw_who, irq, strerror(errno));
				close(h->fd);
				delete h;
				return 0;
			}
			h->armed = true;
		}
	}
	return h;
}

//before the lw bridge is touched : a read there w/ no slave behind it (menu.rbf , another core , the bridge in
//reset) can stall the bus . reads only : the device tree , then the hps' own registers (fpgamgr stat , gpo , gpi ;
//rstmgr brgmodrst , Cyclone V HPS TRM)
#define HW_FPGAMGR 0xFF706000u
#define HW_RSTMGR 0xFFD05000u

bool clipper_hw_ready(char* why, u32 n)
{
	char c[256];
	size_t nc = 0;
	FILE* t = fopen("/proc/device-tree/compatible", "rb");
	if (t)
	{
		nc = fread(c, 1, sizeof(c) - 1, t);
		fclose(t);
	}
	c[nc] = 0;
	//nul separated strings
	bool soc = false;
	for (size_t i = 0; i < nc; i += strlen(c + i) + 1)
		soc = soc || !strncmp(c + i, "altr,socfpga", 12);
	if (!soc)
	{
		snprintf(why, n, "not a cyclone v soc (/proc/device-tree/compatible)");
		return false;
	}
	int f = open("/dev/mem", O_RDONLY | O_SYNC | O_CLOEXEC);
	if (f < 0)
	{
		snprintf(why, n, "/dev/mem : %s (root?)", strerror(errno));
		return false;
	}
	void* fm = mmap(0, 4096, PROT_READ, MAP_SHARED, f, HW_FPGAMGR);
	void* rm = mmap(0, 4096, PROT_READ, MAP_SHARED, f, HW_RSTMGR);
	close(f);
	bool ok = false;
	if (fm == MAP_FAILED || rm == MAP_FAILED)
		snprintf(why, n, "mmap : %s", strerror(errno));
	else
	{
		volatile u32* m = (volatile u32*)fm;
		u32 st = m[0], gpo = m[0x10 / 4], gpi = m[0x14 / 4], br = ((volatile u32*)rm)[0x1C / 4];
		if ((st & 7) != 4)
			snprintf(why, n, "the fpga isn't configured (fpgamgr stat %08X)", st);
		else if (gpi)
			snprintf(why, n, "not a clipper bitstream (gpi %08X , clipper drives 0 ; menu.rbf or another core)", gpi);
		else if (br & 2)
			snprintf(why, n, "the lightweight bridge is in reset (brgmodrst %X)", br);
		else if ((gpo >> 30) != 2)
			snprintf(why, n, "the core is held in reset (gpo %08X)", gpo);
		else
			ok = true;
	}
	if (fm != MAP_FAILED)
		munmap(fm, 4096);
	if (rm != MAP_FAILED)
		munmap(rm, 4096);
	return ok;
}
