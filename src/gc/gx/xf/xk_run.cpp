//the table of the vertex kernels , their maker and their memory (xk.h)
#include "xk.h"
#include "xk_poll.h"
#include "platform/plat.h"
#ifdef __linux__
#include <sys/mman.h>
#ifndef __arm__
#include <ucontext.h>
#include <signal.h>
#endif
#endif
#ifdef __SANITIZE_THREAD__
#include <sanitizer/tsan_interface.h>
#endif

u8 xk_mode;
xk_make_fn* xk_by;
u32 xk_todo;
u8* xk_stk;

bool xk_mode_by(const char* v)
{
	static const char* const n[] = { "off", "on", "sync" };
	for (u8 i = 0; i <= XKM_SYNC; i++)
		if (!strcmp(v, n[i]))
		{
			xk_mode = i;
			return true;
		}
	return false;
}

#define XK_TAB 512//places , a power of 2
static struct
{
	bool on;
	xk_ent* e;
	u16 tab[XK_TAB];//an entry's number + 1 (the gx thread's)
	u32 n;//entries (__atomic , release : its key is there)
	u32 n0;//.. from the file , the first ones
	u32 full;//new types there was no room for
	//the maker's
	u8* code;
	u32 at;
	xk_mem* m;
} T;

//---- the code
//rwx as the jit's own (rt_tcb.cpp) : the gx thread runs the kernels that are there while the next one is written
static u8* code_new()
{
#ifdef __linux__
	void* p = mmap(0, XK_CODE, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	return p == MAP_FAILED ? 0 : (u8*)p;
#else
	return 0;
#endif
}
static void code_free(u8* p)
{
#ifdef __linux__
	if (p)
		munmap(p, XK_CODE);
#endif
}

//---- the maker's stack and the way there and back
//its registers and where it goes on are on its stack while it doesn't run , the ones of who runs it on his
#ifdef __arm__
struct xk_ctx
{
	void* sp;
};
//what a function has to keep (aapcs) : r4 - r11 , d8 - d15 , the fpscr (each thread's own modes) . r12 and 10 words : sp stays 8 aligned .
//(not in a function of c++ : gcc would look at what that one changes)
extern "C" void xk_ctx_go(xk_ctx* from, const xk_ctx* to);
asm(".pushsection .text\n"
    ".balign 32\n"
    ".arm\n"
    ".type xk_ctx_go , %function\n"
    "xk_ctx_go:\n"
    "vmrs r12 , fpscr\n"
    "push {r4 - r12 , lr}\n"
    "vpush {d8 - d15}\n"
    "str sp , [r0]\n"
    "ldr sp , [r1]\n"
    "vpop {d8 - d15}\n"
    "pop {r4 - r12 , lr}\n"
    "vmsr fpscr , r12\n"
    "bx lr\n"
    ".size xk_ctx_go , . - xk_ctx_go\n"
    ".popsection");
#define ctx_go xk_ctx_go
static void ctx_new(xk_ctx* c, u8* stk, u32 n, void (*fn)())
{
	u32* p = (u32*)(void*)(stk + n) - 26;
	memset(p, 0, 26 * 4);
	p[25] = (u32)(uintptr_t)fn;
	c->sp = p;
}
#elif defined(__linux__)
typedef ucontext_t xk_ctx;
static void ctx_go(xk_ctx* from, xk_ctx* to)
{
	//(it would bring the signals of the thread it was on before)
	pthread_sigmask(SIG_SETMASK, 0, &to->uc_sigmask);
	swapcontext(from, to);
}
static void ctx_new(xk_ctx* c, u8* stk, u32 n, void (*fn)())
{
	getcontext(c);
	c->uc_stack.ss_sp = stk;
	c->uc_stack.ss_size = n;
	c->uc_link = 0;
	makecontext(c, fn, 0);
}
#else
//(no memory for code either : code_new)
struct xk_ctx
{
};
static void ctx_go(xk_ctx*, xk_ctx*)
{
}
static void ctx_new(xk_ctx*, u8*, u32, void (*)())
{
}
#endif

//own : who runs it , 1 (exchange w/ acquire , 0 w/ release) : the rest and all that is on the stack , the code and T.m are his . it stops on one
//core and goes on on the other
static struct
{
	alignas(64) u32 own;
	xk_wait_fn* w;//who runs it now : does he still wait
	void* p;
	u32 n;//all entries before it are done
	u64 t0, us;//when this piece (or type) began , what the pieces of the type before it took
	u64 all;//us of all pieces (__atomic)
	xk_ctx me, back;
#ifdef __SANITIZE_THREAD__
	void *fme, *fback;
#endif
} M;
static u64 field_all;//M.all at the last xk_field , that thread's
static bool take()
{
	return !__atomic_exchange_n(&M.own, 1, __ATOMIC_ACQUIRE);
}
static void give()
{
	__atomic_store_n(&M.own, 0, __ATOMIC_RELEASE);
}
//who runs it is back soon
static void take_wait()
{
	for (const u64 t = plat_time_us(); !take(); plat_thread_yield())
		if (plat_time_us() - t > 10000000)
			xk_die(0, "their maker isn't given back");
}

//below the stack : a function's frame at most , nobody writes there (it stops the process) . above it : at a stop there has to be that much left
#define XK_GUARD (64 << 10)
static void maker();
static bool maker_new()
{
	u8* const p = (u8*)plat_page_alloc(XK_GUARD + XK_STACK);
	if (!p || !plat_page_protect(p, XK_GUARD, false))
		return false;
	//(all of it is there : no page faults later)
	memset(p + XK_GUARD, 0, XK_STACK);
	take_wait();
	M.n = 0;
	M.us = M.t0 = M.all = 0;
	ctx_new(&M.me, p + XK_GUARD, XK_STACK, maker);
#ifdef __SANITIZE_THREAD__
	M.fme = __tsan_create_fiber(0);
#endif
	field_all = 0;
	__atomic_store_n(&xk_stk, p + XK_GUARD, __ATOMIC_RELAXED);
	give();
	return true;
}
//what it was at is dropped w/ its stack , it holds nothing
static void maker_free()
{
	if (!xk_stk)
		return;
	take_wait();
#ifdef __SANITIZE_THREAD__
	__tsan_destroy_fiber(M.fme);
#endif
	plat_page_free(xk_stk - XK_GUARD, XK_GUARD + XK_STACK);
	__atomic_store_n(&xk_stk, (u8*)0, __ATOMIC_RELAXED);
	__atomic_store_n(&xk_todo, 0, __ATOMIC_RELAXED);
	give();
}
static void leave()
{
#ifdef __SANITIZE_THREAD__
	__tsan_switch_to_fiber(M.fback, 0);
#endif
	ctx_go(&M.me, &M.back);
}

__attribute__((noinline)) void xk_yield()
{
	const uintptr_t at = (uintptr_t)__builtin_frame_address(0) - (uintptr_t)xk_stk;
	if (at >= XK_STACK)
		return;
	if (at < XK_GUARD)
		xk_die(0, "their maker's stack is full , %u of %u bytes left", (u32)at, XK_STACK);
	if (!M.w(M.p))
		leave();
}
bool xk_idle(xk_wait_fn* w, void* p)
{
	if (!xk_work() || !take())
		return false;
	//(the end came between the two)
	if (!xk_stk)
	{
		give();
		return false;
	}
	const u64 t = plat_time_us();
	M.t0 = t;
	M.w = w;
	M.p = p;
#ifdef __SANITIZE_THREAD__
	M.fback = __tsan_get_current_fiber();
	__tsan_switch_to_fiber(M.fme, 0);
#endif
	ctx_go(&M.back, &M.me);
	const u64 e = plat_time_us();
	M.us += e - M.t0;
	__atomic_store_n(&M.all, M.all + (e - t), __ATOMIC_RELAXED);
	give();
	return true;
}

//(the clock every 4 stops)
struct xk_until
{
	u64 t;
	u32 n;
};
static bool until(void* p)
{
	xk_until* const u = (xk_until*)p;
	return ++u->n & 3 || plat_time_us() < u->t;
}
void xk_field()
{
	const u64 a = __atomic_load_n(&M.all, __ATOMIC_RELAXED), d = a - field_all;
	field_all = a;
	if (d >= XK_SHARE || !xk_work())
		return;
	xk_until u = { plat_time_us() + XK_SHARE - d, 0 };
	xk_idle(until, &u);
	field_all = __atomic_load_n(&M.all, __ATOMIC_RELAXED);
}

//---- the making
u32 xk_pc_size(u32 k)
{
	static const u8 w[XKC_N] = { 12, 4, 2, 2, 2, 2, 2, 10, 2, 2, 4, 4, 4, 4, 4, 4, 8, 12, 8, 12, 2, 2, 4, 2 };
	return w[k] * 4u;
}
bool xk_make(xk_ent* e, cbuf& c)
{
	return xk_make_as(e, c, &xk_par_run, T.m);
}
static void make(xk_ent* e)
{
	M.us = 0;
	M.t0 = plat_time_us();
	cbuf c;
	u8 st = XKS_CANT;
	if (XK_CODE - T.at < XK_ROOM)
		e->why = "no room for its code";
	else
	{
		cb_init(c, T.code + T.at, XK_ROOM, (u64)(uintptr_t)(T.code + T.at));
		if ((xk_by ? xk_by : xk_make)(e, c))
		{
			char b[XK_NAME];
			bool ok = !c.oflow && c.len && e->np <= XK_PCS && e->kb <= XK_KB;
			for (u32 i = 0; i < e->np && ok; i++)
				ok = e->pc[i].k < XKC_N && !(e->pc[i].ofs & 7) && e->pc[i].ofs + xk_pc_size(e->pc[i].k) <= e->kb;
			if (!ok)
				xk_die(0, "%s : %u bytes of code , %u constants in %u bytes", xk_name(&e->key, b), c.len, e->np, e->kb);
			e->bytes = c.len;
			T.at += (c.len + 63) & ~63u;
			//(by address : both cores' , whoever wrote them)
			for (u32 i = 0; i < c.len; i += 512)
			{
				xk_poll();
				__builtin___clear_cache((char*)c.p + i, (char*)c.p + (c.len - i < 512 ? c.len : i + 512));
			}
			__atomic_store_n(&e->fn, (xk_fn*)(void*)c.p, __ATOMIC_RELEASE);
			st = XKS_OK;
		}
	}
	e->us = (u32)(M.us + plat_time_us() - M.t0);
	__atomic_store_n(&e->st, st, __ATOMIC_RELEASE);
}
//the one w/ the most vertices drawn w/o it so far , 0 : none waits . (the count is the gx thread's , a hint here)
static xk_ent* next()
{
	const u32 n = __atomic_load_n(&T.n, __ATOMIC_ACQUIRE);
	while (M.n < n && T.e[M.n].st != XKS_WAIT)
		M.n++;
	xk_ent* e = 0;
	u32 m = 0;
	for (u32 i = M.n; i < n; i++)
	{
		if (!(i & 7))
			xk_poll();
		xk_ent* const x = &T.e[i];
		if (x->st != XKS_WAIT)
			continue;
		const u32 v = __atomic_load_n((const u32*)(const void*)&x->vtx[1] + HOST_BIG_ENDIAN, __ATOMIC_RELAXED);
		if (!e || v > m)
			e = x, m = v;
	}
	return e;
}
static void maker()
{
	for (;;)
		if (xk_ent* const e = next())
		{
			make(e);
			__atomic_fetch_sub(&xk_todo, 1, __ATOMIC_RELAXED);
		}
		else
			leave();
}

//---- the file's
static const u8* vf;
static u32 vfn;
void xk_file_use(const u8* p, u32 n)
{
	vf = p;
	vfn = n;
}
static void put_tab(const xk_key* k, u32 n);
static bool file_in()
{
	char e[256];
	if (!vf)
		return true;
	if (!xk_file_check(vf, vfn, e, sizeof(e)))
	{
		printf("gx: vertex kernels : the file's : %s\n", e);
		return false;
	}
	const xkf_head* h = (const xkf_head*)vf;
	for (u32 i = 0; i < h->n; i++)
	{
		xk_ent* t = &T.e[i];
		const u8* c = xk_file_get(vf, i, t);
		if (t->st == XKS_OK)
		{
			memcpy(T.code + T.at, c, t->bytes);
			t->fn = (xk_fn*)(void*)(T.code + T.at);
			T.at += (t->bytes + 63) & ~63u;
		}
		put_tab(&t->key, i);
	}
	T.n = h->n;
	__builtin___clear_cache((char*)T.code, (char*)T.code + T.at);
	return true;
}

//---- the gx thread's side
bool xk_init()
{
	T.on = false;
	if (xk_mode == XKM_OFF)
		return true;
	T.code = code_new();
	if (!T.code)
	{
		printf("gx: vertex kernels : no memory that code can run from , off\n");
		xk_mode = XKM_OFF;
		return true;
	}
	//(no page faults later . before the file's are in it)
	memset(T.code, 0, XK_CODE);
	T.e = (xk_ent*)plat_page_alloc(XK_ENTS * sizeof(xk_ent));
	if (T.e)
		memset((void*)T.e, 0, XK_ENTS * sizeof(xk_ent));
	T.m = xk_mem_new();
	memset(T.tab, 0, sizeof(T.tab));
	T.n = T.full = T.at = 0;
	if (!T.e || !T.m)
	{
		printf("gx: vertex kernels : no memory\n");
		return false;
	}
	if (!file_in())
		return false;
	T.n0 = T.n;
	if (xk_mode == XKM_ON && !maker_new())
	{
		printf("gx: vertex kernels : no memory for their maker's stack\n");
		return false;
	}
	T.on = true;
	return true;
}

void xk_term()
{
	maker_free();
	if (T.on)
		xk_log();
	code_free(T.code);
	if (T.e)
		plat_page_free(T.e, XK_ENTS * sizeof(xk_ent));
	xk_mem_free(T.m);
	T.code = 0;
	T.e = 0;
	T.m = 0;
	T.n = T.n0 = 0;
	T.on = false;
}

//key's place , or the free one it would have
static u32 find(const xk_key* k)
{
	u32 w[sizeof(xk_key) / 4], h = 0;
	static_assert(sizeof(xk_key) % 4 == 0, "");
	memcpy(w, k, sizeof(w));
	for (u32 i = 0; i < sizeof(w) / 4; i++)
		h = (h << 5 | h >> 27) + w[i] * 0x9E3779B1u;
	h ^= h >> 15;
	u32 i = h % XK_TAB;
	while (T.tab[i] && memcmp(&T.e[T.tab[i] - 1].key, k, sizeof(*k)))
		i = (i + 1) % XK_TAB;
	return i;
}
static void put_tab(const xk_key* k, u32 n)
{
	T.tab[find(k)] = (u16)(n + 1);
}
xk_ent* xk_get(const xk_key* k)
{
	if (!T.on)
		return 0;
	const u32 i = find(k);
	if (T.tab[i])
		return &T.e[T.tab[i] - 1];
	if (T.n == XK_ENTS)
	{
		T.full++;
		return 0;
	}
	xk_ent* e = &T.e[T.n];
	e->key = *k;
	T.tab[i] = (u16)(T.n + 1);
	if (xk_mode == XKM_SYNC)
	{
		T.n++;
		make(e);
		return e;
	}
	__atomic_store_n(&T.n, T.n + 1, __ATOMIC_RELEASE);
	__atomic_fetch_add(&xk_todo, 1, __ATOMIC_RELEASE);
	return e;
}

void xk_log()
{
	u32 ok = 0, cant = 0, by = 0, f = 0, used = 0;
	u64 us = 0, v[2] = {}, vf0 = 0;
	for (u32 i = 0; i < T.n; i++)
	{
		const xk_ent* e = &T.e[i];
		cant += e->st == XKS_CANT;
		v[0] += e->vtx[0];
		v[1] += e->vtx[1];
		if (e->file)
		{
			f++;
			used += (e->vtx[0] | e->vtx[1]) != 0;
			vf0 += e->vtx[0];
			continue;
		}
		ok += e->st == XKS_OK;
		us += e->st == XKS_OK ? e->us : 0;
		by += e->st == XKS_OK ? e->bytes : 0;
	}
	if (!T.n)
		return;
	u32 wait = 0;
	for (u32 i = 0; i < T.n; i++)
		wait += T.e[i].st == XKS_WAIT;
	printf("gx: vertex kernels : %u types , %u of the file (%u drawn) , %u made (%.1f ms each , %u bytes in all) , %u can't be yet , %u not done ; vertices %llu through them (%llu through the file's) , %llu of these types not\n", T.n, f, used, ok, ok ? (f64)us / 1000 / ok : 0, by, cant, wait, (unsigned long long)v[0], (unsigned long long)vf0, (unsigned long long)v[1]);
	if (T.full)
		printf("gx: vertex kernels : no room in the table , %u times\n", T.full);
	char b[XK_NAME];
	for (u32 i = 0; i < T.n; i++)
	{
		const xk_ent* e = &T.e[i];
		xk_name(&e->key, b);
		if (e->file && !(e->vtx[0] | e->vtx[1]))
			continue;
		if (e->st == XKS_OK && e->file)
			printf("gx:   the file's , %u bytes , %u insns , %.1f cycles , %llu vertices , %llu not : %s\n", e->bytes, e->r.ins, (f64)e->r.cyc / 10, (unsigned long long)e->vtx[0], (unsigned long long)e->vtx[1], b);
		else if (e->st == XKS_OK)
			printf("gx:   made , %.1f ms , %u bytes , %u insns , %.1f cycles , %llu vertices , %llu not : %s\n", (f64)e->us / 1000, e->bytes, e->r.ins, (f64)e->r.cyc / 10, (unsigned long long)e->vtx[0], (unsigned long long)e->vtx[1], b);
		else
			printf("gx:   %s , %llu vertices : %s\n", e->st == XKS_CANT ? e->why : "not done", (unsigned long long)e->vtx[1], b);
	}
#if NGC_AOT_RUN
	//(the ones it didn't get to are wanted too)
	if (!(ok + wait))
		return;
	printf("gx: vertex kernels : the types the file doesn't have , as lines for the game's aotconfig (docs/dynarec/AOT.md) :\n");
	for (u32 i = 0; i < T.n; i++)
		if (T.e[i].st != XKS_CANT && !T.e[i].file)
			printf("vertex %s\n", xk_name(&T.e[i].key, b));
	if (T.n - cant > XKF_TYPES)
		printf("gx: vertex kernels : a config takes %u types at most , w/ the file's these are %u : leave out the ones w/ the fewest vertices\n", XKF_TYPES, T.n - cant);
#endif
}
