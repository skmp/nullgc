//the aot file (gc/aot/aot_file.h , docs/dynarec/AOT-FILE.md 1 , 2) : what is written is what was linked , it is put in its place right ,
//and whatever isn't right in it is refused , never a crash : each section , each record . the name's search
//NGC_FI_N random changes w/ right checksums (NGC_FI_SEED)
#include "unit.h"
#if NGC_AOT_RUN
#include "gc/aot/aot_file.h"
#include "gc/aot/aot_run.h"
#include "gc/aot/aot_sha.h"
#include "gc/gc_config.h"
#include "gc/gx/xf/xk.h"
#include <string>
#include <vector>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d : %s\n",__FILE__,__LINE__,#c); } } while(0)

typedef std::vector<u8> bytes;
static std::string hex_of(const void* p, size_t n)
{
	u8 h[32];
	char t[65];
	aot_sha_of(p, n, h);
	aot_hex(h, 32, t);
	return t;
}
static std::string hash_of(const char* s)
{
	aot_text t;
	aot_text_make(t, s, (u32)strlen(s));
	const std::string r = t.hash;
	aot_text_free(t);
	return r;
}
static std::string text_of(const char* s)
{
	aot_text t;
	aot_text_make(t, s, (u32)strlen(s));
	const std::string r(t.p, t.n);
	aot_text_free(t);
	return r;
}
static void t_sums()
{
	//fips 180-4's examples , a million a , all lengths around a block in pieces
	CHECK(hex_of("", 0) == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
	CHECK(hex_of("abc", 3) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
	CHECK(hex_of("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", 56) == "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
	const std::string m(1000000, 'a');
	CHECK(hex_of(m.data(), m.size()) == "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
	for (u32 n = 50; n < 200; n++)
	{
		u8 h[32];
		char t[65];
		aot_sha s;
		aot_sha_init(s);
		for (u32 i = 0; i < n; i += 1 + i % 7)
			aot_sha_add(s, m.data(), std::min(1 + i % 7, n - i));
		aot_sha_end(s, h);
		aot_hex(h, 32, t);
		CHECK(hex_of(m.data(), n) == t);
	}
	CHECK(aot_crc(0, "123456789", 9) == 0xCBF43926);
	CHECK(aot_crc(aot_crc(0, "1234", 4), "56789", 5) == 0xCBF43926);
}
static void t_text()
{
	CHECK(hash_of("") == hex_of("", 0));
	CHECK(hash_of("# all of it\n\n  \t\n") == hex_of("", 0));
	CHECK(hash_of("  nopass cse # why\r\n\nleft 80003100") == hex_of("nopass cse\nleft 80003100\n", 25));
	CHECK(hash_of("nopass cse\n") != hash_of("nopass dse\n"));
	CHECK(text_of("a\tb\r\n\xE3#\x01\nlast") == "a b\n\\xe3#\\x01\nlast\n");
	//(as written it is what it was)
	CHECK(text_of(text_of("a\tb\r\n\xE3#\x01\nlast").c_str()) == text_of("a\tb\r\n\xE3#\x01\nlast"));
}
static void t_flt()
{
	//cut anywhere , too long a number
	const u8 b[] = { 0x81, 0x01, 0x03, 0x07, 0xF5, 9, 1, 2, 3, 4, AFL_MOVED };
	aot_fltr x = { 0x100, 0x80003100, 0, 0, 0, {}, false };
	const u8* p = b;
	CHECK(aot_flt_next(p, b + sizeof(b), x) && p == b + sizeof(b));
	CHECK(x.at == 0x100 + 4 * 129 && x.gpc == 0x80003100 - 8 && x.rem == -2 && x.pos == 5 && x.go == 9 && x.said == AFL_MOVED && x.ord[3] == 4);
	for (u32 n = 0; n < sizeof(b); n++)
	{
		p = b;
		CHECK(!aot_flt_next(p, b + n, x));
	}
	//(no such one)
	for (const u8 v : { (u8)0, (u8)(AFL_MOVED + 1) })
	{
		u8 q[sizeof(b)];
		memcpy(q, b, sizeof(b));
		q[sizeof(b) - 1] = v;
		p = q;
		CHECK(!aot_flt_next(p, q + sizeof(q), x));
	}
	const u8 l[] = { 0xFF, 0xFF, 0xFF, 0xFF, 0x10, 0, 0 };
	p = l;
	CHECK(!aot_flt_next(p, l + sizeof(l), x));
}

#if NGC_AOT
#include "aot_fuzz.h"
#include "gc/aot/aot_hsave.h"
#include "gc/aot/aot_a32_valid.h"
#include "gc/aot/aot_nat.h"
#include "gc/gc_context.h"
#include "gc/gekko/mtag.h"
#include "gc/jit/a32_regs.h"
#include "gc/jit/rt.h"

static u64 seed;
static u32 rn(u32 n)
{
	seed = seed * 6364136223846793005ull + 1442695040888963407ull;
	return (u32)(seed >> 33) % n;
}
static std::string dir;
static const u32 kCode = 4 << 20;
static u8* code;
static an_mod m;
static aot_id id;
static char flags[256];
static bytes vert;//the section VERT the next file gets
static std::vector<aot_leave> gone;
static bytes slurp(const std::string& path)
{
	bytes b;
	FILE* f = fopen(path.c_str(), "rb");
	for (int c; f && (c = fgetc(f)) != EOF;)
		b.push_back((u8)c);
	if (f)
		fclose(f);
	return b;
}
static void spit(const std::string& path, const bytes& b)
{
	FILE* f = fopen(path.c_str(), "wb");
	CHECK(f && fwrite(b.data(), 1, b.size(), f) == b.size());
	if (f)
		fclose(f);
}
static u32 get(const bytes& b, u32 o)
{
	return b[o] | b[o + 1] << 8 | b[o + 2] << 16 | (u32)b[o + 3] << 24;
}
static void put(bytes& b, u32 o, u32 v)
{
	for (u32 i = 0; i < 4; i++)
		b[o + i] = (u8)(v >> 8 * i);
}
static u32 text_at(const bytes& b, const char* k)
{
	const std::string t(b.begin(), b.begin() + std::min<size_t>(b.size(), 65536));
	const size_t i = t.find(std::string("\n") + k + ": ");
	CHECK(i != std::string::npos);
	return (u32)(i + strlen(k) + 3);
}
static u32 bin(const bytes& b)
{
	return (u32)atoi((const char*)&b[text_at(b, "binary-offset")]);
}
//the checksums right again
static void seal(bytes& b)
{
	const u32 o = bin(b), n = get(b, o + 8);
	if (n < 100)
	{
		for (u32 i = 0; i < n; i++)
		{
			const u32 s = o + 16 + 24 * i, at = get(b, s + 4), z = get(b, s + 8);
			if ((u64)o + at + z <= b.size())
				put(b, s + 20, aot_crc(0, &b[o + at], z));
		}
		put(b, o + 12, aot_crc(0, &b[o + 16], 24 * n));
	}
	const std::string h = hex_of(&b[o], b.size() - o);
	memcpy(&b[text_at(b, "binary-sha256")], h.data(), 64);
}
//section id's place in its table , its bytes
static u32 sect(const bytes& b, const char* s, u32* at, u32* n)
{
	const u32 o = bin(b);
	for (u32 i = 0; i < get(b, o + 8); i++)
		if (const u32 t = o + 16 + 24 * i; !memcmp(&b[t], s, 4))
		{
			*at = o + get(b, t + 4);
			*n = get(b, t + 8);
			return t;
		}
	CHECK(false);
	return 0;
}

static std::string path, hash;
static aot_want want()
{
	aot_want w;
	memset((void*)&w, 0, sizeof(w));
	memcpy(w.game, id.game, 8);
	memcpy(w.dol, id.dol, 32);
	w.version = aot_version();
	w.flags = flags;
	w.config = hash.c_str();
	return w;
}
static char why[512];
//what is done w/ a file that is taken : all of it is read
static u32 use(const aot_mod* f)
{
	static bytes img;
	static std::vector<u32> tab;
	char e[256];
	img.assign(aot_file_room(f) + 32, 0);
	tab.assign(f->info->text_n + 1, 0);
	u32 h = aot_file_place(f, img.data(), 0x10000000, 0x20000000, 0, e, sizeof(e));
	aot_file_tab(f, 0x10000000, tab.data());
	return h + tab[0];
}
static bool taken(const bytes& b)
{
	spit(path, b);
	why[0] = 0;
	const aot_mod* f = aot_file_load(path.c_str(), want(), why, sizeof(why));
	if (f)
		use(f);
	const bool r = f != 0;
	aot_file_free(f);
	return r;
}
static bool said(const bytes& b, const char* what)
{
	const bool ok = !taken(b) && strstr(why, what);
	if (!ok)
		printf("  not '%s' : %s\n", what, why);
	return ok;
}

//a module out of random program n
static bool make(af_prog& a, u32 kind, u32 n, nir_arena* ar)
{
	char err[512];
	af_gen(a, kind, n);
	af_sums(a);
	af_own(a, AA_DEFAULT | AA_PS1_SINGLE);
	//(rets that look at the lr)
	if (!(n % 3))
	{
		a.c.assume &= ~(u32)AA_LR_PAIRED;
		a.p.conv.n = 0;
	}
	aot_hsaves(a.p);
	an_free(m);
	an_init(m, code, kCode, 0);
	gone.clear();
	for (u32 i = 0; i < a.p.fn.n; i++)
	{
		nfn f;
		f.ar = ar;
		if (a.p.fn[i].base == i && a.p.fn.n > 3 && n % 4 == i % 4 && i)
		{
			gone.push_back(aot_leave{ a.p.fn[i].pc, i & 1 ? "left out by the config" : "too big" });
			continue;
		}
		if (!aot_ir(f, a.p, a.p.fn[i].base, a.p.fn[i].var, AIR_AFTER, err, sizeof(err)) || !aot_ir_final(f, err, sizeof(err), aot_cur.nopass & ~(u32)ANP_FRAME) || !an_add(m, f, a.p.fn[i].var))
		{
			printf("  program %u : function %u : %s %s\n", n, i, err, nir_fail_msg(f));
			return false;
		}
	}
	//(none of them ends in an insn that sets npc)
	for (u32 i = 0; i < m.site.n && !(n & 1); i++)
		if (m.site[i].kind == ANS_EXIT)
		{
			m.site[i].kind = ANS_NPC;
			break;
		}
	if (!an_sides(m, a.p, AIR_AFTER, AOT_NONE, err, sizeof(err)) || !an_link(m, a.p.sect[0].addr, a.ncode))
	{
		printf("  program %u : %s %s\n", n, err, m.why);
		return false;
	}
	//compares of slots , w/ a constant and w/ a slot : none of them has one (dse.cpp makes them for the jit)
	static const u64 cmp[] = { 4, sm_ent(S_CR + 2, SMK_CMP, sm_cmp(S_GPR + 7, false, true, 2)), sm_ent(0x7F, SMK_HOME, 0), sm_ent(S_CR + 3, SMK_CMP, sm_cmp(S_GPR + 9, true, false, 1)), sm_ent(S_GPR + 11, SMK_HOME, 0) };
	m.site[m.site.n / 2].sm = m.sm.n;
	for (const u64 e : cmp)
		av_add(m.sm) = e;
	//calls of C whatever their condition
	for (u32 k = 0; k < 6; k++)
	{
		an_reloc& r = av_add(m.relo);
		r = an_reloc{ m.c.len, AFR_CALL, (u32)(k % 3 ? ACF_aot_hcpy : ACF_aot_hset) };
		cb_u32(m.c, k & 1 ? 0xEB000000 : 0x1A000000);
	}
	//(the emitter's own , or some w/ anything in them)
	m.flt.n = n & 4 ? 0 : m.flt.n;
	for (u32 i = 0; i < m.fn.n && n & 4; i++)
	{
		const an_fn& f = m.fn[i];
		for (u32 at = f.at + 4 * rn(5), pc = f.pc; at < f.at + f.len && f.pc != AOT_NONE; at += 4 * (1 + rn(rn(8) ? 9 : 300)), pc += 4 * (s32)(rn(40) - 19))
		{
			an_flt& x = av_add(m.flt);
			pc = pc - 0x80000000u < 0x1000000 ? pc : f.pc;
			x = an_flt{ at, pc, (s16)(rn(3) ? rn(100) - 50 : rn(65536) - 32768), (u8)(rn(3) ? 0xFF : rn(10)), (u8)(rn(4) ? 0 : 1 + rn(255)), { 0, 0, 0, 0 } };
			for (u32 k = 0; k < 4 && !rn(5); k++)
				x.ord[k] = (u8)rn(256);
		}
	}
	return !m.c.oflow;
}
static bool save(const char* config, const std::string& to, char* err, u32 cap)
{
	aot_text c;
	aot_text_make(c, config, (u32)strlen(config));
	avec<aot_leave> l = { gone.data(), (u32)gone.size(), 0 };
	const aot_about q = { &id, &c, flags, &l, vert.empty() ? 0 : vert.data(), (u32)vert.size() };
	const bool ok = aot_file_write(m, q, to.c_str(), err, cap);
	hash = c.hash;
	aot_text_free(c);
	return ok;
}
static const an_fn* named(const af_fn& f)
{
	for (u32 i = 0; i < m.fn.n; i++)
		if (m.fn[i].at == f.at)
			return &m.fn[i];
	return 0;
}
//f is m , record by record
static u32 wides;//constants of two words
static bool same(const aot_mod* f)
{
	const af_info& I = *f->info;
	bool ok = I.image == m.c.len && !memcmp(f->code, m.c.p, m.c.len) && I.enter == m.enter && I.back == m.back && I.leave == m.stub[ANT_C] && I.calli == m.stub[ANT_CALLI] && I.miss == m.miss && I.fault == m.fault && I.mtag == m.mtag && I.room == m.room && I.entry == m.entry && I.text_lo == m.lo && I.text_n == m.n;
	CHECK(ok);
	ok = ok && f->nfn == m.fn.n && f->nsite == m.site.n && f->nrel == m.relo.n && f->nleft == gone.size() && f->nhst == m.hst.n;
	CHECK(ok);
	for (u32 i = 0; i < f->nfn && ok; i++)
	{
		const af_fn& x = f->fn[i];
		const an_fn* const g = named(x);
		ok = g && x.len == g->hot && x.cat == g->at + g->hot && x.clen == g->len - g->hot && x.pc == (g->fr.side ? g->pc0 : g->pc) && ((x.fl & AFF_SIDE) != 0) == (g->fr.side != 0) && x.g == g->fr.g && x.d0 == g->fr.d0 && x.nd == g->fr.nd && x.slots == g->fr.slots && x.spl * 8u == g->spl && x.pfl * 8u == g->pfl && x.nhs == g->nh && ((x.fl & AFF_VAR) != 0) == (g->var != 0) && ((x.fl & AFF_NOSP) != 0) == g->nosp;
		for (u32 k = 0; k < x.nhs && ok; k++)
			ok = f->hs[x.hs0 + k].at == m.hs[g->h0 + k].at && f->hs[x.hs0 + k].slot == m.hs[g->h0 + k].slot;
	}
	CHECK(ok);
	for (u32 i = 0; i < f->nsite && ok; i++)
	{
		const af_site& x = f->site[i];
		const an_site& s = m.site[i];
		const af_cyc& c = f->cyc[x.c >> 20];
		const u32 k = s.kind, w = x.c & 0xFFFFF;
		ok = (x.a & 0xFFFFFF) * 4 == s.at && (x.a >> 24 & 15) == k && x.a >> 28 == s.fr && c.rem == s.rem && c.n == s.n;
		ok = ok && (k == AFS_IND ? x.b >> 24 == hr_reg(s.ha) : k == AFS_NPC || (m.fn[s.fn].pc == AOT_NONE && !m.fn[s.fn].fr.side) || (k == AFS_GPB && !s.gpc) || 0x80000000 + (x.b & 0xFFFFFF) * 4 == s.gpc);
		const u32 *q = w ? f->maps + w - 1 : 0, *e = q ? q + 1 + (q[0] & 0xFF) : 0;
		ok = ok && (q ? q[0] >> 8 : 0) == s.hs + 1;
		if (ok && s.hs != AOT_NONE)
		{
			const af_hst& h = f->hst[s.hs];
			ok = (h.own[0] | (u64)h.own[1] << 32) == m.hst[s.hs].own && (h.open[0] | (u64)h.open[1] << 32) == m.hst[s.hs].open && h.sp == m.hst[s.hs].sp;
		}
		const u64* const l = s.sm == AOT_NONE ? 0 : &m.sm[s.sm];
		q += q != 0;
		for (u32 j = 1; l && j <= (u32)l[0] && ok; j += sm_words(sm_kind(l[j])))
		{
			const u32 kd = sm_kind(l[j]), lo = sm_loc(l[j]);
			const bool wide = kd == SMK_K && l[j + 1] >> 32;
			wides += wide;
			if (kd == SMK_HOME)
				continue;
			ok = q < e && (*q & 15) == (wide ? (u32)AFM_KD : kd) && (*q >> 4 & 0xFFF) == sm_slot(l[j]) && *q >> 16 == lo;
			q++;
			if (sm_words(kd) == 1 || !ok)
				continue;
			const bool reg = kd >= SMK_CMPS || kd == SMK_HPTR ? lo >> 8 != HR_NONE : false;
			ok = q < e && *q == (kd == SMK_CMP ? sm_slot(l[j + 1]) : reg ? 0
			                                                             : (u32)l[j + 1]);
			q++;
			if (wide)
				ok = ok && q < e && *q++ == l[j + 1] >> 32;
		}
		ok = ok && q == e;
		if (!ok)
			printf("  site %u at %X\n", i, s.at);
	}
	CHECK(ok);
	for (u32 i = 0; i < f->nrel && ok; i++)
		ok = f->rel[i].at == m.relo[i].at && (f->rel[i].k & 0xFF) == m.relo[i].kind && (m.relo[i].kind != AFR_CALL || !strcmp(f->cnam + (f->rel[i].k >> 8), an_cfns[m.relo[i].v].name));
	CHECK(ok);
	u32 k = 0;
	for (u32 i = 0; i < f->nfn && ok; i++)
	{
		aot_fltr x = { f->fn[i].at, f->fn[i].pc, 0, 0, 0, {}, false };
		for (const u8 *p = f->flt + ((const u32*)f->flt)[i], *e = f->flt + ((const u32*)f->flt)[i + 1]; p < e && ok; k++)
			ok = aot_flt_next(p, e, x) && k < m.flt.n && x.at == m.flt[k].at && x.gpc == m.flt[k].gpc && x.rem == m.flt[k].rem && x.pos == m.flt[k].pos && x.go == m.flt[k].go && !memcmp(x.ord, m.flt[k].ord, 4) && x.said == m.flt[k].said;
	}
	CHECK(ok && k == m.flt.n);
	//each function a line , its guest code
	for (u32 i = 0; i < m.fn.n && ok; i++)
	{
		const an_fn& g = m.fn[i];
		u32 n = 0, t = 0;
		for (u32 j = 0; j < f->nent; j++)
			n += f->ent[j].gpc == g.pc && (f->ent[j].a & 0xFFFFFF) * 4 == g.std && f->ent[j].a >> 24 & AFE_STD;
		for (u32 j = 0; j < f->ntext; j++)
			t += named(f->fn[f->text[j].fn]) == &g && g.pc - f->text[j].lo < f->text[j].bytes;
		ok = g.pc == AOT_NONE || g.var || (n == !g.part && t);//(one a side block does : not by its own start)
	}
	CHECK(ok);
	for (u32 i = 0; i < f->nleft && ok; i++)
		ok = f->left[i].pc == gone[i].pc && !strcmp(f->cnam + f->left[i].why, gone[i].why);
	CHECK(ok);
	return ok;
}

//---- in its place ----
static u32 w32(const bytes& b, u32 o)
{
	return get(b, o);
}
static u32 mov(u32 a, u32 b)
{
	return ((a >> 4 & 0xF000) | (a & 0xFFF)) | ((b >> 4 & 0xF000) | (b & 0xFFF)) << 16;
}
static u32 ror(u32 i)
{
	const u32 r = i >> 8 << 1, v = i & 0xFF;
	return r ? v >> r | v << (32 - r) : v;
}
static void place(const aot_mod* f, u32 at, u32 tab, u32 far)
{
	char e[256];
	const u32 n = aot_file_room(f);
	bytes b(n + 16, 0xEE);
	u32 fn[ACF_COUNT];
	for (u32 i = 0; i < ACF_COUNT; i++)
		fn[i] = at + far + 64 * i + (i == ACF_aot_hset ? 1 : 0);//(one is thumb)
	CHECK(aot_file_place(f, b.data(), at, tab, fn, e, sizeof(e)));
	const u32 cold = f->info->cold;
	bytes was(f->code, f->code + cold);
	bool ok = true;
	for (u32 i = 0; i < f->nrel && f->rel[i].at < cold; i++)
	{
		const u32 o = f->rel[i].at, a = w32(b, o), w = w32(was, o);
		switch (f->rel[i].k & 0xFF)
		{
		case AFR_WORD:
			ok &= a == w + at;
			break;
		case AFR_MOV:
			ok &= mov(a, w32(b, o + 4)) == mov(w, w32(was, o + 4)) + at && !((a ^ w) & 0xFFF0F000);
			break;
		case AFR_TAB:
			ok &= ror(a & 0xFFF) + ror(w32(b, o + 4) & 0xFFF) == tab && !((a ^ w) & 0xFFFFF000);
			break;
		case AFR_CALL: {
			const u32 k = (u32)(an_cfn_find(f->cnam + (f->rel[i].k >> 8)) - an_cfns);
			u32 to = at + o + 8 + (u32)((s32)(a << 8) >> 6);
			const s32 d = (s32)(fn[k] - (at + o + 8));
			const bool v = d < -(32 << 20) || d >= 32 << 20 || (fn[k] & 1);
			if (v)
			{
				ok &= to >= at + cold && to + AF_VENEER <= at + n && w32(b, to - at + 8) == 0xE12FFF1C;
				to = ok ? mov(w32(b, to - at), w32(b, to - at + 4)) : 0;
			}
			ok &= to == fn[k] && !((a ^ w) & 0xFF000000);
			break;
		}
		}
		//(the rest as it was)
		for (u32 k = i ? f->rel[i - 1].at + ((f->rel[i - 1].k & 0xFF) == AFR_MOV || (f->rel[i - 1].k & 0xFF) == AFR_TAB ? 8 : 4) : 0; k < o; k += 4)
			ok &= w32(b, k) == w32(was, k);
	}
	CHECK(ok);
	for (u32 i = n; i < n + 16; i++)
		CHECK(b[i] == 0xEE);
	std::vector<u32> t(f->info->text_n);
	aot_file_tab(f, at, t.data());
	for (u32 i = 0; i < f->info->text_n; i++)
	{
		u32 want = at + f->info->miss;
		for (u32 k = 0; k < m.fn.n; k++)
			if (m.fn[k].pc == f->info->text_lo + 4 * i && !m.fn[k].var && !m.fn[k].nosp && !m.fn[k].part)
				want = at + m.fn[k].std;
		ok &= t[i] == want;
	}
	CHECK(ok);
	//as it lies there : right , and w/ a bit of a word another one
	const auto good = [&]() { return aot_file_check(f, b.data(), at, tab, fn, t.data(), e, sizeof(e)); };
	CHECK(good());
	if (!ok)
		return;
	u32 by = 0;
	const u32 ven = n;
	const u32 step = 4 * std::max(1u, ven / 4 / 3000);
	for (u32 o = 0; o < ven + 4 * f->info->text_n; o += o < ven ? step : 4)
	{
		u8* const q = o < ven ? &b[o] : (u8*)&t[(o - ven) / 4];
		u32 r = 0, k = rn(32);
		while (r < f->nrel && !(f->rel[r].at <= o && o < f->rel[r].at + ((f->rel[r].k & 0xFF) == AFR_TAB ? 8 : 4)))
			r++;
		//(0 turned right is 0)
		if (o < ven && r < f->nrel && (f->rel[r].k & 0xFF) == AFR_TAB && !(w32(b, o) & 0xFF) && k >= 8 && k < 12)
			k = 0;
		q[k >> 3] ^= 1 << (k & 7);
		if (good())
		{
			by++;
			printf("  aot_file : bit %u of +%X changed got by\n", k, o);
		}
		q[k >> 3] ^= 1 << (k & 7);
	}
	CHECK(!by && good());
}
//.. the pieces : each when it is asked for , in any order . what is there then does what the file says
static void view(const aot_pcs& s, bytes& o)//memory , each piece where the file has it (one that isn't there : as if it had come)
{
	const aot_mod* const f = s.m;
	const u32 cold = f->info->cold;
	o.assign(f->code, f->code + f->info->image);
	memcpy(o.data(), s.p, cold);
	for (u32 i = 0; i < f->nrel; i++)
		if (const u32 q = f->rel[i].at; q >= cold && (f->rel[i].k & 0xFF) == AFR_MOV)
		{
			const u32 v = mov(w32(o, q), w32(o, q + 4)) + s.at;
			put(o, q, (w32(o, q) & 0xFFF0F000) | (v & 0xF000) << 4 | (v & 0xFFF));
			put(o, q + 4, (w32(o, q + 4) & 0xFFF0F000) | (v >> 16 & 0xF000) << 4 | (v >> 16 & 0xFFF));
		}
	for (u32 i = 0; i < s.n; i++)
	{
		const u32 k = s.ord[i], lo = f->wait[k].at, hi = k + 1 < f->nwait ? f->wait[k + 1].at : f->info->image;
		u32 r = 0;
		while (r < f->nrel && f->rel[r].at < lo)
			r++;
		for (u32 a = lo; a < hi; a += 4)
		{
			u32 w = 0;
			memcpy(&w, s.p + s.to[k] + a - lo, 4);
			if (r < f->nrel && f->rel[r].at == a)
			{
				const u32 t = f->rel[r].k & 0xFF, z = t == AFR_POOL ? 4 * (f->rel[r].k >> 8) : t == AFR_MOV ? 8
				                                                                                            : 4;
				t == AFR_CALL ? (void)0 : (void)memcpy(&o[a], s.p + s.to[k] + a - lo, z);
				a += z - 4;
				r++;
				continue;
			}
			if ((w & 0x0E000000) == 0x0A000000 && w >> 28 != 15)
			{
				const u32 to = s.to[k] + a - lo + 8 + (u32)((s32)(w << 8) >> 6);
				u32 is = aot_pcs_was(s, to);
				for (u32 q = 0; q < f->nwait && is == AF_NONE; q++)
					is = s.via[q] == to ? f->wait[q].at : is;
				w = (w & 0xFF000000) | ((is - a - 8) >> 2 & 0xFFFFFF);
			}
			memcpy(&o[a], &w, 4);
		}
	}
}
static u64 fixed_, pools_, waits_;
static void pieces(const aot_mod* f, u32 at, u32 tab, u32 far)
{
	char e[1500];
	const u32 n = aot_file_room(f), all = aot_pcs_all(f), nw = f->nwait;
	bytes b(n + all + 16, 0xEE), o;
	u32 fn[ACF_COUNT];
	for (u32 i = 0; i < ACF_COUNT; i++)
		fn[i] = at + far + 64 * i;
	CHECK(aot_file_place(f, b.data(), at, tab, fn, e, sizeof(e)));
	aot_pcs s;
	aot_pcs_init(s, f, b.data(), at, tab, fn, n + all);
	const auto good = [&]() {
		bool r = true;
		for (u32 i = 0; i < s.n && r; i++)
			r = aot_pcs_check(s, s.ord[i], e, sizeof(e));
		return r;
	};
	const auto image = [&]() {
		view(s, o);
		const bool r = av_image(m, o.data(), at, e, sizeof(e));
		if (!r)
			printf("  aot_file : %u of %u pieces there : %s\n", s.n, nw, e);
		return r;
	};
	//a bit of any word there is : seen (what the last ones have behind them is a way)
	const auto bits = [&](u32 lo) {
		u32 by = 0;
		const u32 step = 4 * std::max(1u, (s.end - lo) / 4 / 60);
		for (u32 q = lo; q < s.end; q += step)
		{
			const u32 k = rn(32);
			bool own = aot_pcs_was(s, q) != AF_NONE;
			//(a way nobody needs any more)
			for (u32 i = 0; i < nw && !own; i++)
				own = s.head[i] && q - s.via[i] < AF_VIA;
			b[q + (k >> 3)] ^= 1 << (k & 7);
			if (own && good())
			{
				by++;
				printf("  aot_file : bit %u of +%X changed got by , in a piece\n", k, q);
			}
			b[q + (k >> 3)] ^= 1 << (k & 7);
		}
		return by;
	};
	std::vector<u32> l;
	for (u32 i = 0; i < nw; i++)
		if (f->wait[i].pc)
			l.push_back(i);
	for (u32 i = (u32)l.size(); i > 1; i--)
		std::swap(l[i - 1], l[rn(i)]);
	CHECK(aot_pcs_was(s, n) == AF_NONE && aot_pcs_was(s, f->info->cold - 4) == f->info->cold - 4 && aot_pcs_now(s, 4) == 4);
	const u32 some = (u32)l.size() / 6 + 1;
	bool ok = true;
	for (u32 i = 0; i < l.size() && ok; i++)
	{
		const u32 k = l[i], e0 = s.end, n0 = s.n;
		ok = !s.to[k] && aot_pcs_now(s, f->wait[k].at) == AF_NONE && (aot_pcs_get(s, k, e, sizeof(e)) || (printf("  %s\n", e), false)) && s.to[k] == e0 && s.n > n0 && s.end <= s.hi;
		for (u32 j = n0; j < s.n && ok; j++)
			ok = aot_pcs_check(s, s.ord[j], e, sizeof(e)) || (printf("  %s\n", e), false);
		//(only who is there has the way to it changed)
		for (u32 j = 0; j < nw && ok; j++)
			ok = !s.head[j] || (!s.to[j] && s.via[j]);
		for (u32 a = f->wait[k].at, j = 0; j < 3 && ok; j++, a += 4)
			ok = aot_pcs_was(s, s.to[k] + 4 * j) == a || aot_piece(f, a) != k;
		waits_ += s.end - e0 != 0;
		if (i % some == some / 2)
		{
			CHECK(good() && image());
			CHECK(!bits(e0));
		}
	}
	CHECK(ok);
	CHECK(s.n == nw && good() && image());
	for (u32 i = 0; i < nw; i++)
		CHECK(!s.head[i]);
	CHECK(!bits(s.lo));
	for (u32 i = 0; i < 16; i++)
		CHECK(b[n + all + i] == 0xEE);
	fixed_ += s.fixed;
	for (u32 i = 0; i < f->nrel; i++)
		pools_ += (f->rel[i].k & 0xFF) == AFR_POOL;
	aot_pcs_free(s);
	//no room : nothing has changed , a smaller one still has some
	aot_pcs_init(s, f, b.data(), at, tab, fn, n + all / 3);
	u32 not_ = 0;
	for (const u32 k : l)
	{
		const bytes was = b;
		const u32 e0 = s.end, n0 = s.n, b0 = s.nbr;
		if (aot_pcs_get(s, k, e, sizeof(e)))
			continue;
		ok &= strstr(e, "no room for the side entry") && b == was && s.end == e0 && s.n == n0 && s.nbr == b0 && !s.to[k];
		for (u32 i = 0; i < nw; i++)
			ok &= s.via[i] < s.end && s.to[i] < s.end;
		if (++not_ == 20)
			break;
	}
	CHECK(ok && good() && (l.size() < 8 || not_));
	aot_pcs_free(s);
}
//the linked image's own check of them : each rule broken once
static void planted()
{
	char e[1500];
	const u32 cold = m.cold, last = m.wait.n - 1;
	const auto no = [&](const char* what) {
		const bool r = av_image(m, m.c.p, 0, e, sizeof(e));
		if (r)
			printf("  aot_file : %s got by\n", what);
		return !r;
	};
	CHECK(av_image(m, m.c.p, 0, e, sizeof(e)));
	const auto word = [&](u32 at, u32 w, const char* what) {
		u32 was;
		memcpy(&was, m.c.p + at, 4);
		memcpy(m.c.p + at, &w, 4);
		CHECK(no(what));
		memcpy(m.c.p + at, &was, 4);
	};
	const auto b = [](u32 at, u32 to) { return 0xEA000000 | ((to - at - 8) >> 2 & 0xFFFFFF); };
	//(a piece of two words at least , its last one)
	u32 k = 0;
	while (k + 2 < last && m.wait[k + 2].at - m.wait[k + 1].at < 8)
		k++;
	const u32 end = m.wait[k + 1].at - 4;
	word(end, b(end, m.wait[k + 1].at + 4), "a branch into the middle of a piece");
	word(end, 0xE51F0004 + (rn(8) << 12), "a word of code loaded as a constant");
	word(end, 0xE08F0001, "a piece that asks where it is");
	word(end, 0xFFFFFFFF, "no instruction");
	word(m.stub[ANT_GO], b(m.stub[ANT_GO], m.wait[k].at), "code there from the start that goes to a piece");
	m.wait[k].at += 4;
	CHECK(no("a piece that begins elsewhere"));
	m.wait[k].at -= 4;
	const u32 pc = m.wait[k].pc;
	m.wait[k].pc = pc ? 0 : 0x80003104;
	CHECK(no("another one's piece"));
	m.wait[k].pc = pc;
	m.cold -= 32;
	CHECK(no("the border elsewhere"));
	m.cold = cold;
	for (u32 i = 0; i < m.relo.n; i++)
		if (m.relo[i].kind == AFR_POOL)
		{
			m.relo[i].v++;
			CHECK(no("code called a constant"));
			m.relo[i].v--;
			break;
		}
	CHECK(av_image(m, m.c.p, 0, e, sizeof(e)));
}
#if NGC_JIT_A32
//calli runs : a function , a hole , out of the table
static void calli(const aot_mod* f, u32 pc)
{
	const u32 z = (aot_file_room(f) + 0xFFFFF) & ~0xFFFFFu;
	u8* const p = (u8*)mmap(0, z + (3 << 20), PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	CHECK(p != MAP_FAILED);
	const u32 tab = ((u32)(uintptr_t)p + z + 0xFFFFF) & ~0xFFFFFu;
	char e[256];
	CHECK(f->info->text_n * 4 < 1 << 20 && aot_file_place(f, p, (u32)(uintptr_t)p, tab, 0, e, sizeof(e)));
	aot_file_tab(f, (u32)(uintptr_t)p, (u32*)(uintptr_t)tab);
	//(who leaves : ip comes back , 1 beside it for a function)
	const u32 out[] = { 0xE1A0000C, 0xE3A01000, 0xE12FFF1E }, in[] = { 0xE1A0000C, 0xE3A01001, 0xE12FFF1E };
	memcpy(p + f->info->leave, out, 12);
	const u32 std = ((u32*)(uintptr_t)tab)[(pc - f->info->text_lo) / 4] - (u32)(uintptr_t)p;
	memcpy(p + std, in, 12);
	//f(ip , to)
	const u32 go[] = { 0xE1A0C000, 0xE12FFF11 };
	u8* const g = p + z + (2 << 20) + 4096;
	memcpy(g, go, 8);
	__builtin___clear_cache((char*)p, (char*)p + z + (3 << 20));
	typedef u64 fn(u32 pc, u32 to);
	const u32 to = (u32)(uintptr_t)p + f->info->calli;
	CHECK((((fn*)g)(pc, to) >> 32) == 1);
	const u32 hi = f->info->text_lo + 4 * f->info->text_n;
	for (const u32 x : { pc + 4, f->info->text_lo - 4, hi, hi - 4, 0u, 0xFFFFFFFCu, 0x80000000u })
		if (x < f->info->text_lo || x >= hi || ((u32*)(uintptr_t)tab)[(x - f->info->text_lo) / 4] == (u32)(uintptr_t)p + f->info->miss)
			CHECK(((fn*)g)(x, to) == x);
	munmap(p, z + (3 << 20));
}
#endif

//---- what isn't right ----
static void wrong(const bytes& b)
{
	static const char* const kS[] = { "INFO", "CTX ", "TEXT", "CODE", "RELO", "CNAM", "FUNC", "SITE", "CYCL", "MAPS", "HSAV", "HSTA", "ENTR", "FAUL", "LEFT", "WAIT", "VERT" };
	const u32 o = bin(b);
	u32 at, n;
	for (const char* s : kS)
	{
		bytes x = b;
		const u32 t = sect(b, s, &at, &n);
		char say[64];
		snprintf(say, sizeof(say), "damaged : section %s", s);
		//one bit
		if (n)
		{
			x[at + rn(n)] ^= (u8)(1 << rn(8));
			CHECK(said(x, say));
		}
		//.. of its line
		x = b;
		x[t + rn(24)] ^= (u8)(1 << rn(8));
		CHECK(said(x, "damaged : the section table"));
		//records of another size , more of them than there are bytes , past the end , before the last one
		x = b;
		const u32 z = get(b, t + 16);
		put(x, t + 16, z * 2);
		seal(x);
		CHECK(!taken(x));
		put(x, t + 12, get(b, t + 12) / 2);
		if (!(get(b, t + 12) & 1) && n)
		{
			seal(x);
			CHECK(said(x, z * 2 == 2 ? "records of 2 bytes" : "has records of"));
		}
		for (u32 k = 0; k < 6; k++)
		{
			static const u32 kV[] = { 0xFFFFFFFF, 0xFFFFFFE0, 0x80000000, 0 };
			x = b;
			put(x, t + 4 + 4 * (k % 3), k < 4 ? kV[k] : get(b, t + 4 + 4 * (k % 3)) + 32);
			seal(x);
			CHECK(!taken(x) || (k == 3 && !n));
		}
		//not there , twice , another name
		x = b;
		x[t] = 'x';
		seal(x);
		CHECK(said(x, "damaged : no section"));
		x[t] = 'X';
		seal(x);
		CHECK(said(x, "which this build doesn't know"));
	}
	//cut anywhere , longer
	for (u32 k = 0; k < 200; k++)
	{
		bytes x(b.begin(), b.begin() + (k < 100 ? rn(o + 64) : rn((u32)b.size())));
		CHECK(!taken(x));
	}
	bytes x = b;
	x.push_back(0);
	CHECK(said(x, "damaged"));
	x = b;
	x[o - 1] = ' ';
	CHECK(said(x, "something behind its text"));
	//(without the parts' own sums : the whole's)
	x = b;
	x[text_at(b, "binary-sha256")] ^= 1;
	CHECK(said(x, "binary-sha256"));
	x = b;
	put(x, o + 4, AF_FORMAT + 1);
	CHECK(said(x, ("format " + std::to_string(AF_FORMAT + 1)).c_str()));
	//the text's lines
	const struct
	{
		const char *k, *say;
	} kT[] = { { "game", "another game" }, { "dol-sha256", "another dol" }, { "version", "another version" }, { "flags", "other options" }, { "config-sha256", "another config" }, { "module", "a side file" }, { "functions", "damaged" }, { "binary-offset", "" }, { "binary-bytes", "" } };
	for (const auto& t : kT)
	{
		x = b;
		u8& c = x[text_at(b, t.k)];
		c = c == '1' ? '2' : '1';
		CHECK(said(x, t.say));
	}
	for (u32 k = 0; k < 2000; k++)
	{
		x = b;
		x[rn(o)] = (u8)rn(256);
		taken(x);
	}
	//a config line that isn't what the hash says
	const std::string t(b.begin(), b.begin() + o);
	const size_t l = t.find("\n| nopass");
	CHECK(l != std::string::npos);
	x = b;
	x[l + 4] = 'x';
	CHECK(said(x, "config lines"));
}
//records w/ something else in them , the sums right : refused , or as good as any (all of it is used)
static void records(const bytes& b, u32 n)
{
	static const char* const kS[] = { "INFO", "CTX ", "TEXT", "RELO", "CNAM", "FUNC", "SITE", "CYCL", "MAPS", "HSAV", "HSTA", "ENTR", "FAUL", "LEFT", "CODE", "WAIT", "VERT" };
	u32 ok = 0;
	for (u32 i = 0; i < n; i++)
	{
		bytes x = b;
		for (u32 k = 1 + rn(3); k; k--)
		{
			u32 at, z;
			sect(b, kS[rn(sizeof(kS) / sizeof(kS[0]))], &at, &z);
			if (z < 4)
				continue;
			const u32 w = at + 4 * rn(z / 4);
			switch (rn(5))
			{
			case 0:
				put(x, w, get(x, w) ^ 1u << rn(32));
				break;
			case 1:
				put(x, w, get(x, w) + rn(9) - 4);
				break;
			case 2:
				put(x, w, rn(2) ? 0 : 0xFFFFFFFF);
				break;
			case 3:
				x[w + rn(4)] = (u8)rn(256);
				break;
			case 4: {
				//(another record's word)
				put(x, w, get(x, at + 4 * rn(z / 4)));
				break;
			}
			}
		}
		if (!rn(8))
			put(x, bin(b) + 16 + 4 * rn(6 * 16), rn(2) ? rn(1000) : rn(0x7FFFFFFF) * 2);
		seal(x);
		ok += taken(x);
	}
	printf("  aot_file : %u of %u changed ones taken\n", ok, n);
}
//---- vertex kernels ----
//(the middle one : there can't be a kernel for it yet)
static const char* const kType[] = { "vb16,nt0,nc1/1,ortho,p:1.4.2.0+0,c0:1.5.1.0+8,U0.m3", "vb24,nt1,nc1/1,p:1.4.3.0+0,n:3.4.3.0+12,t0:1.4.2.0+14,L0.m0.on1.a0.d20.at30.l111,g0:2.3.0.p0.q1", "vb24,nt1,nc1/1,p:1.4.3.0+0,c0:1.5.1.0+20,t0:1.4.2.0+12,U0.m3,g0:2.5.0.p0.id.q1" };
static bytes types_of(std::initializer_list<u32> l)
{
	std::vector<xk_key> k(l.size());
	u32 n = 0;
	char err[1024];
	for (const u32 i : l)
		CHECK(!xk_read(kType[i], &k[n++]));
	bytes b(xk_file_cap(n));
	const u32 z = xk_file_make(k.data(), n, b.data(), 0, 0, err, sizeof(err));
	CHECK(z || (printf("  %s\n", err), false));
	b.resize(z);
	return b;
}
static std::string lines_of(std::initializer_list<u32> l)
{
	std::string s;
	for (const u32 i : l)
		s += std::string(" vertex\t") + kType[i] + "  # why\r\n";
	return s;
}
//record i's own sum right again (xk_file.cpp)
static void vsum(u8* v, u32 i)
{
	const xkf_head* const h = (const xkf_head*)v;
	xkf_rec* const r = (xkf_rec*)(h + 1) + i;
	const u8* const pc = (const u8*)((const xkf_rec*)(h + 1) + h->n) + r->pc * sizeof(xk_pc);
	const u32 c0 = (u32)(sizeof(*h) + h->n * sizeof(*r) + h->npc * sizeof(xk_pc) + 63) & ~63u;
	u32 s = 2166136261u;
	const auto add = [&](const u8* p, u32 n) {
		for (u32 k = 0; k < n; k++)
			s = (s ^ p[k]) * 16777619;
	};
	r->sum = 0;
	add((const u8*)r, sizeof(*r));
	add(pc, r->np * (u32)sizeof(xk_pc));
	add(v + c0 + r->at, r->len);
	r->sum = s;
}
//somebody changed b's VERT , all sums outside of it right
static void verts(const bytes& b)
{
	u32 at, n;
	sect(b, "VERT", &at, &n);
	const auto rec = [&](bytes& x, u32 i) { return (xkf_rec*)&x[at + sizeof(xkf_head)] + i; };
	CHECK(get(b, at + 4) == 3 && rec(const_cast<bytes&>(b), 0)->len && !rec(const_cast<bytes&>(b), 1)->len);
	//any bit
	for (u32 i = 0; i < 300; i++)
	{
		bytes x = b;
		x[at + (i & 1 ? rn(16 + 3 * 192) : rn(n))] ^= (u8)(1 << rn(8));
		seal(x);
		CHECK(said(x, "damaged : VERT"));
	}
	//a kernel under another's key (the constants' lists differ) , a type's own that isn't the config's : each w/ its own sum right
	bytes x = b;
	std::swap(rec(x, 0)->key, rec(x, 2)->key);
	vsum(&x[at], 0);
	vsum(&x[at], 2);
	seal(x);
	CHECK(said(x, "other constants than its key has"));
	//a packed vertex of another size : no key
	x = b;
	rec(x, 0)->key.vb += 4;
	vsum(&x[at], 0);
	seal(x);
	CHECK(said(x, "damaged : VERT : vertex kernel 0"));
	//(everything right but the type)
	x = b;
	rec(x, 0)->key.clr[0].ofs++;
	vsum(&x[at], 0);
	seal(x);
	CHECK(said(x, "vertex kernel 0 isn't for the type of its config"));
	put(x, at, get(b, at) ^ 1);
	seal(x);
	CHECK(said(x, "no vertex kernels where they should be"));
}
//what must be refused though nobody but the writer can have done it
static void rules(const bytes& b)
{
	u32 at, n;
	const auto set = [&](const char* s, u32 rec, u32 ofs, u32 v, const char* say) {
		bytes x = b;
		sect(b, s, &at, &n);
		CHECK(rec + ofs + 4 <= n);
		put(x, at + rec + ofs, v);
		seal(x);
		const bool ok = said(x, say);
		if (!ok)
			printf("  %s + %u\n", s, rec + ofs);
		CHECK(ok);
	};
	set("INFO", 0, 0, 8, "INFO says");
	for (const u32 k : { 4u, 8u, 12u, 16u, 20u, 44u, 52u })
		if (k != 44)
			set("INFO", 0, k == 52 ? 48 : k, 0x7FFFFFF0, "INFO");
	set("INFO", 0, 44, 5, "side file");
	set("INFO", 0, 56, 0x7FFFFFF0, "INFO");
	set("INFO", 0, 60, 4, "INFO");
	//the pieces : where they begin , whose they are , a branch into the middle of one
	{
		u32 c, z, w, q;
		sect(b, "INFO", &w, &z);
		const u32 cold = get(b, w + 4);
		set("INFO", 0, 4, cold - 4, "damaged");
		sect(b, "WAIT", &w, &q);
		CHECK(q > 16 && get(b, w) == cold);
		set("WAIT", 0, 0, cold + 4, "WAIT 0");
		set("WAIT", 8, 0, cold, "WAIT 0");
		set("WAIT", q - 8, 0, 0x7FFFFFF0, "WAIT");
		for (u32 k = 0, n0 = 0, n1 = 0; k < q; k += 8)
			if (const u32 pc = get(b, w + k + 4); !(pc ? n1++ : n0++))
				set("WAIT", k, 4, pc ? 0 : 0x80003100, "WAIT");
		sect(b, "CODE", &c, &z);
		bytes x = b;
		//(the first piece's last word , the second one's second)
		u32 k = 0;
		while (k + 16 < q && get(b, w + k + 16) - get(b, w + k + 8) < 8)
			k += 8;
		const u32 a = get(b, w + k + 8) - 4;
		put(x, c + a, 0xEA000000);
		seal(x);
		CHECK(said(x, "WAIT"));
		//what is there from the start goes to none
		u32 fn;
		sect(b, "FUNC", &fn, &z);
		const u32 h = get(b, fn), to = get(b, w + k + 8);
		for (const u32 op : { 0xEA000000u, 0x0A000000u, 0xEB000000u })
		{
			x = b;
			put(x, c + h, op | ((to - h - 8) >> 2 & 0xFFFFFF));
			seal(x);
			CHECK(said(x, "goes to a piece"));
		}
	}
	set("CTX ", 40, 0, 1, "another context");
	set("CTX ", 0, 0, 1, "another context");
	set("TEXT", 0, 12, 0x10000, "TEXT 0");
	set("TEXT", 0, 0, 0x81800000, "TEXT 0");
	set("RELO", 0, 0, 0x7FFFFFFC, "RELO 0");
	set("RELO", 0, 4, 99, "RELO 0");
	set("FUNC", 32, 0, 0, "FUNC 1");
	set("FUNC", 0, 4, 0x7FFFFFFC, "FUNC 0");
	set("SITE", 0, 0, 0, "SITE 0");
	set("SITE", 12, 0, 1, "SITE 1");
	set("SITE", 0, 8, 0xFFFFF, "SITE 0");
	set("SITE", 0, 8, 0xFFF00000, "SITE 0");
	set("ENTR", 0, 4, 0x01FFFFFF, "ENTR 0");
	set("ENTR", 8, 0, 0x80000000, "ENTR 1");
	set("FAUL", 0, 0, 0, "FAUL 0");
	set("FAUL", 4, 0, 0x7FFFFFFF, "FAUL 0");
	set("LEFT", 0, 4, 1, "LEFT 0");
	verts(b);
	//a name nobody has
	bytes x = b;
	sect(b, "CNAM", &at, &n);
	x[at + 4] ^= 1;
	seal(x);
	CHECK(said(x, "which this build doesn't have"));
	//sections a later one may have
	sect(b, "LEFT", &at, &n);
	const u32 o = bin(b);
	x = b;
	put(x, o + 8, get(b, o + 8) + 1);
	bytes line(24, 0);
	memcpy(line.data(), "ordr", 4);
	//(its line where the space before the first section is : there may be none)
	const u32 end = o + 16 + 24 * get(b, o + 8), first = o + get(b, o + 16 + 4);
	if (first - end >= 24)
	{
		put(line, 4, (u32)b.size() - o + (-((u32)b.size() - o) & 31));
		put(line, 8, 4);
		put(line, 12, 1);
		put(line, 16, 4);
		memcpy(&x[end], line.data(), 24);
		while ((x.size() - o) & 31)
			x.push_back(0);
		x.insert(x.end(), 4, 7);
		char s[16];
		snprintf(s, sizeof(s), "%u", (u32)x.size() - o);
		const u32 q = text_at(x, "binary-bytes");
		CHECK(x[q + strlen(s)] == '\n');
		memcpy(&x[q], s, strlen(s));
		seal(x);
		CHECK(taken(x));
		x[end] = 'O';
		seal(x);
		CHECK(said(x, "section Ordr"));
	}
}
//who is taken at the start
static void t_open()
{
	char err[512], dol[4096];
	const std::string g = dir + "/game", c = g + "/aotcache", k = g + "/aotconfig";
	for (const std::string& d : { g, c, k })
		mkdir(d.c_str(), 0755);
	//(the smallest there is)
	bytes d(0x120, 0);
	d[0x02] = 1;//(text 0 at 0x100)
	d[0x48] = 0x80;
	d[0x4A] = 0x31;
	d[0x93] = 0x20;
	d[0xE0] = 0x80;
	d[0xE2] = 0x31;
	snprintf(dol, sizeof(dol), "%s/x.dol", g.c_str());
	spit(dol, d);
	const aot_id keep = id;
	const gc_config cfg = gc_cfg;
	const std::string h = hash;
	CHECK(aot_identify(dol, 0, id, err, sizeof(err)) && id.bytes == 0x120 && !strcmp(id.game, "dol") && !strcmp(id.title, "x.dol"));
	CHECK(!aot_identify(0, dol, id, err, sizeof(err)) && !aot_identify("/nonexistent", 0, id, err, sizeof(err)));
	CHECK(aot_identify(dol, 0, id, err, sizeof(err)));
	gc_cfg.dol_file = dol;
	gc_cfg.disc_file = 0;
	gc_cfg.aot_cache = 0;
	const auto opens = [&]() {
		const aot_mod* f = aot_open();
		const bool r = f != 0;
		aot_file_free(f);
		return r;
	};
	CHECK(!opens());
	CHECK(save("nopass cse\n", c + "/dol-1.ngcaot", err, sizeof(err)) && opens());
	spit(c + "/dol-0.ngcaot", bytes(100, 'x'));
	CHECK(opens());
	//two that fit , then a config says which
	CHECK(save("nopass dse\n", c + "/dol-2.ngcaot", err, sizeof(err)) && !opens());
	char n[17];
	aot_hex(id.dol, 8, n);
	const std::string f = k + "/dol-" + n + ".cfg";
	spit(f, bytes({ 'n', 'o', 'p', 'a', 's', 's', ' ', 'd', 's', 'e' }));
	CHECK(opens());
	spit(f, bytes({ 'n', 'o', 'p', 'a', 's', 's', ' ', 's', 'a', 'v', 'e', 's' }));
	CHECK(!opens());
	remove(f.c_str());
	remove((c + "/dol-2.ngcaot").c_str());
	CHECK(opens());
	gc_cfg.aot_cache = k.c_str();
	CHECK(!opens());
	//beside the program comes first
	CHECK(save("nopass dse\n", g + "/dol-3.ngcaot", err, sizeof(err)) && opens());
	gc_cfg.aot_cache = 0;
	CHECK(opens());
	//another option
	const u32 tier = !jit_fp_fast ? FP_EXACT : jit_fp_loose ? FP_FAST
	                                                        : FP_SAFE;
	for (u32 t = FP_EXACT; t <= FP_FAST; t++)
	{
		jit_fp_set(t);
		CHECK(opens() == (t == tier));
	}
	jit_fp_set(tier);
	//w/ --aot off : the vertex kernels alone
	{
		bool bad;
		const auto takes = [&](u32 types) {
			const aot_mod* const f = aot_open_verts(&bad);
			const bool r = f && !bad && aot_file_types(f) == types && !f->code && !f->nfn;
			aot_file_free(f);
			return f ? r : !types && !bad;
		};
		const std::string one = c + "/dol-1.ngcaot", two = c + "/dol-2.ngcaot", t0 = lines_of({ 0, 1 }), t1 = lines_of({ 2 });
		const bytes none = vert, v0 = types_of({ 0, 1 }), v1 = types_of({ 2 });
		remove((g + "/dol-3.ngcaot").c_str());
		vert = none;
		//(no types , no file)
		remove(one.c_str());
		CHECK(takes(0));
		vert = v0;
		CHECK(save(t0.c_str(), one, err, sizeof(err)) && takes(2) && opens());
		//its code isn't read , another option is nothing to it
		bytes b = slurp(one), x = b;
		u32 at, z;
		sect(b, "CODE", &at, &z);
		x[at] ^= 1;
		spit(one, x);
		CHECK(!opens() && takes(2));
		spit(one, b);
		jit_fp_set(tier == FP_FAST ? FP_SAFE : FP_FAST);
		CHECK(!opens() && takes(2));
		jit_fp_set(tier);
		//damaged : the end
		sect(b, "VERT", &at, &z);
		for (u32 i = 0; i < 100; i++)
		{
			x = b;
			x[at + rn(z)] ^= (u8)(1 << rn(8));
			if (i & 1)
				seal(x);
			spit(one, x);
			CHECK(!aot_open_verts(&bad) && bad);
		}
		for (u32 i = 0; i < 100; i++)
		{
			x = b;
			x[bin(b) + rn(4)] ^= (u8)(1 << rn(8));
			x[bin(b) + 12 + rn(4 + 24 * 17)] ^= (u8)(1 << rn(8));
			spit(one, x);
			CHECK(!aot_open_verts(&bad) && bad);
		}
		x = b;
		x.pop_back();
		spit(one, x);
		CHECK(!aot_open_verts(&bad) && bad);
		//another build's isn't
		x = b;
		x[text_at(b, "version")] ^= 1;
		spit(one, x);
		CHECK(takes(0));
		x = b;
		put(x, bin(b) + 4, AF_FORMAT + 1);
		spit(one, x);
		CHECK(takes(0));
		//two w/ other kernels : the end , w/ the same ones either will do
		spit(one, b);
		CHECK(save(("nopass cse\n" + t0).c_str(), two, err, sizeof(err)) && !opens() && takes(2));
		vert = v1;
		CHECK(save(t1.c_str(), two, err, sizeof(err)));
		CHECK(!aot_open_verts(&bad) && bad && !opens());
		//.. for another --fp : this one's alone counts , whatever is w/ the other
		const u32 other = tier == FP_FAST ? FP_SAFE : FP_FAST;
		const auto fp = [&](u32 t) {
			jit_fp_set(t);
			aot_flags_text(flags, sizeof(flags));
		};
		for (u32 k = 0; k < 2; k++)
		{
			const std::string &a = k ? one : two, &z = k ? two : one;
			vert = v0;
			CHECK(save(t0.c_str(), a, err, sizeof(err)));
			fp(other);
			vert = v1;
			CHECK(save(t1.c_str(), z, err, sizeof(err)) && takes(1) && opens());
			fp(tier);
			CHECK(takes(2) && opens());
			b = x = slurp(z);
			x.pop_back();
			spit(z, x);
			CHECK(takes(2) && opens());
			fp(other);
			CHECK(!aot_open_verts(&bad) && bad && !opens());
			//(both are for others)
			fp(FP_EXACT + FP_SAFE + FP_FAST - tier - other);
			CHECK(!aot_open_verts(&bad) && bad && !opens());
			spit(z, b);
			CHECK(!aot_open_verts(&bad) && bad && !opens());
			//(this one's in the second directory , another's in the first)
			const std::string y = g + "/dol-3.ngcaot";
			CHECK(!rename(z.c_str(), y.c_str()) && takes(1));
			fp(tier);
			CHECK(takes(2) && opens());
			CHECK(!rename(y.c_str(), z.c_str()));
		}
		vert = v0;
		CHECK(save(t0.c_str(), one, err, sizeof(err)));
		vert = v1;
		CHECK(save(t1.c_str(), two, err, sizeof(err)));
		//.. a config says which , or neither
		spit(f, bytes(t1.begin(), t1.end()));
		CHECK(takes(1) && opens());
		spit(f, bytes({ 'j', 'u', 'n', 'k' }));
		CHECK(takes(0));
		remove(f.c_str());
		//a file that has none
		remove(two.c_str());
		vert.clear();
		CHECK(save("nopass cse\n", one, err, sizeof(err)));
		const aot_mod* const m0 = aot_open_verts(&bad);
		CHECK(m0 && !bad && !aot_file_types(m0));
		aot_file_free(m0);
		//what the writer reads back : types that aren't the config's
		CHECK(!save(t0.c_str(), two, err, sizeof(err)) && strstr(err, "isn't for the type"));
		vert = v0;
		CHECK(!save("", two, err, sizeof(err)) && strstr(err, "2 vertex kernels , its config has 0 types"));
		CHECK(!save(lines_of({ 1, 0 }).c_str(), two, err, sizeof(err)) && strstr(err, "isn't for the type"));
		CHECK(access(two.c_str(), F_OK));
		vert = none;
	}
	for (const std::string& x : { c + "/dol-0.ngcaot", c + "/dol-1.ngcaot", g + "/dol-3.ngcaot", std::string(dol) })
		remove(x.c_str());
	for (const std::string& x : { k, c, g })
		rmdir(x.c_str());
	id = keep;
	gc_cfg = cfg;
	hash = h;
}
static void t_file()
{
	const gc_context ctx = *gc_ctx();
	const bool fast = jit_fp_fast, val = jit_debug.validate, board = jit_board, il = gc_cfg.gx_inline, rx = gc_cfg.gx_relaxed;
	const u8 fm = rt_fm_on;
	jit_board = jit_fp_fast = jit_debug.validate = gc_cfg.gx_relaxed = true;
	gc_cfg.gx_inline = false;
	rt_fm_on = 1;
	af_init();
	gc_ctx()->fpscr = 0;
	gc_ctx()->msr |= 0x2000;
	mtag_update();
	const char* t = getenv("TMPDIR");
	char d[4096], err[512];
	snprintf(d, sizeof(d), "%s/ngc_aot_file_%d", t ? t : "/tmp", (int)getpid());
	mkdir(d, 0755);
	dir = d;
	path = dir + "/a.ngcaot";
	const char* e = getenv("NGC_FI_SEED");
	seed = e ? strtoull(e, 0, 0) : 1;
	e = getenv("NGC_FI_N");
	const u32 n = e ? (u32)atoi(e) : 3000;
	code = (u8*)malloc(kCode);
	nir_arena* ar = nir_arena_new();
	memset(&id, 0, sizeof(id));
	strcpy(id.game, "TEST01");
	strcpy(id.title, "a title\tw/ \xE3\x81 in it");
	for (u32 i = 0; i < 32; i++)
		id.dol[i] = (u8)(i * 37);
	id.bytes = 12345;
	aot_flags_text(flags, sizeof(flags));
	const std::string lines = "#why\nnopass cse #x\n\tleft 80003100\n" + lines_of({ 0, 1, 2 });
	const char* const config = lines.c_str();
	const bytes all = types_of({ 0, 1, 2 });
	u32 seen[AFR_GUEST] = {}, kinds = 0;
	for (u32 k = 1; k <= 12; k++)
	{
		af_prog a;
		if (!make(a, k & 1 ? AF_FAST : AF_PIPE, k, ar))
		{
			CHECK(false);
			af_free(a);
			continue;
		}
		vert = all;
		CHECK(save(config, path, err, sizeof(err)) || (printf("  %s\n", err), false));
		const aot_mod* f = aot_file_load(path.c_str(), want(), why, sizeof(why));
		CHECK(f || (printf("  %s\n", why), false));
		if (f)
		{
			same(f);
			CHECK(aot_file_types(f) == 3 && f->nvert == all.size() && !memcmp(f->vert, all.data(), all.size()));
			for (u32 i = 0; i < f->nrel; i++)
				seen[f->rel[i].k & 0xFF]++;
			for (u32 i = 0; i < f->nsite; i++)
				kinds |= 1u << (f->site[i].a >> 24 & 15);
			place(f, 0x10000000, 0x20000000, 0x100000);
			place(f, 0xB6F00020, 0x0FF00000, 0x3000000);
			place(f, 0x02000000, 0xABC00000, 0xFF000000);
			planted();
			pieces(f, 0x10000000, 0x20000000, k & 1 ? 0x100000 : 0x3000000);
#if NGC_JIT_A32
			for (u32 i = 0; i < m.fn.n; i++)
				if (m.fn[i].pc != AOT_NONE && !m.fn[i].var && !m.fn[i].nosp && !m.fn[i].part)
				{
					calli(f, m.fn[i].pc);
					break;
				}
#endif
		}
		aot_file_free(f);
		//twice the same but for the time
		bytes b = slurp(path);
		CHECK(save(config, path, err, sizeof(err)));
		bytes c = slurp(path);
		const u32 w = text_at(b, "built");
		for (u32 i = 0; i < 20; i++)
			b[w + i] = c[w + i] = 0;
		CHECK(b == c);
		c = slurp(path);
		if (k == 2 || k == 3)
		{
			wrong(c);
			rules(c);
			records(c, n / 2);
		}
		if (k == 4)
		{
			vert.clear();
			t_open();
			vert = all;
		}
		//what a record has no room for
		if (k == 5)
		{
			const u32 g = m.site[0].gpc, r = m.fn[0].spl;
			m.site[0].kind = ANS_EXIT;
			m.site[0].gpc = 0x90000000;
			CHECK(!save(config, path, err, sizeof(err)) && strstr(err, "no address in ram"));
			m.site[0].gpc = g;
			m.fn[0].spl = 256 * 8;
			CHECK(!save(config, path, err, sizeof(err)) && strstr(err, "a frame of"));
			m.fn[0].spl = (u16)r;
			CHECK(slurp(path) == c);
			//(nothing half is left , nor who died in the middle)
			spit(path + ".999999999.tmp", c);
			CHECK(save(config, path, err, sizeof(err)));
			CHECK(access((path + ".999999999.tmp").c_str(), F_OK) && access((path + "." + std::to_string(getpid()) + ".tmp").c_str(), F_OK));
			CHECK(!save(config, dir + "/none/a.ngcaot", err, sizeof(err)) && strstr(err, "can't write"));
		}
		af_free(a);
	}
	for (const u32 k : { AFR_CALL, AFR_WORD, AFR_MOV, AFR_TAB })
		CHECK(seen[k]);
	printf("  aot_file : pieces : %llu asked for , %llu branches changed , %llu pools of constants\n", (unsigned long long)waits_, (unsigned long long)fixed_, (unsigned long long)pools_);
	CHECK(waits_ && fixed_ && pools_);
	if ((kinds & 0x7F) != 0x7F || !wides)
		printf("  kinds %X , wide %u\n", kinds, wides);
	CHECK((kinds & 0x7F) == 0x7F && wides);
	remove(path.c_str());
	rmdir(d);
	an_free(m);
	nir_arena_free(ar);
	free(code);
	af_term();
	jit_fp_fast = fast;
	jit_debug.validate = val;
	jit_board = board;
	gc_cfg.gx_inline = il;
	gc_cfg.gx_relaxed = rx;
	rt_fm_on = fm;
	*gc_ctx() = ctx;
	mtag_update();
}
#endif

static int t_aot_file()
{
	fails = 0;
	t_sums();
	t_text();
	t_flt();
#if NGC_AOT
	t_file();
#endif
	return fails;
}
UNIT_TEST(aot_file, t_aot_file);
#endif
