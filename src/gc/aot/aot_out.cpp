//out.nir.cost : what the blocks of each take , numbers for tools/aot_weigh.py
//out.nir , out.nir.sum : per function and variant the header , then the ir before , after and w/ registers (AOT.md)
#include "aot.h"
#include "aot_hle.h"
#include <stdarg.h>
#include "gc/mem/gmem.h"
#include "gc/gekko/gisa.h"

//text that grows
struct tbuf
{
	char* p;
	u32 n, cap;
};
static void t_room(tbuf& t, u32 n)
{
	if (t.n + n < t.cap)
		return;
	t.cap = (t.n + n) * 2;
	t.p = (char*)realloc(t.p, t.cap);
	verify(t.p != 0);
}
static void t_ir(tbuf& t, const char* part, const nfn& f)
{
	t_room(t, 4096);
	t.n += (u32)snprintf(t.p + t.n, t.cap - t.n, "%s\n", part);
	const u32 n = nir_print(f, t.p + t.n, t.cap - t.n);
	if (t.n + n >= t.cap)
	{
		t_room(t, n + 1);
		nir_print(f, t.p + t.n, t.cap - t.n);
	}
	t.n += n;
}

struct wout
{
	FILE *f, *s, *c;
};
static void w2(const wout& w, const char* fmt, ...) NGC_PRINTF(2, 3);
static void w2(const wout& w, const char* fmt, ...)
{
	va_list a;
	va_start(a, fmt);
	vfprintf(w.f, fmt, a);
	va_end(a);
	va_start(a, fmt);
	vfprintf(w.s, fmt, a);
	va_end(a);
}
//" r4=0xCC008000 cr1.eq=0"
static void known(const wout& w, const aot_prog& p, u32 k0, u32 nk)
{
	char t[16];
	for (u32 k = k0; k < k0 + nk; k++)
	{
		const aot_known& n = p.known[k];
		if (n.bit)
			w2(w, " %s.%s=%u", slot_name(n.slot, t), n.bit == 1 ? "lt" : n.bit == 2   ? "gt"
			                                                             : n.bit == 3 ? "eq"
			                                                                          : "so",
			   n.val);
		else
			w2(w, " %s=0x%X", slot_name(n.slot, t), n.val);
	}
}
static void head(const wout& w, const aot_prog& p, u32 g, u32 v)
{
	const aot_variant& x = p.var[p.fn[g].v0 + v];
	const u32 i = x.at;
	const aot_fn& f = p.fn[i];
	char t[1024];
	w2(w, "fn @%08X name=%s found=%s insns=%u blocks=%u variants=%u variant=%u%s%s%s%s%s\n", f.pc, aot_name(p, f.pc), aot_found_name(f.found), f.ni, f.nb, p.fn[g].nv, v, (f.fl & AFN_REC) ? " recursive" : "", (f.fl & AFN_CTXSW) ? " context_switch" : "", (f.fl & AFN_NORET) ? " noreturn" : "", (f.fl & AFN_HELPER) ? " helper" : "", (f.fl & AFN_TAKEN) ? " address_taken" : "");
	w2(w, "  callers ");
	for (u32 k = 0; k < f.nc; k++)
	{
		const aot_site& s = p.site[p.csite[f.c0 + k]];
		w2(w, " %08X", p.fn[s.fn].pc);
		if (p.fn[s.fn].var)
			w2(w, ".%u", p.fn[s.fn].var);
		w2(w, "@%08X", s.pc);
	}
	w2(w, "%s\n  calls   ", (f.fl & AFN_CALLERS) ? "" : " ?");
	for (u32 k = 0; k < f.ns; k++)
	{
		const aot_site& s = p.site[f.s0 + k];
		for (u32 j = 0; j < s.nt; j++)
		{
			const aot_fn& c = p.fn[p.tgt[s.t0 + j]];
			w2(w, " %08X", c.pc);
			if (c.var)
				w2(w, ".%u", c.var);
			w2(w, "@%08X", s.pc);
		}
		if (!s.all)
			w2(w, " ind@%08X", s.pc);
	}
	for (u32 k = 0, n = 0; k < f.ns; k++)
		if (const aot_site& s = p.site[f.s0 + k]; s.inl)
			w2(w, "%s %08X.%u@%08X", n++ ? "" : "\n  inlined ", p.fn[p.tgt[s.t0]].pc, p.fn[p.tgt[s.t0]].var, s.pc);
	bool hle = false;
	for (u32 k = 0; k < f.ns; k++)
	{
		const aot_site& s = p.site[f.s0 + k];
		if (!s.hle)
			continue;
		w2(w, "%s %s@%08X", hle ? "" : "\n  hle     ", aot_hle_no(aot_config_fn(*p.cfg, p.fn[p.tgt[s.t0]].pc)->hle - 1u)->name, s.pc);
		hle = true;
		for (u32 j = 0; j < p.hno.n && s.hle == AHS_NO; j++)
			if (p.hno[j].pc == s.pc)
			{
				ss_print(p.hno[j].s, t, sizeof(t));
				w2(w, ":not(%s)", t);
				break;
			}
	}
	const struct
	{
		const char* n;
		const sset* s;
	} set[] = { { "in      ", &f.sum.in }, { "out     ", &f.sum.out }, { "live_out", &f.sum.live_out }, { "saves   ", &f.sum.saves }, { "def     ", &f.sum.def } };
	w2(w, "\n");
	for (u32 k = 0; k < 5; k++)
	{
		ss_print(*set[k].s, t, sizeof(t));
		w2(w, "  %s %s", set[k].n, t);
		if (k == 3 && !ss_eq(f.sum.saves, f.sum.kept))
		{
			ss_print(f.sum.kept, t, sizeof(t));
			w2(w, " (kept: %s)", t[0] ? t : "-");
		}
		w2(w, "\n");
	}
	ss_print(f.fa.pres, t, sizeof(t));
	w2(w, "  keeps    %s\n  frame    %u%s%s%s%s%s\n", f.fa.ok ? t : "?", f.fa.frame, (f.fl & AFN_ESC) ? " address_out" : "", (f.fl & AFN_SARGS) ? " stack_args" : "", (f.fl & AFN_BAL) ? "" : " unbalanced", (f.fl & AFN_LR) ? "" : " other_lr", (f.fl & AFN_LRX) ? " blr_by_pointer" : "");
	for (u32 k = 0; k < f.nb; k++)
		if (p.blk[f.b0 + k].jt != AOT_NONE)
		{
			const aot_jt& j = p.jt[p.blk[f.b0 + k].jt];
			w2(w, "  table    %08X@%08X entries=%u targets=%u%s\n", j.table, j.pc, j.count, j.nt, j.all ? "" : " ?");
		}
	for (u32 k = 0; k < f.nb && (f.fl & AFN_JTX); k++)
	{
		const aot_blk& b = p.blk[f.b0 + k];
		const u32 x = b.pc + 4 * (b.ng - 1);
		if ((b.fl & AB_LEAVE) && gisa::decode(g_fetch32(x)) == gisa::GOP_bcctrx)
			w2(w, "  table    ?@%08X\n", x);
	}
	w2(w, "  mem     ");
	for (u32 k = 0; k < AMC_COUNT; k++)
		w2(w, " %s:%u", amc_name(k), f.sum.mem[k]);
	w2(w, "\n  known   ");
	known(w, p, p.fn[g].sum.k0, p.fn[g].sum.nk);
	if (p.fn[g].sum.nk)
		w2(w, " (all callers)");
	if (v)
	{
		w2(w, "\n  variant ");
		known(w, p, x.k0, x.nk);
		w2(w, " : calls %u weight %u , gets psq %u gpipe %u mmio %u branches %u ram %u , gone %u%s", x.uses, x.w, x.psq, x.gp, x.mmio, x.br, x.ram, x.gone, x.chk ? " , checked at the standard entry" : x.lean ? " , lean"
		                                                                                                                                                                                                        : "");
	}
	//(who comes from a place nobody knows may take a variant after looking , and whoever comes one of the config's)
	for (u32 k = 1; k < p.fn[g].nv && !v; k++)
	{
		const aot_variant& y = p.var[f.v0 + k];
		if ((f.fl & AFN_CALLERS) && !y.chk)
			continue;
		w2(w, "\n  check    %u :", k);
		known(w, p, y.k0, y.nk);
	}
	if (f.sum.nonote)
		w2(w, "\n  nonote   loops %u", f.sum.nonote);
	w2(w, "\n  assumed  %s\n  resume  ", aot_assume_str(f.sum.assumed | aot_ir_assumed(p, i), t, sizeof(t)));
	for (u32 k = 0; k < f.sum.nr; k++)
		w2(w, " %08X", p.resume[f.sum.r0 + k]);
	w2(w, "\n");
}

void aot_stats_str(const aot_mcnt* m, u32 s0, u32 s1, char* b, u32 cap)
{
#define D(x) m[0].x, m[1].x
	snprintf(b, cap, "nodes %u -> %u  ctx ld %u -> %u  ctx st %u -> %u  mem ld %u -> %u  mem st %u -> %u  saves %u -> %u  cr %u -> %u  carry %u -> %u  interp %u -> %u  calls %u -> %u", D(nodes), D(ctx_ld), D(ctx_st), D(mem_ld), D(mem_st), s0, s1, D(cmp), D(ca), D(interp), D(call));
#undef D
}
void aot_a32_str(const aot_a32* a, char* b, u32 cap)
{
#define D(x) a[0].x.n, a[1].x.n
	snprintf(b, cap, "insns %u -> %u  bytes %u -> %u  cost %llu -> %llu  ctx ld %u -> %u  ctx st %u -> %u  names ld %u -> %u  names st %u -> %u  fills %u -> %u  spills %u -> %u  remats %u -> %u  moves %u -> %u  kept %u -> %u", D(all), a[0].bytes, a[1].bytes, (unsigned long long)(a[0].cost + 32) / 64, (unsigned long long)(a[1].cost + 32) / 64, D(ctx_ld), D(ctx_st), D(name_ld), D(name_st), D(fill), D(spill), D(remat), D(move), a[0].keep, a[1].keep);
#undef D
}

static void n_add(aot_cnt& x, const aot_cnt& y)
{
	x.n += y.n;
	x.w += y.w;
}
void aot_a32_add(aot_a32& d, const aot_a32& s)
{
	n_add(d.ctx_ld, s.ctx_ld);
	n_add(d.ctx_st, s.ctx_st);
	n_add(d.name_ld, s.name_ld);
	n_add(d.name_st, s.name_st);
	n_add(d.fill, s.fill);
	n_add(d.spill, s.spill);
	n_add(d.remat, s.remat);
	n_add(d.move, s.move);
	n_add(d.call, s.call);
	n_add(d.all, s.all);
	d.keep += s.keep;
	d.keep_wb += s.keep_wb;
	d.names += s.names;
	d.nspill += s.nspill;
	d.bytes += s.bytes;
	d.sites += s.sites;
	d.cost += s.cost;
	d.nat += s.nat;
	d.hot += s.hot;
	d.data += s.data;
	d.ways.places += s.ways.places;
	d.ways.std += s.ways.std;
	d.ways.joined += s.ways.joined;
	d.ways.shared += s.ways.shared;
	d.ways.gone += s.ways.gone;
	d.ways.more += s.ways.more;
	d.ways.heads += s.ways.heads;
	d.ways.slow += s.ways.slow;
	d.ways.vals += s.ways.vals;
	d.ways.way += s.ways.way;
	d.ways.tests += s.ways.tests;
	d.ways.left += s.ways.left;
	d.ways.parts += s.ways.parts;
	d.ways.side += s.ways.side;
}

//---- out.nir.cost ----
static void cost_head(FILE* o, const aot_prog& p, u32 g, u32 v)
{
	const u32 i = p.var[p.fn[g].v0 + v].at;
	const aot_fn& f = p.fn[i];
	fprintf(o, "fn %08X %u %u %s\n", f.pc, v, f.ni, aot_name(p, f.pc));
	for (u32 k = 0; k < f.nb; k++)
	{
		const aot_blk& b = p.blk[f.b0 + k];
		fprintf(o, "g %08X %u %d %d %X", b.pc, b.ng, b.taken == AOT_NONE ? -1 : (s32)b.taken, b.fall == AOT_NONE ? -1 : (s32)b.fall, b.fl);
		for (u32 j = 0; b.jt != AOT_NONE && j < p.jt[b.jt].nt; j++)
			fprintf(o, " %u", p.tgt[p.jt[b.jt].t0 + j]);
		fprintf(o, "\n");
	}
	for (u32 k = 0; k < f.ns; k++)
	{
		const aot_site& s = p.site[f.s0 + k];
		fprintf(o, "s %08X %u", s.pc, s.kind);
		for (u32 j = 0; j < s.nt; j++)
			fprintf(o, " %08X.%u", p.fn[p.tgt[s.t0 + j]].pc, p.fn[p.tgt[s.t0 + j]].var);
		fprintf(o, "\n");
		if (s.inl)
			fprintf(o, "h %08X %08X.%u\n", s.pc, p.fn[p.tgt[s.t0]].pc, p.fn[p.tgt[s.t0]].var);
		if (s.hle == AHS_ON)
			fprintf(o, "h %08X %08X.%u%s\n", s.pc, p.fn[p.tgt[s.t0]].pc, p.fn[p.tgt[s.t0]].var, aot_hle_at(p, s)->fl & AH_OWN ? " C" : "");
	}
}
static void cost_part(FILE* o, const char* part, const nfn& f, const aot_a32& a, aot_ksum* k)
{
	aot_frm x;
	aot_frame(a, &x);
	fprintf(o, "part %s %u %u %u %u\n", part, x.in, x.ci, x.out, x.co);
	aot_rows_out(o, f, k);
}
static void kinds_str(const aot_ksum* k, const aot_frm& x, char* b, u32 cap)
{
	u32 l = 0;
	for (u32 j = 0; j < AK_COUNT; j++)
		if (k[0].n[j] | k[1].n[j])
			l += (u32)snprintf(b + l, cap - l, "%s %u -> %u  ", aot_kind_name(j), k[0].n[j], k[1].n[j]);
	snprintf(b + l, cap - l, "cold %u -> %u  frame in %u out %u", k[0].cold, k[1].cold, x.in, x.out);
}

//one of them . the header has numbers of the last ir : it is written once all is made
static void one(const wout& w, aot_prog& p, u32 i, u32 v, bool jit, nir_arena* ar, tbuf& t, aot_tot& T)
{
	const u32 ci = p.var[p.fn[i].v0 + v].at;
	const aot_fn& g = p.fn[ci];
	static char h[16384];
	static aot_ksum ks0;
	char e[512];
	nfn f;
	aot_a32 a[2];
	aot_mcnt m[2];
	memset(m, 0, sizeof(m));
	memset(a, 0, sizeof(a));
	f.ar = ar;
	t.n = 0;
	const char* why = (p.fn[i].fl & AFN_BIG) ? "too big" : (p.fn[i].fl & AFN_BAD)    ? "not code"
	                                                       : (p.fn[i].fl & AFN_LEFT) ? "left out by the config"
	                                                                                 : 0;
	const bool none = p.var[p.fn[i].v0 + v].none, bad = !why && !none;
	why = none ? "all its calls are inlined" : why;
	aot_ksum ks[2];
	memset(ks, 0, sizeof(ks));
	cost_head(w.c, p, i, v);
	for (u32 k = AIR_BEFORE; k <= AIR_AFTER && !why; k++)
	{
		const char* const part = k == AIR_BEFORE ? "before" : "after";
		const u32 n = (u32)snprintf(e, sizeof(e), "%s: ", part);
		if (!aot_ir(f, p, i, v, k, e + n, sizeof(e) - n))
		{
			why = e;
			break;
		}
		aot_count(f, &m[k]);
		p.fn[ci].sum.assumed |= aot_cur.assumed;
		p.fn[ci].sum.nonote = aot_cur.nonote;
		t_ir(t, part, f);
		//(before's registers are counted , not written)
		if (!aot_ir_final(f, e + n, sizeof(e) - n, k == AIR_BEFORE ? (u64)(ANP_ALLOC | ANP_FRAME) : aot_cur.nopass))
		{
			why = e;
			break;
		}
		p.fn[ci].sum.assumed |= aot_cur.assumed;
		aot_a32_stats(f, &a[k], true);
		if (!a[k].emitted)
		{
			snprintf(e + n, sizeof(e) - n, "the encoder: %s", nir_fail_msg(f));
			why = e;
			break;
		}
		//(a variant's before is the generic one's)
		if (k == AIR_AFTER || !v)
			cost_part(w.c, k == AIR_BEFORE ? "before" : "final", f, a[k], &ks[k]);
		else
			ks[k] = ks0;
		ks0 = k == AIR_BEFORE ? ks[k] : ks0;
	}
	head(w, p, i, v);
	if (why)
	{
		w2(w, "  %s  %s\nendfn\n", bad ? "refused" : "skipped", why);
		if (none)
			return;
		aot_skip& s = av_add(T.skip);
		s.fn = ci;
		s.bad = bad;
		T.bad += bad;
		snprintf(s.why, sizeof(s.why), "%.255s", why);
		return;
	}
	const u32 s0 = ss_count(g.sum.saves), s1 = ss_count(g.sum.kept);
	aot_a32_head(f, a[1], h, sizeof(h));
	w2(w, "%s", h);
	aot_stats_str(m, s0, s1, h, sizeof(h));
	w2(w, "  stats    %s  a32 nodes %u\n", h, f.nseq);
	aot_a32_str(a, h, sizeof(h));
	w2(w, "  a32      %s\n", h);
	aot_frm x;
	aot_frame(a[1], &x);
	kinds_str(ks, x, h, sizeof(h));
	w2(w, "  rows     %s\n", h);
	nir_note = aot_row_note;
	t_ir(t, "final", f);
	nir_note = 0;
	fwrite(t.p, 1, t.n, w.f);
	w2(w, "endfn\n");
	const u32 q = v != 0;
	T.fns[q]++;
	T.sv[q][0] += s0;
	T.sv[q][1] += s1;
	for (u32 k = 0; k < 2; k++)
	{
		for (u32 j = 0; j < sizeof(m[k]) / 4; j++)
			((u32*)&T.m[q][k])[j] += ((const u32*)&m[k])[j];
		aot_a32_add(T.a[q][k], a[k]);
	}
	T.kept_fn[q] += a[1].keep != 0;
	if (!v && jit)
	{
		fprintf(w.c, "part jit\n");
		T.rgn += aot_jit_out(w.c, p, i, ar);
	}
}

bool aot_write(aot_prog& p, const char* path, bool jit, aot_tot& T, char* err, u32 errcap)
{
	char sp[4096], cp[4096];
	snprintf(sp, sizeof(sp), "%s.sum", path);
	snprintf(cp, sizeof(cp), "%s.cost", path);
	const wout w = { fopen(path, "wb"), fopen(sp, "wb"), fopen(cp, "wb") };
	nir_arena* ar = nir_arena_new();
	tbuf t = { 0, 0, 0 };
	bool ok = w.f && w.s && w.c && ar;
	aot_hints_init(p);
	memset((void*)&T, 0, sizeof(T));
	u32 n = 0, k = 0;
	for (u32 i = 0; i < aot_nbase(p); i++)
		n += (p.fn[i].fl & AFN_ONLY) != 0;
	for (u32 i = 0, pc = 1; i < aot_nbase(p) && ok; i++)
	{
		if (!(p.fn[i].fl & AFN_ONLY))
			continue;
		for (u32 v = 0; v < p.fn[i].nv; v++)
			one(w, p, i, v, jit, ar, t, T);
		for (k++; k * 10 / n >= pc && pc < 10; pc++)
		{
			char s[32];
			snprintf(s, sizeof(s), "ir , %u0 %% done", pc);
			aot_next(s);
		}
	}
	free(t.p);
	if (ar)
		nir_arena_free(ar);
	if (w.f)
		ok = (ferror(w.f) == 0) & (fclose(w.f) == 0) & ok;
	if (w.s)
		ok = (ferror(w.s) == 0) & (fclose(w.s) == 0) & ok;
	if (w.c)
		ok = (ferror(w.c) == 0) & (fclose(w.c) == 0) & ok;
	if (!ok)
		snprintf(err, errcap, "can't write %s", path);
	return ok;
}
