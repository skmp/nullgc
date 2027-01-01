//the aot file (aot_file.h , docs/dynarec/AOT-FILE.md 1 , 2 , 7) : read , checked , put in its place , looked for at the start . who writes
//it : aot_build.cpp
#define _FILE_OFFSET_BITS 64//(readdir gives up on a big directory's places else)
#include "aot_file.h"
#include "aot_run.h"
#include "aot_sha.h"
#include "gc/gc_config.h"
#include "gc/gc_context.h"
#include "gc/mmio.h"
#include "gc/bootrom/boot.h"
#include "gc/gx/xf/xk.h"
#include "gc/jit/a32.h"
#include "gc/jit/a32_regs.h"
#include "gc/jit/jit.h"
#include "gc/jit/passes.h"
#include "platform/plat.h"
#include <algorithm>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <memory>
#include <stdarg.h>

extern const char aot_version_hex[];//(made by cmake/aot_version.cmake)
const char* aot_version()
{
	return aot_version_hex;
}
//what the code generator asks , no more : --smc , --jit-regions , --idle-skip are the jit's own
u32 aot_flags_text(char* b, u32 cap)
{
	return (u32)snprintf(b, cap, "a32 fp=%s hptr=%u cycles=%s irqregs=%s alias=%s gx=%s fifo=%s trace=%s", jit_fp_name(), a32_mem_hp, jit_cycle_full ? "full" : "reduced", jit_irq_regs ? "keep" : "drop", jit_alias_guard ? "on" : "off", gc_cfg.gx_relaxed && !gc_cfg.gx_inline ? "relaxed" : "strict", gc_cfg.wii_fifo ? "wii" : "gc", mmio_trace ? "on" : "off");
}

static bool no(char* err, u32 cap, const char* fmt, ...) NGC_PRINTF(3, 4);
static bool no(char* err, u32 cap, const char* fmt, ...)
{
	va_list a;
	va_start(a, fmt);
	vsnprintf(err, cap, fmt, a);
	va_end(a);
	return false;
}

//---- a config's text ----
void aot_text_make(aot_text& t, const char* s, u32 n)
{
	t.p = (char*)malloc(4 * (size_t)n + 2);
	verify(t.p != 0);
	t.n = t.lines = 0;
	aot_sha h;
	aot_sha_init(h);
	for (u32 i = 0; i < n;)
	{
		u32 e = i;
		while (e < n && s[e] != '\n')
			e++;
		u32 l = e;
		if (l > i && s[l - 1] == '\r')
			l--;
		char* const q = t.p + t.n;
		for (; i < l; i++)
		{
			const u8 c = s[i] == '\t' ? ' ' : (u8)s[i];
			if (c >= 0x20 && c < 0x7F)
				t.p[t.n++] = (char)c;
			else
			{
				static const char x[] = "0123456789abcdef";
				const char k[4] = { '\\', 'x', x[c >> 4], x[c & 15] };
				memcpy(t.p + t.n, k, 4);
				t.n += 4;
			}
		}
		i = e + 1;
		const char *a = q, *b = std::find(q, t.p + t.n, '#');
		while (a < b && *a == ' ')
			a++;
		while (a < b && b[-1] == ' ')
			b--;
		if (a < b)
		{
			aot_sha_add(h, a, (size_t)(b - a));
			aot_sha_add(h, "\n", 1);
		}
		t.p[t.n++] = '\n';
		t.lines++;
	}
	t.p[t.n] = 0;
	u8 d[32];
	aot_sha_end(h, d);
	aot_hex(d, 32, t.hash);
}
bool aot_text_load(aot_text& t, const char* path)
{
	plat_file* f = plat_file_open(path, PLAT_FILE_READ);
	const u64 n = f ? plat_file_size(f) : 0;
	char* p = f && n <= AF_TEXT_MAX ? (char*)malloc((size_t)n + 1) : 0;
	const bool ok = p && plat_file_read(f, 0, p, (u32)n) == n;
	if (ok)
		aot_text_make(t, p, (u32)n);
	free(p);
	if (f)
		plat_file_close(f);
	return ok;
}
void aot_text_free(aot_text& t)
{
	free(t.p);
	memset((void*)&t, 0, sizeof(t));
}
void aot_build_id(const char* flags, const char* config, char* o)
{
	char t[1024];
	const int n = snprintf(t, sizeof(t), "version: %s\nflags: %s\nconfig-sha256: %s\n", aot_version(), flags, config);
	verify(n > 0 && n < (int)sizeof(t));
	u8 h[32];
	aot_sha_of(t, (size_t)n, h);
	aot_hex(h, 8, o);
}

//---- the program ----
struct psrc
{
	plat_file* f;
	u64 ofs;
};
static bool p_read(const psrc& s, u64 ofs, void* p, u32 n)
{
	return plat_file_read(s.f, s.ofs + ofs, p, n) == n;
}
static bool dol_id(const psrc& s, aot_id& id)
{
	u8 h[DOL_HDR_SIZE];
	if (!p_read(s, 0, h, sizeof(h)))
		return false;
	u64 e = sizeof(h);
	for (u32 i = 0; i < 18; i++)
		if (const u32 n = boot_be32(&h[DOL_SIZE + i * 4]))
			e = std::max(e, (u64)boot_be32(&h[DOL_OFS + i * 4]) + n);
	if (e > 2 * RAM_SIZE)
		return false;
	aot_sha x;
	aot_sha_init(x);
	static u8 b[1 << 16];
	for (u64 i = 0; i < e; i += sizeof(b))
	{
		const u32 n = (u32)std::min(e - i, (u64)sizeof(b));
		if (!p_read(s, i, b, n))
			return false;
		aot_sha_add(x, b, n);
	}
	aot_sha_end(x, id.dol);
	id.bytes = (u32)e;
	return true;
}
static const char* base(const char* path)
{
	const char* s = strrchr(path, '/');
	return s ? s + 1 : path;
}
bool aot_identify(const char* dol, const char* disc, aot_id& id, char* err, u32 cap)
{
	memset(&id, 0, sizeof(id));
	const char* const path = dol ? dol : disc;
	psrc s = { path ? plat_file_open(path, PLAT_FILE_READ) : 0, 0 };
	if (!s.f)
		return no(err, cap, "can't read %s", path ? path : "nothing");
	bool ok = true;
	if (dol)
	{
		snprintf(id.game, sizeof(id.game), "dol");
		snprintf(id.title, sizeof(id.title), "%s", base(dol));
	}
	else
	{
		u8 h[GCM_HDR_SIZE];
		ok = p_read(s, 0, h, sizeof(h)) && boot_be32(&h[OSG_DISC_MAGIC]) == GCM_MAGIC;
		for (u32 i = 0; i < 6 && ok; i++)
			id.game[i] = isalnum(h[i]) && h[i] < 0x80 ? (char)h[i] : '_';
		if (ok)
			memcpy(id.title, &h[0x20], sizeof(id.title) - 1);
		s.ofs = ok ? boot_be32(&h[GCM_DOL_OFS]) : 0;
	}
	const bool is = ok;
	ok = ok && dol_id(s, id);
	plat_file_close(s.f);
	return ok || no(err, cap, is ? "%s: no executable in it" : "%s: no disc image", path);
}
//path's directory
static void dir_of(const char* path, char* o, u32 cap)
{
	const char* s = strrchr(path, '/');
	snprintf(o, cap, "%.*s", s ? std::max((int)(s - path), 1) : 1, s ? path : ".");
}
static bool there(const char* path)
{
	plat_file* f = plat_file_open(path, PLAT_FILE_READ);
	if (f)
		plat_file_close(f);
	return f != 0;
}
bool aot_config_find(const aot_id& id, const char* prog, const char* cache, char* path, u32 cap)
{
	char d[2][4096], h[17];
	dir_of(prog, d[0], sizeof(d[0]));
	snprintf(d[1], sizeof(d[1]), "%s/..", cache ? cache : "");
	aot_hex(id.dol, 8, h);
	for (u32 i = 0; i < (cache ? 2u : 1u); i++)
	{
		snprintf(path, cap, "%s/aotconfig/%s-%s.cfg", d[i], id.game, h);
		if (there(path))
			return true;
		//(without a disc the name says nothing)
		snprintf(path, cap, "%s/aotconfig/%s.cfg", d[i], id.game);
		if (strcmp(id.game, "dol") && there(path))
			return true;
	}
	return false;
}

//---- reading it ----
u32 aot_ctx_fields(u32* o)
{
	u32 n = 0;
	const auto at = [&](u32 v) {
		if (o)
			o[n] = v;
		n++;
	};
	at(sizeof(gc_context));
	for (u32 s = 0; s < S_GUEST_END; s++)
		at((u32)slot_inf(s).ofs);
#define F(f) at((u32)CTX_OFS(f))
	F(pc), F(npc), F(exc_pending), F(spr_srr0), F(spr_srr1), F(spr_wpar), F(dc), F(scyc), F(snext), F(mtag), F(exc_taken), F(fpden);
	F(gp_fill), F(gp_bursts), F(gp_lim), F(gp_wptr), F(gp_buf), F(spr), F(AN_SP_LIM), F(AN_FAST), F(AN_GO), F(AN_LATE), F(AN_SIDE), F(AN_TCYC), F(AN_TDEC), F(AN_TTB), F(AN_QUIET), F(AN_GCODE), F(AN_WANT), F(AN_SSLICE), F(AN_SFREE), F(AN_SLICES), F(AN_DCREF), F(pi), F(gx);
#undef F
	return n;
}

bool aot_flt_next(const u8*& p, const u8* e, aot_fltr& x)
{
	u32 v[3];
	for (u32 k = 0; k < 3; k++)
	{
		v[k] = 0;
		for (u32 s = 0;; s += 7)
		{
			if (p == e || s > 28 || (s == 28 && *p > 15))
				return false;
			v[k] |= (u32)(*p & 0x7F) << s;
			if (!(*p++ & 0x80))
				break;
		}
	}
	x.at += 4 * v[0];
	x.gpc += 4 * (v[1] >> 1 ^ (0 - (v[1] & 1)));
	const u32 r = v[2] >> 1;
	x.rem = (s32)(r >> 1 ^ (0 - (r & 1)));
	x.pos = 0xFF;
	x.go = 0;
	memset(x.ord, 0, sizeof(x.ord));
	x.said = AFL_NONE;
	if (!(v[2] & 1))
		return true;
	if (p == e)
		return false;
	const u8 b = *p++;
	if ((u32)(e - p) < (b & AFX_GO ? 1u : 0u) + (b & AFX_ORD ? 4u : 0u) + (b & AFX_SAID ? 1u : 0u))
		return false;
	x.pos = b & AFX_POS ? b & 15 : 0xFF;
	if (b & AFX_GO)
		x.go = *p++;
	if (b & AFX_ORD)
	{
		memcpy(x.ord, p, 4);
		p += 4;
	}
	if (b & AFX_SAID)
		x.said = *p++;
	return !(b & AFX_SAID) || x.said == AFL_SAID || x.said == AFL_MOVED;
}

struct rng
{
	u32 lo, hi, fn;
};
struct rd
{
	aot_mod m;
	char* why;
	u32 cap;
	const u32* ctx;
	u32 nctx;
	bool other;//it isn't damaged , another build made it
};
static bool in_ram(u32 a, u32 n)
{
	return a >= 0x80000000u && a - 0x80000000u <= RAM_SIZE && n <= RAM_SIZE - (a - 0x80000000u);
}
static u32 word(const u8* p)
{
	return p[0] | (u32)p[1] << 8 | (u32)p[2] << 16 | (u32)p[3] << 24;
}
//a register's byte : one there is , or a spill slot of the function's frame
static bool reg_ok(const af_fn& f, u32 h)
{
	if (sm_sp(h))
		return f.spl + sm_spn(h) < f.slots;
	const u32 r = hr_reg(h);
	return h != HR_NONE && (hr_cls(h) == A32C_G ? r < 15 && r != A_SP : hr_cls(h) <= A32C_D && r < 32);
}
static bool slot_ok(u32 s, bool mem)
{
	return s < S_GUEST_END || (mem && (s == S_GP || (s >= S_MEM && s - S_MEM < S_GUEST_END)));
}
//map w (its header) of a site of f
static bool map_ok(const aot_mod& m, const af_fn& f, const u32* w)
{
	const u32 n = w[0] & 0xFF;
	for (u32 i = 1; i <= n; i++)
	{
		const u32 k = w[i] & 15, s = w[i] >> 4 & 0xFFF, l = w[i] >> 16, h = l & 0xFF, x = l >> 8;
		if (k >= AFM_COUNT || !slot_ok(s, true) || i + af_words(k) - 1 > n)
			return false;
		bool ok = true;
		switch (k)
		{
		case AFM_REG:
		case AFM_WORD:
		case AFM_ADD:
			ok = reg_ok(f, h);
			break;
		case AFM_SPILL:
			ok = f.spl + l < f.slots;
			break;
		case AFM_F32:
			ok = reg_ok(f, h) && (!x || f.pfl + (x - 1) / 2 < f.slots);
			break;
		case AFM_HPTR:
		case AFM_CMPS:
		case AFM_CMPU:
			ok = reg_ok(f, h) && (x == HR_NONE || reg_ok(f, x));
			break;
		case AFM_CMP:
			ok = slot_ok(h, false) && ((l >> 9 & 1) || slot_ok(w[i + 1], false));
			break;
		case AFM_CTX:
			ok = slot_ok(l, false);
			break;
		}
		if (!ok)
			return false;
		i += af_words(k) - 1;
	}
	return (w[0] >> 8) <= m.nhst;
}
static bool name_ok(const aot_mod& m, u32 v)
{
	return v < m.ncnam && (!v || !m.cnam[v - 1]);
}
//add , sub w/ an immediate
static bool is_adi(u32 w)
{
	return (w & 0x0FE00000) == 0x02800000 || (w & 0x0FE00000) == 0x02400000;
}
static u32 rel_z(const af_rel& r)
{
	const u32 k = r.k & 0xFF;
	return k == AFR_POOL ? 4 * (r.k >> 8) : k == AFR_MOV || k == AFR_TAB ? 8
	                                                                     : 4;
}
static bool rel_ok(const aot_mod& m, const af_rel& r, u32* n)
{
	const u32 k = r.k & 0xFF, v = r.k >> 8, z = rel_z(r);
	*n = z;
	if ((r.at & 3) || r.at > m.info->image || m.info->image - r.at < z)
		return false;
	const u32 a = word(m.code + r.at), b = z == 8 ? word(m.code + r.at + 4) : 0;
	switch (k)
	{
	case AFR_CALL:
		return name_ok(m, v) && (a & 0x0E000000) == 0x0A000000 && a >> 28 != 15;
	case AFR_WORD:
		return !v && a < m.info->cold && !(a & 3);
	case AFR_MOV:
		//(a switch's is its table's less its lowest number : anywhere)
		return !v && (a & 0x0FF00000) == 0x03000000 && (b & 0x0FF00000) == 0x03400000 && !((a ^ b) & 0xF000F000);
	case AFR_POOL:
		return z && r.at >= m.info->cold;
	case AFR_TAB:
		return !v && is_adi(a) && is_adi(b) && !((a ^ b) & 0xFFFFF000);
	}
	return false;
}
static u32 imm16(u32 w)
{
	return (w >> 4 & 0xF000) | (w & 0xFFF);
}
//a branch to an offset ; the mode's own (blx) isn't one
static bool is_b(u32 w)
{
	return (w & 0x0E000000) == 0x0A000000 && w >> 28 != 15;
}
static u32 b_to(u32 w, u32 at)
{
	return at + 8 + ((w & 0xFFFFFF) ^ 0x800000) * 4 - 0x2000000;
}
static u32 b_put(u32 w, u32 at, u32 to)
{
	return (w & 0xFF000000) | ((to - at - 8) >> 2 & 0xFFFFFF);
}
u32 aot_piece(const aot_mod* m, u32 at)
{
	const af_wait *b = m->wait, *e = b + m->nwait, *x = std::upper_bound(b, e, at, [](u32 v, const af_wait& k) { return v < k.at; });
	return x == b || at >= m->info->image ? AF_NONE : (u32)(x - b) - 1;
}
static u32 w_end(const aot_mod& m, u32 k)
{
	return k + 1 < m.nwait ? m.wait[k + 1].at : m.info->image;
}
static const af_rel* rel_at(const aot_mod& m, u32 at)//the first one there or behind
{
	return std::lower_bound(m.rel, m.rel + m.nrel, at, [](const af_rel& r, u32 v) { return r.at < v; });
}
static const af_ent* ent_at(const aot_mod& m, u32 pc)
{
	const af_ent *e = m.ent + m.nent, *x = std::lower_bound(m.ent, e, pc, [](const af_ent& a, u32 v) { return a.gpc < v; });
	return x != e && x->gpc == pc ? x : 0;
}
//the cold area is pieces , nothing goes across a border but branches to where one begins . the first one that isn't so , AF_NONE
static u32 pieces(const aot_mod& m)
{
	const af_info& I = *m.info;
	if (m.nwait ? m.wait[0].at != I.cold : I.cold != I.image)
		return 0;
	for (u32 i = 0; i < m.nwait; i++)
	{
		const af_wait& w = m.wait[i];
		const u32 e = w_end(m, i);
		const af_ent* const x = w.pc ? ent_at(m, w.pc) : 0;
		if ((w.at & 3) || e <= w.at || e > I.image || (w.pc && (!x || (x->a >> 24 & AFE_STD) || (x->a & 0xFFFFFF) * 4 != w.at)))
			return i;
	}
	for (u32 i = 0; i < m.nent; i++)
	{
		const u32 at = (m.ent[i].a & 0xFFFFFF) * 4, k = aot_piece(&m, at);
		if (m.ent[i].a >> 24 & AFE_STD ? k != AF_NONE : k == AF_NONE || m.wait[k].at != at || m.wait[k].pc != m.ent[i].gpc)
			return k == AF_NONE ? 0 : k;
	}
	for (u32 i = 0; i < m.nfn; i++)
	{
		const af_fn& f = m.fn[i];
		const u32 k = aot_piece(&m, f.at), e = k == AF_NONE ? I.cold : w_end(m, k);
		if (f.at + f.len > e || (f.clen && (f.cat < (k == AF_NONE ? 0 : m.wait[k].at) || f.cat + f.clen > e)) || ((f.fl & AFF_SIDE) != 0) != (k != AF_NONE))
			return k == AF_NONE ? 0 : k;
	}
	const af_rel* r = rel_at(m, I.cold);
	if (r != m.rel && r[-1].at + rel_z(r[-1]) > I.cold)
		return 0;
	for (u32 i = 0; i < m.nwait; i++)
	{
		const u32 e = w_end(m, i);
		for (u32 a = m.wait[i].at; a < e; a += 4)
		{
			if (r != m.rel + m.nrel && r->at == a)
			{
				const u32 k = r->k & 0xFF, n = rel_z(*r++);
				//(calli is no piece , nor does a piece know where another one is)
				if (k == AFR_TAB || k == AFR_WORD || n > e - a || (k == AFR_MOV && ((imm16(word(m.code + a)) | imm16(word(m.code + a + 4)) << 16) >= I.cold)))
					return i;
				a += n - 4;
				continue;
			}
			const u32 w = word(m.code + a), to = b_to(w, a);
			if (!is_b(w) || (to >= m.wait[i].at && to < e) || to < I.cold)
				continue;
			if (const u32 k = aot_piece(&m, to); k == AF_NONE || m.wait[k].at != to)
				return i;
		}
	}
	return AF_NONE;
}
//what is loaded at the start has no branch to a piece , it isn't there : the first one's place , AF_NONE . its constants (nothing but the
//load says that they are) may look like one
static u32 to_piece(const aot_mod& m)
{
	const u32 cold = m.info->cold, all = m.info->image;
	std::unique_ptr<u8[]> data(new u8[cold / 4 + 1]());
	const af_rel *r = m.rel, *const re = r + m.nrel;
	for (u32 a = 0; a < cold; a += 4)
	{
		if (r != re && r->at == a)
		{
			a += rel_z(*r++) - 4;
			continue;
		}
		if (data[a / 4])
			continue;
		const u32 w = word(m.code + a);
		if (is_b(w) && b_to(w, a) - cold < all - cold)
			return a;
		//ldr , vldr off pc
		const bool f = (w & 0x0F3F0E00) == 0x0D1F0A00;
		if (!f && (w & 0x0F7F0000) != 0x051F0000)
			continue;
		const u32 o = f ? (w & 0xFF) * 4 : w & 0xFFF, at = w >> 23 & 1 ? a + 8 + o : a + 8 - o;
		for (u32 i = 0; i < (f && (w >> 8 & 1) ? 2u : 1u); i++)
			if (at + 4 * i < cold)
				data[at / 4 + i] = 1;
	}
	return AF_NONE;
}
//every index , every place . who is refused here was written by something else than this : nothing of it is used
static bool sound(rd& R)
{
	const aot_mod& m = R.m;
	const af_info& I = *m.info;
	const auto bad = [&](const char* what, u32 i) { return no(R.why, R.cap, "damaged : %s %u isn't right", what, i); };
	const u32 z = I.image;
	const auto at = [&](u32 a) { return !(a & 3) && a < I.cold; };
	if ((z & 3) || I.cold > z || (I.cold & 3) || !at(I.enter) || !at(I.back) || !at(I.leave) || !at(I.calli) || !at(I.miss) || !at(I.fault) || !at(I.go) || (I.text_lo & 0xFFF) || I.text_n > RAM_SIZE / 4 || !in_ram(I.text_lo, 4 * I.text_n) || !in_ram(I.entry, 4) || (I.entry & 3) || !I.room || I.room > 1u << 20 || I.mtag > 0xFFFF || I.as > (AFI_CODE | AFI_OBS))
		return bad("INFO", 0);
	if (I.module)
		return no(R.why, R.cap, "a side file (module %u)", I.module);
	if (R.nctx != aot_ctx_fields(0))
		return no(R.why, R.cap, "another context : %u fields and not %u", R.nctx, aot_ctx_fields(0));
	static u32 cx[256];
	verify(R.nctx <= sizeof(cx) / 4);
	aot_ctx_fields(cx);
	for (u32 i = 0; i < R.nctx; i++)
		if (R.ctx[i] != cx[i])
			return no(R.why, R.cap, "another context : field %u is at %X and not %X", i, R.ctx[i], cx[i]);
	if (m.ncnam && m.cnam[m.ncnam - 1])
		return bad("CNAM", 0);
	for (u32 i = 0; i < m.nhs; i++)
		if (m.hs[i].slot >= S_GUEST_END || m.hs[i].zero || (m.hs[i].at & 3))
			return bad("HSAV", i);
	for (u32 i = 0; i < m.nhst; i++)
		if (m.hst[i].sp & 3)
			return bad("HSTA", i);
	//functions , their code a list of ranges
	std::unique_ptr<rng[]> g(new rng[2 * (size_t)m.nfn + 1]);
	u32 ng = 0;
	for (u32 i = 0; i < m.nfn; i++)
	{
		const af_fn& f = m.fn[i];
		const u32 fr = 8 * f.slots + 8 * f.nd + 4 * (u32)__builtin_popcount(f.g);
		if ((f.at & 3) || (f.len & 3) || !f.len || f.at >= z || f.len > z - f.at || (f.clen & 3) || (f.clen && ((f.cat & 3) || f.cat >= z || f.clen > z - f.cat)) || (i && f.at <= m.fn[i - 1].at))
			return bad("FUNC", i);
		if ((f.pc == AF_NONE) != ((f.fl & AFF_THUNK) != 0) || (f.pc != AF_NONE && ((f.pc & 3) || !in_ram(f.pc, 4))) || f.fl > 31 || (f.g & 0xA000) || f.d0 + f.nd > 32 || (fr & 7) || fr > I.room || f.spl > f.slots || f.pfl > f.slots || f.hs0 + f.nhs > m.nhs || f.nhs > 64)
			return bad("FUNC", i);
		g[ng++] = rng{ f.at, f.at + f.len, i };
		if (f.clen)
			g[ng++] = rng{ f.cat, f.cat + f.clen, i };
	}
	std::sort(g.get(), g.get() + ng, [](const rng& a, const rng& b) { return a.lo < b.lo; });
	for (u32 i = 1; i < ng; i++)
		if (g[i].lo < g[i - 1].hi)
			return bad("FUNC", g[i].fn);
	for (u32 i = 0; i < m.ntext; i++)
	{
		const af_text& t = m.text[i];
		if ((t.lo & 3) || (t.bytes & 3) || !t.bytes || !in_ram(t.lo, t.bytes) || t.fn >= m.nfn || m.fn[t.fn].pc == AF_NONE)
			return bad("TEXT", i);
	}
	for (u32 i = 0, e = 0; i < m.nrel; i++)
	{
		u32 n;
		if (m.rel[i].at < e || !rel_ok(m, m.rel[i], &n))
			return bad("RELO", i);
		if ((m.rel[i].k & 0xFF) == AFR_CALL && !an_cfn_find(m.cnam + (m.rel[i].k >> 8)))
			return no(R.why, R.cap, "it calls %.40s , which this build doesn't have", m.cnam + (m.rel[i].k >> 8));
		e = m.rel[i].at + n;
	}
	//the maps , one behind the other
	std::unique_ptr<u8[]> head(new u8[(size_t)m.nmaps + 1]());
	for (u32 i = 0; i < m.nmaps; i += 1 + (m.maps[i] & 0xFF))
	{
		if ((m.maps[i] & 0xFF) >= m.nmaps - i)
			return bad("MAPS", i);
		head[i] = 1;
	}
	for (u32 i = 0, q = 0; i < m.nsite; i++)
	{
		const af_site& s = m.site[i];
		const u32 a = (s.a & 0xFFFFFF) * 4, k = s.a >> 24 & 15, w = s.c & 0xFFFFF;
		if (!a || a > z || (i && a <= (m.site[i - 1].a & 0xFFFFFF) * 4) || k >= AFS_COUNT || s.a >> 31 || (s.b & 0xFFFFFF) >= RAM_SIZE / 4 || (k == AFS_IND ? s.b >> 24 >= 15 : s.b >> 24 != 0) || s.c >> 20 >= m.ncyc)
			return bad("SITE", i);
		while (q < ng && g[q].hi < a)
			q++;
		if (q == ng || g[q].lo >= a)
			return bad("SITE", i);
		if (w && (w > m.nmaps || !head[w - 1] || !map_ok(m, m.fn[g[q].fn], m.maps + w - 1)))
			return bad("the map of SITE", i);
	}
	for (u32 i = 0; i < m.nent; i++)
	{
		const af_ent& e = m.ent[i];
		const u32 fl = e.a >> 24;
		if ((e.gpc & 3) || !in_ram(e.gpc, 4) || (i && e.gpc <= m.ent[i - 1].gpc) || (e.a & 0xFFFFFF) * 4 >= z || !(fl & (AFE_STD | AFE_SIDE)))
			return bad("ENTR", i);
	}
	const u32 o0 = 4 * (m.nfn + 1);
	if (m.nflt < o0 || word(m.flt) != o0 || word(m.flt + 4 * m.nfn) != m.nflt)
		return bad("FAUL", 0);
	for (u32 i = 0; i < m.nfn; i++)
	{
		const u32 a = word(m.flt + 4 * i), b = word(m.flt + 4 * i + 4);
		const af_fn& f = m.fn[i];
		if (b < a || b > m.nflt || (b > a && (f.pc == AF_NONE || !I.fault)))
			return bad("FAUL", i);
		aot_fltr x = { f.at, f.pc, 0, 0, 0, { 0, 0, 0, 0 } };
		u32 last = 0;
		for (const u8 *p = m.flt + a, *e = m.flt + b; p < e;)
		{
			if (!aot_flt_next(p, e, x) || !((x.at - f.at < f.len) || (x.at - f.cat < f.clen)) || (last && x.at <= last) || (x.gpc & 3) || !in_ram(x.gpc, 4) || x.rem < -0x8000 || x.rem > 0x7FFF || (x.pos != 0xFF && (x.pos == 13 || x.pos == 15)))
				return bad("FAUL", i);
			last = x.at;
		}
	}
	if (const u32 i = pieces(m); i != AF_NONE)
		return bad("WAIT", i);
	if (const u32 a = to_piece(m); a != AF_NONE)
		return no(R.why, R.cap, "damaged : CODE +%X goes to a piece , that isn't there at the start", a);
	for (u32 i = 0; i < m.nleft; i++)
		if ((m.left[i].pc & 3) || !in_ram(m.left[i].pc, 4) || !name_ok(m, m.left[i].why))
			return bad("LEFT", i);
	return true;
}
static bool verts_ok(rd& R)
{
	char e[XK_NAME + 200];
	return xk_file_check(R.m.vert, R.m.nvert, e, sizeof(e)) || no(R.why, R.cap, "damaged : VERT : %s", e);
}
//the section table
static bool table_ok(rd& R, const af_head* h, const af_sect* s)
{
	return aot_crc(0, s, h->nsect * sizeof(af_sect)) == h->crc || no(R.why, R.cap, "damaged : the section table");
}
static bool head_ok(rd& R, const af_head* h, u32 n)
{
	if (n < sizeof(af_head) || memcmp(h->id, "NAOT", 4))
		return no(R.why, R.cap, "damaged : no NAOT where the binary part begins");
	if (h->format != AF_FORMAT)
	{
		R.other = true;
		return no(R.why, R.cap, "format %u , this build has %u", h->format, AF_FORMAT);
	}
	if (h->nsect > 256 || sizeof(af_head) + h->nsect * sizeof(af_sect) > n)
		return no(R.why, R.cap, "damaged : %u sections", h->nsect);
	return true;
}

//its sections , p 4 byte aligned
static bool parts(rd& R, const u8* p, u32 n)
{
	aot_mod& m = R.m;
	const af_info* info = 0;
	const struct
	{
		char id[5];
		u32 z;
		const void* p;
		u32* n;
	} kSect[] = {
		{ "INFO", sizeof(af_info), &info, 0 },
		{ "CTX ", 4, &R.ctx, &R.nctx },
		{ "TEXT", sizeof(af_text), &m.text, &m.ntext },
		{ "CODE", 1, &m.code, 0 },
		{ "RELO", sizeof(af_rel), &m.rel, &m.nrel },
		{ "CNAM", 1, &m.cnam, &m.ncnam },
		{ "FUNC", sizeof(af_fn), &m.fn, &m.nfn },
		{ "SITE", sizeof(af_site), &m.site, &m.nsite },
		{ "CYCL", sizeof(af_cyc), &m.cyc, &m.ncyc },
		{ "MAPS", 4, &m.maps, &m.nmaps },
		{ "HSAV", sizeof(af_hs), &m.hs, &m.nhs },
		{ "HSTA", sizeof(af_hst), &m.hst, &m.nhst },
		{ "ENTR", sizeof(af_ent), &m.ent, &m.nent },
		{ "FAUL", 1, &m.flt, &m.nflt },
		{ "LEFT", sizeof(af_left), &m.left, &m.nleft },
		{ "WAIT", sizeof(af_wait), &m.wait, &m.nwait },
		{ "VERT", 1, &m.vert, &m.nvert },
	};
	const u32 ns = sizeof(kSect) / sizeof(kSect[0]);
	const af_head* h = (const af_head*)p;
	const af_sect* s = (const af_sect*)(h + 1);
	if (!head_ok(R, h, n) || !table_ok(R, h, s))
		return false;
	u32 end = sizeof(af_head) + h->nsect * sizeof(af_sect), seen = 0, code = 0;
	for (u32 i = 0; i < h->nsect; i++, s++)
	{
		char id[5];
		for (u32 k = 0; k < 4; k++)
			id[k] = s->id[k] >= 0x20 && s->id[k] < 0x7F ? s->id[k] : '?';
		id[4] = 0;
		if ((s->ofs & 31) || s->ofs < end || s->ofs - end > 31 || s->ofs > n || s->bytes > n - s->ofs || (u64)s->count * s->esize != s->bytes)
			return no(R.why, R.cap, "damaged : section %s has %u bytes at %u , %u of %u", id, s->bytes, s->ofs, s->count, s->esize);
		for (u32 k = end; k < s->ofs; k++)
			if (p[k])
				return no(R.why, R.cap, "damaged : something in front of section %s", id);
		end = s->ofs + s->bytes;
		if (aot_crc(0, p + s->ofs, s->bytes) != s->crc)
			return no(R.why, R.cap, "damaged : section %s", id);
		u32 k = 0;
		while (k < ns && memcmp(kSect[k].id, s->id, 4))
			k++;
		if (k == ns)
		{
			if (s->id[0] >= 'A' && s->id[0] <= 'Z')
				return no(R.why, R.cap, "section %s , which this build doesn't know", id);
			continue;
		}
		if (seen >> k & 1)
			return no(R.why, R.cap, "damaged : two sections %s", id);
		if (s->esize != kSect[k].z)
			return no(R.why, R.cap, "section %s has records of %u bytes and not %u", id, s->esize, kSect[k].z);
		seen |= 1u << k;
		const void* q = p + s->ofs;
		memcpy((void*)kSect[k].p, &q, sizeof(q));
		if (kSect[k].n)
			*kSect[k].n = s->count;
		code = k == 3 ? s->bytes : code;
		if (!k && s->count != 1)
			return no(R.why, R.cap, "damaged : %u INFO", s->count);
	}
	for (u32 k = 0; k < ns; k++)
		if (!(seen >> k & 1))
			return no(R.why, R.cap, "damaged : no section %s", kSect[k].id);
	if (end != n)
		return no(R.why, R.cap, "damaged : %u bytes behind the last section", n - end);
	m.info = info;
	if (info->image != code)
		return no(R.why, R.cap, "damaged : INFO says %u bytes of code , there are %u", info->image, code);
	return sound(R) && verts_ok(R);
}
//.. VERT alone , of n bytes at ofs of f . o : its bytes , malloc'd (an aot_mod's room in front)
static bool vert_part(rd& R, plat_file* f, u32 ofs, u32 n, u8** o)
{
	static u8 b[sizeof(af_head) + 256 * sizeof(af_sect)];
	const af_head* const h = (const af_head*)b;
	const af_sect* const s = (const af_sect*)(h + 1);
	if (n >= sizeof(*h) && plat_file_read(f, ofs, b, sizeof(*h)) != sizeof(*h))
		return no(R.why, R.cap, "can't be read");
	if (!head_ok(R, h, n))
		return false;
	const u32 z = h->nsect * (u32)sizeof(af_sect);
	if (plat_file_read(f, ofs + sizeof(*h), b + sizeof(*h), z) != z)
		return no(R.why, R.cap, "can't be read");
	if (!table_ok(R, h, s))
		return false;
	const af_sect* v = 0;
	for (u32 i = 0; i < h->nsect; i++)
		if (!memcmp(s[i].id, "VERT", 4))
		{
			if (v)
				return no(R.why, R.cap, "damaged : two sections VERT");
			v = &s[i];
		}
	if (!v)
		return no(R.why, R.cap, "damaged : no section VERT");
	if ((v->ofs & 31) || v->ofs < sizeof(*h) + z || v->ofs > n || v->bytes > n - v->ofs || v->esize != 1 || v->count != v->bytes)
		return no(R.why, R.cap, "damaged : section VERT has %u bytes at %u , %u of %u", v->bytes, v->ofs, v->count, v->esize);
	u8* const mem = (u8*)malloc(sizeof(aot_mod) + 32 + (size_t)v->bytes);
	if (!mem)
		return no(R.why, R.cap, "no memory for %u bytes", v->bytes);
	u8* const p = (u8*)(((uintptr_t)mem + sizeof(aot_mod) + 31) & ~(uintptr_t)31);
	R.m.vert = p;
	R.m.nvert = v->bytes;
	bool ok = plat_file_read(f, ofs + v->ofs, p, v->bytes) == v->bytes || no(R.why, R.cap, "can't be read");
	ok = ok && (aot_crc(0, p, v->bytes) == v->crc || no(R.why, R.cap, "damaged : section VERT"));
	ok = ok && verts_ok(R);
	if (ok)
		*o = mem;
	else
		free(mem);
	return ok;
}
u32 aot_file_types(const aot_mod* m)
{
	return ((const xkf_head*)m->vert)->n;
}

//---- the text ----
struct hdr
{
	enum
	{
		GAME,
		TITLE,
		DOL,
		DOLN,
		VERSION,
		FLAGS,
		CONFIG,
		BOFS,
		BN,
		BSHA,
		MODULE,
		FUNCS,
		BUILT,
		CFGN,
		COUNT
	};
	const char* v[COUNT];
	u32 l[COUNT];
	const char* cfg;//its lines
	u32 ncfg;
};
static const char* const kName[hdr::COUNT] = { "game", "title", "dol-sha256", "dol-bytes", "version", "flags", "config-sha256", "binary-offset", "binary-bytes", "binary-sha256", "module", "functions", "built", "config" };
static bool is(const hdr& h, u32 k, const char* s)
{
	return strlen(s) == h.l[k] && !memcmp(h.v[k], s, h.l[k]);
}
static bool num(const hdr& h, u32 k, u32* v)
{
	u64 x = 0;
	for (u32 i = 0; i < h.l[k]; i++)
	{
		if (h.v[k][i] < '0' || h.v[k][i] > '9' || i > 9)
			return false;
		x = x * 10 + (u32)(h.v[k][i] - '0');
	}
	*v = (u32)x;
	return h.l[k] && x <= 0xFFFFFFFF;
}
//p[0 , n) , up to its end line . the bytes , 0 : no such text
static u32 text(hdr& h, const char* p, u32 n)
{
	memset((void*)&h, 0, sizeof(h));
	u32 left = 0;
	bool first = true, cfg = false;
	for (u32 i = 0; i < n;)
	{
		const char* s = p + i;
		const char* e = (const char*)memchr(s, '\n', n - i);
		if (!e)
			return 0;
		const u32 l = (u32)(e - s);
		for (u32 k = 0; k < l; k++)
			if (s[k] < 0x20 || s[k] > 0x7E)
				return 0;
		i += l + 1;
		if (first)
		{
			if (l != 8 || memcmp(s, "ngcaot 1", 8))
				return 0;
			first = false;
			continue;
		}
		if (left)
		{
			if (l < 2 || memcmp(s, "| ", 2))
				return 0;
			left--;
			continue;
		}
		if (cfg)
		{
			bool all = l == 3 && !memcmp(s, "end", 3);
			for (u32 k = 0; k < hdr::COUNT; k++)
				all &= h.v[k] != 0;
			return all ? i : 0;
		}
		const char* c = (const char*)memchr(s, ':', l);
		if (!c || (c + 1 < e && c[1] != ' '))
			return 0;
		for (u32 k = 0; k < hdr::COUNT; k++)
		{
			if (strlen(kName[k]) != (size_t)(c - s) || memcmp(kName[k], s, (size_t)(c - s)))
				continue;
			if (h.v[k])
				return 0;
			h.v[k] = c + 1 < e ? c + 2 : e;
			h.l[k] = (u32)(e - h.v[k]);
			if (k == hdr::CFGN)
			{
				if (!num(h, k, &h.ncfg))
					return 0;
				left = h.ncfg;
				h.cfg = p + i;
				cfg = true;
			}
		}
	}
	return 0;
}
//its config lines are the ones the hash is of
static bool own_config(const hdr& h)
{
	const char* p = h.cfg;
	u32 n = 0;
	for (u32 i = 0; i < h.ncfg; i++)
		p = (const char*)memchr(p, '\n', AF_TEXT_MAX) + 1;
	char* const b = (char*)malloc((size_t)(p - h.cfg) + 1);
	verify(b != 0);
	p = h.cfg;
	for (u32 i = 0; i < h.ncfg; i++)
	{
		const char* const e = (const char*)memchr(p, '\n', AF_TEXT_MAX) + 1;
		memcpy(b + n, p + 2, (size_t)(e - p) - 2);
		n += (u32)(e - p) - 2;
		p = e;
	}
	aot_text t;
	aot_text_make(t, b, n);
	free(b);
	const bool ok = is(h, hdr::CONFIG, t.hash);
	aot_text_free(t);
	return ok;
}
//the types in VERT are its vertex lines' , in their order
static bool own_types(const hdr& h, const aot_mod& m, char* why, u32 cap)
{
	const xkf_head* const v = (const xkf_head*)m.vert;
	const xkf_rec* const r = (const xkf_rec*)(v + 1);
	const char* p = h.cfg;
	u32 n = 0;
	for (u32 i = 0; i < h.ncfg; i++)
	{
		const char* const e = (const char*)memchr(p, '\n', AF_TEXT_MAX);
		const char *a = p + 2, *z = std::find(a, e, '#');
		p = e + 1;
		while (a < z && *a == ' ')
			a++;
		while (a < z && z[-1] == ' ')
			z--;
		if (z - a < 7 || memcmp(a, "vertex ", 7))
			continue;
		a += 7;
		while (*a == ' ')
			a++;
		char b[XK_NAME];
		if (n == v->n || strlen(xk_name(&r[n].key, b)) != (size_t)(z - a) || memcmp(a, b, (size_t)(z - a)))
			return no(why, cap, "damaged : vertex kernel %u isn't for the type of its config : %.*s", n, (int)(z - a), a);
		n++;
	}
	return n == v->n || no(why, cap, "damaged : %u vertex kernels , its config has %u types", v->n, n);
}
const aot_mod* aot_file_load(const char* path, const aot_want& w, char* why, u32 cap, u8* fits)
{
	if (fits)
		*fits = AFT_NO;
	if (HOST_BIG_ENDIAN)
	{
		no(why, cap, "the code is for a little endian cpu");
		return 0;
	}
	plat_file* f = plat_file_open(path, PLAT_FILE_READ);
	if (!f)
	{
		no(why, cap, "can't be read");
		return 0;
	}
	const u64 size = plat_file_size(f);
	const u32 nt = (u32)std::min(size, (u64)AF_TEXT_MAX);
	char* const t = (char*)malloc(nt + 1);
	verify(t != 0);
	aot_mod* r = 0;
	const auto read = [&]() {
		hdr h;
		const u32 got = plat_file_read(f, 0, t, nt), e = text(h, t, got);
		if (!e)
			return no(why, cap, "no aot file , or its text is damaged");
		if (!is(h, hdr::GAME, w.game))
			return no(why, cap, "another game (%.*s)", std::min((int)h.l[hdr::GAME], 16), h.v[hdr::GAME]);
		char d[65];
		aot_hex(w.dol, 32, d);
		if (!is(h, hdr::DOL, d))
			return no(why, cap, "another dol");
		if (!is(h, hdr::VERSION, w.version))
			return no(why, cap, "another version of the code generator (%.*s.. , this one is %.8s..)", std::min((int)h.l[hdr::VERSION], 8), h.v[hdr::VERSION], w.version);
		if (!w.verts && !is(h, hdr::FLAGS, w.flags))
			return no(why, cap, "for other options (%.*s , now %s)", std::min((int)h.l[hdr::FLAGS], 200), h.v[hdr::FLAGS], w.flags);
		if (w.config && !is(h, hdr::CONFIG, w.config))
			return no(why, cap, "another config (%.*s.. , the one here is %.16s..)", std::min((int)h.l[hdr::CONFIG], 16), h.v[hdr::CONFIG], w.config);
		if (!is(h, hdr::MODULE, "main"))
			return no(why, cap, "a side file (%.*s)", std::min((int)h.l[hdr::MODULE], 64), h.v[hdr::MODULE]);
		if (fits)
			*fits = is(h, hdr::FLAGS, w.flags) ? AFT_ALL : AFT_KERNELS;
		if (!own_config(h))
			return no(why, cap, "damaged : its config lines aren't what config-sha256 says");
		u32 ofs, n, nf;
		if (!num(h, hdr::BOFS, &ofs) || !num(h, hdr::BN, &n) || !num(h, hdr::FUNCS, &nf) || (ofs & (AF_PAGE - 1)) || ofs < e || ofs - e >= AF_PAGE || ofs > got)
			return no(why, cap, "damaged : its text says where nothing can be");
		if ((u64)ofs + n != size)
			return no(why, cap, "damaged : %llu bytes and not %llu", (unsigned long long)size, (unsigned long long)ofs + n);
		for (u32 i = e; i < ofs; i++)
			if (t[i] != '\n')
				return no(why, cap, "damaged : something behind its text");
		rd R;
		memset((void*)&R, 0, sizeof(R));
		R.why = why;
		R.cap = cap;
		if (w.verts)
		{
			u8* q = 0;
			if (!vert_part(R, f, ofs, n, &q))
			{
				if (fits && R.other)
					*fits = AFT_NO;
				return false;
			}
			if (!own_types(h, R.m, why, cap))
			{
				free(q);
				return false;
			}
			r = (aot_mod*)q;
			*r = R.m;
			r->mem = q;
			return true;
		}
		u8* const mem = (u8*)malloc(sizeof(aot_mod) + 32 + (size_t)n);
		if (!mem)
			return no(why, cap, "no memory for %u bytes", n);
		u8* const p = (u8*)(((uintptr_t)mem + sizeof(aot_mod) + 31) & ~(uintptr_t)31);
		u8 x[32];
		bool ok = plat_file_read(f, ofs, p, n) == n || no(why, cap, "can't be read");
		//(the parts first : they say which)
		ok = ok && parts(R, p, n);
		if (ok)
		{
			aot_sha_of(p, n, x);
			aot_hex(x, 32, d);
			ok = is(h, hdr::BSHA, d) || no(why, cap, "damaged : binary-sha256 isn't its binary part's");
		}
		u32 k = 0;
		for (u32 i = 0; i < R.m.nfn && ok; i++)
			k += R.m.fn[i].pc != AF_NONE && !(R.m.fn[i].fl & AFF_SIDE);
		ok = ok && (k == nf || no(why, cap, "damaged : %u functions and not %u", k, nf)) && own_types(h, R.m, why, cap);
		if (!ok)
		{
			free(mem);
			return false;
		}
		r = (aot_mod*)mem;
		*r = R.m;
		r->mem = mem;
		return true;
	};
	read();
	free(t);
	plat_file_close(f);
	return r;
}
void aot_file_free(const aot_mod* m)
{
	if (m)
		free(m->mem);
}

//---- its place ----
static void put(u8* p, u32 v)
{
	for (u32 i = 0; i < 4; i++)
		p[i] = (u8)(v >> (8 * i));
}
//CNAM offsets' C functions (+ 1) , each one's veneer : in the order they come in RELO
static u32 veneers(const aot_mod* m, u16* cf, u32* ven)
{
	u32 end = m->info->cold;
	memset(cf, 0, 2 * m->ncnam);
	memset(ven, 0, 4 * ACF_COUNT);
	for (u32 i = 0; i < m->nrel; i++)
	{
		const u32 v = m->rel[i].k >> 8;
		if ((m->rel[i].k & 0xFF) != AFR_CALL || cf[v])
			continue;
		const u32 k = (u32)(an_cfn_find(m->cnam + v) - an_cfns);
		cf[v] = (u16)(k + 1);
		ven[k] = ven[k] ? ven[k] : end;
		end += ven[k] == end ? AF_VENEER : 0;
	}
	return end;
}
static_assert(ACF_COUNT <= sizeof(aot_pcs::ven) / 4 && ACF_COUNT < 0xFFFF, "aot_pcs.ven , cf");
u32 aot_file_room(const aot_mod* m)
{
	std::unique_ptr<u16[]> cf(new u16[(size_t)m->ncnam + 1]);
	u32 ven[ACF_COUNT];
	return veneers(m, cf.get(), ven);
}
//movw , movt
static u32 mov16(u32 w, u32 v)
{
	return (w & 0xFFF0F000) | (v & 0xF000) << 4 | (v & 0xFFF);
}
static u32 cfn_at(const u32* cfn, u32 k)
{
	return cfn ? cfn[k] : (u32)(uintptr_t)an_cfns[k].fn;
}
//relocation r in the bytes q , they run at address `a` . ven : its C function's veneer , for a branch there
static bool rel_put(const aot_mod* m, const af_rel& r, u8* q, u32 a, u32 at, u32 tab, const u32* cfn, const u16* cf, const u32* ven, char* err, u32 cap)
{
	const u32 w = word(q);
	switch (r.k & 0xFF)
	{
	case AFR_WORD:
		put(q, w + at);
		break;
	case AFR_MOV: {
		const u32 b = word(q + 4), v = (imm16(w) | imm16(b) << 16) + at;
		put(q, mov16(w, v & 0xFFFF));
		put(q + 4, mov16(b, v >> 16));
		break;
	}
	case AFR_TAB:
		//(8 bits , turned right by twice the 4 above them)
		put(q, (w & 0xFFFFF000) | 6 << 8 | (tab >> 20 & 0xFF));
		put(q + 4, (word(q + 4) & 0xFFFFF000) | 4 << 8 | tab >> 28 << 4);
		break;
	case AFR_CALL: {
		const u32 k = cf[r.k >> 8] - 1u, to = cfn_at(cfn, k);
		s64 d = (s64)to - ((s64)a + 8);
		if ((to & 1) || d < -0x2000000 || d > 0x1FFFFFC)
			d = (s64)at + ven[k] - ((s64)a + 8);
		if ((d & 3) || d < -0x2000000 || d > 0x1FFFFFC)
			return no(err, cap, "%s is out of a call's reach", an_cfns[k].name);
		put(q, (w & 0xFF000000) | ((u32)(d >> 2) & 0xFFFFFF));
		break;
	}
	}
	return true;
}
bool aot_file_place(const aot_mod* m, u8* p, u32 at, u32 tab, const u32* cfn, char* err, u32 cap)
{
	if ((at & 31) || (tab & 0xFFFFF))
		return no(err, cap, "no place for code (%08X) or for the table (%08X)", at, tab);
	std::unique_ptr<u16[]> cf(new u16[(size_t)m->ncnam + 1]);
	u32 ven[ACF_COUNT];
	veneers(m, cf.get(), ven);
	memcpy(p, m->code, m->info->cold);
	for (u32 k = 0; k < ACF_COUNT; k++)
		if (ven[k])
		{
			const u32 to = cfn_at(cfn, k);
			put(p + ven[k], mov16(0xE300C000, to & 0xFFFF));
			put(p + ven[k] + 4, mov16(0xE340C000, to >> 16));
			put(p + ven[k] + 8, 0xE12FFF1C);
		}
	for (u32 i = 0; i < m->nrel && m->rel[i].at < m->info->cold; i++)
		if (!rel_put(m, m->rel[i], p + m->rel[i].at, at + m->rel[i].at, at, tab, cfn, cf.get(), ven, err, cap))
			return false;
	return true;
}
void aot_file_tab(const aot_mod* m, u32 at, u32* tab)
{
	const af_info& I = *m->info;
	for (u32 i = 0; i < I.text_n; i++)
		tab[i] = at + I.miss;
	for (u32 i = 0; i < m->nent; i++)
	{
		const af_ent& e = m->ent[i];
		const u32 fl = e.a >> 24;
		if ((fl & AFE_STD) && !(fl & AFE_NOCALL) && (e.gpc - I.text_lo) / 4 < I.text_n)
			tab[(e.gpc - I.text_lo) / 4] = at + (e.a & 0xFFFFFF) * 4;
	}
}

//what movw + movt at q make of register d , false : they aren't that
static bool made_by(const u8* q, u32* d, u32* v)
{
	const u32 a = word(q), b = word(q + 4);
	*d = a >> 12 & 15;
	*v = (a & 0xFFF) + (a >> 16 & 15) * 0x1000 + (b & 0xFFF) * 0x10000 + (b >> 16 & 15) * 0x10000000;
	return (a >> 20 & 0xFF) == 0x30 && (b >> 20 & 0xFF) == 0x34 && *d == (b >> 12 & 15) && a >> 28 == b >> 28;
}
//the constant of a data processing insn
static u32 dp_imm(u32 w)
{
	u32 v = w & 0xFF;
	for (u32 k = w >> 8 & 15; k; k--)
		v = v >> 2 | v << 30;
	return v;
}
//relocation r as it is at p + o now , its address at + o
static bool rel_is(const aot_mod* m, const af_rel& r, const u8* p, u32 o, u32 at, u32 tab, const u32* cfn, u32 room, char* err, u32 cap)
{
	const af_info& I = *m->info;
	const u8 *const q = p + o, *const f = m->code + r.at;
	const u32 w = word(q), is = word(f);
	u32 d, v, e, x;
	switch (r.k & 0xFF)
	{
	case AFR_WORD:
		return w - at == is || no(err, cap, "in memory : the word at +%X is %08X , not +%X", o, w, is);
	case AFR_MOV:
		return (made_by(f, &e, &x) && made_by(q, &d, &v) && d == e && w >> 28 == is >> 28 && v - at == x) || no(err, cap, "in memory : movw , movt at +%X don't make +%X (%08X %08X)", o, x, w, word(q + 4));
	case AFR_POOL:
		for (u32 i = 0; i < rel_z(r); i += 4)
			if (word(q + i) != word(f + i))
				return no(err, cap, "in memory : the constant at +%X is %08X , not %08X", o + i, word(q + i), word(f + i));
		return true;
	case AFR_TAB:
		return (!((w ^ is) >> 12) && !((word(q + 4) ^ word(f + 4)) >> 12) && dp_imm(w) + dp_imm(word(q + 4)) == tab) || no(err, cap, "in memory : the table's address at +%X is %08X , not %08X", o, dp_imm(w) + dp_imm(word(q + 4)), tab);
	case AFR_CALL: {
		const an_cfn* const c = an_cfn_find(m->cnam + (r.k >> 8));
		const u32 fn = cfn_at(cfn, (u32)(c - an_cfns));
		//(24 bits w/ a sign , words , from 8 behind it)
		v = at + o + 8 + ((w & 0xFFFFFF) ^ 0x800000) * 4 - 0x2000000;
		if (w >> 24 != is >> 24)
			return no(err, cap, "in memory : +%X is %08X , no call of %s", o, w, c->name);
		//(by a veneer : ip , bx ip)
		if (const u32 z = v - at; z >= I.cold && z < room)
		{
			if ((z - I.cold) % AF_VENEER || !made_by(p + z, &d, &v) || d != 12 || word(p + z) >> 28 != 14 || word(p + z + 8) != 0xE12FFF1C)
				return no(err, cap, "in memory : the call at +%X goes to +%X , no veneer", o, z);
			return v == fn || no(err, cap, "in memory : the call of %s at +%X goes to %08X by +%X , not %08X", c->name, o, v, z, fn);
		}
		return v == fn || no(err, cap, "in memory : the call of %s at +%X goes to %08X , not %08X", c->name, o, v, fn);
	}
	}
	return no(err, cap, "in memory : a relocation nobody knows at +%X", o);
}
//.. a word that was changed since then : a branch to where w says
static bool pw_is(const aot_pword& w, u32 b, u32 is, u32 at, char* err, u32 cap)
{
	const u32 to = at + w.at + 8 + ((b & 0xFFFFFF) ^ 0x800000) * 4 - 0x2000000;
	return (is == w.was && b >> 24 == 0xEA && to == w.to) || no(err, cap, "in memory : +%X is %08X , no branch from %08X to %08X", w.at, b, w.was, w.to);
}
bool aot_file_check(const aot_mod* m, const u8* p, u32 at, u32 tab, const u32* cfn, const u32* t, char* err, u32 cap, const aot_pword* pw, u32 npw)
{
	const af_info& I = *m->info;
	const u32 room = aot_file_room(m);
	const af_rel *r = m->rel, *const e = r + m->nrel;
	for (u32 o = 0; o < I.cold;)
	{
		if (r != e && r->at == o)
		{
			if (!rel_is(m, *r, p, o, at, tab, cfn, room, err, cap))
				return false;
			o += rel_z(*r++);
			continue;
		}
		if (npw && pw->at == o)
		{
			if (!pw_is(*pw++, word(p + o), word(m->code + o), at, err, cap))
				return false;
			npw--;
		}
		else if (word(p + o) != word(m->code + o))
			return no(err, cap, "in memory : +%X is %08X , the file has %08X", o, word(p + o), word(m->code + o));
		o += 4;
	}
	//each veneer : a piece may need one nobody has needed so far
	std::unique_ptr<u16[]> cf(new u16[(size_t)m->ncnam + 1]);
	u32 ven[ACF_COUNT];
	veneers(m, cf.get(), ven);
	for (u32 k = 0; k < ACF_COUNT; k++)
		if (u32 d, v; ven[k] && (!made_by(p + ven[k], &d, &v) || d != 12 || v != cfn_at(cfn, k) || word(p + ven[k]) >> 28 != 14 || word(p + ven[k] + 8) != 0xE12FFF1C))
			return no(err, cap, "in memory : +%X is no veneer for %s", ven[k], an_cfns[k].name);
	//a function's standard entry where a call by a pointer may go , else the way out
	for (u32 i = 0, e = 0; t && i < I.text_n; i++)
	{
		const u32 pc = I.text_lo + 4 * i;
		u32 want = I.miss;
		while (e < m->nent && m->ent[e].gpc < pc)
			e++;
		if (e < m->nent && m->ent[e].gpc == pc && (m->ent[e].a >> 24 & (AFE_STD | AFE_NOCALL)) == AFE_STD)
			want = 4 * (m->ent[e].a & 0xFFFFFF);
		if (t[i] - at != want)
			return no(err, cap, "in memory : the table has %08X for %08X , not +%X", t[i], pc, want);
	}
	if (npw)
		return no(err, cap, "in memory : a branch at +%X where nothing may be changed", pw->at);
	return true;
}

//---- the pieces ----
u32 aot_pcs_all(const aot_mod* m)
{
	return m->info->image - m->info->cold + AF_VIA * m->nwait;
}
template<typename T>
static T* zeros(u32 n)
{
	T* const p = (T*)calloc((size_t)n + 1, sizeof(T));
	verify(p != 0);
	return p;
}
void aot_pcs_init(aot_pcs& s, const aot_mod* m, u8* p, u32 at, u32 tab, const u32* cfn, u32 hi)
{
	memset((void*)&s, 0, sizeof(s));
	s.m = m;
	s.p = p;
	s.at = at;
	s.tab = tab;
	s.cfn = cfn;
	s.cf = zeros<u16>(m->ncnam);
	s.lo = s.end = veneers(m, s.cf, s.ven);
	s.hi = hi;
	s.to = zeros<u32>(m->nwait);
	s.via = zeros<u32>(m->nwait);
	s.head = zeros<u32>(m->nwait);
	s.ord = zeros<u32>(m->nwait);
}
void aot_pcs_free(aot_pcs& s)
{
	free(s.to);
	free(s.via);
	free(s.head);
	free(s.ord);
	free(s.br);
	free(s.cf);
	memset((void*)&s, 0, sizeof(s));
}
u32 aot_pcs_was(const aot_pcs& s, u32 q)
{
	if (q < s.lo)
		return q < s.m->info->cold ? q : AF_NONE;
	const u32 *e = s.ord + s.n, *x = std::upper_bound((const u32*)s.ord, e, q, [&](u32 v, u32 k) { return v < s.to[k]; });
	if (x == s.ord)
		return AF_NONE;
	const u32 k = x[-1], o = q - s.to[k] + s.m->wait[k].at;
	return o < w_end(*s.m, k) ? o : AF_NONE;
}
u32 aot_pcs_now(const aot_pcs& s, u32 at)
{
	const u32 k = aot_piece(s.m, at);
	if (k == AF_NONE)
		return at < s.m->info->cold ? at : AF_NONE;
	return s.to[k] ? s.to[k] + at - s.m->wait[k].at : AF_NONE;
}
//what branches of piece k go to other pieces : f(where , the piece)
template<typename F>
static void onward(const aot_mod& m, u32 k, F f)
{
	const af_rel *r = rel_at(m, m.wait[k].at), *const re = m.rel + m.nrel;
	const u32 lo = m.wait[k].at, hi = w_end(m, k);
	for (u32 a = lo; a < hi; a += 4)
	{
		if (r != re && r->at == a)
		{
			a += rel_z(*r++) - 4;
			continue;
		}
		const u32 w = word(m.code + a);
		if (const u32 to = is_b(w) ? b_to(w, a) : 0; to >= m.info->cold && to - lo >= hi - lo)
			f(a, aot_piece(&m, to));
	}
}
static void tell(u8* p, u32 n)
{
	__builtin___clear_cache((char*)p, (char*)p + n);
}
bool aot_pcs_get(aot_pcs& s, u32 k, char* err, u32 cap)
{
	const aot_mod& m = *s.m;
	//who comes : their places , then the ways to those that don't
	const u32 n0 = s.n, end0 = s.end;
	u32 end = s.end, nv = 0;
	const auto come = [&](u32 q) {
		s.ord[s.n++] = q;
		s.to[q] = end;
		end += w_end(m, q) - m.wait[q].at;
	};
	bool ok = !s.to[k] || no(err, cap, "piece %u is there", k);
	if (ok)
		come(k);
	for (u32 i = n0; i < s.n; i++)
		onward(m, s.ord[i], [&](u32, u32 q) {
			if (!s.to[q] && !m.wait[q].pc)
				come(q);
		});
	const u32 code = end;
	for (u32 i = n0; i < s.n; i++)
		onward(m, s.ord[i], [&](u32, u32 q) {
			if (s.to[q] || s.via[q])
				return;
			s.via[q] = end;
			end += AF_VIA;
			nv++;
		});
	ok = ok && (end <= s.hi || no(err, cap, "no room for the side entry at %08X : %u pieces have %u of %u bytes , this one needs %u more ; the file has %u bytes in %u", m.wait[k].pc, n0, end0 - s.lo, s.hi - s.lo, end - end0, m.info->image - m.info->cold, m.nwait));
	for (u32 i = n0; i < s.n && ok; i++)
	{
		const u32 q = s.ord[i], a = m.wait[q].at, z = w_end(m, q) - a, to = s.to[q];
		u8* const p = s.p + to;
		memcpy(p, m.code + a, z);
		const af_rel* r = rel_at(m, a);
		for (u32 o = 0; o < z && ok; o += 4)
		{
			if (r != m.rel + m.nrel && r->at == a + o)
			{
				ok = rel_put(&m, *r, p + o, s.at + to + o, s.at, s.tab, s.cfn, s.cf, s.ven, err, cap);
				o += rel_z(*r++) - 4;
				continue;
			}
			//(what isn't in the piece is as far away as it was from another place)
			const u32 w = word(p + o), t = is_b(w) ? b_to(w, a + o) : a;
			if (t - a >= z && t < m.info->cold)
				put(p + o, b_put(w, to + o, t));
		}
	}
	if (!ok)
	{
		for (u32 i = n0; i < s.n; i++)
			s.to[s.ord[i]] = 0;
		for (u32 i = 0; i < m.nwait && nv; i++)
			if (s.via[i] >= code)
			{
				s.via[i] = 0;
				nv--;
			}
		s.n = n0;
		return false;
	}
	for (u32 i = n0; i < s.n; i++)
	{
		const u32 q0 = s.ord[i], d = s.to[q0] - m.wait[q0].at;
		onward(m, q0, [&](u32 a, u32 q) {
			const bool is = s.to[q] != 0;
			put(s.p + (a + d), b_put(word(s.p + (a + d)), a + d, is ? s.to[q] : s.via[q]));
			if (is)
				return;
			if (s.nbr == s.capbr)
			{
				s.capbr = s.capbr ? 2 * s.capbr : 256;
				s.br = (aot_pcs::branch*)realloc((void*)s.br, s.capbr * sizeof(*s.br));
				verify(s.br != 0);
			}
			s.br[s.nbr] = { a + d, s.head[q] };
			s.head[q] = ++s.nbr;
			//(new)
			if (const u32 v = s.via[q]; v >= code)
			{
				put(s.p + v, mov16(0xE300C000, m.wait[q].pc & 0xFFFF));
				put(s.p + v + 4, mov16(0xE340C000, m.wait[q].pc >> 16));
				put(s.p + v + 8, b_put(0xEA000000, v + 8, m.info->go));
			}
		});
	}
	s.end = end;
	tell(s.p + end0, end - end0);
	//who waited for it
	for (u32 b = s.head[k]; b; b = s.br[b - 1].next)
	{
		const u32 a = s.br[b - 1].at;
		put(s.p + a, b_put(word(s.p + a), a, s.to[k]));
		tell(s.p + a, 4);
		s.fixed++;
	}
	s.head[k] = 0;
	return true;
}
bool aot_pcs_check(const aot_pcs& s, u32 k, char* err, u32 cap, const aot_pword* pw, u32 npw)
{
	const aot_mod& m = *s.m;
	const u32 a = m.wait[k].at, z = w_end(m, k) - a, to = s.to[k];
	if (!to || to < s.lo || to + z > s.end)
		return no(err, cap, "in memory : the piece at %08X isn't there", m.wait[k].pc);
	const af_rel* r = rel_at(m, a);
	for (u32 o = 0; o < z; o += 4)
	{
		if (r != m.rel + m.nrel && r->at == a + o)
		{
			if (!rel_is(&m, *r, s.p, to + o, s.at, s.tab, s.cfn, s.lo, err, cap))
				return false;
			o += rel_z(*r++) - 4;
			continue;
		}
		const u32 w = word(s.p + to + o), is = word(m.code + a + o);
		if (npw && pw->at == to + o)
		{
			if (!pw_is(*pw++, w, is, s.at, err, cap))
				return false;
			npw--;
			continue;
		}
		const u32 t = (is & 0x0E000000) == 0x0A000000 && is >> 28 != 15 ? a + o + 8 + ((is & 0xFFFFFF) ^ 0x800000) * 4 - 0x2000000 : a;
		if (t - a < z)
		{
			if (w != is)
				return no(err, cap, "in memory : +%X (piece %08X + %X) is %08X , the file has %08X", to + o, m.wait[k].pc, o, w, is);
			continue;
		}
		const u32 now = to + o + 8 + ((w & 0xFFFFFF) ^ 0x800000) * 4 - 0x2000000, want = aot_pcs_now(s, t);
		if (w >> 24 != is >> 24)
			return no(err, cap, "in memory : +%X (piece %08X + %X) is %08X , no branch to +%X", to + o, m.wait[k].pc, o, w, t);
		if (now == want)
			continue;
		//(who isn't there : its guest address to ip , to go)
		u32 d, v;
		const u32 q = aot_piece(&m, t);
		if (want != AF_NONE || q == AF_NONE || now < s.lo || now > s.end - AF_VIA || !made_by(s.p + now, &d, &v) || d != 12 || v != m.wait[q].pc || !v || word(s.p + now) >> 28 != 14 || word(s.p + now + 8) >> 24 != 0xEA || now + 16 + ((word(s.p + now + 8) & 0xFFFFFF) ^ 0x800000) * 4 - 0x2000000 != m.info->go)
			return no(err, cap, "in memory : the branch at +%X (piece %08X + %X) goes to +%X , not to +%X of the file", to + o, m.wait[k].pc, o, now, t);
	}
	if (npw)
		return no(err, cap, "in memory : a branch at +%X where nothing may be changed", pw->at);
	return true;
}

//---- at the start ----
#define AO_FILES 256//a directory's , of one game
static int by_name(const void* a, const void* b)
{
	return strcmp(*(char* const*)a, *(char* const*)b);
}
//names of game's files in dir
static u32 files(const char* dir, const char* game, char** o)
{
	u32 n = 0;
	DIR* d = opendir(dir);
	const size_t l = strlen(game);
	if (d || errno == ENOENT)
		errno = 0;
	while (const dirent* e = d ? readdir(d) : 0)
	{
		if (n == AO_FILES)
		{
			printf("aot: %s has more than %u files for %s , not all are looked at\n", dir, AO_FILES, game);
			break;
		}
		const size_t k = strlen(e->d_name);
		if (k > l + 8 && !strncmp(e->d_name, game, l) && e->d_name[l] == '-' && !strcmp(e->d_name + k - 7, ".ngcaot"))
			o[n++] = strdup(e->d_name);
		errno = 0;
	}
	if (errno)
		printf("aot: can't list %s : %s\n", dir, strerror(errno));
	if (d)
		closedir(d);
	qsort(o, n, sizeof(o[0]), by_name);
	return n;
}
//what is looked for , and where
struct look
{
	aot_id id;
	aot_want w;
	char dir[2][4110], cfg[8300], flags[256];
	u32 nd;
	aot_text c;
	bool own;//no config beside the emulator
};
static bool look_for(look& l)
{
	char err[512], cache[4110];
	memset((void*)&l, 0, sizeof(l));
	const char* const prog = gc_cfg.dol_file ? gc_cfg.dol_file : gc_cfg.disc_file;
	if (!aot_identify(gc_cfg.dol_file, gc_cfg.disc_file, l.id, err, sizeof(err)))
	{
		printf("aot: %s\n", err);
		return false;
	}
	dir_of(prog, l.dir[0], 4096);
	snprintf(cache, sizeof(cache), "%.4095s/aotcache", l.dir[0]);
	snprintf(l.dir[1], sizeof(l.dir[1]), "%s", gc_cfg.aot_cache ? gc_cfg.aot_cache : cache);
	l.nd = strcmp(l.dir[0], l.dir[1]) ? 2 : 1;
	aot_flags_text(l.flags, sizeof(l.flags));
	l.own = !aot_config_find(l.id, prog, gc_cfg.aot_cache, l.cfg, sizeof(l.cfg));
	if (!l.own && !aot_text_load(l.c, l.cfg))
	{
		printf("aot: can't read %s\n", l.cfg);
		return false;
	}
	memcpy(l.w.game, l.id.game, sizeof(l.w.game));
	memcpy(l.w.dol, l.id.dol, 32);
	l.w.version = aot_version();
	l.w.flags = l.flags;
	l.w.config = l.own ? 0 : l.c.hash;
	return true;
}
static void say_two(const look& l, const char* dir, const char* a, const char* b, char* o, u32 cap)
{
	snprintf(o, cap, "aot: more than one file for %s fits in %s :\naot:   %s\naot:   %s\naot: they have different configs : keep one , or put the config into %s/aotconfig\n", l.id.game, dir, a, b, l.dir[0]);
}
const aot_mod* aot_open()
{
	static look L;
	if (!look_for(L))
		return 0;
	const aot_id& id = L.id;
	const auto& dir = L.dir;
	aot_text& c = L.c;
	const bool own = L.own;
	const u32 nd = L.nd;
	char err[1024], dol[65], build[17];
	aot_hex(id.dol, 32, dol);
	const aot_mod* r = 0;
	static char list[64 << 10];
	u32 l = 0, nl = 0;
	list[0] = 0;
	bool two = false;
	for (u32 i = 0; i < nd && !r && !two; i++)
	{
		char* n[AO_FILES];
		const u32 k = files(dir[i], id.game, n);
		s32 fit = -1;
		for (u32 j = 0; j < k; j++)
		{
			char p[8300];
			snprintf(p, sizeof(p), "%s/%s", dir[i], n[j]);
			const aot_mod* const m = aot_file_load(p, L.w, err, sizeof(err));
			if (m && r)
			{
				static char t[16384];
				say_two(L, dir[i], n[fit], n[j], t, sizeof(t));
				printf("%s", t);
				aot_file_free(m);
				two = true;
				break;
			}
			if (m)
			{
				r = m;
				fit = (s32)j;
				continue;
			}
			nl++;
			if (l < sizeof(list))
				l += (u32)snprintf(list + l, sizeof(list) - l, "aot:   %s : %s\n", n[j], err);
		}
		if (r && !two)
			printf("aot: %s/%s\naot: config : %s\n", dir[i], n[fit], own ? "the file's own" : L.cfg);
		for (u32 j = 0; j < k; j++)
			free(n[j]);
	}
	if (two)
	{
		aot_file_free(r);
		r = 0;
	}
	//(of a file that should have done : why it didn't)
	else if (r && nl)
		printf("aot: not taken :\n%s", list);
	else if (!r)
	{
		if (own)
			aot_text_make(c, "", 0);
		aot_build_id(L.flags, c.hash, build);
		printf("aot: no file for %s (dol %.16s , build %s%s)\n", id.game, dol, build, own ? " or another config's" : "");
		printf("aot: looked in %s%s%s\n%s", dir[0], nd == 2 ? " , " : "", nd == 2 ? dir[1] : "", list);
		printf("aot: make it : the launcher's AOT Cache , or nullGC_aot (a pc's nullGC_headless) --aot-build %s %s%s\n", dir[1], gc_cfg.dol_file ? "" : "--disc ", gc_cfg.dol_file ? gc_cfg.dol_file : gc_cfg.disc_file);
	}
	aot_text_free(c);
	fflush(stdout);
	return r;
}
const aot_mod* aot_open_verts(bool* bad)
{
	static look L;
	*bad = false;
	if (!look_for(L))
	{
		//(a program that can't be read : who boots it says so)
		*bad = L.id.bytes != 0;
		return 0;
	}
	L.w.verts = true;
	//the one --aot on would take , if there is one : its flags are this run's . another --fp's is good too , but no reason to stop then
	const aot_mod* r = 0;
	char err[1024], first[1200] = "", name[256] = "";
	static char stop[16384];//why it can't be , of the ones that fit as well as r does
	stop[0] = 0;
	u32 nl = 0, at = 0;
	u8 best = AFT_NO;
	for (u32 i = 0; i < L.nd && best != AFT_ALL; i++)
	{
		char* n[AO_FILES];
		const u32 k = files(L.dir[i], L.id.game, n);
		const u8 was = best;
		for (u32 j = 0; j < k; j++)
		{
			char p[8300];
			u8 fits;
			snprintf(p, sizeof(p), "%s/%s", L.dir[i], n[j]);
			const aot_mod* const m = aot_file_load(p, L.w, err, sizeof(err), &fits);
			if (fits == AFT_NO)
			{
				if (!nl++)
					snprintf(first, sizeof(first), "%.100s : %.1000s", n[j], err);
				continue;
			}
			if (fits < best || fits == was)
			{
				aot_file_free(m);
				continue;
			}
			if (fits > best)
			{
				aot_file_free(r);
				r = 0;
				stop[0] = 0;
				best = fits;
			}
			if (!m)
			{
				if (!stop[0])
					snprintf(stop, sizeof(stop), "aot: %s : %s\naot: its vertex kernels are used w/ --aot off too : make it again or delete it\n", p, err);
			}
			else if (!r)
			{
				r = m;
				at = i;
				snprintf(name, sizeof(name), "%s", n[j]);
			}
			else
			{
				//(one for each --fp , say : its kernels are the same)
				if (!stop[0] && (m->nvert != r->nvert || memcmp(m->vert, r->vert, m->nvert)))
					say_two(L, L.dir[i], name, n[j], stop, sizeof(stop));
				aot_file_free(m);
			}
		}
		for (u32 j = 0; j < k; j++)
			free(n[j]);
	}
	*bad = stop[0] != 0;
	printf("%s", stop);
	if (r && !*bad)
	{
		if (const u32 t = aot_file_types(r))
			printf("aot: off : the cpu's code in the file isn't used , only its vertex kernels , %u types : %s/%s\n", t, L.dir[at], name);
		else
			printf("aot: off : %s/%s has no vertex kernels (no vertex line in its config) , they are made while it runs\n", L.dir[at], name);
	}
	if (*bad)
	{
		aot_file_free(r);
		r = 0;
	}
	else if (!r)
	{
		printf("aot: off : no file for %s w/ vertex kernels fits , they are made while it runs", L.id.game);
		if (nl)
			printf(" (%u don't , the first : %s)", nl, first);
		printf("\n");
	}
	aot_text_free(L.c);
	fflush(stdout);
	return r;
}
