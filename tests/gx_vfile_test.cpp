//vertex types as text (gx/xf/xk_name.cpp) and their kernels in a file (xk_file.cpp) , on any host
#include "unit.h"
#include "gc/gx/xf/xk.h"
#include "platform/plat.h"
#include <set>
#include <string>
#include <vector>

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d : %s\n",__FILE__,__LINE__,#c); } } while(0)

static u32 rs;
static u32 rn(u32 n)
{
	rs = rs * 1664525 + 1013904223;
	return (u32)((u64)(rs ^ rs >> 15) * n >> 32);
}
//any key there is : every field over all it can have
static xk_at any_at(bool clr, bool nrm)
{
	if (!rn(4))
		return {};
	const u8 m = (u8)(1 + rn(3)), c = (u8)(nrm && !rn(3) ? 9 : 1 + rn(3));
	if (clr)
		return { m, (u8)rn(6), 1, 0, (u8)rn(256) };
	return { m, (u8)rn(5), c, (u8)rn(32), (u8)rn(256) };
}
static xk_key any_key()
{
	xk_key k = {}, p;
	k.nc = (u8)rn(3);
	k.nt = (u8)rn(9);
	k.ncol = (u8)rn(3);
	k.qo = (u8)rn(2);
	k.ortho = (u8)rn(2);
	k.pm = (u8)rn(2);
	k.vb = (u8)((4 + (k.nc == 2 ? 2 : 0) + k.nt * 2 + (k.qo ? (k.nt + 1) & ~1 : 0)) * 4);
	k.pos = any_at(false, false);
	k.nrm = any_at(false, true);
	for (u32 i = 0; i < 2; i++)
	{
		k.clr[i] = any_at(true, false);
		xk_ch& c = k.ch[i];
		c.msrc = (u8)rn(4);
		c.lit = (u8)rn(4);
		if (!c.lit)
			continue;
		c.asrc = (u8)(rn(4) & c.lit);
		for (u32 j = 0; j < 2; j++)
			if (c.lit >> j & 1)
			{
				c.df[j] = (u8)rn(3);
				c.at[j] = (u8)rn(4);
			}
		for (u32 j = 0, n = rn(9); j < n; j++)
			c.l[j] = (u8)(c.lit == 3 ? 1 + rn(3) : c.lit);
		c.grey = c.l[0] && rn(2);
	}
	for (u32 i = 0; i < 8; i++)
		k.tex[i] = any_at(false, false);
	for (u32 i = 0; i < k.nt; i++)
	{
		xk_tg& t = k.tg[i];
		t.kind = (u8)rn(3);
		t.id = (u8)rn(2);
		t.q1 = (u8)rn(2);
		if (t.kind == XG_CLR)
			t.row = (u8)(32 + rn(2));
		if (t.kind != XG_REG)
			continue;
		t.row = (u8)rn(14);
		t.in = (u8)rn(4);
		t.r3 = (u8)rn(2);
		t.post = (u8)rn(5);
		t.mofs = (u8)(t.in >= 2 ? rn(256) : 0);
	}
	if (rn(12))
		return k;
	xk_pos_key(&k, &p);
	return p;
}

static void t_names()
{
	rs = 1;
	std::set<std::string> keys, names;
	char b[XK_NAME], b2[XK_NAME];
	u32 most = 0, bits[sizeof(xk_key)] = {}, damaged = 0, other = 0, not_keys = 0;
	for (u32 i = 0; i < 200000; i++)
	{
		const xk_key k = any_key();
		xk_key q;
		const char* const w = xk_bad(&k);
		if (w)
		{
			CHECK(!w);
			continue;
		}
		xk_name(&k, b);
		const u32 l = (u32)strlen(b);
		most = l > most ? l : most;
		CHECK(!strpbrk(b, " \t#"));
		memset(&q, 0xA5, sizeof(q));
		CHECK(!xk_read(b, &q) && !memcmp(&q, &k, sizeof(k)));
		//as many texts as keys
		if (i < 60000)
		{
			keys.insert(std::string((const char*)&k, sizeof(k)));
			names.insert(b);
		}
		for (u32 j = 0; j < sizeof(k); j++)
			bits[j] |= ((const u8*)&k)[j];
		//any bit of it changed : no key , or another text
		q = k;
		((u8*)&q)[rn(sizeof(q))] ^= (u8)(1 << rn(8));
		xk_name(&q, b2);
		CHECK(strcmp(b, b2));
		if (xk_bad(&q))
		{
			not_keys++;
			CHECK(!strcmp(b2 + strlen(b2) - 2, ",?") && xk_read(b2, &q));
		}
		//damaged text : refused , or the key it is the name of now
		memcpy(b2, b, l + 1);
		const u32 a = rn(l);
		switch (rn(5))
		{
		case 0:
			b2[a] = (char)(33 + rn(94));
			break;
		case 1:
			b2[a] = 0;
			break;
		case 2:
			memmove(b2 + a, b2 + a + 1, l - a);
			break;
		case 3:
			memmove(b2 + a + 1, b2 + a, l - a + 1);
			break;
		default:
			b2[l] = b[a];
			b2[l + 1] = 0;
		}
		if (!strcmp(b, b2))
			continue;
		if (xk_read(b2, &q))
		{
			damaged++;
			continue;
		}
		other++;
		CHECK(memcmp(&q, &k, sizeof(k)) && !strcmp(xk_name(&q, b), b2));
	}
	CHECK(keys.size() == names.size());
	for (u32 j = 0; j < sizeof(xk_key); j++)
		if (!bits[j] && j != offsetof(xk_key, clr[0].fb) && j != offsetof(xk_key, clr[1].fb))
			fails++, printf("gx_vfile : byte %u of the key was never anything\n", j);
	static const char* const no[] = { "", "vb16", "pos,", "pos,p:1.4.3.0+0,q", "pos,p:1.4.3.0", "vb16,nt0,nc0/0,p:1.4.3.0+256", "vb16,nt0,nc0/0,p:1.4.3.00+0", "vb20,nt0,nc0/0,p:1.4.3.0+0",
	                                  "vb16,nt0,nc0/0,pm,ortho,p:1.4.3.0+0", "vb16,nt0,nc0/0,p:1.4.3.0+0,p:1.4.3.0+0", "vb16,nt0,nc0/0,p:1.4.3.0+0 ", "vb16,nt0,nc0/0,p:4.4.3.0+0", "vb16,nt0,nc0/0,L0.m3.on1.a2.d00.at00.l", "vb16,nt0,nc0/0,c2:1.5.1.0+0", "vb16,nt0,nc0/0,,p:1.4.3.0+0" };
	xk_key q;
	for (const char* s : no)
		if (!xk_read(s, &q))
			fails++, printf("gx_vfile : taken : %s\n", s);
	CHECK(!xk_read("vb16,nt0,nc0/0,p:1.4.3.0+0", &q) && !xk_read("pos,ortho,pm,p:3.4.2.0+1", &q) && q.kd == XKK_POS);
	printf("gx_vfile : %u keys , %u texts , the longest %u ; a bit changed : %u no keys ; damaged texts : %u refused , %u another's\n", (u32)keys.size(), (u32)names.size(), most, not_keys, damaged, other);
}

//types as homebrew has them , one there is no kernel for
static const char* const types[] = {
	"vb24,nt1,nc1/1,p:1.4.3.0+0,c0:1.5.1.0+20,t0:1.4.2.0+12,U0.m3,g0:2.5.0.p0.id.q1",
	"vb16,nt0,nc1/1,ortho,p:1.4.2.0+0,c0:1.5.1.0+8,U0.m3",
	"vb24,nt1,nc1/1,p:3.4.3.0+0,n:3.4.3.0+2,t0:3.4.2.0+4,L0.m0.on3.a0.grey.d22.at33.l3,g0:2.5.0.p0.id.q1",
	"vb24,nt1,nc1/1,p:1.4.3.0+0,n:3.4.3.0+12,t0:1.4.2.0+14,L0.m0.on1.a0.d20.at30.l111,g0:2.3.0.p0.q1",
	"vb32,nt1,nc1/1,q,pm,p:2.1.3.8+9,t0:1.1.2.7+1,U0.m0,g0:2.5.3.p1.r3.m1",
	"pos,p:1.4.3.0+0",
};
#define NT (sizeof(types) / sizeof(types[0]))
//(another one : another generator , order or encoder . the kernels' bits are the other tests' , this one is that every host makes the same file ; its header and records
//are in the host's order , a big endian one's has another)
#define VF_SUM 0xB3AE9B09
static void t_file()
{
	xk_key k[NT];
	for (u32 i = 0; i < NT; i++)
		CHECK(!xk_read(types[i], &k[i]));
	char err[1024];
	std::vector<u32> m(xk_file_cap(NT) / 4 + 1);
	u8* const p = (u8*)m.data();
	u32 said = 0;
	const u32 n = xk_file_make(
	k, NT, p, [](void* q, u32 i, const xk_ent* e) {
		printf("gx_vfile : %s , %u us , %u bytes , %.1f cycles : %s\n", e->st == XKS_OK ? "made" : e->why, e->us, e->bytes, e->r.cyc / 10.0, types[i]);
		++*(u32*)q;
	},
	&said, err, sizeof(err));
	CHECK(n && said == NT);
	if (!n)
		return;
	CHECK(xk_file_check(p, n, err, sizeof(err)));
	u32 sum = 2166136261u;
	for (u32 i = 0; i < n; i++)
		sum = (sum ^ p[i]) * 16777619;
	printf("gx_vfile : %u bytes , their sum %08X\n", n, sum);
	CHECK(HOST_BIG_ENDIAN || sum == VF_SUM);
	//in the table before anybody asks , the code as it was made
	const u8 mode = xk_mode;
	xk_make_fn* const by = xk_by;
	xk_term();
	xk_by = [](xk_ent*, cbuf&) { fails++; printf("gx_vfile : made again\n"); return false; };
	xk_file_use(p, n);
	//(w/ a maker : its memory's preparations leave them alone)
	for (u8 m : { XKM_SYNC, XKM_ON })
	{
		xk_mode = m;
		CHECK(xk_init());
		for (u32 i = 0; i < NT; i++)
		{
			xk_ent t;
			const u8* c = xk_file_get(p, i, &t);
			const xk_ent* e = xk_get(&k[i]);
			CHECK(e && e->file && e->st == (i != 3 ? XKS_OK : XKS_CANT));
			if (!e || !xk_ready(e))
				continue;
			CHECK(!((uintptr_t)e->fn & 63) && !memcmp((const void*)e->fn, c, t.bytes) && e->np == t.np && !memcmp(e->pc, t.pc, sizeof(t.pc)));
		}
		xk_term();
	}
	xk_by = by;
	//any bit changed is seen
	for (u32 i = 0; i < 4000; i++)
	{
		const u32 a = rn(i & 1 ? n - ((const xkf_head*)p)->code : n);
		const u8 was = p[a];
		p[a] ^= (u8)(1 << rn(8));
		if (xk_file_check(p, n, err, sizeof(err)))
			fails++, printf("gx_vfile : byte %u changed and nobody saw it\n", a);
		p[a] = was;
	}
	CHECK(xk_file_check(p, n, err, sizeof(err)) && !xk_file_check(p, n - 4, err, sizeof(err)));
	p[0] ^= 1;
	xk_file_use(p, n);
	CHECK(!xk_init());
	xk_term();
	p[0] ^= 1;
	xk_file_use(0, 0);
	xk_mode = mode;
	CHECK(xk_init());
}
//random types down to code , all of their bytes : a compiler that does the generator's calls in another order makes another sum
#define VR_SUM 0xA4C63FDB
static void t_bytes()
{
	static xk_ent e;
	static u8 b[XK_ROOM], b2[XK_ROOM];
	xk_mem* m = xk_mem_new();
	CHECK(m != 0);
	u32 sum = 2166136261u, made = 0, cant = 0;
	rs = 7;
	for (u32 i = 0; i < 1500; i++)
	{
		e.key = any_key();
		if (xk_cant(&e.key))
			continue;
		const qs_par p = { 2, 40, i + 1 };
		cbuf c;
		cb_init(c, b, sizeof(b), 0x10000000);
		if (!xk_make_as(&e, c, &p, m))
		{
			cant++;
			continue;
		}
		made++;
		for (u32 j = 0; j < c.len; j++)
			sum = (sum ^ b[j]) * 16777619;
		//.. for another place : the same
		if (made % 16)
			continue;
		cbuf d;
		cb_init(d, b2, sizeof(b2), 0x7F654300);
		CHECK(xk_make_as(&e, d, &p, m) && d.len == c.len && !memcmp(b, b2, c.len));
	}
	xk_mem_free(m);
	printf("gx_vfile : %u random types to code , %u can't be , their sum %08X\n", made, cant, sum);
	CHECK(made > 100 && sum == VR_SUM);
}
static int t_vfile()
{
	fails = 0;
	t_names();
	t_bytes();
	t_file();
	return fails;
}
UNIT_TEST(gx_vfile, t_vfile);
