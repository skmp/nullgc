//assumptions , the config file (docs/dynarec/AOT.md) , the MiSTer's configuration
#include "aot.h"
#include "aot_hle.h"
#include "aot_regs.h"
#include <algorithm>
#include <ctype.h>
#include "gc/gc_config.h"
#include "gc/mmio.h"
#include "gc/jit/jit.h"
#include "gc/jit/rt.h"
#include "gc/jit/idle.h"
#include "gc/jit/a32.h"
#include "gc/gekko/gisa.h"
#include "gc/gx/xf/xk.h"

static const char* const aa_names[] = { "os_transparent", "context_private", "stack_private", "code_constant", "lr_paired", "indirect_abi", "config", "local_bounds", "ps1_single", "code_complete", "sp_paired", "pipe_words", "unknown_abi", "hle_abi", "ptr_segment", "ptr_ram", "div_defined", "as_observed", "float_ram", "ptr_down", "sibling_private", "fctiw_low", "root_consts", "abi_fprs", "result_last" };
#define AA_COUNT (sizeof(aa_names) / sizeof(aa_names[0]))

static constexpr struct
{
	const char* n;
	u64 bit;//ANP_*
} kPass[] = {
	{ "consts", ANP_CONSTS },//what all callers pass
	{ "variants", ANP_VARIANTS },//copies of a function for what some callers pass , the config's too
	{ "lean", ANP_LEAN },//copies of a function for the callers that read little after it
	{ "branches", ANP_BRANCHES },//decided branches , the blocks behind them
	{ "sums", ANP_SUMS },//what calls and returns read and change
	{ "saves", ANP_SAVES },//saves nobody needs
	{ "join", ANP_JOIN },//a block only one other leads to is part of that one
	{ "cse", ANP_CSE },//values and loads a block has already
	{ "dse", ANP_DSE },//stores of guest registers nothing reads , over blocks
	{ "gp_runs", ANP_GPRUNS },//gather pipe writes in runs
	{ "hptr", ANP_HPTR },//one host pointer for accesses off one base
	{ "inline", ANP_INLINE },//small functions in their callers
	{ "hle", ANP_HLE },//functions we do ourselves (the config's hle lines)
	{ "idiom", ANP_IDIOM },//!!x and fields put together
	{ "pipe", ANP_PIPE },//the gather pipe's position in a register over blocks
	{ "alloc", ANP_ALLOC },//one register allocator over the whole function (off : registers in a block , the slots in memory between them)
	{ "sink", ANP_SINK },//its values where they are wanted : behind loops , singles as singles
	{ "bits", ANP_BITS },//singles that are only moved are words
	{ "copies", ANP_COPIES },//words from ram to the pipe , more than one at once
	{ "kept", ANP_KEPT },//registers stored for somebody who can't get them back
	{ "varargs", ANP_VARARGS },//f1-f8 of a call that says it has none
	{ "halves", ANP_HALVES },//what results nobody reads are made of
	{ "lanes", ANP_LANES },//P_lanes
	{ "known", ANP_KNOWN },//masks , extensions that change nothing by what is known over blocks
	{ "carry", ANP_CARRY },//ca stays in the host's flags
	{ "near", ANP_NEAR },//host pointers for few accesses near each other
	{ "fold", ANP_FOLD },//shifts in the operand of the insn that wants them
	{ "early", ANP_EARLY },//context stores up to where the value is done with
	{ "unit", ANP_UNIT },//what pairs are made of by neon , not by the vfp
	{ "high", ANP_HIGH },//pairs above d15 first
	{ "ftemp", ANP_FTEMP },//a fctiw(z)'s double in the own frame
	{ "peep", ANP_PEEP },//.. of the next one , registers chosen
	{ "share", ANP_SHARE },//values and loads over blocks , out of loops
	{ "hptrs", ANP_HPTRS },//host pointers over blocks and loops
	{ "pairs", ANP_PAIRS },//two floats at once : matrices , vectors
	{ "again", ANP_AGAIN },//.. a float loaded twice where there are none
	{ "frame", ANP_FRAME },//one native function : calls , returns , tables (without : the jit's sites)
	{ "conv", ANP_CONV },//arguments , results and lr in registers
	{ "hsaves", ANP_HSAVES },//saves of the callers' registers stay out of the guest's stack
	{ "fconv", ANP_FCONV },//singles left in the context as singles
	{ "charge", ANP_CHARGE },//the time of more guest blocks at once
	{ "unswitch", ANP_UNSWITCH },//tests that don't change in a loop in front of it , a copy of it for each way
	{ "order", ANP_ORDER },//loops turned round , a branch less each time
	{ "fctiw", ANP_FCTIW },//fctiw(z) w/o the upper word
	{ "root", ANP_ROOT },//frsqrte and its steps are one root
	{ "indexed", ANP_INDEXED },//the tests for ram of pointers made of a base and a counter in front of the loop
	{ "ahead", ANP_AHEAD },//elements by a list are asked for some numbers early
	{ "strides", ANP_STRIDES },//.. what long steps get to
	{ "cmpk", ANP_CMPK },//a single == a number by its bits , in such loops
	{ "note", ANP_NOTE },//the numbers a loop copies vertices by are told the gx thread
	{ "fuse", ANP_FUSE },//a single's product and sum in one insn
};
//(two branches' new ones had the same)
static constexpr bool bits_apart()
{
	u64 m = 0;
	for (const auto& p : kPass)
	{
		if (m & p.bit)
			return false;
		m |= p.bit;
	}
	return true;
}
static_assert(bits_apart(), "two passes have one bit");
const char* aot_pass_name(u32 i, u64* bit)
{
	if (i >= sizeof(kPass) / sizeof(kPass[0]))
		return 0;
	*bit = kPass[i].bit;
	return kPass[i].n;
}
u64 aot_pass_all()
{
	u64 m = 0;
	for (u32 i = 0; i < sizeof(kPass) / sizeof(kPass[0]); i++)
		m |= kPass[i].bit;
	return m;
}
//(the frame's resume points and maps are the allocator's , places in registers need the frame's calls)
u64 aot_nopass(u64 m)
{
	m |= m & ANP_ALLOC ? (u64)ANP_FRAME : 0u;
	m |= m & ANP_FRAME ? (u64)(ANP_CONV | ANP_HSAVES | ANP_CHARGE) : 0u;
	m |= m & ANP_CONV ? (u64)ANP_FCONV : 0u;
	//(nobody looks at what calls read then)
	m |= m & ANP_SUMS ? (u64)(ANP_KEPT | ANP_VARARGS | ANP_HALVES) : 0u;
	return m;
}

const char* aot_assume_str(u32 m, char* buf, u32 cap)
{
	u32 l = 0;
	snprintf(buf, cap, "-");
	for (u32 i = 0; i < AA_COUNT; i++)
		if (((m >> i) & 1) && l < cap)
			l += (u32)snprintf(buf + l, cap - l, "%s%s", l ? " " : "", aa_names[i]);
	return buf;
}

const char* aot_found_name(u32 k)
{
	static const char* const n[] = { "entry", "call", "tail", "ptr", "gap" };
	return k <= AF_GAP ? n[k] : "?";
}

void aot_config_init(aot_config& c)
{
	memset((void*)&c, 0, sizeof(c));
	c.assume = AA_DEFAULT | (jit_fp_fast ? AA_PS1_SINGLE | AA_FCTIW_LOW : 0u) | (jit_fp_fast && jit_fp_loose ? AA_ROOT_CONSTS : 0u);
	c.variants = 4;
}
void aot_config_free(aot_config& c)
{
	av_free(c.fn);
	av_free(c.site);
	av_free(c.tgt);
	av_free(c.con);
	av_free(c.kv);
	av_free(c.left);
	av_free(c.acc);
	av_free(c.accr);
	av_free(c.vert);
}

const aot_cfn* aot_config_fn(const aot_config& c, u32 pc)
{
	for (u32 i = 0; i < c.fn.n; i++)
		if (c.fn[i].pc == pc)
			return &c.fn[i];
	return 0;
}
const aot_csite* aot_config_site(const aot_config& c, u32 pc)
{
	for (u32 i = 0; i < c.site.n; i++)
		if (c.site[i].pc == pc)
			return &c.site[i];
	return 0;
}
//how many of the lines are at pcs under pc
static u32 acc_at(const avec<aot_cacc>& v, u32 pc)
{
	return (u32)(std::lower_bound((const aot_cacc*)v.p, (const aot_cacc*)v.p + v.n, pc, [](const aot_cacc& x, u32 a) { return x.lo < a; }) - v.p);
}
const aot_cacc* aot_config_acc(const aot_config& c, u32 pc)
{
	if (const u32 i = acc_at(c.acc, pc); i < c.acc.n && c.acc[i].lo == pc)
		return &c.acc[i];
	for (u32 i = 0; i < c.accr.n; i++)
		if (pc >= c.accr[i].lo && pc <= c.accr[i].hi)
			return &c.accr[i];
	return 0;
}

//addresses are hex w/ or w/o 0x , values as in C
static bool num(const char* s, u32 base, u32* v)
{
	char* e;
	if (!isxdigit((u8)*s))
		return false;
	unsigned long long x = strtoull(s, &e, base);
	*v = (u32)x;
	return *e == 0 && x <= 0xFFFFFFFFull;
}
static bool code_addr(const char* s, u32* v)
{
	return num(s, 16, v) && *v && !(*v & 3);
}

const char* const aot_ack_name[ACK_COUNT] = { "none", "ram", "mixed", "mmio", "mmio" };
#define CF_MAXW 256
//what is wrong , w/ the word
static const char* cf_bad(const char* m, const char* w)
{
	static char t[256];
	snprintf(t, sizeof(t), "%s : %.64s", m, w);
	return t;
}
static const char* cf_line(aot_config& c, char** w, u32 n)
{
	u32 a, v;
	if (!strcmp(w[0], "assume") || !strcmp(w[0], "noassume"))
	{
		if (n < 2)
			return "which one ?";
		for (u32 i = 1; i < n; i++)
		{
			u32 k = 0;
			while (k < AA_COUNT && (1u << k == AA_CONFIG || strcmp(aa_names[k], w[i])))
				k++;
			if (k == AA_COUNT)
				return cf_bad("no such assumption", w[i]);
			c.assume = w[0][0] == 'a' ? c.assume | 1u << k : c.assume & ~(1u << k);
		}
		return 0;
	}
	if (!strcmp(w[0], "nopass"))
	{
		if (n < 2)
			return "which one ?";
		for (u32 i = 1; i < n; i++)
		{
			u32 k = 0;
			u64 m = 0;
			const char* s;
			while ((s = aot_pass_name(k, &m)) != 0 && strcmp(s, w[i]))
				k++;
			if (!s)
				return cf_bad("no such pass", w[i]);
			c.nopass |= m;
		}
		return 0;
	}
	if (!strcmp(w[0], "fn"))
	{
		if (n < 3)
			return "fn ADDR what";
		if (!code_addr(w[1], &a))
			return cf_bad("not a code address", w[1]);
		u32 k = 0;
		while (k < c.fn.n && c.fn[k].pc != a)
			k++;
		if (k == c.fn.n)
			av_add(c.fn).pc = a;
		aot_cfn& f = c.fn[k];
		if (!strcmp(w[2], "name") && n == 4 && strlen(w[3]) < sizeof(f.name))
			strcpy(f.name, w[3]);
		else if (!strcmp(w[2], "fastmem") && n == 3)
			f.fl |= ACF_FASTMEM;
		else if (!strcmp(w[2], "context_switch") && n == 3)
			f.fl |= ACF_CTXSW;
		else if (!strcmp(w[2], "noreturn") && n == 3)
			f.fl |= ACF_NORET;
		else if (!strcmp(w[2], "once") && n == 3)
			f.fl |= ACF_ONCE;
		else if (!strcmp(w[2], "carries") && n == 3)
			f.fl |= ACF_CARRY;
		else if (!strcmp(w[2], "abi") && n == 3)
			f.fl |= ACF_ABI;
		else if ((!strcmp(w[2], "inline") || !strcmp(w[2], "noinline")) && n == 3)
			f.fl = (u16)((f.fl & ~(ACF_INLINE | ACF_NOINLINE)) | (w[2][0] == 'i' ? ACF_INLINE : ACF_NOINLINE));
		else if (!strcmp(w[2], "nonote") && n == 3)
			f.fl |= ACF_NONOTE;
		else if (!strcmp(w[2], "hle") && n > 3)
		{
			u32 h = 0;
			while (aot_hle_no(h) && strcmp(aot_hle_no(h)->name, w[3]))
				h++;
			if (!aot_hle_no(h))
				return cf_bad("not a function we do", w[3]);
			f.hle = (u8)(h + 1);
			f.strict = false;
			f.hcyc = 0;
			f.hcrc = f.hlen = 0;
			for (u32 i = 4; i < n; i++)
				if (!strcmp(w[i], "strict"))
					f.strict = true;
				else if (!strncmp(w[i], "cycles=", 7) && num(w[i] + 7, 10, &v) && v && v < 0x10000)
					f.hcyc = (u16)v;
				else if (!strncmp(w[i], "crc=", 4) && num(w[i] + 4, 16, &v))
					f.hcrc = v;
				else if (!strncmp(w[i], "len=", 4) && num(w[i] + 4, 0, &v) && v && v <= 0x10000)
					f.hlen = v;
				else
					return cf_bad("not strict , cycles=1..65535 , crc=X (hex) or len=1..65536", w[i]);
			if (!f.hlen != !f.hcrc)
				return "hle : crc= and len= come together";
		}
		else if (!strcmp(w[2], "variant") && n > 3)
		{
			const u32 set = c.kv.n ? c.kv[c.kv.n - 1].set + 1 : 0;
			for (u32 i = 3; i < n; i++)
			{
				char* q = strchr(w[i], '=');
				if (!q || !num(q + 1, 0, &v))
					return cf_bad("not r3=value , gqr2=value or cr1.eq=0 / 1", w[i]);
				const u32 l = (u32)(q - w[i]);
				aot_ckv x = { a, set, 0, 0, v };
				if (l == 6 && !memcmp(w[i], "cr1.eq", 6) && v < 2)
				{
					x.slot = S_CR + 1;
					x.bit = 3;
				}
				else
				{
					sset s = ss_none();
					u32 k = 0;
					if (!ss_word(&s, w[i], l))
						return cf_bad("not r3=value , gqr2=value or cr1.eq=0 / 1", w[i]);
					while (k < S_GUEST_END && !ss_has(s, k))
						k++;
					sset one = ss_none();
					ss_add(one, k);
					if (!ss_eq(s, one) || !((k < 32 && k != 1) || (k >= S_GQR && k < S_GQR + 8)))
						return cf_bad("not r3=value , gqr2=value or cr1.eq=0 / 1", w[i]);
					x.slot = (u16)k;
				}
				av_add(c.kv) = x;
			}
		}
		else if (!strcmp(w[2], "in"))
		{
			f.in = f.out = ss_none();
			bool out = false;
			for (u32 i = 3; i < n; i++)
				if (!out && !strcmp(w[i], "out"))
					out = true;
				else if (!ss_word(out ? &f.out : &f.in, w[i], (u32)strlen(w[i])))
					return cf_bad("not a register", w[i]);
			if (!out)
				return "fn ADDR in .. out ..";
			f.fl |= ACF_GIVEN;
		}
		else
			return cf_bad("fn : name N (63 letters at most) , fastmem , context_switch , noreturn , once , carries , abi , inline , noinline , nonote , variant r3=.. , hle NAME or in .. out .. , not", w[2]);
		f.start |= strcmp(w[2], "nonote") != 0;
		return 0;
	}
	if (!strcmp(w[0], "site"))
	{
		if (n < 3)
			return "site ADDR what";
		if (!code_addr(w[1], &a))
			return cf_bad("not a code address", w[1]);
		u32 k = 0;
		while (k < c.site.n && c.site[k].pc != a)
			k++;
		if (k == c.site.n)
			av_add(c.site).pc = a;
		if (!strcmp(w[2], "abi") && n == 3)
			c.site[k].abi = true;
		else if (!strcmp(w[2], "targets") && n > 3)
		{
			c.site[k].t0 = c.tgt.n;
			c.site[k].nt = n - 3;
			for (u32 i = 3; i < n; i++)
			{
				if (!code_addr(w[i], &v))
					return cf_bad("not a code address", w[i]);
				av_add(c.tgt) = v;
			}
		}
		else
			return cf_bad("site : targets .. or abi , not", w[2]);
		return 0;
	}
	if (!strcmp(w[0], "gqr"))
	{
		if (n != 4 || strcmp(w[2], "=") || !num(w[1], 0, &a) || a > 7 || !num(w[3], 0, &v))
			return "gqr N = value";
		c.gqr_set |= 1u << a;
		c.gqr[a] = v;
		return 0;
	}
	if (!strcmp(w[0], "const"))
	{
		if (n != 4 || strcmp(w[2], "=") || !code_addr(w[1], &a) || !num(w[3], 0, &v))
			return "const ADDR = value";
		for (u32 i = 0; i < c.con.n; i++)
			if (c.con[i].addr == a && c.con[i].val != v)
				return cf_bad("it has another value already", w[1]);
		aot_cconst& k = av_add(c.con);
		k.addr = a;
		k.val = v;
		return 0;
	}
	if (!strcmp(w[0], "access"))
	{
		if (n < 3)
			return "access ADDR ram , mixed or mmio [REGISTER]";
		aot_cacc x = {};
		char* const to = strchr(w[1], '-');
		if (to)
			*to = 0;
		if (!code_addr(w[1], &x.lo) || (to && !code_addr(to + 1, &x.hi)))
			return cf_bad("not a code address", w[1]);
		x.hi = to ? x.hi : x.lo;
		if (to && x.hi <= x.lo)
			return "access LO-HI : they are the first insn and the last one";
		for (u32 k = ACK_RAM; k <= ACK_MMIO && !x.k; k++)
			x.k = strcmp(w[2], aot_ack_name[k]) ? 0 : (u8)k;
		if (!x.k || n > (x.k == ACK_MMIO ? 4u : 3u))
			return cf_bad("access : ram , mixed , mmio or mmio REGISTER , not", w[n > 3 ? 3 : 2]);
		if (n == 4)
		{
			x.k = ACK_REG;
			x.reg = aot_reg_addr(w[3]);
			if (!x.reg && (!num(w[3], 16, &x.reg) || x.reg >> 16 != 0xCC00))
				return cf_bad("not a register (pi.intsr , vi.dpv .. , pipe , or 0xCC00....)", w[3]);
			if (to)
				return "access LO-HI : one register for all of them ?";
		}
		avec<aot_cacc>& v = to ? c.accr : c.acc;
		for (u32 i = 0; i < v.n; i++)
			if (x.lo <= v[i].hi && v[i].lo <= x.hi && (x.k != v[i].k || x.reg != v[i].reg))
				return cf_bad("another access line says something else of it", w[1]);
		const u32 i = acc_at(v, x.lo);
		av_add(v);
		memmove(v.p + i + 1, v.p + i, (v.n - 1 - i) * sizeof(x));
		v[i] = x;
		return 0;
	}
	if (!strcmp(w[0], "junk") && n == 1)
	{
		c.junk = true;
		return 0;
	}
	if (!strcmp(w[0], "variants"))
	{
		if (n != 2 || !num(w[1], 10, &v) || !v || v > 64)
			return "variants 1..64";
		c.variants = v;
		return 0;
	}
	if (!strcmp(w[0], "left"))
	{
		if (n < 2)
			return "left ADDR ..";
		for (u32 i = 1; i < n; i++)
		{
			if (!code_addr(w[i], &v))
				return cf_bad("not a code address", w[i]);
			av_add(c.left) = v;
		}
		return 0;
	}
	if (!strcmp(w[0], "dol"))
	{
		const size_t l = n == 2 ? strlen(w[1]) : 0;
		if (l < 16 || l > 64 || strspn(w[1], "0123456789abcdef") != l || (c.dol[0] && strcmp(c.dol, w[1])))
			return "dol HASH , once : 16 to 64 digits of the program's sha-256 , 0-9 a-f";
		strcpy(c.dol, w[1]);
		return 0;
	}
	if (!strcmp(w[0], "vertex"))
	{
		static char t[XK_NAME + 128];
		xk_key k;
		if (n != 2)
			return "vertex NAME , as the log of a run prints it";
		if (const char* const y = xk_read(w[1], &k))
		{
			snprintf(t, sizeof(t), "vertex : %s : %.*s", y, XK_NAME, w[1]);
			return t;
		}
		for (u32 i = 0; i < c.vert.n; i++)
			if (!memcmp(&c.vert[i], &k, sizeof(k)))
			{
				snprintf(t, sizeof(t), "vertex : this type is there already : %.*s", XK_NAME, w[1]);
				return t;
			}
		if (c.vert.n == XKF_TYPES)
		{
			snprintf(t, sizeof(t), "vertex : more than %u types", XKF_TYPES);
			return t;
		}
		av_add(c.vert) = k;
		return 0;
	}
	return cf_bad("unknown line", w[0]);
}
bool aot_config_parse(aot_config& c, const char* s, char* err, u32 errcap)
{
	static char l[8192];
	for (u32 ln = 1; *s; ln++)
	{
		const char* e = strchr(s, '\n');
		u32 n = e ? (u32)(e - s) : (u32)strlen(s);
		if (n >= sizeof(l))
		{
			snprintf(err, errcap, "line %u: too long", ln);
			return false;
		}
		memcpy(l, s, n);
		l[n] = 0;
		s += n + (e != 0);
		if (n && l[n - 1] == '\r')
			l[n - 1] = 0;
		if (char* h = strchr(l, '#'))
			*h = 0;
		//(aot_text_make keeps it , its line would be another one in the file)
		if (strchr(l, '\r'))
		{
			snprintf(err, errcap, "line %u: a cr that isn't at its end", ln);
			return false;
		}
		char* w[CF_MAXW];
		u32 k = 0;
		for (char* t = strtok(l, " \t"); t; t = strtok(0, " \t"))
		{
			if (k == CF_MAXW)
			{
				snprintf(err, errcap, "line %u: too many words", ln);
				return false;
			}
			w[k++] = t;
		}
		const char* m = k ? cf_line(c, w, k) : 0;
		if (m)
		{
			snprintf(err, errcap, "line %u: %s", ln, m);
			return false;
		}
	}
	return true;
}
bool aot_config_file(aot_config& c, const char* path, char* err, u32 errcap)
{
	FILE* f = fopen(path, "rb");
	if (!f)
	{
		snprintf(err, errcap, "can't read %s", path);
		return false;
	}
	static char t[1 << 20];
	size_t n = fread(t, 1, sizeof(t) - 1, f);
	bool all = n < sizeof(t) - 1;
	fclose(f);
	t[n] = 0;
	if (!all)
		snprintf(err, errcap, "%s: too big", path);
	else if (memchr(t, 0, n))
	{
		snprintf(err, errcap, "%s: a 0 byte in it", path);
		all = false;
	}
	return all && aot_config_parse(c, t, err, errcap);
}

//---- the board ---- what mister/Scripts/nullGC.sh starts it with (its defaults)
void aot_board_config()
{
	jit_board = true;//2 gb window , two views of guest ram , lazy icbi (what the host's runtime would say)
	rt_fm_on = 1;
	mmio_trace = false;
	jit_fp_set(FP_FAST);
	jit_smc = SMC_FLUSH;
	jit_regions = true;
	jit_cycle_full = false;
	jit_irq_regs = false;
	jit_alias_guard = false;
	jit_idle_skip = IDLE_NORMAL;
	a32_mem_hp = 2;
	//(threaded and relaxed : the gather pipe's runs)
	gc_cfg.gx_relaxed = true;
	gc_cfg.gx_inline = false;
	gc_cfg.wii_fifo = false;
}
