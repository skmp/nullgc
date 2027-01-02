//the end of nullGC --analyze : the program in numbers , on stdout and at the end of the .sum (tools/aot_diff.py reads it) .
//nothing in here may differ between two runs : no times , paths , memory
#include "aot.h"
#include "aot_a32_valid.h"
#include "aot_alloc.h"
#include "aot_late.h"
#include "aot_opt.h"
#include "aot_regs.h"
#include <stdarg.h>
#include <algorithm>

static FILE* say_to;
void aot_say(const char* fmt, ...)
{
	char b[1024];
	va_list a;
	va_start(a, fmt);
	vsnprintf(b, sizeof(b), fmt, a);
	va_end(a);
	printf("aot:   %s", b);
	if (say_to)
		fprintf(say_to, "  %s", b);
}

static void found(const aot_prog& p)
{
	static const struct
	{
		u32 fl;
		const char* n;
	} fl[] = { { AFN_CALLERS, "all callers known" }, { AFN_TAKEN, "address taken" }, { AFN_NORET, "never return" }, { AFN_AGAIN, "come back by a context" }, { AFN_REC, "recursive" }, { AFN_CTXSW, "whole contexts" }, { AFN_HELPER, "save helpers" }, { AFN_BAL, "stack back" }, { AFN_LR, "return to their lr" }, { AFN_LRX, "blr by a pointer" }, { AFN_ESC, "frame's address out" }, { AFN_SARGS, "stack arguments" }, { AFN_DUP, "share code" }, { AFN_CUT, "end in a call" }, { AFN_ILL, "end in an illegal insn" }, { AFN_JTX, "tables open" } };
	u32 how[AF_GAP + 1] = { 0, 0, 0, 0, 0 }, ni = 0, big = 0, bad = 0, most = 0;
	for (u32 i = 0; i < p.nbase; i++)
	{
		const aot_fn& f = p.fn[i];
		how[f.found]++;
		ni += f.ni;
		most = f.ni > most ? f.ni : most;
		big += (f.fl & AFN_BIG) != 0;
		bad += (f.fl & AFN_BAD) != 0;
	}
	aot_say("functions   %u  insns %u  the largest %u  too big %u  not code %u\n", p.nbase, ni, most, big, bad);
	aot_say("found by   ");
	for (u32 k = 0; k <= AF_GAP; k++)
	{
		printf(" %s %u", aot_found_name(k), how[k]);
		if (say_to)
			fprintf(say_to, " %s %u", aot_found_name(k), how[k]);
	}
	printf("\n");
	if (say_to)
		fprintf(say_to, "\n");
	//(insns two functions share are once in here)
	const u32 cov = p.text - p.left - p.pad;
	aot_say("text words  %u  in functions %u (%.2f %% of what isn't 0)  0: %u  left %u\n", p.text, cov, cov + p.left ? 100.0 * cov / (cov + p.left) : 0.0, p.pad, p.left);
	for (u32 k = 0; k < sizeof(fl) / sizeof(fl[0]); k++)
	{
		u32 n = 0;
		for (u32 i = 0; i < p.nbase; i++)
			n += (p.fn[i].fl & fl[k].fl) != 0;
		aot_say("fn %-22s %u\n", fl[k].n, n);
	}
}
static void sites(const aot_prog& p)
{
	u32 kind[4] = { 0, 0, 0, 0 }, res[2] = { 0, 0 }, cfg = 0, abi = 0, sure = 0, ent = 0, open = 0;
	for (u32 i = 0; i < p.bs0; i++)
	{
		const aot_site& s = p.site[i];
		kind[s.kind]++;
		if (s.kind != LE_IND && s.kind != LE_ITAIL)
			continue;
		res[s.all]++;
		cfg += s.all && (s.assumed & AA_CONFIG);
		abi += !s.all && (s.abi || (p.cfg->assume & AA_INDIRECT_ABI));
	}
	for (u32 i = 0; i < p.jt.n; i++)
	{
		sure += p.jt[i].all;
		ent += p.jt[i].count;
	}
	for (u32 i = 0; i < p.nbase; i++)
		open += (p.fn[i].fl & AFN_JTX) != 0;
	aot_say("sites       call %u  tail %u  indirect %u  indirect tail %u\n", kind[LE_CALL], kind[LE_TAIL], kind[LE_IND], kind[LE_ITAIL]);
	aot_say("indirect    targets known %u (config %u)  not known %u (by the abi %u)\n", res[1], cfg, res[0], abi);
	aot_say("jump tables %u  nothing else possible %u  entries %u  functions w/ open ones %u\n", p.jt.n, sure, ent, open);
	u32 mem[AMC_COUNT];
	memset(mem, 0, sizeof(mem));
	for (u32 i = 0; i < p.nbase; i++)
		for (u32 k = 0; k < AMC_COUNT; k++)
			mem[k] += p.fn[i].sum.mem[k];
	char b[256];
	u32 l = 0;
	for (u32 k = 0; k < AMC_COUNT; k++)
		l += (u32)snprintf(b + l, sizeof(b) - l, "  %s %u", amc_name(k), mem[k]);
	aot_say("accesses  %s\n", b);
	for (u32 k = 0; k < 2; k++)
		if (p.sda_ok[k])
			aot_say("r%-2u         0x%08X\n", k ? 13 : 2, p.sda[k]);
		else
			aot_say("r%-2u         not known\n", k ? 13 : 2);
}
static void sums(const aot_prog& p)
{
	u32 known = 0, some = 0, sv = 0, kept = 0, gone = 0, frames = 0, pres = 0, ni = 0, fpr = 0, ps1 = 0, base = 0;
	for (u32 i = 0; i < p.nbase; i++)
	{
		const aot_fn& f = p.fn[i];
		known += f.sum.ok;
		some += !ss_eq(f.sum.live_out, ss_all());
		const u32 a = ss_count(f.sum.saves), b = ss_count(f.sum.kept);
		sv += a;
		kept += b;
		gone += b < a;
		frames += a != 0;
		pres += f.fa.ok ? ss_count(f.fa.pres) : 0;
		ni += f.sum.ok && !ss_eq(f.sum.in, ss_all());
		base = f.fa.v0 + f.fa.nv > base ? f.fa.v0 + f.fa.nv : base;//(the generic ones' saves)
		for (u32 k = 14; k < 32; k++)
		{
			fpr += ss_has(f.sum.saves, S_PS0 + k);
			ps1 += ss_has(f.sum.saves, S_PS1 + k);
		}
	}
	u32 st = 0, stg = 0, ld = 0, ldg = 0;
	for (u32 i = 0; i < p.sv.n && i < base; i++)
	{
		const aot_save& x = p.sv[i];
		if (x.r == 32)
			continue;
		(x.fl & ASV_LD ? ld : st)++;
		(x.fl & ASV_LD ? ldg : stg) += (x.fl & ASV_GONE) != 0;
	}
	aot_say("summaries   %u  don't read everything %u  callers don't %u  registers preserved %u\n", known, ni, some, pres);
	aot_say("saves       registers %u  in functions %u  stay %u  functions that lose some %u  fprs %u  w/ ps1 %u\n", sv, frames, kept, gone, fpr, ps1);
	aot_say("save insns  stores %u  gone %u  loads %u  gone %u (lr's aren't in it)\n", st, stg, ld, ldg);
}
//the edges nobody knows the other end of
static void edges(const aot_prog& p)
{
	u32 unk = 0, both = 0, own = 0, cfg = 0, lean = 0, ni = 0, sites = 0;
	char b[1024];
	for (u32 i = 0; i < p.nbase; i++)
	{
		const aot_fn& f = p.fn[i];
		unk += !(f.fl & AFN_CALLERS);
		both += !(f.fl & AFN_CALLERS) && f.nc;
		own += (f.fa.keeps & AKE_OWN) != 0;
		cfg += (f.fa.keeps & AKE_CFG) != 0;
		for (u32 k = 1; k < f.nv; k++)
			if (const aot_variant& v = p.var[f.v0 + k]; v.lean)
			{
				lean++;
				ni += p.fn[v.at].ni;
				sites += v.uses;
			}
	}
	aot_say("unknown     callers of functions %u , %u of them have known ones too  registers kept for somebody by %u functions , %u by the config\n", unk, both, own, cfg);
	aot_say("lean        copies %u  insns %u  calls %u\n", lean, ni, sites);
	u32 jk = 0;
	for (u32 i = 0; i < p.nbase && p.cfg->junk; i++)
	{
		sset ji, jo;
		aot_junk(p, i, &ji, &jo);
		jk += ss_any(ji) || ss_any(jo);
	}
	if (p.cfg->junk)
		aot_say("junk        in registers assumed unread , by the standard entries of %u functions\n", jk);
	if (!(p.cfg->assume & AA_OBSERVED))
		return;
	ss_print(p.obs_in, b, sizeof(b));
	aot_say("observed    read by the functions w/ unknown callers    %s\n", b);
	ss_print(p.obs_out, b, sizeof(b));
	aot_say("observed    read after the calls through pointers       %s\n", b);
}
void aot_fprs_say(const aot_prog& p)
{
	//(a line for a function , by its first read)
	struct
	{
		u32 fn, n;
	} k = { AOT_NONE, 0 };
	const auto say = [](void* u, u32 fn, u32 pc, u32 regs, u32 from) {
		auto& q = *(decltype(k)*)u;
		if (fn == q.fn)
			return;
		q.fn = fn;
		if (++q.n <= 32)
			aot_say("abi_fprs    %08X reads f%u%s at %08X , behind a call that may leave %08X's there : taken for somebody else's\n", fn, (u32)__builtin_ctz(regs), regs & (regs - 1) ? " .." : "", pc, from);
	};
	const u32 n = aot_fprs_read(p, say, &k);
	if (n)
		aot_say("abi_fprs    %u such reads in %u functions : if one is meant for it the assumption is wrong for this program\n", n, k.n);
}
void aot_nonote_say(const aot_prog& p, bool only)
{
	for (u32 k = 0; k < p.cfg->fn.n; k++)
	{
		const aot_cfn& c = p.cfg->fn[k];
		const u32 i = c.fl & ACF_NONOTE ? aot_fn_at(p, c.pc) : AOT_NONE;
		if (i == AOT_NONE || (only && !(p.fn[i].fl & AFN_ONLY)))
			continue;
		const aot_fn& f = p.fn[i];
		u32 n = 0;
		for (u32 v = 0; v < f.nv; v++)
			n += p.fn[p.var[f.v0 + v].at].sum.nonote;
		const char* const why = f.fl & (AFN_BIG | AFN_BAD | AFN_LEFT) ? "the function has no code here" : aot_on(*p.cfg, ANP_NOTE) ? "no loop there would take notes"
		                                                                                                                           : "nopass note is there";
		if (n)
			aot_say("nonote      %08X : loops w/o notes %u\n", c.pc, n);
		else
			aot_say("nonote      %08X : the line does nothing , %s\n", c.pc, why);
	}
}
static void assumed(const aot_prog& p)
{
	char b[256];
	u32 none = 0;
	aot_say("assume      %s\n", aot_assume_str(p.cfg->assume & ~(u32)AA_CONFIG, b, sizeof(b)));
	u32 l = 0;
	u64 m = 0;
	for (u32 k = 0; const char* s = aot_pass_name(k, &m); k++)
		if (!aot_on(*p.cfg, m))
			l += (u32)snprintf(b + l, sizeof(b) - l, " %s", s);
	if (l)
		aot_say("nopass     %s\n", b);
	avec<u32> a;
	memset((void*)&a, 0, sizeof(a));
	for (u32 i = 0; i < p.nbase; i++)
	{
		const u32 m = p.fn[i].sum.assumed | aot_ir_assumed(p, i);
		av_add(a) = m;
		none += !m;
	}
	for (u32 k = 0; k < 32; k++)
	{
		u32 n = 0;
		for (u32 i = 0; i < a.n; i++)
			n += (a[i] >> k) & 1;
		if (n)
			aot_say("assumed %-15s by functions %u\n", aot_assume_str(1u << k, b, sizeof(b)), n);
	}
	aot_say("assumed nothing         by functions %u\n", none);
	av_free(a);
}
//"bytes 0 -> 12" : bytes +12
static void added(char* b)
{
	char* o = b;
	for (const char* s = b; *s;)
	{
		if (!strncmp(s, "0 -> ", 5) && s > b && s[-1] == ' ')
		{
			s += 5;
			*o++ = '+';
		}
		else
			*o++ = *s++;
	}
	*o = 0;
}
//the program before is its functions , each once . after : those and the variants , which are all more of it
static void code(const aot_prog& p, const aot_tot& t)
{
	static const char* const n[] = { "generic", "variants", "both" };
	char b[1024];
	for (u32 q = 0; q < 3; q++)
	{
		const u32 k = q < 2 ? q : 0;
		aot_mcnt m[2] = { t.m[k][0], t.m[k][1] };
		aot_a32 a[2] = { t.a[k][0], t.a[k][1] };
		u32 s0 = t.sv[k][0], s1 = t.sv[k][1];
		if (q == 1)
		{
			memset(&m[0], 0, sizeof(m[0]));
			memset(&a[0], 0, sizeof(a[0]));
			s0 = 0;
		}
		else if (q == 2)
		{
			for (u32 j = 0; j < sizeof(m[1]) / 4; j++)
				((u32*)&m[1])[j] += ((const u32*)&t.m[1][1])[j];
			aot_a32_add(a[1], t.a[1][1]);
			s1 += t.sv[1][1];
		}
		aot_say("%-11s functions %u\n", n[q], q < 2 ? t.fns[q] : t.fns[0] + t.fns[1]);
		aot_stats_str(m, s0, s1, b, sizeof(b));
		if (q == 1)
			added(b);
		aot_say("%-8s ir  %s\n", n[q], b);
		aot_a32_str(a, b, sizeof(b));
		if (q == 1)
			added(b);
		aot_say("%-8s a32 %s\n", n[q], b);
		if (q == 2)
		{
			if (a[0].bytes)
				aot_say("both     a32 bytes %+.1f %%\n", 100.0 * ((double)a[1].bytes - a[0].bytes) / a[0].bytes);
			if (a[1].nat)
				aot_say("both     native frames %u  bytes %u , %u of them cold , records %u\n", a[1].nat, a[1].bytes, a[1].bytes - a[1].hot, a[1].data);
			if (const aot_ways& w = a[1].ways; w.places)
			{
				aot_say("both     entries %u = joined %u + side %u + start %u ; recipes %u values ; side blocks %u , bytes %u ; shared %u ; tests %u , left out %u\n", w.places, w.joined, w.places - w.joined - w.std, w.std, w.vals, w.parts, w.side, w.shared, w.tests, w.left);
				aot_say("both     entries bytes %u , joined for the side blocks alone %u , loop heads %u , by side blocks %u , exits to no function %u\n", w.way, w.more, w.heads, w.slow, w.gone);
			}
			//(a host address for each word of the program's code , an_link . the stubs between conventions aren't made here)
			u32 tb = 0;
			for (u32 k = 0; k < p.sect.n; k++)
				tb += p.sect[k].kind == AX_TEXT ? p.sect[k].size : 0;
			if (a[1].nat && a[0].bytes)
				aot_say("both     in all %u , against before's code %+.1f %% : w/ records , and %u for calls by pointer\n", a[1].bytes + a[1].data + tb, 100.0 * ((double)a[1].bytes + a[1].data + tb - a[0].bytes) / a[0].bytes, tb);
			continue;
		}
		aot_say("%-8s registers over calls in functions %u  over a call %u  only there %u  calls %u\n", n[q], t.kept_fn[q], a[1].keep, a[1].keep_wb, a[1].call.n);
	}
	if (t.rgn)
		aot_say("jit         regions %u\n", t.rgn);
	const aot_alloc_stats& r = alloc_st;
	aot_say("alloc       %llu functions , %llu h nodes\n", (unsigned long long)r.fns, (unsigned long long)r.nodes);
	//(only on the screen : two runs' .sum are the same)
	printf("aot:   alloc's time  promote %.1f ms  alloc %.1f ms\n", r.us_promote / 1000.0, r.us_alloc / 1000.0);
	if (av_st.fns)
	{
		aot_say("checked     code of %llu functions , %llu rows , %llu ways through some of them\n", (unsigned long long)av_st.fns, (unsigned long long)av_st.rows, (unsigned long long)av_st.ways);
		printf("aot:   the code's check  %.1f ms , %llu blocks (%llu again)\n", av_st.us / 1000.0, (unsigned long long)av_st.blocks, (unsigned long long)av_st.again);
	}
	if (aot_words)
		aot_say("bits        singles loaded as words %llu\n", (unsigned long long)aot_words);
	if (cb_n[2] | cb_n[4] | ca_n)
		aot_say("flags       compares w/ 0 gone %u  carries that stay %u  made behind their loop %u\n", cb_n[2], cb_n[4], ca_n);
	if (kb_n)
		aot_say("word bits   masks gone %u\n", kb_n);
	if (lt_n.st)
		aot_say("late        fprs left as f32s %u (one for both lanes %u)  looked at before a use %u  marks taken back %u\n", lt_n.st, lt_n.both, lt_n.look, lt_n.clr);
	//the known limits , then what stops it : all of them
	aot_say("skipped     %u\n", t.skip.n - t.bad);
	for (u32 k = 0; k < 2; k++)
	{
		if (k && t.bad)
			aot_say("refused     %u : no code is written\n", t.bad);
		for (u32 i = 0; i < t.skip.n; i++)
			if (const aot_skip& s = t.skip[i]; s.bad == (k != 0))
				aot_say("%s     %08X.%u  insns %u : %s\n", k ? "refused" : "skipped", p.fn[s.fn].pc, p.fn[s.fn].var, p.fn[s.fn].ni, s.why);
	}
}
//the config's access lines in use
static void access(const aot_prog& p)
{
	u32 n[ACK_COUNT] = {}, c = 0;
	for (u32 i = 0; i < p.acl.n; i++)
		n[p.acl[i].k]++;
	if (p.acl.n)
		aot_say("access      lines for %u : ram %u  mixed %u  mmio %u  of one register %u\n", p.acl.n, n[ACK_RAM], n[ACK_MIXED], n[ACK_MMIO], n[ACK_REG]);
	for (u32 i = 0; i < p.acl.n; i++)
	{
		const aot_cacc& a = p.acl[i];
		char r[24];
		aot_say("access      %08X %s%s%s\n", a.lo, aot_ack_name[a.k], a.k == ACK_REG ? " " : "", a.k == ACK_REG ? aot_reg_name(a.reg, r, sizeof(r)) : "");
	}
	for (u32 i = 0; i < p.acc.n; i++)
		c += (p.acc[i].fl & AAC_LINE) && !aot_line(p, p.acc[i].pc);
	aot_say("access      %u at an address nobody knows , w/o a line : each time one isn't ram is a fault\n", c);
}
//what leaving the aot's code cost in a run (--aot-count's file)
static bool crossings(const aot_prog& p, const char* path)
{
	static const char* const kHow[] = { "by the dispatcher", "on by itself", "a fault" };
	static const u32 kCost[] = { AOX_DISP, AOX_GO, AOX_FAULT };
	FILE* const f = fopen(path, "r");
	if (!f)
		return false;
	struct one
	{
		u32 pc, how;
		char what[12];
		u64 n;
	};
	avec<one> l;
	memset((void*)&l, 0, sizeof(l));
	char s[256], k[12], to[12], side;
	bool ok = true;
	while (ok && fgets(s, sizeof(s), f))
	{
		u32 a, b;
		unsigned long long n;
		const char* const t = strstr(s, " , ");
		if (sscanf(s, "x %11s %x %c %x %11s %llu", k, &a, &side, &b, to, &n) == 6)
		{
			//(AN_GO looks where a return or a jump goes , what isn't code of the aot is the dispatcher's)
			const bool go = (!strcmp(k, "return") || !strcmp(k, "pointer")) && (!strcmp(to, "function") || !strcmp(to, "place") || !strcmp(to, "side"));
			one& o = av_add(l);
			o.pc = a;
			o.how = go;
			o.n = n;
			snprintf(o.what, sizeof(o.what), "%s", k);
		}
		else if (sscanf(s, "access %x", &a) == 1 && t && sscanf(t, " , %llu", &n) == 1)
		{
			one& o = av_add(l);
			o.pc = a;
			o.how = 2;
			o.n = n;
			strcpy(o.what, "access");
		}
		else
			ok = false;
	}
	fclose(f);
	u64 n[3] = {}, all = 0;
	for (u32 i = 0; i < l.n; i++)
		n[l[i].how] += l[i].n;
	for (u32 i = 0; i < 3; i++)
	{
		all += n[i] * kCost[i];
		aot_say("crossing    %-18s %llu times x %u = %.1f million cycles\n", kHow[i], (unsigned long long)n[i], kCost[i], n[i] * kCost[i] / 1e6);
	}
	aot_say("crossing    all %.1f million cycles of the host , by what each took on a pi 4 : an estimate\n", all / 1e6);
	//by the place it is left at
	std::sort(l.p, l.p + l.n, [](const one& a, const one& b) { return a.pc != b.pc ? a.pc < b.pc : a.how != b.how ? a.how < b.how
		                                                                                                          : strcmp(a.what, b.what) < 0; });
	u32 m = 0;
	for (u32 i = 0; i < l.n; i++)
		if (m && l[m - 1].pc == l[i].pc && l[m - 1].how == l[i].how && !strcmp(l[m - 1].what, l[i].what))
			l[m - 1].n += l[i].n;
		else
			l[m++] = l[i];
	std::sort(l.p, l.p + m, [](const one& a, const one& b) { const u64 x = a.n * kCost[a.how], y = b.n * kCost[b.how]; return x != y ? x > y : a.pc < b.pc; });
	for (u32 i = 0; i < m && i < 20; i++)
	{
		u32 q = AOT_NONE;
		for (u32 j = 0; j < p.nbase; j++)
			if (p.fn[j].pc <= l[i].pc && (q == AOT_NONE || p.fn[j].pc > p.fn[q].pc))
				q = j;
		aot_say("crossing    %08X %-9s %-18s %10llu times  %8.1f million  %s\n", l[i].pc, l[i].what, kHow[l[i].how], (unsigned long long)l[i].n, l[i].n * kCost[l[i].how] / 1e6, q == AOT_NONE ? "-" : aot_name(p, p.fn[q].pc));
	}
	av_free(l);
	return ok;
}
bool aot_report(const aot_prog& p, const char* path, const aot_tot& t, const char* cross, char* err, u32 errcap)
{
	char sp[4096];
	snprintf(sp, sizeof(sp), "%s.sum", path);
	say_to = fopen(sp, "ab");
	if (say_to)
		fprintf(say_to, "program\n");
	printf("aot: program\n");
	found(p);
	sites(p);
	sums(p);
	aot_vars_say(p);
	aot_inl_say(p);
	edges(p);
	assumed(p);
	aot_fprs_say(p);
	aot_nonote_say(p, true);
	access(p);
	code(p, t);
	bool ok = say_to != 0;
	const bool bad = cross && !crossings(p, cross);
	if (say_to)
	{
		fprintf(say_to, "endprogram\n");
		ok = (ferror(say_to) == 0) & (fclose(say_to) == 0);
	}
	say_to = 0;
	if (!ok)
		snprintf(err, errcap, "can't write %s", sp);
	else if (bad)
		snprintf(err, errcap, "%s isn't what --aot-count writes", cross);
	return ok && !bad;
}
