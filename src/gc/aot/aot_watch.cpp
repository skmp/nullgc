//nullGC --aot-build --aot-progress (docs/dynarec/AOT-FILE.md 8.1) : the build in a process of its own , this one passes on what it says ,
//tells how far it is once a second , and how it ended . it is killed as it is , whatever it does : the half file is taken away here
#include "aot.h"
#include "aot_file.h"
#include <algorithm>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/prctl.h>
#endif

//---- the stages ---- as aot_step names them , in order , w/ the seconds each took on the MiSTer for a program of W_DOL bytes (800 mhz , a
//game's config) . only what they are to each other matters once the first ones are over (homebrew : functions may be a third of it)
#define W_DOL 1488448
//.. of a vertex kernel , they are the config's and not the program's (a guess from the pc's , xk_par_file)
#if defined(__arm__)
#define W_VERT 8.0
#else
#define W_VERT 0.6
#endif
static const struct
{
	const char* name;
	double w;
} kStage[] = {
	{ "load", 0.1 },
	{ "functions", 22.4 },
	{ "facts", 7.9 },
	{ "constants , variants", 9.7 },
	{ "facts w/ them", 8.3 },
	{ "summaries", 22.4 },
	{ "facts", 7.9 },
	{ "constants , variants", 9.8 },
	{ "facts w/ them", 9.1 },
	{ "summaries", 49.2 },
	{ "code", 274.7 },
	{ "link", 43.5 },
	{ "write", 2.1 },
};
enum
{
	W_N = sizeof(kStage) / sizeof(kStage[0]),
	W_CODE = W_N - 3
};
struct wdid
{
	u32 n, all;
	u32 types;//vertex kernels that will be made
};
static wdid* W;//shared w/ the build , 0 : nobody asks
void aot_did(u32 n, u32 all)
{
	if (!W)
		return;
	__atomic_store_n(&W->all, all, __ATOMIC_RELAXED);
	__atomic_store_n(&W->n, n, __ATOMIC_RELAXED);
}

void aot_types(u32 n)
{
	if (W)
		__atomic_store_n(&W->types, n, __ATOMIC_RELAXED);
}

static double now()
{
	timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (double)t.tv_sec + (double)t.tv_nsec * 1e-9;
}
//x of the time a stage should take are over : how much of it is done , never all
static double soft(double x)
{
	return x < 0.7 ? x : 1 - 0.09 / (x - 0.4);
}
struct wpos
{
	double t0, ts;//the start , this stage's
	double k;//seconds for one of the table's
	double sum;//the table's
	double lo, hi;//where this stage begins and ends in it
	double at;//.. now
	int i;
	//the vertex kernels , apart from the table : in seconds
	bool v;//they are being made
	bool vdone;
	double vt;//.. since
	double vs;//they took
	double v1;//one takes
	u32 vn;//done
	double pct;//said
	char name[64];
};
static void stage(wpos& p, const char* name)
{
	const double t = now();
	if (p.v)
	{
		p.v = false;
		p.vdone = true;
		p.vs = t - p.vt;
	}
	if (!strcmp(name, AOT_VERT))
	{
		snprintf(p.name, sizeof(p.name), "%s", name);
		p.v = true;
		p.vt = t;
		W->all = 0;
		return;
	}
	int i = p.i + 1;
	while (i < W_N && strcmp(kStage[i].name, name))
		i++;
	snprintf(p.name, sizeof(p.name), "%s", name);
	p.ts = t;
	W->all = 0;
	if (i == W_N)
	{
		//another round of what was there before : half of the way to the code
		double c = 0;
		for (i = 0; i < W_CODE; i++)
			c += kStage[i].w;
		p.lo = p.at;
		p.hi = std::max(p.at, (p.at + c) / 2);
		return;
	}
	p.i = i;
	p.lo = 0;
	for (int j = 0; j < i; j++)
		p.lo += kStage[j].w;
	p.hi = p.lo + kStage[i].w;
	//(the first ones are too short to go by)
	if (p.lo > 10)
		p.k = (t - p.t0 - p.vs) / p.lo;
}
static void tell(wpos& p)
{
	const double t = now();
	const u32 all = __atomic_load_n(&W->all, __ATOMIC_RELAXED), n = __atomic_load_n(&W->n, __ATOMIC_RELAXED);
	const u32 types = __atomic_load_n(&W->types, __ATOMIC_RELAXED);
	double vr = 0;//the vertex kernels' rest
	if (p.v)
	{
		p.vs = t - p.vt;
		if (n > p.vn)
		{
			p.vn = n;
			p.v1 = p.vs / n;
		}
		vr = std::max(p.v1 * types - p.vs, types > p.vn ? p.v1 * (types - p.vn - 1) : 0.0);
	}
	else if (!p.vdone)
		vr = p.v1 * types;
	const double w = p.hi - p.lo;
	const double t1 = t - p.t0 - p.vs;//all but them
	const double f = all ? (double)n / all : w > 0 ? soft((t - p.ts) / (w * p.k))
	                                               : 0;
	p.at = std::max(p.at, p.v ? p.lo : p.lo + w * std::min(f, 1.0));
	if (!p.v && all && p.at > 10)
		p.k = t1 / p.at;
	//(a stage that takes longer than it should , some programs' first : the rest does too , nobody knows how much)
	const double k = !p.v && !all && w > 0 && t - p.ts > w * p.k ? sqrt(p.k * t1 / p.at) : p.k;
	p.pct = std::max(p.pct, std::min(100 * (p.at * p.k + p.vs) / (p.sum * p.k + p.vs + vr), 99.9));
	printf("aot-progress: %.1f %.0f %.0f %s\n", p.pct, t - p.t0, (p.sum - p.at) * std::max(k, p.k) + vr, p.name);
	fflush(stdout);
}

//---- the process ----
static volatile sig_atomic_t sig_;
static void on_sig(int s)
{
	sig_ = s;
}
//what process pid has left in dir
static void sweep(const char* dir, int pid)
{
	char end[32];
	const int l = snprintf(end, sizeof(end), ".%d.tmp", pid);
	DIR* d = opendir(dir);
	while (const dirent* e = d ? readdir(d) : 0)
	{
		const size_t n = strlen(e->d_name);
		char p[4400];
		if (n <= (size_t)l || strcmp(e->d_name + n - (size_t)l, end))
			continue;
		snprintf(p, sizeof(p), "%s/%s", dir, e->d_name);
		remove(p);
	}
	if (d)
		closedir(d);
}
struct wline
{
	char b[1024];
	u32 n;
	bool mem;//it says that there was no memory
};
static void line(wline& l, wpos& p)
{
	l.b[l.n] = 0;
	l.n = 0;
	printf("%s\n", l.b);
	if (const char* s = strstr(l.b, " s  "); s && !strncmp(l.b, "aot: ", 5) && strspn(l.b + 5, " .0123456789") == (size_t)(s - l.b - 5) + 1)
		stage(p, s + 4);
	//(types.h verify of a pointer , c++)
	l.mem |= (!strncmp(l.b, "Verify Failed", 13) && strstr(l.b, " != 0")) || strstr(l.b, "bad_alloc");
}

int aot_watch(const aot_args& a)
{
	char err[512];
	aot_id id;
	if (!aot_identify(a.dol, a.disc, id, err, sizeof(err)))
	{
		printf("aot: %s\n", err);
		return AOX_IMAGE;
	}
	//(files are 5 to 7 times the program)
	struct statvfs v;
	const u64 need = 8 * (u64)id.bytes + (1 << 20);
	if (statvfs(a.build, &v))
	{
		printf("aot: can't write to %s : %s\n", a.build, strerror(errno));
		return AOX_WRITE;
	}
	if ((u64)v.f_bavail * v.f_frsize < need)
	{
		printf("aot: no space : %s has %.1f mb , the file may take %.1f\n", a.build, (double)((u64)v.f_bavail * v.f_frsize) / 1e6, (double)need / 1e6);
		return AOX_WRITE;
	}
	int fd[2];
	void* const m = mmap(0, sizeof(wdid), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
	if (m == MAP_FAILED || pipe(fd))
	{
		printf("aot: %s\n", strerror(errno));
		return AOX_MEMORY;
	}
	W = (wdid*)m;
	struct sigaction sa, old[3];
	static const int kSig[3] = { SIGINT, SIGTERM, SIGHUP };
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_sig;
	for (u32 i = 0; i < 3; i++)
		sigaction(kSig[i], &sa, &old[i]);
	signal(SIGPIPE, SIG_IGN);//who listens is gone : the write says so
	fflush(stdout);
	const pid_t me = getpid(), pid = fork();
	if (pid < 0)
	{
		printf("aot: no process for it : %s\n", strerror(errno));
		return AOX_MEMORY;
	}
	if (!pid)
	{
		for (u32 i = 0; i < 3; i++)
			sigaction(kSig[i], &old[i], 0);
		signal(SIGPIPE, SIG_DFL);
#ifdef __linux__
		prctl(PR_SET_PDEATHSIG, SIGKILL);
		//no memory : this one goes , before the program that started it
		if (const int o = open("/proc/self/oom_score_adj", O_WRONLY | O_CLOEXEC); o >= 0)
		{
			if (write(o, "1000", 4) != 4)
				errno = 0;
			close(o);
		}
#endif
		if (getppid() != me)
			_exit(AOX_CRASH);
		dup2(fd[1], 1);
		dup2(fd[1], 2);
		close(fd[0]);
		close(fd[1]);
		setvbuf(stdout, 0, _IOLBF, 1024);
		const int rv = aot_main(a);
		fflush(stdout);
		_exit(rv);
	}
	close(fd[1]);
	wpos p;
	memset((void*)&p, 0, sizeof(p));
	for (u32 i = 0; i < W_N; i++)
		p.sum += kStage[i].w;
	p.i = -1;
	p.v1 = W_VERT;
	p.t0 = p.ts = now();
#if defined(__arm__)
	p.k = (double)id.bytes / W_DOL;
#else
	p.k = (double)id.bytes / W_DOL / 23;
#endif
	snprintf(p.name, sizeof(p.name), "start");
	static wline l;
	double next = p.t0;
	bool lost = false;
	for (;;)
	{
		if (const double t = now(); t >= next)
		{
			tell(p);
			next = t + 1;
		}
		lost = lost || ferror(stdout);
		if (sig_ || lost)
			break;
		pollfd q = { fd[0], POLLIN, 0 };
		if (poll(&q, 1, 200) <= 0)
			continue;
		char b[4096];
		const ssize_t n = read(fd[0], b, sizeof(b));
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			break;
		for (ssize_t i = 0; i < n; i++)
			if (b[i] == '\n' || l.n == sizeof(l.b) - 1)
			{
				line(l, p);
				if (b[i] != '\n')
					l.b[l.n++] = b[i];
			}
			else
				l.b[l.n++] = b[i];
		fflush(stdout);
	}
	const int sig = sig_;
	if (sig || lost)
		kill(pid, SIGKILL);
	int st = 0;
	rusage u;
	memset(&u, 0, sizeof(u));
	while (wait4(pid, &st, 0, &u) < 0 && errno == EINTR)
		if (sig_)
			kill(pid, SIGKILL);
	if (l.n)
		line(l, p);
	close(fd[0]);
	const bool done = WIFEXITED(st) && (WEXITSTATUS(st) == AOX_OK || WEXITSTATUS(st) == AOX_LEFT);
	if (!done)
		sweep(a.build, pid);
	for (u32 i = 0; i < 3; i++)
		sigaction(kSig[i], &old[i], 0);
	int rv;
	if (WIFEXITED(st))
		rv = WEXITSTATUS(st);
	else if (sig_ || lost)
	{
		printf("aot: stopped by a signal\n");
		rv = 128 + (sig_ ? (int)sig_ : SIGPIPE);
	}
	else if (WTERMSIG(st) == SIGKILL || l.mem)
	{
		printf("aot: stopped : not enough memory (it had %.0f mb)\n", (double)u.ru_maxrss / 1024);
		rv = AOX_MEMORY;
	}
	else
	{
		printf("aot: stopped : it died of signal %d\n", WTERMSIG(st));
		rv = AOX_CRASH;
	}
	if (done)
		printf("aot-progress: 100.0 %.0f 0 done\n", now() - p.t0);
	fflush(stdout);
	munmap(m, sizeof(wdid));
	W = 0;
	return rv;
}
