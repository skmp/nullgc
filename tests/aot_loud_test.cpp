//what refuses a function stops the compilation (docs/dynarec/AOT.md) : every pass , the validators and the encoder are given
//something wrong once , aot_write has to tell function , pass and reason and count it . the exit code : cli_aot
#include "unit.h"
#if NGC_AOT
#include "aot_fuzz.h"
#include "gc/aot/aot_alloc.h"
#include "gc/aot/aot_opt.h"
#include "gc/gc_config.h"
#include "gc/gc_context.h"
#include "gc/gekko/mtag.h"
#include "gc/jit/passes.h"
#include "gc/jit/rt.h"
#include <string>
#include <vector>
#include <unistd.h>

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d : %s\n",__FILE__,__LINE__,#c); } } while(0)

static std::vector<std::string> seen;//passes , as they ran
static const char* at_;//the pass that gets it
static bool (*how_)(nfn& f);
static bool did;
static u32 who;//the first function it could be done to , no other
static void left(nfn& f, const char* name)
{
	//(a side block's are others , one block gets it)
	const bool side = !aot_cur.p;
	const std::string pass = std::string(side ? "side block: " : "") + name;
	bool is = false;
	for (const std::string& s : seen)
		is |= s == pass;
	if (!is)
		seen.push_back(pass);
	if (at_ && pass == at_ && (!did || (!side && who == aot_cur.fn)) && how_(f))
	{
		did = true;
		who = aot_cur.fn;
	}
}
//an operand is what the node itself makes (a phi's may be) , a guest insn that isn't there
static bool itself(nfn& f)
{
	for (u32 i = 0; i < f.nseq; i++)
	{
		irn& n = f.n[f.seq[i]];
		for (u32 k = 0; k < kOps[n.op].na && n.op != OP_phi && n.op != OP_h_phi; k++)
			if (okind(n.a[k]) == K_VAL)
			{
				n.a[k] = mk_val(f.seq[i], 0);
				return true;
			}
	}
	return false;
}
static bool no_insn(nfn& f)
{
	f.gidx[f.seq[0]] = (u16)(f.ng + 5);
	return true;
}
static bool full(nfn& f)
{
	f.oflow = 1;
	return true;
}
//a constant is another : right ir , not the same values
static bool other_k(nfn& f)
{
	for (u32 i = 0; i < f.nseq; i++)
		if (f.n[f.seq[i]].op == OP_h_const && f.n[f.seq[i]].ty == T_I32)
		{
			f.aux[f.seq[i]] ^= 0x10;
			return true;
		}
	return false;
}
static bool far_slot(nfn& f)
{
	for (u32 i = 0; i < f.nseq; i++)
		if (f.n[f.seq[i]].op == OP_h_spill || f.n[f.seq[i]].op == OP_h_fill)
		{
			f.n[f.seq[i]].a[0] = mk_imm(2000);
			return true;
		}
	return false;
}

static char path[256];
static aot_tot T;
//the program w/ how done to what pass leaves . how many are refused
static u32 run(af_prog& a, const char* pass, bool (*how)(nfn& f))
{
	char err[512], s[300];
	at_ = pass;
	how_ = how;
	did = false;
	pm_left = left;
	CHECK(aot_write(a.p, path, false, T, err, sizeof(err)) && aot_report(a.p, path, T, 0, err, sizeof(err)));
	pm_left = 0;
	u32 n = 0, told = 0;
	for (u32 i = 0; i < T.skip.n; i++)
		n += T.skip[i].bad;
	snprintf(s, sizeof(s), "%s.sum", path);
	FILE* f = fopen(s, "rb");
	for (char l[1024]; f && fgets(l, sizeof(l), f);)
		told += !strncmp(l, "  refused     800", 17);
	if (f)
		fclose(f);
	CHECK(n == T.bad && told == n);
	return n;
}
static void done()
{
	av_free(T.skip);
}
static bool says(const char* part, const char* why)
{
	return T.skip.n == 1 && strstr(T.skip[0].why, part) == T.skip[0].why && strstr(T.skip[0].why, why);
}

static int t_aot_loud()
{
	fails = 0;
	did = false;
	const gc_context keep = *gc_ctx();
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
	snprintf(path, sizeof(path), "%s/ngc_aot_loud_%d.nir", t ? t : "/tmp", (int)getpid());
	af_prog a;
	//(one that spills)
	for (u32 k = 1; k < 20 && !did; k++)
	{
		if (k > 1)
			af_free(a);
		af_gen(a, AF_FAST, k);
		af_sums(a);
		af_own(a, AA_DEFAULT | AA_PS1_SINGLE);
		a.c.nopass = 0;
		for (u32 i = 0; i < a.p.fn.n; i++)
			a.p.fn[i].fl |= AFN_ONLY;
		seen.clear();
		run(a, "charge", far_slot);
		done();
	}
	CHECK(did);
	CHECK(!run(a, 0, 0) && T.fns[0]);
	done();
	//whichever pass leaves something wrong : one function is refused , w/ its name , the others are looked at all the same
	const std::vector<std::string> all = seen;
	u32 n = 0, late = 0;
	for (const std::string& s : all)
	{
		const char* const p = s.c_str();
		const bool side = !strncmp(p, "side block: ", 12);
		char want[64];
		snprintf(want, sizeof(want), "%safter %s: ", side ? "side block: " : "", side ? p + 12 : p);
		u32 k = run(a, p, itself);
		//(nothing to do it to , or behind the allocator where it makes no difference)
		if (!k)
		{
			done();
			k = run(a, p, no_insn);
		}
		//(behind the allocator the checker of finished code has its rows , aot_enter_valid.cpp the ways in and out)
		const bool ents = T.skip.n && (strstr(T.skip[0].why, "the encoder: entries: ") || strstr(T.skip[0].why, "rows: ")), ok = did && k == 1 && T.skip.n == 1 && (ents || strstr(T.skip[0].why, want)) && T.fns[0];
		late += ents;
		CHECK(ok);
		if (!ok)
			printf("  %s : %u refused , %s\n", p, k, T.skip.n ? T.skip[0].why : "-");
		n += k;
		done();
	}
	CHECK(late);
	//no room , the registers aren't the values , too few registers , a word the encoder hasn't
	CHECK(run(a, "promote", full) == 1 && says("after: ", "promote: arena overflow"));
	done();
	CHECK(run(a, "alloc", other_k) == 1 && says("after: ", "after alloc: its values: "));
	done();
	CHECK(run(a, "charge", far_slot) == 1 && says("after: ", "rows: "));
	done();
	//(.. nobody has looked at)
	jit_debug.validate = false;
	CHECK(run(a, "charge", far_slot) == 1 && says("after: ", "the encoder: "));
	jit_debug.validate = true;
	done();
	alloc_k[0] = 1;
	CHECK(run(a, 0, 0) > 0 && strstr(T.skip[0].why, "after: alloc: "));
	alloc_k[0] = 0;
	done();
	//(a known limit isn't one of them)
	a.p.fn[0].fl |= AFN_BIG;
	CHECK(!run(a, 0, 0) && T.skip.n && !T.skip[0].bad);
	done();
	printf("  aot_loud : %u passes , each refused once\n", n);
	af_free(a);
	for (const char* x : { "", ".sum", ".cost" })
		remove((std::string(path) + x).c_str());
	af_term();
	jit_fp_fast = fast;
	jit_debug.validate = val;
	jit_board = board;
	gc_cfg.gx_inline = il;
	gc_cfg.gx_relaxed = rx;
	rt_fm_on = fm;
	*gc_ctx() = keep;
	mtag_update();
	return fails;
}
UNIT_TEST(aot_loud, t_aot_loud);
#endif
