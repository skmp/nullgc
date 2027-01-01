//the table of the vertex kernels and its maker (gx/xf/xk_run.cpp) , on any host : types from everywhere while two threads wait and draw ,
//off in the middle of one , a full table , a full code region : the kernels are jumps to a function here ; the generator's own , in pieces
//on two threads , the same bytes as in one go ; who comes first , a field's share , what a stop has to keep , a full stack . (a ThreadSanitizer
//build runs it too : ngc_unit gx_vrun)
#include "unit.h"
#include "gc/gx/xf/xk.h"
#include "gc/gx/xf/xk_poll.h"
#include "gc/gx/gx.h"
#include "platform/plat.h"
#if defined(__linux__) && !defined(__SANITIZE_THREAD__)
#include <sys/wait.h>
#include <unistd.h>
#define FORKS 1
#endif

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d : %s\n",__FILE__,__LINE__,#c); } } while(0)

static u32 rs = 1;
static u32 rn(u32 n)
{
	rs = rs * 1664525 + 1013904223;
	return (u32)((u64)(rs ^ rs >> 15) * n >> 32);
}
static xk_key key_of(u32 i)
{
	xk_key k = {};
	k.vb = 16;
	k.pos = { 1, 4, 3, 0, (u8)i };
	k.nrm.ofs = (u8)(i >> 8);
	return k;
}
static u32 num_of(const xk_key* k)
{
	return k->pos.ofs | (u32)k->nrm.ofs << 8;
}

static u32 calls;
static void kernel(const u8* const*, s32 n, const void*, const xk_out*)
{
	calls += (u32)n;
}
#if defined(__x86_64__) || defined(__arm__)
#define RUNS 1
#else
#define RUNS 0
#endif
static u32 slow, big;//stops of the maker in a kernel , bytes
static u32 stops;//so far
static u32 order[16], norder;
static bool maker(xk_ent* e, cbuf& c)
{
	const u32 i = num_of(&e->key);
	if (norder < 16)
		order[norder++] = i;
	for (u32 k = 0, n = slow ? i * 37 % slow : 0; k < n; k++)
	{
		for (u32 j = 0; j < 100; j++)
			plat_cpu_relax();
		stops++;
		xk_poll();
	}
	e->why = "every 5th";
	if (i % 5 == 4)
		return false;
	e->np = 1 + i % XK_PCS;
	for (u32 k = 0; k < e->np; k++)
		e->pc[k] = { XKC_K12, (u8)i, (u16)(k * 8) };
	e->kb = e->np * 8;
	e->r.ins = i;
	const u64 f = (u64)(uintptr_t)kernel;
#ifdef __arm__
	cb_u32(c, 0xE51FF004);//ldr pc , [pc , #-4]
	cb_u32(c, (u32)f);
#else
	cb_u16(c, 0x25FF);//jmp [rip]
	cb_u32(c, 0);
	cb_u64(c, f);
#endif
	while (c.len < big)
		cb_u32(c, 0);
	return true;
}
//all of a finished one is there
static void look(const xk_ent* e, u32 i)
{
	xk_fn* f = xk_ready(e);
	if (!f)
		return;
	CHECK(num_of(&e->key) == i && i % 5 != 4 && e->np == 1 + i % XK_PCS && e->kb == e->np * 8 && e->r.ins == i);
	for (u32 k = 0; k < e->np; k++)
		CHECK(e->pc[k].k == XKC_K12 && e->pc[k].i == (u8)i && e->pc[k].ofs == k * 8);
	if (RUNS)
	{
		const u32 c = calls;
		f(0, 4, 0, 0);
		CHECK(calls == c + 4);
	}
}
//a wait : n looks of the maker , over is over : nobody asks again
struct wait_t
{
	u32 n;
	bool over;
};
static bool waits(void* p)
{
	wait_t* w = (wait_t*)p;
	if (w->over)
		printf("FAIL : asked again after the end\n"), __atomic_fetch_add(&fails, 1, __ATOMIC_RELAXED);
	w->over = !w->n--;
	return !w->over;
}
static bool idle(u32 n)
{
	wait_t w = { n, false };
	return xk_idle(waits, &w);
}
static bool wait_all(xk_ent* const* e, u32 n)
{
	for (u32 t = 0; t < 200000; t++)
	{
		u32 w = 0;
		for (u32 i = 0; i < n; i++)
			w += xk_state(e[i]) == XKS_WAIT;
		if (!w)
			return true;
		if (!idle(1000))
			plat_thread_yield();
	}
	return false;
}
//the other thread : waits now and then , a field
static bool other_stop;
static u32 other_ran, other_n;//.. so far , this one's
static u32 other(void* p)
{
	u32 x = 12345, ran = 0;
	while (!__atomic_load_n(&other_stop, __ATOMIC_ACQUIRE))
	{
		x = x * 1664525 + 1013904223;
		if (xk_work())
			ran += idle(x >> 8 & 255);
		__atomic_store_n(&other_n, ran, __ATOMIC_RELAXED);
		if (!(x >> 28))
			xk_field();
		plat_thread_yield();
	}
	other_ran += ran;
	return 0;
}
static plat_thread* other_on()
{
	other_stop = false;
	other_n = 0;
	return plat_thread_create(other, 0);
}
static void other_off(plat_thread* t)
{
	__atomic_store_n(&other_stop, true, __ATOMIC_RELEASE);
	plat_thread_join(t);
}

static void t_threads()
{
	u32 early = 0, late = 0, mine = 0;
	other_ran = 0;
	//(a busy host may keep the other one off its cpu all that time)
	for (u32 r = 0; r < 12 || (r < 400 && !(mine && other_ran)); r++)
	{
		slow = r % 3 * 400;
		big = 0;
		CHECK(xk_init());
		plat_thread* const o = other_on();
		static xk_ent* e[XK_ENTS];
		memset(e, 0, sizeof(e));
		const u32 types = r == 3 ? XK_ENTS : 1 + rn(120), n = 2000 + rn(20000);
		for (u32 k = 0; k < n; k++)
		{
			//(new ones all the time , not only first)
			const u32 lim = types * (k + n / 8) / n + 1, i = rn(lim < types ? lim : types);
			const xk_key q = key_of(i);
			xk_ent* x = xk_get(&q);
			CHECK(x && (!e[i] || e[i] == x) && num_of(&x->key) == i);
			e[i] = x;
			if (!x)
				break;
			const bool on = xk_ready(x) != 0;
			(on ? early : late)++;
			look(x, i);
			__atomic_store_n((u32*)&x->vtx[!on], (u32)x->vtx[!on] + 4, __ATOMIC_RELAXED);
			if (xk_work() && !(k & 15))
				mine += idle(rn(100));
		}
		//every other time it's off w/ some of them not there yet
		if (r & 1)
		{
			u32 m = 0;
			for (u32 i = 0; i < types; i++)
				if (e[i])
				{
					xk_ent* t = e[i];
					e[i] = 0;
					e[m++] = t;
				}
			CHECK(wait_all(e, m));
			for (u32 i = 0; i < m; i++)
			{
				const u32 q = num_of(&e[i]->key);
				CHECK((xk_ready(e[i]) != 0) == (q % 5 != 4));
				look(e[i], q);
			}
		}
		other_off(o);
		xk_term();
		const xk_key q = key_of(0);
		CHECK(!xk_get(&q));
	}
	printf("gx_vrun : %u looks w/ a kernel there , %u w/o ; the maker ran %u times on this thread , %u on the other\n", early, late, mine, other_ran);
	CHECK(early && late && mine && other_ran);
}

//the generator's own : in pieces of any length , on both threads , against one go
static const char* const names[] = {
	"vb24,nt1,nc1/1,p:1.4.3.0+0,c0:1.5.1.0+20,t0:1.4.2.0+12,U0.m3,g0:2.5.0.p0.id.q1",
	"vb24,nt1,nc1/1,p:3.4.3.0+0,n:3.4.3.0+2,t0:3.4.2.0+4,L0.m0.on3.a0.grey.d22.at33.l3,g0:2.5.0.p0.id.q1",
	"vb24,nt1,nc1/1,p:3.3.3.8+0,n:3.1.3.6+2,c0:3.5.1.0+4,t0:3.3.2.10+6,L0.m3.on1.a0.grey.d20.at30.l111,g0:2.5.0.p0.id.q1",
	"vb32,nt2,nc1/1,p:3.3.3.8+0,n:3.1.3.6+2,c0:3.5.1.0+4,t0:3.3.2.10+6,L0.m1.on1.a0.d20.at30.l11,g0:2.5.0.p0.id.q1,g1:2.0.1.p0.q1",
	"vb32,nt1,nc1/1,q,pm,p:2.1.3.8+9,t0:1.1.2.7+1,U0.m0,g0:2.5.3.p1.r3.m1",
	"vb16,nt0,nc1/1,ortho,p:1.3.2.0+0,c0:1.5.1.0+4,U0.m3"
};
#define NAMES (sizeof(names) / sizeof(names[0]))
static void t_same()
{
#ifdef __SANITIZE_THREAD__
	const u32 var = 1;
#else
	const u32 var = 3;
#endif
	xk_mem* const m = xk_mem_new();
	xk_ent* const a = (xk_ent*)plat_page_alloc(NAMES * var * sizeof(xk_ent));
	u8* const code = (u8*)plat_page_alloc(NAMES * var * XK_ROOM);
	for (u32 i = 0; i < NAMES * var; i++)
	{
		const char* const w = xk_read(names[i % NAMES], &a[i].key);
		if (w)
			printf("FAIL %s : %s\n", names[i % NAMES], w);
		CHECK(!w);
		a[i].key.pos.ofs = (u8)(a[i].key.pos.ofs + i / NAMES * 64);
		cbuf c;
		cb_init(c, code + i * XK_ROOM, XK_ROOM, 0);
		CHECK(xk_make_as(&a[i], c, &xk_par_run, m));
		a[i].bytes = c.len;
	}
	xk_mode = XKM_ON;
	xk_by = 0;
	CHECK(xk_init());
	plat_thread* const o = other_on();
	xk_ent* e[NAMES * 3];
	u32 n = 0, mine = 0;
	other_ran = 0;
	//(they come one after the other , the last one once both had a turn)
	for (u32 k = 0; k < 4000000; k++)
	{
		if (n < NAMES * var && !(k & 7) && (n + 1 < NAMES * var || k > 3000000 || (mine && __atomic_load_n(&other_n, __ATOMIC_RELAXED))))
			e[n] = xk_get(&a[n].key), n++;
		if (xk_work())
		{
			//(once it had a turn the other one is to have one before all is made)
			if (!mine || k > 3000000 || __atomic_load_n(&other_n, __ATOMIC_RELAXED))
				mine += idle(rn(300));
		}
		else if (n == NAMES * var)
			break;
		plat_thread_yield();
	}
	other_off(o);
	for (u32 i = 0; i < n; i++)
	{
		xk_fn* const f = xk_ready(e[i]);
		CHECK(f && e[i]->bytes == a[i].bytes && e[i]->np == a[i].np && e[i]->kb == a[i].kb);
		CHECK(f && !memcmp((const void*)f, code + i * XK_ROOM, a[i].bytes) && !memcmp(e[i]->pc, a[i].pc, a[i].np * sizeof(xk_pc)));
	}
	u32 deep = 0;
	while (deep < XK_STACK && !xk_stk[deep])
		deep++;
	printf("gx_vrun : %u kernels in %u pieces here and %u on the other thread , the same bytes as in one ; %u bytes of the stack\n", n, mine, other_ran, XK_STACK - deep);
	CHECK(n == NAMES * var && mine && other_ran && XK_STACK - deep < XK_STACK / 2);
	xk_term();
	xk_mem_free(m);
	plat_page_free(a, NAMES * var * sizeof(xk_ent));
	plat_page_free(code, NAMES * var * XK_ROOM);
}

static void t_turns()
{
	xk_mode = XKM_ON;
	//nobody waits : the share a field alone
	xk_by = 0;
	CHECK(xk_init());
	xk_key k;
	CHECK(!xk_read(names[1], &k));
	const xk_ent* const x = xk_get(&k);
	u32 n = 0;
	for (; xk_state(x) == XKS_WAIT && n < 1000000; n++)
		xk_field();
	CHECK(xk_ready(x) && n > 2);
	printf("gx_vrun : %u fields for one , %.1f ms\n", n, x->us / 1000.0);
	xk_term();
	//less of it when they waited
	xk_by = maker;
	slow = 1u << 30;
	big = 0;
	CHECK(xk_init());
	k = key_of(100000 & 0xFFFF);
	xk_get(&k);
	xk_field();
	const u64 t = plat_time_us();
	while (plat_time_us() - t < 4 * XK_SHARE)
		idle(100);
	u32 s = stops;
	xk_field();
	CHECK(stops == s);
	xk_field();
	CHECK(stops > s);
	//the end , in the middle of it ; and again
	xk_term();
	slow = 0;
	CHECK(xk_init() && !xk_work());
	//the one w/ the most vertices first
	static const u32 v[6] = { 7, 900, 0, 31, 100000, 30 }, want[6] = { 4, 1, 3, 5, 0, 2 };
	for (u32 i = 0; i < 6; i++)
	{
		k = key_of(i);
		xk_get(&k)->vtx[1] = v[i];
	}
	norder = 0;
	CHECK(idle(~0u) && !xk_work() && norder == 6);
	for (u32 i = 0; i < 6; i++)
		CHECK(order[i] == want[i]);
	//nothing to do
	CHECK(!idle(1));
	xk_term();
}

//what a function has to keep , over a stop : by who waits , by the maker
#ifdef __arm__
//r4 - r6 , r8 - r10 , d8 - d15 , the fpscr's modes full of seed's , f(a , b) , bits : what isn't as it was
static u32 keeps(void (*f)(void*, void*), void* a, void* b, u32 seed)
{
	u32 in[24], out[24], old;
	for (u32 i = 0; i < 24; i++)
		in[i] = seed * (2 * i + 1);
	in[23] = seed & 0x01C00000;
	register u32 r0 asm("r0") = (u32)a;
	register u32 r1 asm("r1") = (u32)b;
	register u32 r2 asm("r2") = (u32)f;
	register u32 r3 asm("r3") = (u32)in;
	asm volatile("vmrs %[old] , fpscr\n"
	             "sub sp , sp , #8\n"
	             "str %[old] , [sp]\n"
	             "str %[out] , [sp , #4]\n"
	             "vldmia r3! , {d8 - d15}\n"
	             "ldmia r3! , {r4 - r6 , r8 - r10}\n"
	             "ldr r12 , [r3 , #4]\n"
	             "vmsr fpscr , r12\n"
	             "blx r2\n"
	             "vmrs r2 , fpscr\n"
	             "ldr r0 , [sp]\n"
	             "ldr r1 , [sp , #4]\n"
	             "add sp , sp , #8\n"
	             "vmsr fpscr , r0\n"
	             "vstmia r1! , {d8 - d15}\n"
	             "stmia r1! , {r4 - r6 , r8 - r10}\n"
	             "str r2 , [r1 , #4]\n"
	             : "+r"(r0), "+r"(r1), "+r"(r2), "+r"(r3), [old] "=&r"(old)
	             : [out] "r"(out)
	             : "r4", "r5", "r6", "r8", "r9", "r10", "r12", "lr", "cc", "memory", "d0", "d1", "d2", "d3", "d4", "d5", "d6", "d7", "d8", "d9", "d10", "d11", "d12", "d13", "d14", "d15",
	               "d16", "d17", "d18", "d19", "d20", "d21", "d22", "d23", "d24", "d25", "d26", "d27", "d28", "d29", "d30", "d31");
	u32 bad = 0;
	for (u32 i = 0; i < 22; i++)
		bad |= (in[i] != out[i]) << i;
	return bad | ((in[23] ^ out[23]) & 0x01C00000 ? 1u << 23 : 0);
}
static void k_poll(void*, void*)
{
	xk_poll();
}
static void k_idle(void* w, void* p)
{
	xk_idle((xk_wait_fn*)w, p);
}
static u32 kept, kept_n;
static bool k_maker(xk_ent* e, cbuf& c)
{
	for (u32 i = 0; i < 1000; i++, kept_n++)
		kept |= keeps(k_poll, 0, 0, 0x9E3779B1u * (i + 1));
	return maker(e, c);
}
static void t_keeps()
{
	xk_by = k_maker;
	CHECK(xk_init());
	const xk_key k = key_of(0);
	xk_get(&k);
	u32 bad = 0, n = 0;
	for (; xk_work(); n++)
	{
		wait_t w = { n % 5, false };
		bad |= keeps(k_idle, (void*)waits, &w, 0x85EBCA6Bu * (n + 1));
	}
	printf("gx_vrun : registers kept over %u waits , %u stops : %X %X\n", n, kept_n, bad, kept);
	CHECK(!bad && !kept && n > 100 && kept_n == 1000);
	xk_term();
}
#endif

//a maker that goes too deep : it says so , or stops at what is below the stack (w/o a stop on its way)
#if FORKS
static __attribute__((noinline)) u32 deep(u32 n, bool poll)
{
	volatile u8 b[4096];
	b[n & 4095] = (u8)n;
	if (poll)
		xk_poll();
	return n ? deep(n - 1, poll) + b[n & 4095] : 0;
}
static bool deep_maker(xk_ent* e, cbuf&)
{
	e->why = deep(1000, !num_of(&e->key)) ? "deep" : "not";
	return false;
}
static void t_stack()
{
	xk_by = deep_maker;
	for (u32 i = 0; i < 2; i++)
	{
		int fd[2];
		fflush(stdout);
		CHECK(!pipe(fd));
		const pid_t p = fork();
		if (!p)
		{
			dup2(fd[1], 1);
			const xk_key k = key_of(i);
			if (xk_init() && xk_get(&k))
				idle(~0u);
			_exit(0);
		}
		close(fd[1]);
		char b[2048];
		u32 n = 0;
		for (ssize_t r; n < sizeof(b) - 1 && (r = read(fd[0], b + n, sizeof(b) - 1 - n)) > 0;)
			n += (u32)r;
		b[n] = 0;
		close(fd[0]);
		int st = 0;
		CHECK(waitpid(p, &st, 0) == p && WIFSIGNALED(st));
		CHECK((strstr(b, "stack is full") != 0) == !i);
	}
}
#endif
static void t_full()
{
	//more types than the table has , the ones that are there stay
	slow = big = 0;
	CHECK(xk_init());
	static xk_ent* e[XK_ENTS + 9];
	for (u32 i = 0; i < XK_ENTS + 9; i++)
	{
		const xk_key q = key_of(i);
		e[i] = xk_get(&q);
		CHECK((e[i] != 0) == (i < XK_ENTS));
	}
	for (u32 i = 0; i < XK_ENTS; i++)
	{
		const xk_key q = key_of(i);
		CHECK(xk_get(&q) == e[i]);
	}
	CHECK(wait_all(e, XK_ENTS));
	xk_term();
	//more code than there is room for
	big = XK_ROOM - 64;
	xk_mode = XKM_SYNC;
	CHECK(xk_init());
	u32 no = 0;
	for (u32 i = 0; i < 200; i++)
	{
		const xk_key q = key_of(i);
		const xk_ent* x = xk_get(&q);
		CHECK(x && xk_state(x) != XKS_WAIT);
		look(x, i);
		no += i % 5 != 4 && !xk_ready(x);
	}
	CHECK(no > 0);
	xk_term();
	big = 0;
	//the generator's own : made , or a reason
	xk_by = 0;
	CHECK(xk_init());
	xk_key q = {};
	q.vb = 24;
	q.nc = q.nt = q.ncol = 1;
	q.pos = { 1, 4, 3, 0, 0 };
	q.clr[0] = { 1, 5, 1, 0, 12 };
	q.tex[0] = { 1, 4, 2, 0, 16 };
	q.ch[0].msrc = 3;
	q.tg[0] = { XG_REG, 5, 0, 0, 1, 0, 1, 0 };
	const xk_ent* x = xk_get(&q);
	CHECK(x && (xk_ready(x) ? xk_state(x) == XKS_OK : xk_state(x) == XKS_CANT && x->why));
	xk_term();
	xk_mode = XKM_OFF;
	CHECK(xk_init() && !xk_get(&q));
	xk_term();
}
static int t_vrun()
{
	fails = 0;
	const u8 m = xk_mode;
	xk_make_fn* const by = xk_by;
	//(the xf has one of its own when it's on ; the gx thread waits , it would make some of these)
	gx_stop();
	xk_term();
	xk_mode = XKM_ON;
	xk_by = maker;
	t_threads();
	t_full();
	t_same();
	t_turns();
#ifdef __arm__
	t_keeps();
#endif
#if FORKS
	t_stack();
#endif
	xk_mode = m;
	xk_by = by;
	CHECK(xk_init());
	gx_start();
	return fails;
}
UNIT_TEST(gx_vrun, t_vrun);
