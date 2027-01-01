#ifndef __PSL1GHT__
//64 bit off_t on 32 bit hosts (disc images)
#define _FILE_OFFSET_BITS 64
#include "plat.h"
#include "plat_a9_timer.h"
#include "plat_pin.h"
#include <stdlib.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <errno.h>
#include <time.h>
#include <pthread.h>
#include <signal.h>
#include <unistd.h>
#include <sched.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>

//threads
struct plat_thread
{
	pthread_t th;
	plat_thread_fn* fn;
	void* param;
	u32 rv;
};

#ifdef __linux__
static cpu_set_t pin_all;//what the process had
#endif
static bool pins;

static void* plat_thread_tramp(void* p)
{
	plat_thread* t = (plat_thread*)p;
#ifdef __linux__
	//(a thread has its maker's)
	if (pins)
		sched_setaffinity(0, sizeof(pin_all), &pin_all);
#endif
	//the fpga's interrupts (host/fpga_irq.h) : the thread that wants them unblocks them
	sigset_t s;
	sigemptyset(&s);
	sigaddset(&s, SIGUSR1);
	sigaddset(&s, SIGUSR2);
	pthread_sigmask(SIG_BLOCK, &s, 0);
	t->rv = t->fn(t->param);
	return 0;
}

plat_thread* plat_thread_create(plat_thread_fn* fn, void* param)
{
	plat_thread* t = (plat_thread*)malloc(sizeof(plat_thread));
	if (!t)
		return 0;
	t->fn = fn;
	t->param = param;
	t->rv = 0;
	if (pthread_create(&t->th, 0, plat_thread_tramp, t) != 0)
	{
		free(t);
		return 0;
	}
	return t;
}

u32 plat_thread_join(plat_thread* t)
{
	pthread_join(t->th, 0);
	u32 rv = t->rv;
	free(t);
	return rv;
}
void plat_thread_yield()
{
	sched_yield();
}

bool plat_thread_urgent()
{
	sched_param sp = {};
	sp.sched_priority = 1;
	return pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp) == 0;
}
bool plat_pins_on()
{
#ifdef __linux__
	pins = sched_getaffinity(0, sizeof(pin_all), &pin_all) == 0 && CPU_COUNT(&pin_all) == 2 && CPU_ISSET(0, &pin_all) && CPU_ISSET(1, &pin_all);
#endif
	return pins;
}
void plat_thread_pin(u32 cpu)
{
#ifdef __linux__
	if (!pins)
		return;
	cpu_set_t cs;
	CPU_ZERO(&cs);
	CPU_SET(cpu, &cs);
	if (sched_setaffinity(0, sizeof(cs), &cs) != 0)
		printf("plat: no pinning to cpu %u (%s)\n", cpu, strerror(errno));
#endif
}
void plat_thread_background()
{
#ifdef __linux__
	//(linux : 0 is this thread , posix says the process)
	setpriority(PRIO_PROCESS, 0, 10);
#endif
}

//mutex
struct plat_mutex
{
	pthread_mutex_t m;
};

plat_mutex* plat_mutex_create()
{
	plat_mutex* m = (plat_mutex*)malloc(sizeof(plat_mutex));
	if (m)
		pthread_mutex_init(&m->m, 0);
	return m;
}
void plat_mutex_destroy(plat_mutex* m)
{
	pthread_mutex_destroy(&m->m);
	free(m);
}
void plat_mutex_lock(plat_mutex* m)
{
	pthread_mutex_lock(&m->m);
}
void plat_mutex_unlock(plat_mutex* m)
{
	pthread_mutex_unlock(&m->m);
}

//condition variable , on the monotonic clock
struct plat_cond
{
	pthread_cond_t c;
};

plat_cond* plat_cond_create()
{
	plat_cond* c = (plat_cond*)malloc(sizeof(plat_cond));
	if (c)
	{
		pthread_condattr_t ca;
		pthread_condattr_init(&ca);
		pthread_condattr_setclock(&ca, CLOCK_MONOTONIC);
		pthread_cond_init(&c->c, &ca);
		pthread_condattr_destroy(&ca);
	}
	return c;
}
void plat_cond_destroy(plat_cond* c)
{
	pthread_cond_destroy(&c->c);
	free(c);
}
void plat_cond_wait(plat_cond* c, plat_mutex* m)
{
	pthread_cond_wait(&c->c, &m->m);
}
bool plat_cond_wait_ms(plat_cond* c, plat_mutex* m, u32 ms)
{
	timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	ts.tv_sec += ms / 1000;
	ts.tv_nsec += (long)(ms % 1000) * 1000000;
	if (ts.tv_nsec >= 1000000000)
	{
		ts.tv_sec++;
		ts.tv_nsec -= 1000000000;
	}
	return pthread_cond_timedwait(&c->c, &m->m, &ts) != ETIMEDOUT;
}
void plat_cond_signal(plat_cond* c)
{
	pthread_cond_signal(&c->c);
}
void plat_cond_broadcast(plat_cond* c)
{
	pthread_cond_broadcast(&c->c);
}

//time
void plat_sleep_ms(u32 ms)
{
	timespec ts;
	ts.tv_sec = ms / 1000;
	ts.tv_nsec = (long)(ms % 1000) * 1000000;
	while (nanosleep(&ts, &ts) != 0 && errno == EINTR)
		;
}
void plat_sleep_us(u32 us)
{
	timespec ts;
	ts.tv_sec = us / 1000000;
	ts.tv_nsec = (long)(us % 1000000) * 1000;
	while (nanosleep(&ts, &ts) != 0 && errno == EINTR)
		;
}
//cgroup v2 cpu.max of the own group and its parents : the smallest quota/period , rounded up , ~0 if none
static u32 cgroup_cpus()
{
	u32 r = ~0u;
#ifdef __linux__
	char path[512], line[256];
	FILE* f = fopen("/proc/self/cgroup", "r");
	if (!f)
		return r;
	path[0] = 0;
	while (fgets(line, sizeof(line), f))
	{
		if (strncmp(line, "0::", 3) == 0)
		{
			snprintf(path, sizeof(path), "/sys/fs/cgroup%s", line + 3);
			break;
		}
	}
	fclose(f);
	size_t l = strlen(path);
	while (l && (path[l - 1] == '\n' || path[l - 1] == '/'))
		path[--l] = 0;
	while (l >= 14)
	{
		char fn[600];
		snprintf(fn, sizeof(fn), "%s/cpu.max", path);
		f = fopen(fn, "r");
		if (f)
		{
			unsigned long q, p;
			if (fscanf(f, "%lu %lu", &q, &p) == 2 && p)
			{
				unsigned long n = (q + p - 1) / p;
				if (n < r)
					r = n ? (u32)n : 1;
			}
			fclose(f);
		}
		char* sl = strrchr(path, '/');
		if (!sl)
			break;
		*sl = 0;
		l = (size_t)(sl - path);
	}
#endif
	return r;
}
//the cpus this process can run on : affinity mask (taskset , cpusets) , cgroup quota , online count
u32 plat_cpu_count()
{
	long n = sysconf(_SC_NPROCESSORS_ONLN);
#ifdef __linux__
	cpu_set_t cs;
	if (pins)
		n = CPU_COUNT(&pin_all);//(not the caller's one)
	else if (sched_getaffinity(0, sizeof(cs), &cs) == 0)
		n = CPU_COUNT(&cs);
#endif
	u32 q = cgroup_cpus();
	if (n > 0 && (u32)n > q)
		n = q;
	return n > 1 ? (u32)n : 1;
}
u64 plat_time_us()
{
	u64 us;
	if (plat_a9_time_us(&us))
		return us;
	timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (u64)ts.tv_sec * 1000000 + (u64)ts.tv_nsec / 1000;
}
s64 plat_time_unix()
{
	return (s64)time(0);
}
s32 plat_time_utc_ofs()
{
	time_t t = time(0);
	tm lt;
	if (!localtime_r(&t, &lt))
		return 0;
	return (s32)lt.tm_gmtoff;
}

//files
struct plat_file
{
	int fd;
};

plat_file* plat_file_open(const char* path, plat_file_mode mode)
{
	int fl = mode == PLAT_FILE_READ ? O_RDONLY : mode == PLAT_FILE_RW ? O_RDWR
	                                                                  : (O_RDWR | O_CREAT | O_TRUNC);
	int fd = open(path, fl | O_CLOEXEC, 0644);
	if (fd < 0)
		return 0;
	plat_file* f = (plat_file*)malloc(sizeof(plat_file));
	if (!f)
	{
		close(fd);
		return 0;
	}
	f->fd = fd;
	return f;
}
void plat_file_close(plat_file* f)
{
	if (!f)
		return;
	close(f->fd);
	free(f);
}
u64 plat_file_size(plat_file* f)
{
	struct stat st;
	if (fstat(f->fd, &st) != 0)
		return 0;
	return (u64)st.st_size;
}
u32 plat_file_read(plat_file* f, u64 ofs, void* dst, u32 len)
{
	u32 done = 0;
	while (done < len)
	{
		ssize_t r = pread(f->fd, (u8*)dst + done, len - done, (off_t)(ofs + done));
		if (r < 0 && errno == EINTR)
			continue;
		if (r <= 0)
			break;
		done += (u32)r;
	}
	return done;
}
u32 plat_file_write(plat_file* f, u64 ofs, const void* src, u32 len)
{
	u32 done = 0;
	while (done < len)
	{
		ssize_t r = pwrite(f->fd, (const u8*)src + done, len - done, (off_t)(ofs + done));
		if (r < 0 && errno == EINTR)
			continue;
		if (r <= 0)
			break;
		done += (u32)r;
	}
	return done;
}
bool plat_file_sync(plat_file* f)
{
	return fsync(f->fd) == 0;
}
bool plat_file_exists(const char* path)
{
	struct stat st;
	return lstat(path, &st) == 0;
}
bool plat_file_rename(const char* from, const char* to)
{
	return rename(from, to) == 0;
}
bool plat_file_delete(const char* path)
{
	return unlink(path) == 0;
}
bool plat_dir_make(const char* path)
{
	char d[1024];
	size_t n = strlen(path);
	if (!n || n >= sizeof(d))
		return false;
	memcpy(d, path, n + 1);
	for (size_t i = 1; i <= n; i++)
	{
		if (d[i] != '/' && d[i])
			continue;
		char c = d[i];
		d[i] = 0;
		mkdir(d, 0777);
		d[i] = c;
	}
	struct stat st;
	return stat(d, &st) == 0 && S_ISDIR(st.st_mode);
}

//host pages
size_t plat_page_size()
{
	static size_t ps = 0;
	if (ps == 0)
		ps = (size_t)sysconf(_SC_PAGESIZE);
	return ps;
}
void* plat_page_alloc(size_t size)
{
	void* rv = mmap(0, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	return rv == MAP_FAILED ? 0 : rv;
}
void plat_page_free(void* ptr, size_t size)
{
	munmap(ptr, size);
}
bool plat_page_protect(void* ptr, size_t size, bool writable)
{
	//mprotect wants a host page aligned start
	unat mask = (unat)plat_page_size() - 1;
	unat start = (unat)ptr & ~mask;
	size += (unat)ptr - start;
	return mprotect((void*)start, size, writable ? (PROT_READ | PROT_WRITE) : PROT_READ) == 0;
}
//address space
void* plat_vmem_reserve(size_t size)
{
	void* rv = mmap(0, size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
	return rv == MAP_FAILED ? 0 : rv;
}
bool plat_vmem_commit(void* ptr, size_t size)
{
	return mprotect(ptr, size, PROT_READ | PROT_WRITE) == 0;
}
bool plat_vmem_protect(void* ptr, size_t size, plat_prot prot)
{
	int p = prot == PLAT_PROT_RW ? (PROT_READ | PROT_WRITE) : prot == PLAT_PROT_RO ? PROT_READ
	                                                                               : PROT_NONE;
	return mprotect(ptr, size, p) == 0;
}
void plat_vmem_release(void* ptr, size_t size)
{
	munmap(ptr, size);
}
#endif
