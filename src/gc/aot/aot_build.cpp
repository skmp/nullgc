//a linked module as the file's sections , in memory (an_pack) or written (aot_file.h , docs/dynarec/AOT-FILE.md 1 , 8) ; nullGC
//--aot-build : every function into one
#define _FILE_OFFSET_BITS 64
#include "aot.h"
#include "aot_nat.h"
#include "aot_run.h"
#include "aot_sha.h"
#include "gc/jit/a32_regs.h"
#include "gc/mem/gmem.h"
#include "gc/mem/mem.h"
#include "gc/gx/xf/xk.h"
#include <algorithm>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <time.h>
#include <unistd.h>

static bool no(char* err, u32 cap, const char* fmt, ...) NGC_PRINTF(3, 4);
static bool no(char* err, u32 cap, const char* fmt, ...)
{
	va_list a;
	va_start(a, fmt);
	vsnprintf(err, cap, fmt, a);
	va_end(a);
	return false;
}

//---- sections ----
enum
{
	W_INFO,
	W_CTX,
	W_TEXT,
	W_CODE,
	W_RELO,
	W_CNAM,
	W_FUNC,
	W_SITE,
	W_CYCL,
	W_MAPS,
	W_HSAV,
	W_HSTA,
	W_ENTR,
	W_FAUL,
	W_LEFT,
	W_WAIT,
	W_VERT,
	W_COUNT
};
struct wsect
{
	avec<u8> b;
	u32 z;//of a record
};
struct wr
{
	const an_mod& m;
	const avec<aot_leave>* left;//0 none
	char* err;
	u32 cap;
	wsect s[W_COUNT];
	avec<u32> ord;//m.fn's by at
	avec<u32> maph;//MAPS index + 1 , by hash
	u32 nmap;
};
static void raw(avec<u8>& v, const void* p, u32 n)
{
	if (v.n + n > v.cap)
	{
		v.cap = std::max(v.cap * 2, v.n + n);
		v.p = (u8*)realloc(v.p, v.cap);
		verify(v.p != 0);
	}
	if (n)
		memcpy(v.p + v.n, p, n);
	v.n += n;
}
template<typename T>
static u32 add(wr& w, u32 k, const T& x)//its number
{
	w.s[k].z = sizeof(T);
	raw(w.s[k].b, &x, sizeof(T));
	return w.s[k].b.n / (u32)sizeof(T) - 1;
}
static u32 name(wr& w, const char* s)
{
	const avec<u8>& b = w.s[W_CNAM].b;
	for (u32 i = 0; i < b.n; i += (u32)strlen((const char*)b.p + i) + 1)
		if (!strcmp((const char*)b.p + i, s))
			return i;
	const u32 at = b.n;
	raw(w.s[W_CNAM].b, s, (u32)strlen(s) + 1);
	return at;
}
#define FIT(c, ...) \
	do \
	{ \
		if (!(c)) \
			return no(w.err, w.cap, __VA_ARGS__); \
	} while (0)

//where its guest code is , a side block's too (AOT_NONE : a thunk)
static u32 pc_of(const an_fn& f)
{
	return f.fr.side ? f.pc0 : f.pc;
}
//m.fn whose code is at a , AOT_NONE
static u32 fn_of(const wr& w, u32 a)
{
	const u32 *b = w.ord.p, *e = b + w.ord.n;
	const u32* x = std::upper_bound(b, e, a, [&](u32 v, u32 i) { return v < w.m.fn[i].at; });
	if (x == b)
		return AOT_NONE;
	const an_fn& f = w.m.fn[x[-1]];
	return a - f.at < f.len ? x[-1] : (u32)AOT_NONE;
}
static bool funcs(wr& w)
{
	const an_mod& m = w.m;
	for (u32 i = 0; i < m.fn.n; i++)
		av_add(w.ord) = i;
	std::sort(w.ord.p, w.ord.p + w.ord.n, [&](u32 a, u32 b) { return m.fn[a].at < m.fn[b].at; });
	for (u32 i = 0; i < w.ord.n; i++)
	{
		const an_fn& f = m.fn[w.ord[i]];
		const u32 n = w.s[W_HSAV].b.n / (u32)sizeof(af_hs);
		FIT(f.fr.slots < 0x10000 && f.fr.nd < 256 && !(f.spl & 7) && !(f.pfl & 7) && f.spl < 256 * 8 && f.pfl < 256 * 8, "function %08X.%u : a frame of %u slots , spills at %u , flags at %u : more than its record has room for", f.pc, f.var, f.fr.slots, f.spl, f.pfl);
		FIT(n + f.nh < 0x10000 && f.nh < 256, "function %08X.%u : more than 65535 guest saves in all", f.pc, f.var);
		af_fn r;
		memset(&r, 0, sizeof(r));
		r.at = f.at;
		r.len = f.hot;
		r.cat = f.at + f.hot;
		r.clen = f.len - f.hot;
		r.pc = pc_of(f);
		r.g = f.fr.g;
		r.d0 = f.fr.d0;
		r.nd = f.fr.nd;
		r.slots = f.fr.slots;
		r.spl = (u8)(f.spl / 8);
		r.pfl = (u8)(f.pfl / 8);
		r.hs0 = (u16)(f.nh ? n : 0);
		r.nhs = (u8)f.nh;
		r.fl = (u8)((f.pc != AOT_NONE && f.var ? AFF_VAR : 0) | (f.nosp ? AFF_NOSP : 0) | (f.fr.side ? AFF_SIDE : f.pc == AOT_NONE ? AFF_THUNK
		                                                                                                                           : 0) |
		            (an_told(f.fr.cv) ? AFF_TOLD : 0));
		add(w, W_FUNC, r);
		for (u32 k = 0; k < f.nh; k++)
		{
			const nir_hs& h = m.hs[f.h0 + k];
			FIT(h.at == (s16)h.at, "function %08X.%u : a guest save %d bytes from r1", f.pc, f.var, h.at);
			add(w, W_HSAV, af_hs{ (s16)h.at, h.slot, 0 });
		}
	}
	return true;
}
//the guest's code , as it is in ram now
static bool guest(wr& w)
{
	const an_mod& m = w.m;
	avec<u32> to = { 0, 0, 0 };
	for (u32 i = 0; i < m.fn.n; i++)
		av_add(to);
	for (u32 i = 0; i < w.ord.n; i++)
		to[w.ord[i]] = i;
	bool ok = true;
	for (u32 i = 0; i < m.text.n && ok; i++)
	{
		const af_text& t = m.text[i];
		const u32 pa = mem_ram_pa(t.lo, 1);
		ok = (pa != 0xFFFFFFFF && t.bytes <= RAM_SIZE - pa) || no(w.err, w.cap, "function %08X : its code isn't in ram", m.fn[t.fn].pc);
		if (ok)
			add(w, W_TEXT, af_text{ t.lo, t.bytes, aot_text_crc(t.lo, t.bytes), to[t.fn] });
	}
	av_free(to);
	return ok;
}
u32 an_pack_map(const u64* e, u32 hst, u32* t)
{
	const u32 k = e ? (u32)e[0] : 0;
	u32 n = 1;
	for (u32 i = 1; i <= k; i += sm_words(sm_kind(e[i])))
	{
		const u32 kd = sm_kind(e[i]), l = sm_loc(e[i]), q = sm_words(kd), wide = kd == SMK_K && e[i + 1] >> 32;
		if (kd == SMK_HOME)
			continue;
		if (n + q + wide > 256 || sm_slot(e[i]) > 0xFFF)
			return 0;
		t[n++] = (wide ? (u32)AFM_KD : kd) | sm_slot(e[i]) << 4 | l << 16;
		//(a compare's b is where a slot goes)
		if (kd == SMK_CMP)
			t[n++] = sm_slot(e[i + 1]);
		else if (q == 2)
		{
			t[n++] = (kd == SMK_K || kd == SMK_ADD || l >> 8 == HR_NONE || (l & 0xFF) == HR_NONE) ? (u32)e[i + 1] : 0;
			if (wide)
				t[n++] = (u32)(e[i + 1] >> 32);
		}
	}
	t[0] = (n - 1) | (hst == AOT_NONE ? 0 : hst + 1) << 8;
	return n;
}
//map e and h as words , once . o : MAPS index + 1
static bool map_of(wr& w, const an_site& s, const u64* e, u32* o)
{
	u32 t[256];
	const an_fn& f = w.m.fn[s.fn];
	const u32 n = an_pack_map(e, s.hs, t);
	FIT(n, "function %08X.%u : the map at %08X has more than 255 words", f.pc, f.var, s.gpc);
	*o = 0;
	if (n == 1 && s.hs == AOT_NONE)
		return true;
	//(half full at most)
	if (2 * w.nmap >= w.maph.n)
	{
		const u32 z = std::max(w.maph.n * 2, 4096u);
		avec<u32> x = { (u32*)calloc(z, 4), z, z };
		verify(x.p != 0);
		const u32* a = (const u32*)w.s[W_MAPS].b.p;
		for (u32 i = 0; i < w.maph.n; i++)
			if (const u32 v = w.maph[i])
			{
				u32 h = aot_crc(0, a + v - 1, 4 * (1 + (a[v - 1] & 0xFF))) & (z - 1);
				while (x[h])
					h = (h + 1) & (z - 1);
				x[h] = v;
			}
		av_free(w.maph);
		w.maph = x;
	}
	u32 h = aot_crc(0, t, 4 * n) & (w.maph.n - 1);
	const u32* a = (const u32*)w.s[W_MAPS].b.p;
	for (; w.maph[h]; h = (h + 1) & (w.maph.n - 1))
		if (a[w.maph[h] - 1] == t[0] && !memcmp(a + w.maph[h] - 1, t, 4 * n))
		{
			*o = w.maph[h];
			return true;
		}
	*o = w.maph[h] = w.s[W_MAPS].b.n / 4 + 1;
	w.nmap++;
	raw(w.s[W_MAPS].b, t, 4 * n);
	FIT(*o < 1u << 20, "more than 1048575 words of maps");
	return true;
}
static bool sites(wr& w)
{
	const an_mod& m = w.m;
	w.s[W_MAPS].z = 4;
	static_assert((u32)ANS_CALL == AFS_CALL && (u32)ANS_TIME == AFS_TIME && (u32)ANS_BACK == AFS_BACK && (u32)ANS_EXIT == AFS_EXIT && (u32)ANS_NPC == AFS_NPC && (u32)ANS_IND == AFS_IND && (u32)ANS_INTERP == AFS_INTERP && (u32)ANS_GPB == AFS_GPB, "a site's kinds are the file's");
	avec<af_cyc> cy = { 0, 0, 0 };
	for (u32 i = 0; i < m.hst.n; i++)
	{
		const an_hst& h = m.hst[i];
		add(w, W_HSTA, af_hst{ { (u32)h.own, (u32)(h.own >> 32) }, { (u32)h.open, (u32)(h.open >> 32) }, h.sp });
	}
	bool ok = true;
	for (u32 i = 0; i < m.site.n && ok; i++)
	{
		ok = [&]() {
			const an_site& s = m.site[i];
			const an_fn& f = m.fn[s.fn];
			FIT(fn_of(w, s.at - 4) == s.fn, "function %08X.%u : the site at %X isn't in its code", f.pc, f.var, s.at);
			//(the ones that don't go by it)
			const bool nopc = s.kind == ANS_NPC || s.kind == ANS_IND || (s.kind == ANS_GPB && !s.gpc) || pc_of(f) == AOT_NONE;
			const u32 pc = nopc ? 0 : s.gpc - 0x80000000u;
			FIT(!(s.at & 3) && s.at / 4 < 1u << 24, "more than 64 mb of code");
			//(a test's module w/o any guest code)
			FIT((!(pc & 3) && pc < RAM_SIZE) || (!s.gpc && !m.text.n), "function %08X.%u : a site (kind %u) at %08X , no address in ram", f.pc, f.var, s.kind, s.gpc);
			u32 k = 0;
			while (k < cy.n && (cy[k].rem != s.rem || cy[k].n != s.n))
				k++;
			if (k == cy.n)
				av_add(cy) = af_cyc{ s.rem, s.n };
			FIT(k < 1u << 12, "more than 4096 pairs of cycles");
			u32 mp = 0;
			if (!map_of(w, s, s.sm == AOT_NONE ? 0 : &m.sm[s.sm], &mp))
				return false;
			add(w, W_SITE, af_site{ s.at / 4 | (u32)s.kind << 24 | (u32)s.fr << 28, pc / 4 | (s.kind == ANS_IND ? hr_reg(s.ha) << 24 : 0), mp | k << 20 });
			return true;
		}();
	}
	for (u32 i = 0; i < cy.n && ok; i++)
		add(w, W_CYCL, cy[i]);
	av_free(cy);
	return ok;
}
static void vput(avec<u8>& b, u32 v)
{
	for (; v > 0x7F; v >>= 7)
		av_add(b) = (u8)(v | 0x80);
	av_add(b) = (u8)v;
}
static u32 zz(s32 v)
{
	return (u32)v << 1 ^ (u32)(v >> 31);
}
static bool faults(wr& w)
{
	const an_mod& m = w.m;
	avec<u8>& b = w.s[W_FAUL].b;
	w.s[W_FAUL].z = 1;
	for (u32 i = 0; i < 4 * (w.ord.n + 1); i++)
		av_add(b);
	u32 k = 0;
	for (u32 i = 0; i <= w.ord.n; i++)
	{
		const u32 at = b.n;
		memcpy(b.p + 4 * i, &at, 4);
		if (i == w.ord.n)
			break;
		const an_fn& f = m.fn[w.ord[i]];
		u32 a = f.at, pc = pc_of(f);
		for (; k < m.flt.n && m.flt[k].at - f.at < f.len; k++)
		{
			const an_flt& x = m.flt[k];
			const bool ord = x.ord[0] | x.ord[1] | x.ord[2] | x.ord[3], more = x.pos != 0xFF || x.go || ord || x.said;
			FIT(!((x.at | x.gpc) & 3) && x.at >= a && pc_of(f) != AOT_NONE && (x.pos < 16 || x.pos == 0xFF), "function %08X.%u : the fault record of %08X isn't right", pc_of(f), f.var, x.gpc);
			vput(b, (x.at - a) / 4);
			vput(b, zz((s32)(x.gpc - pc) / 4));
			vput(b, zz(x.rem) << 1 | more);
			if (more)
				av_add(b) = (u8)((x.pos != 0xFF ? x.pos | AFX_POS : 0) | (x.go ? AFX_GO : 0) | (ord ? AFX_ORD : 0) | (x.said ? AFX_SAID : 0));
			if (x.go)
				av_add(b) = x.go;
			if (ord)
				raw(b, x.ord, 4);
			if (x.said)
				av_add(b) = x.said;
			a = x.at;
			pc = x.gpc;
		}
	}
	FIT(k == m.flt.n, "a fault record at %X is in no function", m.flt[k].at);
	return true;
}
static bool ways(wr& w)
{
	const avec<an_ent>& e = w.m.ent;
	for (u32 i = 0; i < e.n; i++)
	{
		FIT(!(e[i].at & 3) && (!i || e[i].gpc > e[i - 1].gpc), "two ways in at %08X", e[i].gpc);
		add(w, W_ENTR, af_ent{ e[i].gpc, e[i].at / 4 | (u32)e[i].fl << 24 });
	}
	return true;
}
static bool sects(wr& w)
{
	const an_mod& m = w.m;
	static const u8 z[W_COUNT] = { sizeof(af_info), 4, sizeof(af_text), 1, sizeof(af_rel), 1, sizeof(af_fn), sizeof(af_site), sizeof(af_cyc), 4, sizeof(af_hs), sizeof(af_hst), sizeof(af_ent), 1, sizeof(af_left), sizeof(af_wait), 1 };
	for (u32 i = 0; i < W_COUNT; i++)
		w.s[i].z = z[i];
	FIT(m.linked && !(m.c.len & 3), "a module that isn't linked");
	af_info I;
	memset(&I, 0, sizeof(I));
	I.image = m.c.len;
	I.cold = m.wait.n ? m.cold : m.c.len;
	I.enter = m.enter;
	I.back = m.back;
	I.leave = m.stub[ANT_C];
	I.calli = m.stub[ANT_CALLI];
	I.text_lo = m.lo;
	I.text_n = m.n;
	I.entry = m.entry;
	I.room = m.room;
	I.mtag = m.mtag;
	I.fault = m.fault;
	I.miss = m.miss;
	I.go = m.stub[ANT_GO];
	I.as = m.as;
	add(w, W_INFO, I);
	u32 cx[256];
	const u32 n = aot_ctx_fields(0);
	verify(n <= sizeof(cx) / 4);
	aot_ctx_fields(cx);
	for (u32 i = 0; i < n; i++)
		add(w, W_CTX, cx[i]);
	raw(w.s[W_CODE].b, m.c.p, m.c.len);
	for (u32 i = 0; i < m.relo.n; i++)
	{
		const an_reloc& r = m.relo[i];
		add(w, W_RELO, af_rel{ r.at, r.kind | (r.kind == AFR_CALL ? name(w, an_cfns[r.v].name) : r.v) << 8 });
	}
	for (u32 i = 0; w.left && i < w.left->n; i++)
	{
		const aot_leave& l = (*w.left)[i];
		add(w, W_LEFT, af_left{ l.pc, name(w, l.why) });
	}
	for (u32 i = 0; i < m.wait.n; i++)
		add(w, W_WAIT, m.wait[i]);
	FIT(w.s[W_CNAM].b.n < 1u << 24, "too many names");
	return funcs(w) && guest(w) && sites(w) && faults(w) && ways(w);
}

static void gone(wr& w)
{
	for (u32 i = 0; i < W_COUNT; i++)
		av_free(w.s[i].b);
	av_free(w.ord);
	av_free(w.maph);
}
bool an_pack(const an_mod& m, aot_mod* o, char* err, u32 cap)
{
	wr w = { m, 0, err, cap, {}, { 0, 0, 0 }, { 0, 0, 0 }, 0 };
	memset((void*)o, 0, sizeof(*o));
	if (!sects(w))
	{
		gone(w);
		return false;
	}
	const auto take = [&](u32 k, auto*& p, u32* n) {
		avec<u8>& b = w.s[k].b;
		//(never 0)
		raw(b, "", 1);
		p = (std::remove_reference_t<decltype(p)>)b.p;
		if (n)
			*n = (b.n - 1) / w.s[k].z;
		b = { 0, 0, 0 };
	};
	take(W_INFO, o->info, 0);
	take(W_TEXT, o->text, &o->ntext);
	take(W_CODE, o->code, 0);
	take(W_RELO, o->rel, &o->nrel);
	take(W_CNAM, o->cnam, &o->ncnam);
	take(W_FUNC, o->fn, &o->nfn);
	take(W_SITE, o->site, &o->nsite);
	take(W_CYCL, o->cyc, &o->ncyc);
	take(W_MAPS, o->maps, &o->nmaps);
	take(W_HSAV, o->hs, &o->nhs);
	take(W_HSTA, o->hst, &o->nhst);
	take(W_ENTR, o->ent, &o->nent);
	take(W_FAUL, o->flt, &o->nflt);
	take(W_LEFT, o->left, &o->nleft);
	take(W_WAIT, o->wait, &o->nwait);
	gone(w);
	return true;
}
void an_unpack(aot_mod* o)
{
	const void* const p[] = { o->info, o->text, o->code, o->rel, o->cnam, o->fn, o->site, o->cyc, o->maps, o->hs, o->hst, o->ent, o->flt, o->left, o->wait };
	for (const void* q : p)
		free((void*)q);
	memset((void*)o, 0, sizeof(*o));
}

//---- the file ----
static bool all(int fd, const void* p, size_t n)
{
	for (const char* q = (const char*)p; n;)
	{
		const ssize_t k = write(fd, q, n);
		if (k < 0 && errno == EINTR)
			continue;
		if (k <= 0)
			return false;
		q += k;
		n -= (size_t)k;
	}
	return true;
}
//halves of path nobody writes any more
static void stale(const char* path)
{
	char dir[4096];
	const char* const s = strrchr(path, '/');
	snprintf(dir, sizeof(dir), "%.*s", s ? std::max((int)(s - path), 1) : 1, s ? path : ".");
	const char* const b = s ? s + 1 : path;
	const size_t l = strlen(b);
	DIR* d = opendir(dir);
	while (const dirent* e = d ? readdir(d) : 0)
	{
		char* q;
		if (strncmp(e->d_name, b, l) || e->d_name[l] != '.')
			continue;
		const long pid = strtol(e->d_name + l + 1, &q, 10);
		if (pid <= 0 || strcmp(q, ".tmp") || !kill((pid_t)pid, 0) || errno != ESRCH)
			continue;
		char p[8300];
		snprintf(p, sizeof(p), "%s/%s", dir, e->d_name);
		remove(p);
	}
	if (d)
		closedir(d);
}
static bool put_file(wr& w, const aot_about& a, const char* path)
{
	static const char kId[W_COUNT][5] = { "INFO", "CTX ", "TEXT", "CODE", "RELO", "CNAM", "FUNC", "SITE", "CYCL", "MAPS", "HSAV", "HSTA", "ENTR", "FAUL", "LEFT", "WAIT", "VERT" };
	af_sect t[W_COUNT];
	u32 at = sizeof(af_head) + sizeof(t), nf = 0;
	for (u32 i = 0; i < W_COUNT; i++)
	{
		at = (at + 31) & ~31u;
		const wsect& s = w.s[i];
		memcpy(t[i].id, kId[i], 4);
		t[i].ofs = at;
		t[i].bytes = s.b.n;
		t[i].esize = s.z;
		t[i].count = s.b.n / s.z;
		t[i].crc = aot_crc(0, s.b.p, s.b.n);
		at += s.b.n;
	}
	af_head h = { { 'N', 'A', 'O', 'T' }, AF_FORMAT, W_COUNT, aot_crc(0, t, sizeof(t)) };
	avec<u8> b = { 0, 0, 0 };
	raw(b, &h, sizeof(h));
	raw(b, t, sizeof(t));
	static const u8 zero[32] = {};
	for (u32 i = 0; i < W_COUNT; i++)
	{
		raw(b, zero, t[i].ofs - b.n);
		raw(b, w.s[i].b.p, w.s[i].b.n);
	}
	for (u32 i = 0; i < w.m.fn.n; i++)
		nf += w.m.fn[i].pc != AOT_NONE;
	const aot_id& id = *a.id;
	u8 x[32];
	char sha[65], dol[65], when[32], title[256];
	aot_sha_of(b.p, b.n, x);
	aot_hex(x, 32, sha);
	aot_hex(id.dol, 32, dol);
	snprintf(title, sizeof(title), "%s", id.title);
	std::replace(title, title + strlen(title), '\n', ' ');
	aot_text tt;
	aot_text_make(tt, title, (u32)strlen(title));
	const time_t now = time(0);
	tm g;
	gmtime_r(&now, &g);
	strftime(when, sizeof(when), "%Y-%m-%dT%H:%M:%SZ", &g);
	avec<u8> o = { 0, 0, 0 };
	const auto line = [&](const char* k, const char* v) {
		raw(o, k, (u32)strlen(k));
		raw(o, v, (u32)strlen(v));
		raw(o, "\n", 1);
	};
	const auto numb = [&](const char* k, u32 v) {
		char s[16];
		snprintf(s, sizeof(s), "%u", v);
		line(k, s);
	};
	tt.p[tt.n ? tt.n - 1 : 0] = 0;
	const aot_text& c = *a.config;
	//(what is in front of its end decides binary-offset , whose digits are in there)
	u32 ofs = AF_PAGE;
	for (;;)
	{
		o.n = 0;
		line("ngcaot 1", "");
		line("game: ", id.game);
		line("title: ", tt.p);
		line("dol-sha256: ", dol);
		numb("dol-bytes: ", id.bytes);
		line("version: ", aot_version());
		line("flags: ", a.flags);
		line("config-sha256: ", c.hash);
		numb("binary-offset: ", ofs);
		numb("binary-bytes: ", b.n);
		line("binary-sha256: ", sha);
		line("module: ", "main");
		numb("functions: ", nf);
		line("built: ", when);
		numb("config: ", c.lines);
		for (const char *p = c.p, *e = c.p + c.n; p < e;)
		{
			const u32 n = (u32)((const char*)memchr(p, '\n', (size_t)(e - p)) - p) + 1;
			raw(o, "| ", 2);
			raw(o, p, n);
			p += n;
		}
		line("end", "");
		if (o.n <= ofs)
			break;
		ofs = (o.n + AF_PAGE - 1) & ~(u32)(AF_PAGE - 1);
	}
	while (o.n < ofs)
		raw(o, "\n", 1);
	aot_text_free(tt);
	char tmp[4200];
	snprintf(tmp, sizeof(tmp), "%s.%d.tmp", path, (int)getpid());
	bool ok = o.n < AF_TEXT_MAX || no(w.err, w.cap, "the text at its start would be %u bytes , %u at most : a smaller config", o.n, AF_TEXT_MAX);
	if (ok)
	{
		stale(path);
		const int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
		ok = fd >= 0 && all(fd, o.p, o.n) && all(fd, b.p, b.n) && !fsync(fd);
		if (fd >= 0)
			ok = !close(fd) && ok;
		if (!ok)
			no(w.err, w.cap, "can't write %s : %s", tmp, strerror(errno));
	}
	av_free(o);
	av_free(b);
	if (ok)
	{
		aot_want q;
		memset((void*)&q, 0, sizeof(q));
		memcpy(q.game, id.game, sizeof(q.game));
		memcpy(q.dol, id.dol, 32);
		q.version = aot_version();
		q.flags = a.flags;
		q.config = c.hash;
		char e[400];
		const aot_mod* const r = aot_file_load(tmp, q, e, sizeof(e));
		ok = r || no(w.err, w.cap, "what was written can't be read back : %s", e);
		aot_file_free(r);
	}
	if (ok && rename(tmp, path))
		ok = no(w.err, w.cap, "can't rename %s : %s", tmp, strerror(errno));
	if (!ok)
	{
		remove(tmp);
		return false;
	}
	char dir[4096];
	const char* const s = strrchr(path, '/');
	snprintf(dir, sizeof(dir), "%.*s", s ? std::max((int)(s - path), 1) : 1, s ? path : ".");
	const int fd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (fd >= 0)
	{
		fsync(fd);
		close(fd);
	}
	return true;
}
bool aot_file_write(const an_mod& m, const aot_about& a, const char* path, char* err, u32 cap)
{
	wr w = { m, a.left, err, cap, {}, { 0, 0, 0 }, { 0, 0, 0 }, 0 };
	//(none : its head alone)
	static const u8 kNone[64] = { 'X', 'K', 'R', 'N' };
	raw(w.s[W_VERT].b, a.vert ? a.vert : kNone, a.vert ? a.nvert : (u32)sizeof(kNone));
	const bool ok = sects(w) && put_file(w, a, path);
	gone(w);
	return ok;
}

//---- the vertex kernels ---- (gx/xf/xk_file.cpp makes them)
struct vsaid
{
	u32 n, none, bytes;
};
static void v_said(void* p, u32 i, const xk_ent* e)
{
	vsaid& v = *(vsaid*)p;
	char b[XK_NAME];
	xk_name(&e->key, b);
	if (e->st == XKS_OK)
		printf("aot: vertex kernel : %u bytes , %u insns , %.1f cycles , %u spills , %.2f s : %s\n", e->bytes, e->r.ins, (f64)e->r.cyc / 10, e->r.spills, (f64)e->us / 1e6, b);
	else
	{
		v.none++;
		printf("aot: vertex kernel : none , %s : %s\n", e->why, b);
	}
	v.bytes += e->bytes;
	aot_did(i + 1, v.n);
}
//the section VERT , malloc'd
static u8* verts(const aot_config& c, u32* n, vsaid& v, char* err, u32 cap)
{
	v = { c.vert.n, 0, 0 };
	aot_next(AOT_VERT);
	aot_did(0, v.n);
	u8* const o = (u8*)malloc(xk_file_cap(v.n));
	verify(o != 0);
	*n = xk_file_make(c.vert.p, v.n, o, v_said, &v, err, cap);
	if (*n)
		return o;
	free(o);
	return 0;
}

//---- the build ----
#define AB_CODE (64u << 20)//what a site's 24 bits reach
int aot_build(aot_prog& p, const aot_args& a, const aot_id& id, const aot_text& cfg)
{
	char err[1024], flags[256], path[4096], h[17], b[17];
	//(first : what it needs is gone again before the rest takes more)
	u8* vert = 0;
	u32 nvert = 0;
	vsaid vs = {};
	if (p.cfg->vert.n)
	{
		vert = verts(*p.cfg, &nvert, vs, err, sizeof(err));
		if (!vert)
		{
			printf("aot: stopped : the vertex kernels : %s\n", err);
			return 3;
		}
	}
	aot_next("code");
	an_mod m;
	u8* const code = (u8*)malloc(AB_CODE);
	nir_arena* const ar = nir_arena_new();
	verify(code != 0 && ar != 0);
	an_init(m, code, AB_CODE, 0);
	avec<aot_leave> left = { 0, 0, 0 };
	u32 bad = 0, lo = 0xFFFFFFFF, hi = 0, nosp = 0, dup = 0, did = 0, all = 0;
	for (u32 i = 0; i < aot_nbase(p); i++)
		all += p.fn[i].ni;
	for (u32 i = 0; i < aot_nbase(p); i++)
	{
		const aot_fn& g = p.fn[i];
		aot_did(did, all);
		did += g.ni;
		const char* const why = g.fl & AFN_BIG ? "too big" : g.fl & AFN_BAD    ? "not code"
		                                                     : g.fl & AFN_LEFT ? "left out by the config"
		                                                                       : 0;
		if (why)
		{
			av_add(left) = aot_leave{ g.pc, why };
			continue;
		}
		dup += (g.fl & AFN_DUP) != 0;
		for (u32 v = 0; v < g.nv; v++)
		{
			//(all its calls are inlined)
			if (p.var[g.v0 + v].none)
				continue;
			nfn f;
			f.ar = ar;
			bool ok = aot_ir(f, p, i, v, AIR_AFTER, err, sizeof(err)) && aot_ir_final(f, err, sizeof(err), aot_cur.nopass);
			p.fn[p.var[g.v0 + v].at].sum.nonote = aot_cur.nonote;
			if (ok && !f.fr.on)
				ok = no(err, sizeof(err), "it has no native frame (nopass frame or alloc)");
			if (ok && !an_add(m, f, v))
				ok = no(err, sizeof(err), "the encoder: %s", nir_fail_msg(f));
			if (ok)
				continue;
			printf("aot: refused : %08X.%u  insns %u : %s\n", g.pc, v, g.ni, err);
			bad++;
			if (!v)
			{
				av_add(left) = aot_leave{ g.pc, "refused" };
				p.fn[i].fl |= AFN_LEFT;
				break;
			}
		}
	}
	aot_fprs_say(p);
	aot_nonote_say(p, false);
	m.entry = p.entry;
	const u32 nf = m.fn.n;
	for (u32 i = 0; i < nf; i++)
		nosp += m.fn[i].nosp;
	for (u32 i = 0; i < p.sect.n; i++)
		if (p.sect[i].kind == AX_TEXT)
		{
			lo = std::min(lo, p.sect[i].addr);
			hi = std::max(hi, p.sect[i].addr + p.sect[i].size);
		}
	aot_next("link");
	int rv = 0;
	if (bad && !a.keep_going)
	{
		printf("aot: stopped : %u refused , no file is written\n", bad);
		rv = 3;
	}
	else if (!an_sides(m, p, AIR_AFTER, AOT_NONE, err, sizeof(err)))
	{
		printf("aot: stopped : the side blocks : %s\n", err);
		rv = 3;
	}
	else if (!an_link(m, lo & ~3u, (hi - (lo & ~3u) + 3) / 4))
	{
		printf("aot: stopped : the linker : %s\n", m.why[0] ? m.why : m.c.oflow ? "more than 64 mb of code , or a branch too far"
		                                                                        : "a branch goes nowhere");
		rv = 3;
	}
	else
	{
		//(called natively by nobody : AOT-FILE.md 6.3)
		for (u32 i = 0; i < m.ent.n; i++)
			if (const u32 k = m.ent[i].fl & AFE_STD ? aot_fn_at(p, m.ent[i].gpc) : AOT_NONE; k != AOT_NONE && (p.fn[k].fl & AFN_CTXSW))
				m.ent[i].fl |= AFE_NOCALL;
		an_known(m, p);
		aot_flags_text(flags, sizeof(flags));
		aot_build_id(flags, cfg.hash, b);
		aot_hex(id.dol, 8, h);
		snprintf(path, sizeof(path), "%s/%s-%s-%s.ngcaot", a.build, id.game, h, b);
		aot_next("write");
		const aot_about q = { &id, &cfg, flags, &left, vert, nvert };
		if (!aot_file_write(m, q, path, err, sizeof(err)))
		{
			printf("aot: stopped : the file : %s\n", err);
			rv = AOX_WRITE;
		}
		else
		{
			//(what isn't in it , or only in part)
			for (u32 i = 0; i < left.n; i++)
				printf("aot: left to the jit : %08X  %s\n", left[i].pc, left[i].why);
			printf("aot: functions %u  code %u bytes  sites %u  left to the jit %u  r1 not known all the way %u  w/ shared code %u\n", nf, m.c.len, m.site.n, left.n, nosp, dup);
			printf("aot: ways in %u : functions %u , places joined %u , side blocks %u (%u bytes)\n", m.ent.n, m.st.std, m.st.joined, m.st.parts, m.st.side);
			if (vs.n)
				printf("aot: vertex kernels %u  code %u bytes  can't be yet %u\n", vs.n - vs.none, vs.bytes, vs.none);
			printf("aot: %s\n", path);
			if (bad)
				printf("aot: --aot-keep-going : %u refused , they are the jit's in this file\n", bad);
			rv = bad ? 1 : 0;
		}
	}
	av_free(left);
	an_free(m);
	nir_arena_free(ar);
	free(code);
	free(vert);
	return rv;
}
