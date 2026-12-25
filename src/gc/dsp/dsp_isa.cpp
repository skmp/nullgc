//dsp instruction table , disassembler , assembler
#include "dsp_isa.h"
#include <stdarg.h>
#include <string>
#include <map>
#include <vector>

const dsp_op dsp_ops[DOP_COUNT + 1] = {
#define X(id, name, op, mask, words, opr) { name, op, mask, words, opr },
	DSP_OPS(X)
#undef X
	{ "bad", 0, 0, 1, "" },
};
const dsp_op dsp_exts[DEX_COUNT] = {
#define X(id, name, op, mask, opr) { name, op, mask, 0, opr },
	DSP_EXTS(X)
#undef X
};

u8 dsp_op_of[0x10000];
u8 dsp_ext_of[0x100];

const char* const dsp_reg_names[32] = {
	"ar0", "ar1", "ar2", "ar3", "ix0", "ix1", "ix2", "ix3", "wr0", "wr1", "wr2", "wr3", "st0", "st1", "st2", "st3",
	"ac0.h", "ac1.h", "cr", "sr", "prod.l", "prod.m1", "prod.h", "prod.m2", "ax0.l", "ax1.l", "ax0.h", "ax1.h", "ac0.l", "ac1.l", "ac0.m", "ac1.m"
};
static const char* const cc_names[16] = { "ge", "l", "g", "le", "nz", "z", "nc", "c", "x8", "x9", "xa", "xb", "lnz", "lz", "o", "" };

void dsp_isa_init()
{
	static bool done;
	if (done)
		return;
	done = true;
	for (u32 op = 0; op < 0x10000; op++)
	{
		u32 i = 0;
		while (i < DOP_COUNT && (op & dsp_ops[i].mask) != dsp_ops[i].op)
			i++;
		dsp_op_of[op] = (u8)i;
	}
	//every byte has a row , the first match counts (ldax before ld)
	for (u32 x = 0; x < 0x100; x++)
	{
		u32 i = 0;
		while (i < DEX_COUNT - 1 && (x & dsp_exts[i].mask) != dsp_exts[i].op)
			i++;
		dsp_ext_of[x] = (u8)i;
	}
}

//operand kinds , a letter and the low bit of its field
//registers : the field's bits and what it selects
struct reg_kind
{
	char kind;
	u8 bits;
	char regs[8][6];
};
static const reg_kind reg_kinds[] = {
	{ 'a', 2, { "ar0", "ar1", "ar2", "ar3" } },
	{ 'i', 2, { "ix0", "ix1", "ix2", "ix3" } },
	{ 'j', 3, { "ar0", "ar1", "ar2", "ar3", "ix0", "ix1", "ix2", "ix3" } },
	{ 'A', 1, { "ac0", "ac1" } },
	{ 'B', 1, { "ac1", "ac0" } },//the other one
	{ 'm', 1, { "ac0.m", "ac1.m" } },
	{ 'o', 1, { "ac1.m", "ac0.m" } },//the other one
	{ 'H', 1, { "ac0.h", "ac1.h" } },
	{ 'X', 1, { "ax0", "ax1" } },
	{ 'l', 1, { "ax0.l", "ax1.l" } },
	{ 'h', 1, { "ax0.h", "ax1.h" } },
	{ 'x', 1, { "ax0.l", "ax0.h" } },
	{ 'y', 1, { "ax1.l", "ax1.h" } },
	{ 'R', 2, { "ax0.l", "ax1.l", "ax0.h", "ax1.h" } },
	{ 'S', 2, { "ac0.l", "ac1.l", "ac0.m", "ac1.m" } },
	{ 'L', 3, { "ax0.l", "ax1.l", "ax0.h", "ax1.h", "ac0.l", "ac1.l", "ac0.m", "ac1.m" } },
	{ '@', 2, { "ar0", "ar1", "ar2", "ar3" } },//memory at it
	{ 'e', 1, { "ar0", "ar1" } },//memory at it
};
//numbers : s 8 bit signed , u 8 bit , b sr bit 6 + 3 bits , q left shift 0..63 , n right shift as -63..0 ,
//k 0xFF00 | 8 bits , c cr << 8 | 8 bits , I J M the second word (immediate , code , data address)

static const reg_kind* find_kind(char k)
{
	for (const reg_kind& r : reg_kinds)
	{
		if (r.kind == k)
			return &r;
	}
	return 0;
}

static void put(char* out, u32 n, const char* f, ...)
{
	u32 l = (u32)strlen(out);
	va_list v;
	va_start(v, f);
	if (l < n)
		vsnprintf(out + l, n - l, f, v);
	va_end(v);
}

static void dis_operands(const char* o, u16 op, u16 imm, char* out, u32 n)
{
	const char* sep = " ";
	while (*o)
	{
		if (*o == ' ')
		{
			o++;
			continue;
		}
		if (o[0] == 'C')
		{
			o += 2;
			continue;
		}
		char k = *o++;
		u32 sh = 0;
		while (*o >= '0' && *o <= '9')
			sh = sh * 10 + *o++ - '0';
		put(out, n, "%s", sep);
		sep = ", ";
		u32 f = op >> sh;
		if (k == 'r')
			put(out, n, "$%s", dsp_reg_names[f & 31]);
		else if (const reg_kind* r = find_kind(k))
			put(out, n, k == '@' || k == 'e' ? "@$%s" : "$%s", r->regs[f & ((1 << r->bits) - 1)]);
		else if (k == 's')
			put(out, n, "#%d", (s8)f);
		else if (k == 'u')
			put(out, n, "#%u", f & 0xFF);
		else if (k == 'b')
			put(out, n, "#%u", (f & 7) + 6);
		else if (k == 'q')
			put(out, n, "#%u", f & 63);
		else if (k == 'n')
			put(out, n, "#%d", f & 63 ? (s32)(f & 63) - 64 : 0);
		else if (k == 'k')
			put(out, n, "@0x%04X", 0xFF00 | (f & 0xFF));
		else if (k == 'c')
			put(out, n, "@0x%02X", f & 0xFF);
		else
			put(out, n, k == 'I' ? "#0x%04X" : k == 'M' ? "@0x%04X"
			                                            : "0x%04X",
			    imm);
	}
}

u32 dsp_dis(u16 op, u16 imm, char* out, u32 out_n)
{
	dsp_isa_init();
	out[0] = 0;
	u32 id = dsp_op_of[op];
	if (id == DOP_BAD)
	{
		put(out, out_n, ".word 0x%04X", op);
		return 1;
	}
	const dsp_op& d = dsp_ops[id];
	bool cc = d.opr[0] == 'C';
	//the always ones have names of their own
	if (id == DOP_JCC && (op & 15) == 15)
		put(out, out_n, "jmp");
	else if (id == DOP_JRCC && (op & 15) == 15)
		put(out, out_n, "jmpr");
	else
		put(out, out_n, "%s%s", d.name, cc ? cc_names[op & 15] : "");
	const dsp_op* x = 0;
	if (dsp_has_ext(op) && dsp_ext_of[dsp_ext_byte(op)] != DEX_NOP)
		x = &dsp_exts[dsp_ext_of[dsp_ext_byte(op)]];
	if (x)
		put(out, out_n, "'%s", x->name);
	dis_operands(d.opr, op, imm, out, out_n);
	if (x)
	{
		put(out, out_n, " :");
		dis_operands(x->opr, dsp_ext_byte(op), 0, out, out_n);
	}
	return d.words;
}

//assembler
typedef std::vector<std::string> str_list;

struct assembler
{
	std::map<std::string, s32> sym;
	bool first;
	bool last;//every symbol has to be there
	std::string err;

	bool fail(const std::string& e)
	{
		if (err.empty())
			err = e;
		return false;
	}
	bool expr(std::string s, s32* v);
	bool operands(const char* o, const str_list& a, u16* op, u16* imm);
	bool op(std::string name, const std::string& rest, u16* w, u32* n);
	bool line(std::string s, u16* out, u32 out_max, u32* pc, u32* top);
};

static std::string trim(const std::string& s)
{
	size_t a = s.find_first_not_of(" \t\r"), b = s.find_last_not_of(" \t\r");
	return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

static str_list split(const std::string& s, char c)
{
	str_list r;
	size_t p = 0;
	if (trim(s).empty())
		return r;
	for (;;)
	{
		size_t e = s.find(c, p);
		r.push_back(trim(s.substr(p, e == std::string::npos ? e : e - p)));
		if (e == std::string::npos)
			return r;
		p = e + 1;
	}
}

bool assembler::expr(std::string s, s32* v)
{
	s = trim(s);
	if (!s.empty() && (s[0] == '#' || s[0] == '@'))
		s = s.substr(1);
	size_t p = 0;
	s32 sum = 0;
	bool any = false;
	for (;;)
	{
		s32 sg = 1;
		while (p < s.size() && (s[p] == ' ' || s[p] == '+' || s[p] == '-'))
		{
			if (s[p] == '-')
				sg = -sg;
			p++;
		}
		size_t e = p;
		while (e < s.size() && (isalnum((u8)s[e]) || s[e] == '_' || s[e] == '.'))
			e++;
		if (e == p)
			break;
		std::string t = s.substr(p, e - p);
		s32 x = 0;
		if (isdigit((u8)t[0]))
		{
			char* q;
			x = (s32)strtol(t.c_str(), &q, 0);
			if (*q)
				return fail("bad number " + t);
		}
		else if (sym.count(t))
			x = sym[t];
		else if (last)
			return fail("unknown symbol " + t);
		sum += sg * x;
		any = true;
		p = e;
	}
	if (!any || p != s.size())
		return fail("bad expression '" + s + "'");
	*v = sum;
	return true;
}

//fields into op , one given twice (mul $ax0.l , $ax0.h) has to agree
bool assembler::operands(const char* o, const str_list& a, u16* op, u16* imm)
{
	size_t i = 0;
	u32 set = 0;
	while (*o)
	{
		if (*o == ' ')
		{
			o++;
			continue;
		}
		if (*o == 'C')
		{
			o += 2;
			continue;
		}
		char k = *o++;
		u32 sh = 0;
		while (*o >= '0' && *o <= '9')
			sh = sh * 10 + *o++ - '0';
		if (i == a.size())
			return fail("operand missing");
		std::string t = a[i++];
		s32 v = 0;
		u32 m = 0xFF;
		const reg_kind* r = find_kind(k);
		if (k == 'r' || r)
		{
			if (r && (k == '@' || k == 'e'))
			{
				if (t[0] != '@')
					return fail("needs a @$ar : " + t);
				t = trim(t.substr(1));
			}
			if (t[0] == '$')
				t = t.substr(1);
			u32 n = r ? 1 << r->bits : 32;
			m = n - 1;
			while (v < (s32)n && t != (r ? r->regs[v] : dsp_reg_names[v]))
				v++;
			if (v == (s32)n)
				return fail("not a register that fits here : " + t);
		}
		else
		{
			if (!expr(t, &v))
				return false;
			s32 lo = 0, hi = 0xFF;
			switch (k)
			{
			case 's':
				lo = -128;
				hi = 127;
				break;
			case 'b':
				v -= 6;
				hi = 7;
				m = 7;
				break;
			case 'q':
				hi = 63;
				m = 63;
				break;
			case 'n':
				lo = -63;
				hi = 0;
				m = 63;
				break;
			case 'k':
				//0xFFxx or just the low byte
				if ((v & 0xFF00) == 0xFF00)
					v &= 0xFF;
				break;
			case 'c':
				//whatever page cr has , the caller's business
				v &= 0xFF;
				break;
			case 'I':
			case 'J':
			case 'M':
				if (v < -0x8000 || v > 0xFFFF)
					return fail("doesn't fit 16 bits : " + t);
				*imm = (u16)v;
				continue;
			}
			if (last && (v < lo || v > hi))
				return fail("out of range : " + t);
		}
		u32 f = ((u32)v & m) << sh, fm = m << sh;
		if ((set & fm) && (*op & fm) != f)
			return fail("operands don't match : " + t);
		set |= fm;
		*op |= (u16)f;
	}
	if (i != a.size())
		return fail("too many operands");
	return true;
}

bool assembler::op(std::string name, const std::string& rest, u16* w, u32* n)
{
	std::string ext;
	size_t q = name.find('\'');
	if (q != std::string::npos)
	{
		ext = name.substr(q + 1);
		name = name.substr(0, q);
	}
	if (name == "jmp")
		name = "j";
	if (name == "jmpr")
		name = "jr";
	size_t c = rest.find(':');
	str_list a = split(rest.substr(0, c), ',');
	str_list xa;
	if (c != std::string::npos)
		xa = split(rest.substr(c + 1), ',');
	for (u32 i = 0; i < DOP_COUNT; i++)
	{
		const dsp_op& d = dsp_ops[i];
		u32 cc = 16;
		if (d.opr[0] == 'C')
		{
			for (u32 k = 0; k < 16; k++)
			{
				if (name == std::string(d.name) + cc_names[k])
					cc = k;
			}
			if (cc == 16)
				continue;
		}
		else if (name != d.name)
			continue;
		w[0] = (u16)(d.op | (cc & 15));
		w[1] = 0;
		*n = d.words;
		if (!operands(d.opr, a, &w[0], &w[1]))
			return false;
		if (ext.empty() && xa.empty())
			return true;
		if (!dsp_has_ext(d.op))
			return fail(name + " takes no parallel half");
		for (u32 k = 1; k < DEX_COUNT; k++)
		{
			if (ext != dsp_exts[k].name)
				continue;
			u16 x = dsp_exts[k].op, none = 0;
			if (!operands(dsp_exts[k].opr, xa, &x, &none))
				return false;
			//w/ $ar3 the ld encodings are the ldax ones
			if (dsp_ext_of[x] != k)
				return fail("no such '" + ext);
			if ((d.op & 0xF000) == 0x3000 && (x & 0x80))
				return fail("'" + ext + " doesn't fit " + name);
			w[0] |= x;
			return true;
		}
		return fail("unknown '" + ext);
	}
	return fail("unknown instruction " + name);
}

bool assembler::line(std::string s, u16* out, u32 out_max, u32* pc, u32* top)
{
	size_t c = std::min(s.find(';'), s.find("//"));
	s = trim(s.substr(0, c));
	//labels , not the : of a parallel half (the op's name is before that)
	size_t e = 0;
	while (e < s.size() && (isalnum((u8)s[e]) || s[e] == '_'))
		e++;
	if (e && e < s.size() && s[e] == ':')
	{
		std::string l = s.substr(0, e);
		if (first && sym.count(l))
			return fail("defined twice : " + l);
		sym[l] = (s32)*pc;
		return line(s.substr(e + 1), out, out_max, pc, top);
	}
	if (s.empty())
		return true;
	e = s.find_first_of(" \t");
	std::string name = s.substr(0, e), rest = e == std::string::npos ? "" : trim(s.substr(e));
	u16 w[2];
	u32 n = 0;
	if (rest.compare(0, 4, "equ ") == 0)
	{
		s32 v;
		if (!expr(rest.substr(4), &v))
			return false;
		sym[name] = v;
		return true;
	}
	if (name == ".org")
	{
		s32 v;
		if (!expr(rest, &v))
			return false;
		//(the first pass doesn't know all symbols yet)
		if (v < 0 || (u32)v > out_max)
		{
			if (!first)
				return fail(".org outside the memory");
			v = 0;
		}
		*pc = (u32)v;
		return true;
	}
	if (name == ".word")
	{
		for (const std::string& t : split(rest, ','))
		{
			s32 v;
			if (!expr(t, &v))
				return false;
			if (*pc >= out_max)
				return fail("too long");
			out[(*pc)++] = (u16)v;
		}
		*top = std::max(*top, *pc);
		return true;
	}
	for (char& ch : name)
		ch = (char)tolower((u8)ch);
	if (!op(name, rest, w, &n))
		return false;
	if (n > out_max - *pc)
		return fail("too long");
	for (u32 i = 0; i < n; i++)
		out[(*pc)++] = w[i];
	*top = std::max(*top, *pc);
	return true;
}

s32 dsp_asm(const char* src, u16* out, u32 out_max, char* err, u32 err_n)
{
	dsp_isa_init();
	assembler a;
	u32 top = 0;
	memset(out, 0, out_max * 2);
	//till no symbol moves (an equ may use a later label) , then once more for good
	a.first = true;
	a.last = false;
	for (u32 pass = 0;; pass++)
	{
		std::map<std::string, s32> was = a.sym;
		u32 pc = 0, ln = 0;
		std::string all(src);
		for (size_t p = 0; p <= all.size();)
		{
			size_t e = std::min(all.find('\n', p), all.size());
			ln++;
			if (!a.line(all.substr(p, e - p), out, out_max, &pc, &top))
			{
				snprintf(err, err_n, "line %u : %s", ln, a.err.c_str());
				return -1;
			}
			p = e + 1;
		}
		if (a.last)
			break;
		a.first = false;
		a.last = a.sym == was;
		if (pass > 16)
		{
			snprintf(err, err_n, "symbols that depend on each other");
			return -1;
		}
	}
	return (s32)top;
}
