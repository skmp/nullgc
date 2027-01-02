//nir text form reader (the format is in nir_print.cpp) , for tests , fixtures and tools . node ids are kept as written
#include "hreg.h"
#include "nir_vec.h"
#if NGC_AOT
#include "a32_regs.h"
#endif
#include <stdarg.h>

struct prs
{
	nfn* f;
	const char* s;//line
	const char* e;//line end
	u32 line;
	char* err;
	u32 errcap;
	bool bad;
};

static void perr(prs& p, const char* fmt, ...) NGC_PRINTF(2, 3);
static void perr(prs& p, const char* fmt, ...)
{
	if (p.bad)
		return;
	p.bad = true;
	if (!p.errcap)
		return;
	int n = snprintf(p.err, p.errcap, "line %u: ", p.line);
	if (n < 0 || (u32)n >= p.errcap)
		return;
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(p.err + n, p.errcap - n, fmt, ap);
	va_end(ap);
}

static void ws(prs& p)
{
	while (p.s < p.e && (*p.s == ' ' || *p.s == '\t'))
		p.s++;
}
static bool lit(prs& p, const char* t)
{
	ws(p);
	u32 n = strlen(t);
	if ((u32)(p.e - p.s) >= n && memcmp(p.s, t, n) == 0)
	{
		p.s += n;
		return true;
	}
	return false;
}
static bool is_id(char c)
{
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '.';
}
//a word of [a-zA-Z0-9_.]
static u32 word(prs& p, const char** w)
{
	ws(p);
	*w = p.s;
	while (p.s < p.e && is_id(*p.s))
		p.s++;
	return (u32)(p.s - *w);
}
static bool num(prs& p, u64* v, int base)
{
	ws(p);
	const char* b = p.s;
	bool neg = false;
	if (base == 10 && p.s < p.e && *p.s == '-')
	{
		neg = true;
		p.s++;
	}
	if (base == 0 && p.e - p.s > 2 && p.s[0] == '0' && (p.s[1] == 'x' || p.s[1] == 'X'))
	{
		p.s += 2;
		base = 16;
	}
	else if (base == 0)
		base = 10;
	u64 r = 0;
	const char* d0 = p.s;
	while (p.s < p.e)
	{
		char c = *p.s;
		u32 dv;
		if (c >= '0' && c <= '9')
			dv = c - '0';
		else if (base == 16 && c >= 'a' && c <= 'f')
			dv = c - 'a' + 10;
		else if (base == 16 && c >= 'A' && c <= 'F')
			dv = c - 'A' + 10;
		else
			break;
		r = r * base + dv;
		p.s++;
	}
	if (p.s == d0)
	{
		p.s = b;
		return false;
	}
	*v = neg ? (u64)(-(s64)r) : r;
	return true;
}
static u32 ty_find(const char* w, u32 n)
{
	for (u32 t = 0; t < T_COUNT; t++)
	{
		const char* tn = nir_ty_name(t);
		if (strlen(tn) == n && memcmp(tn, w, n) == 0)
			return t;
	}
	return T_COUNT;
}

static opnd p_opnd(prs& p, u8 ak);
#if NGC_AOT
#define PRS_MAXL NIR_MAXB
#else
#define PRS_MAXL 256
#endif
static opnd p_list(prs& p)
{
	opnd v[PRS_MAXL];
	u32 n = 0;
	ws(p);
	if (!lit(p, "]"))
	{
		for (;;)
		{
			if (n >= PRS_MAXL)
			{
				perr(p, "list too long");
				return 0;
			}
			v[n++] = p_opnd(p, AK_VAL);
			if (p.bad)
				return 0;
			if (lit(p, "]"))
				break;
			if (!lit(p, ","))
			{
				perr(p, "list: ',' or ']' expected");
				return 0;
			}
		}
	}
	return mk_pool(nir_list(*p.f, v, n));
}

#if NGC_AOT
//an effect record , <in .. out ..> (nir_print.cpp p_eff)
static u32 p_mem(prs& p, const char* w, u32 n)
{
	u32 m = 0;
	if (n == 1 && *w == '-')
		return 0;
	while (n)
	{
		u32 l = 0, c = 0;
		while (l < n && w[l] != ',')
			l++;
		while (c < AMC_COUNT && !(strlen(amc_name(c)) == l && memcmp(amc_name(c), w, l) == 0))
			c++;
		if (c == AMC_COUNT)
			perr(p, "bad memory class");
		m |= 1u << c;
		l += l < n;
		w += l;
		n -= l;
	}
	return m & AMC_ALL;
}
static opnd p_eff(prs& p)
{
	u16 id = nir_eff(*p.f);
	ir_eff& e = p.f->eff[id];
	e.fl = EF_RET;
	sset* to = 0;
	p.s++;
	for (;;)
	{
		ws(p);
		const char* w = p.s;
		while (p.s < p.e && *p.s != ' ' && *p.s != '>')
			p.s++;
		u32 n = (u32)(p.s - w);
		if (!n)
			break;
		if (n == 1 && *w == '*' && !to)
			e.fl = (e.fl & ~EF_RET) | EF_UNK;
		else if (n == 2 && memcmp(w, "in", 2) == 0)
			to = &e.in;
		else if (n == 3 && memcmp(w, "out", 3) == 0)
		{
			to = &e.out;
			e.fl &= ~EF_RET;
		}
		else if (n == 3 && memcmp(w, "def", 3) == 0)
			to = &e.def;
		else if (n == 3 && memcmp(w, "chg", 3) == 0)
			to = &e.chg;
		else if (n > 4 && n < 10 && memcmp(w, "var=", 4) == 0)
			e.var = (u16)atoi(w + 4);
		else if (n == 5 && memcmp(w, "noret", 5) == 0)
			e.fl |= EF_NORET;
		else if (n > 3 && (memcmp(w, "rd=", 3) == 0 || memcmp(w, "wr=", 3) == 0))
			(*w == 'r' ? e.mrd : e.mwr) = (u8)p_mem(p, w + 3, n - 3);
		else if (!to || !ss_word(to, w, n))
		{
			perr(p, "bad effect '%.*s'", (int)n, w);
			return 0;
		}
	}
	if (!lit(p, ">"))
		perr(p, "'>' expected");
	ss_or(e.chg, e.out);
	return mk_ext(id);
}
#endif

static opnd p_opnd(prs& p, u8 ak)
{
	ws(p);
	u64 v = 0;
	if (p.s >= p.e)
	{
		perr(p, "operand expected");
		return 0;
	}
	char c = *p.s;
#if NGC_AOT
	if (c == '<' && (ak & ~AK_OPT) == AK_EFF)
		return p_eff(p);
#endif
	if (c == '_')
	{
		p.s++;
		return 0;
	}
	if (c == '%')
	{
		p.s++;
		if (!num(p, &v, 10) || v >= NIR_MAXN)
		{
			perr(p, "bad value");
			return 0;
		}
		u32 r = 0;
		if (lit(p, ".1"))
			r = 1;
		opnd o = mk_val((u32)v, r);
		if (lit(p, ".lo"))
			o = mk_sel(o, XS_LO);
		else if (lit(p, ".hi"))
			o = mk_sel(o, XS_HI);
		else if (lit(p, "["))
		{
			if (!num(p, &v, 10) || v > 7 || !lit(p, "]"))
			{
				perr(p, "bad lane");
				return 0;
			}
			o = mk_lane(o, (u32)v);
		}
		while (p.s < p.e && (*p.s == '^' || *p.s == '~'))
			o |= *p.s++ == '^' ? OV_KILL : OV_WEAK;
		return o;
	}
	if (c == '#')
	{
		p.s++;
		if (!num(p, &v, 10) || !imm_fits((s64)v))
		{
			perr(p, "bad immediate");
			return 0;
		}
		return mk_imm((s32)v);
	}
	if (c == '$')
	{
		p.s++;
		if (!num(p, &v, 0))
		{
			perr(p, "bad pool constant");
			return 0;
		}
		return mk_pool(nir_pool(*p.f, v));
	}
	if (c == '[')
	{
		p.s++;
		return p_list(p);
	}
	if (c == '@')
	{
		p.s++;
		const char* w;
		u32 n = word(p, &w);
		u32 h = n ? hr_find(p.f->hd, w, n) : HR_NONE;
		if (h == HR_NONE)
		{
			perr(p, "bad host register");
			return 0;
		}
		return mk_hreg(h);
	}
	const char* w;
	u32 n = word(p, &w);
	if (!n)
	{
		perr(p, "operand expected");
		return 0;
	}
	//bN hC.R xN , else a slot name
	if (w[0] == 'b' && n > 1 && w[1] >= '0' && w[1] <= '9' && (ak & ~AK_OPT) == AK_BLK)
		return mk_blk((u32)atoi(w + 1));
	if (w[0] == 'x' && n > 1 && w[1] >= '0' && w[1] <= '9')
		return mk_ext((u32)atoi(w + 1));
	if (w[0] == 'h' && n > 3 && w[1] >= '0' && w[1] <= '7' && w[2] == '.')
	{
		u32 h = hr_find(0, w, n);
		if (h == HR_NONE)
		{
			perr(p, "bad hreg");
			return 0;
		}
		return mk_hreg(h);
	}
	u32 s = slot_find(w, n);
	if (s == S_SYN_END)
	{
		perr(p, "unknown operand '%.*s'", (int)n, w);
		return 0;
	}
	return mk_slot(s);
}

//hr=r0[,r1] , registers by name ('-' none)
static bool hr_attr(prs& p, u8* hr)
{
	const char* s0 = p.s;
	if (!lit(p, "hr="))
	{
		p.s = s0;
		return false;
	}
	for (u32 k = 0; k < 2; k++)
	{
		if (k && !lit(p, ","))
			break;
		if (lit(p, "-"))
			continue;
		const char* w;
		u32 n = word(p, &w);
		u32 h = n ? hr_find(p.f->hd, w, n) : HR_NONE;
		if (h == HR_NONE)
		{
			perr(p, "bad hr=");
			return false;
		}
		hr[k] = (u8)h;
	}
	return true;
}

//key=value attributes to the end of the line
static bool attr(prs& p, const char* key, u64* v, int base)
{
	const char* s0 = p.s;
	ws(p);
	u32 n = strlen(key);
	if ((u32)(p.e - p.s) > n && memcmp(p.s, key, n) == 0 && p.s[n] == '=')
	{
		p.s += n + 1;
		if (num(p, v, base))
			return true;
		perr(p, "bad %s", key);
		return false;
	}
	p.s = s0;
	return false;
}

#if NGC_AOT
//name=reg , a slot and a register
static bool p_slreg(prs& p, char sep, u32* sl, u32* hr)
{
	const char* w;
	u32 n = word(p, &w);
	*sl = slot_find(w, n);
	if (*sl == S_SYN_END || p.s >= p.e || *p.s != sep)
		return false;
	p.s++;
	n = word(p, &w);
	*hr = n ? hr_find(p.f->hd, w, n) : HR_NONE;
	return *hr != HR_NONE;
}
//pin r31=r5:i32.word[.both]
static void p_pin(prs& p)
{
	nfn& f = *p.f;
	u32 s, h;
	const char* w;
	if (f.npin >= NIR_MAXPIN || !p_slreg(p, '=', &s, &h) || p.s >= p.e || *p.s++ != ':')
	{
		perr(p, "bad pin line");
		return;
	}
	nir_pin& x = f.pin[f.npin++];
	x.slot = (u16)s;
	x.hr = (u8)h;
	x.tw = 0;
	u32 n = word(p, &w), k = 0;
	while (k < n && w[k] != '.')
		k++;
	x.ty = (u8)ty_find(w, k);
	w += k;
	n -= k;
	if (n > 5 && memcmp(w + n - 5, ".both", 5) == 0)
	{
		x.tw = 1;
		n -= 5;
	}
	if (n == 5 && memcmp(w, ".word", 5) == 0)
		x.form = PF_WORD;
	else if (n == 4 && (memcmp(w, ".f64", 4) == 0 || memcmp(w, ".f32", 4) == 0))
		x.form = w[2] == '6' ? PF_F64 : PF_F32;
	else
		perr(p, "bad pin form");
	if (x.ty == T_COUNT)
		perr(p, "bad pin type");
}
//frame saves=r4,r5,lr,d8 slots=1 ret=paired
static void p_frame(prs& p)
{
	nfn& f = *p.f;
	const char* w;
	bool ok = lit(p, "saves=");
	f.fr.on = 1;
	for (bool more = ok && !lit(p, "-"); more && ok; more = lit(p, ","))
	{
		const u32 n = word(p, &w), h = n ? hr_find(f.hd, w, n) : (u32)HR_NONE;
		if (h == HR_NONE)
			ok = false;
		else if (hr_cls(h))
		{
			ok = !f.fr.nd || hr_reg(h) == f.fr.d0 + f.fr.nd;
			f.fr.d0 = f.fr.nd++ ? f.fr.d0 : (u8)hr_reg(h);
		}
		else
			f.fr.g |= (u16)(1u << hr_reg(h));
	}
	u64 sl = 0;
	ok = ok && attr(p, "slots", &sl, 10) && lit(p, "ret=");
	f.fr.slots = (u16)sl;
	const u32 n = ok ? word(p, &w) : 0;
	f.fr.chk = n == 7 && !memcmp(w, "checked", 7);
	if (!ok || (!f.fr.chk && (n != 6 || memcmp(w, "paired", 6))))
		perr(p, "bad frame line");
}
//hsaves r31:-4 f31.1:-20
static void p_hsaves(prs& p)
{
	nir_frame& r = p.f->fr;
	for (ws(p); p.s < p.e && !p.bad; ws(p))
	{
		const char* w;
		const u32 n = word(p, &w), s = slot_find(w, n);
		const bool ok = s < S_GUEST_END && r.nh < NIR_HS && lit(p, ":"), neg = ok && lit(p, "-");
		u64 v = 0;
		if (!ok || !num(p, &v, 10))
			return perr(p, "bad hsaves line");
		r.hs[r.nh++] = { neg ? -(s32)v : (s32)v, (u8)s };
	}
}
//conv in: r3=r0 r1=r2:both lr=told out: r3=r0
static u32 pl_word(prs& p)
{
	const char* w;
	const u32 n = word(p, &w);
	if (n == 4 && !memcmp(w, "told", 4))
		return HR_NONE | CVF_TOLD << 8;
	if (n == 5 && !memcmp(w, "known", 5))
		return HR_NONE | CVF_KNOWN << 8;
	const u32 h = n ? hr_find(&kA32, w, n) : (u32)HR_NONE;
	if (h == HR_NONE)
		perr(p, "bad place");
	return h | (p.s < p.e && *p.s == ':' && lit(p, ":both") ? (u32)CVF_BOTH << 8 : 0u);
}
static void p_conv(prs& p)
{
	nir_conv& c = p.f->fr.cv;
	bool ok = lit(p, "in:");
	for (u32 q = 0; q < 2 && ok && !p.bad; q++)
	{
		cv_pl* const l = q ? c.out : c.in;
		u8& n = q ? c.no : c.ni;
		for (;;)
		{
			ws(p);
			if (p.s >= p.e || (!q && lit(p, "out:")))
				break;
			const char* w;
			const u32 k = word(p, &w), s = slot_find(w, k);
			ok = s < S_GUEST_END && lit(p, "=") && n < (q ? CV_OUT : CV_IN);
			const u32 x = ok ? pl_word(p) : 0;
			if (!ok || p.bad)
				break;
			u64 v = 0;
			if ((x >> 8 & CVF_KNOWN) && (!lit(p, ":") || !num(p, &v, 0)))
				ok = false;
			l[n++] = { (u8)s, (u8)x, (u8)(x >> 8), 0, (u32)v };
		}
	}
	if (!ok)
		perr(p, "bad conv line");
}
//pl= : aux of a cv row
static bool pl_attr(prs& p, u64* aux)
{
	if (!lit(p, "pl="))
		return false;
	*aux = pl_word(p);
	return true;
}
//(gp , m.r31 : in maps only)
static u32 vm_slot_find(const char* w, u32 n)
{
	if (n > 2 && memcmp(w, "m.", 2) == 0)
	{
		const u32 s = slot_find(w + 2, n - 2);
		return s < S_GUEST_END ? S_MEM + s : (u32)S_SYN_END;
	}
	return n == 2 && memcmp(w, "gp", 2) == 0 ? (u32)S_GP : slot_find(w, n);
}
//sm=[slot:kind:reg[/flag] ..]
static bool sm_attr(prs& p, u64* sm)
{
	const char* s0 = p.s;
	if (!lit(p, "sm=["))
	{
		p.s = s0;
		return false;
	}
	static u64 e[2 * S_SYN0];
	u32 n = 0;
	while (!lit(p, "]") && !p.bad)
	{
		const char* w;
		u32 k = word(p, &w);
		const u32 s = vm_slot_find(w, k);
		u64 v = 0, v1 = 0;
		static const char* const kn[] = { "reg", "spill", "word", "f32", "home", "cmp", "k", "hptr", "add", "cmps", "cmpu", "ctx", "ret" };
		u32 kd = 0;
		if (s != S_SYN_END && lit(p, ":"))
		{
			k = word(p, &w);
			while (kd < SMK_COUNT && !(strlen(kn[kd]) == k && memcmp(kn[kd], w, k) == 0))
				kd++;
		}
		else
			kd = SMK_COUNT;
		if (kd >= SMK_COUNT || !lit(p, ":") || n + 2 > sizeof(e) / sizeof(e[0]))
		{
			perr(p, "bad state map");
			break;
		}
		if (kd == SMK_CMP || kd == SMK_SPILL || kd == SMK_RET)
		{
			if (!num(p, &v, 0) || (kd == SMK_CMP && (!lit(p, ":") || !num(p, &v1, 0))))
				perr(p, "bad state map");
		}
		else if (kd == SMK_CTX)
		{
			k = word(p, &w);
			v = slot_find(w, k);
			if (v >= S_GUEST_END)
				perr(p, "bad state map");
		}
		else
		{
			const bool none = (kd == SMK_K || kd == SMK_CMPS || kd == SMK_CMPU) && lit(p, "-");
			k = none ? 0 : word(p, &w);
			v = k ? hr_find(p.f->hd, w, k) : HR_NONE;
			if ((v == HR_NONE && !none) || (p.s < p.e && *p.s == '/' && (p.s++, !num(p, &v1, 10))))
				perr(p, "bad state map");
			v |= v1 << 8;
			if (kd != SMK_CMP && sm_words(kd) == 2 && (!lit(p, ":") || !num(p, &v1, 0)))
				perr(p, "bad state map");
		}
		e[n++] = sm_ent(s, kd, (u32)v);
		if (sm_words(kd) == 2)
			e[n++] = v1;
	}
	*sm = nir_pool(*p.f, n);
	for (u32 k = 0; k < n; k++)
		nir_pool(*p.f, e[k]);
	return true;
}
//vm=[slot:kind:operand[,operand] ..]
static bool vm_attr(prs& p, u64* vm)
{
	const char* s0 = p.s;
	if (!lit(p, "vm=["))
	{
		p.s = s0;
		return false;
	}
	static u64 e[2 * S_SYN0];
	u32 n = 0;
	while (!lit(p, "]") && !p.bad)
	{
		const char* w;
		u32 k = word(p, &w), kd = 0;
		const u32 s = vm_slot_find(w, k);
		if (s != S_SYN_END && lit(p, ":"))
		{
			k = word(p, &w);
			while (kd < VMK_COUNT && !(strlen(kVmk[kd]) == k && memcmp(kVmk[kd], w, k) == 0))
				kd++;
		}
		else
			kd = VMK_COUNT;
		if (kd == VMK_COUNT || !lit(p, ":") || n + 2 > sizeof(e) / sizeof(e[0]))
		{
			perr(p, "bad value map");
			break;
		}
		e[n++] = vm_ent(s, kd, p_opnd(p, AK_VAL));
		if (vm_words(kd) == 2)
		{
			if (!lit(p, ","))
				perr(p, "bad value map");
			e[n++] = p.bad ? 0 : p_opnd(p, AK_VAL);
		}
	}
	*vm = nir_pool(*p.f, n);
	for (u32 k = 0; k < n; k++)
		nir_pool(*p.f, e[k]);
	return true;
}
//pw= : a pool word , aux its index
static bool pw_attr(prs& p, u64* aux)
{
	u64 v;
	if (!attr(p, "pw", &v, 0))
		return false;
	*aux = nir_pool(*p.f, v);
	return true;
}
#else
static bool sm_attr(prs& p, u64* sm)
{
	return false;
}
static bool vm_attr(prs& p, u64* vm)
{
	return false;
}
static bool pw_attr(prs& p, u64* aux)
{
	return false;
}
static bool pl_attr(prs& p, u64* aux)
{
	return false;
}
#endif

//drop : not in the block
static void p_node(prs& p, u8* seen, bool drop = false)
{
	nfn& f = *p.f;
	u64 id = 0;
	if (!lit(p, "%") || !num(p, &id, 10) || id >= f.maxn)
	{
		perr(p, "node id expected");
		return;
	}
	if (seen[id])
	{
		perr(p, "node %%%u twice", (u32)id);
		return;
	}
	seen[id] = 1;
	u32 ty = T_NONE;
	if (lit(p, ":"))
	{
		const char* w;
		u32 n = word(p, &w);
		ty = ty_find(w, n);
		if (ty == T_COUNT)
		{
			perr(p, "bad type");
			return;
		}
		//result 1's type comes from the row
		if (lit(p, ","))
			word(p, &w);
	}
	if (!lit(p, "="))
	{
		perr(p, "'=' expected");
		return;
	}
	const char* w;
	u32 n = word(p, &w);
	u32 op = op_find(w, n);
	if (op == OP_COUNT)
	{
		perr(p, "unknown op '%.*s'", (int)n, w);
		return;
	}
	const op_info& o = kOps[op];
	opnd a[3] = { 0, 0, 0 };
	for (u32 k = 0; k < o.na; k++)
	{
		//absent trailing optional operands : the line ends or the attributes start
		if (o.ak[k] & AK_OPT)
		{
			ws(p);
			const char* q = p.s;
			while (q < p.e && is_id(*q))
				q++;
			if (p.s >= p.e || (q < p.e && *q == '=' && q > p.s))
				break;
		}
		if (k && !lit(p, ","))
		{
			perr(p, "',' expected");
			return;
		}
		a[k] = p_opnd(p, o.ak[k]);
		if (p.bad)
			return;
	}
	u64 aux = 0, gi = NIR_NOGI, fl = 0, dead = 0, sm = NIR_NOSMAP, vm = NIR_NOSMAP;
	u8 hr[2] = { HR_NONE, HR_NONE };
	for (;;)
	{
		ws(p);
		if (p.s >= p.e)
			break;
		if (!attr(p, "aux", &aux, 0) && !attr(p, "gi", &gi, 10) && !attr(p, "fl", &fl, 0) && !attr(p, "dead", &dead, 0) && !hr_attr(p, hr) && !sm_attr(p, &sm) && !vm_attr(p, &vm) && !pw_attr(p, &aux) && !pl_attr(p, &aux) && !attr(p, "sm", &sm, 10))
		{
			perr(p, "junk '%.*s'", (int)(p.e - p.s), p.s);
			return;
		}
		if (p.bad)
			return;
	}
	//nodes keep their ids , the gaps are nops
	while (f.nn <= id)
	{
		u32 g = f.nn++;
		memset(&f.n[g], 0, sizeof(irn));
		f.n[g].op = OP_nop;
		f.aux[g] = 0;
		f.gidx[g] = NIR_NOGI;
		f.dead[g] = 0;
		f.nuses[g] = 0;
		if (f.hreg)
		{
			f.hreg[g][0] = f.hreg[g][1] = HR_NONE;
			f.smap[g] = NIR_NOSMAP;
		}
#if NGC_AOT
		f.vmap[g] = NIR_NOSMAP;
#endif
	}
#if NGC_AOT
	//(<*> says nothing of which one it is)
	if (op == OP_ret || op == OP_h_ret || op == OP_a32_fret)
		f.eff[opay(a[1]) & 0xFFFF].fl |= EF_RET;
#endif
	irn& x = f.n[id];
	x.op = op;
	x.ty = ty;
	x.fl = (u8)fl;
	x.a[0] = a[0];
	x.a[1] = a[1];
	x.a[2] = a[2];
	f.aux[id] = (u32)aux;
	f.gidx[id] = (u16)gi;
	f.dead[id] = dead;
	if (f.hreg)
	{
		f.hreg[id][0] = hr[0];
		f.hreg[id][1] = hr[1];
		f.smap[id] = (u16)sm;
	}
#if NGC_AOT
	f.vmap[id] = (u16)vm;
#endif
	if (nb_cur(f) == NIR_NOBLK)
	{
		perr(p, "node outside a block");
		return;
	}
	if (!drop)
		nb_keep(f, (u16)id);
}

bool nir_parse(nfn& f, const char* text, char* err, u32 errcap)
{
	prs p = { &f, text, text, 0, err, errcap, false };
	static u8 seen[NIR_MAXN];
	memset(seen, 0, sizeof(seen));
	u16 succ[NIR_MAXB][2];
	if (errcap)
		err[0] = 0;
	nb_begin(f);
	const char* t = text;
	while (*t && !p.bad)
	{
		const char* le = strchr(t, '\n');
		if (!le)
			le = t + strlen(t);
		p.line++;
		p.s = t;
		p.e = le;
		const char* c = (const char*)memchr(t, ';', le - t);
		if (c)
			p.e = c;
		ws(p);
		u64 v = 0;
		if (p.s >= p.e)
		{
		}
		else if (lit(p, "rgn"))
		{
			u64 mt = 0, pr = 0, ns = 0;
			if (!lit(p, "@") || !num(p, &v, 16) || !attr(p, "mtag", &mt, 0) || !attr(p, "props", &pr, 0))
				perr(p, "bad rgn line");
			if (lit(p, "host="))
			{
				const char* w;
				u32 n = word(p, &w);
				f.hd = hd_find(w, n);
				if (!f.hd)
					perr(p, "unknown host '%.*s'", (int)n, w);
			}
			attr(p, "nspill", &ns, 10);
			f.pc0 = (u32)v;
			f.mtag = (u16)mt;
			f.nspill = (u16)ns;
			f.props = (u32)pr & (P_GIR | P_MIR | P_SSA | P_DEADF | P_SLOTMODE | P_HIR | P_RA | P_GRA | P_LATE | P_VEC);
		}
#if NGC_AOT
		else if (lit(p, "pin "))
			p_pin(p);
		else if (lit(p, "frame "))
			p_frame(p);
		else if (lit(p, "conv "))
			p_conv(p);
		else if (lit(p, "hsaves "))
			p_hsaves(p);
		else if (lit(p, "drop "))
			p_node(p, seen, true);
#endif
		else if (lit(p, "gi "))
		{
			u64 i = 0, gp = 0, w = 0, ofs = 0, gfl = 0;
			if (!num(p, &i, 10) || i >= f.maxg || !lit(p, "@") || !num(p, &gp, 16) || !num(p, &w, 16) || !lit(p, "+") || !num(p, &ofs, 10))
				perr(p, "bad gi line");
			else
			{
				attr(p, "fl", &gfl, 0);
				ginsn& g = f.g[i];
				g.gpc = (u32)gp;
				g.word = (u32)w;
				g.gop = gisa::decode((u32)w);
				g.ofs = (u8)ofs;
				g.gfl = (u8)gfl;
				if (f.ng <= i)
					f.ng = (u16)(i + 1);
			}
		}
		else if (*p.s == 'b')
		{
			p.s++;
			u64 bi = 0, gp = 0;
			if (!num(p, &bi, 10) || bi != f.nb || !lit(p, "@") || !num(p, &gp, 16) || !lit(p, "succ="))
				perr(p, "bad block line (blocks in order)");
			else
			{
				u16 b = nir_blk(f, (u32)gp);
				nb_at(f, b);
				for (u32 k = 0; k < 2 && !p.bad; k++)
				{
					if (k && !lit(p, ","))
						perr(p, "succ: ',' expected");
					else if (lit(p, "-"))
						succ[b][k] = NIR_NOBLK;
					else if (lit(p, "b") && num(p, &v, 10))
						succ[b][k] = (u16)v;
					else
						perr(p, "bad succ");
				}
				u64 bf = 0, g0 = 0, ng = 0, tpc = 0, fpc = 0, dep = 0;
				attr(p, "fl", &bf, 0);
				if (attr(p, "g", &g0, 10) && (!lit(p, "+") || !num(p, &ng, 10)))
					perr(p, "bad g=");
				attr(p, "tpc", &tpc, 16);
				attr(p, "fpc", &fpc, 16);
				attr(p, "depth", &dep, 10);
				ws(p);
				if (p.s < p.e)
					perr(p, "junk '%.*s'", (int)(p.e - p.s), p.s);
				irb& x = f.b[b];
				x.fl = (bfl_t)bf;
				x.g0 = (u16)g0;
				x.ng = (u16)ng;
				x.tpc = (u32)tpc;
				x.fpc = (u32)fpc;
				x.depth = (u8)dep;
			}
		}
		else if (*p.s == '%')
			p_node(p, seen);
		else
			perr(p, "what's '%.*s'", (int)(p.e - p.s), p.s);
		t = *le ? le + 1 : le;
	}
	nb_end(f);
	for (u32 b = 0; b < f.nb; b++)
	{
		f.b[b].succ[0] = succ[b][0];
		f.b[b].succ[1] = succ[b][1];
	}
	if (f.oflow)
		perr(p, "arena overflow");
	return !p.bad;
}
