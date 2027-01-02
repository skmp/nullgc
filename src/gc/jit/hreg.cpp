//host level core : the H row constraints (kHops , parsed at compile time) , register names , the H checks of the
//validator (hreg.h)
#include "hreg.h"
#include "x64_regs.h"
#include "a32_regs.h"
#include "nir_vec.h"
#include <stdarg.h>

//---- constraint strings ----
//gcc 7 : no lambdas , no continue in the loops
static constexpr bool h_eq(const char* s, u32 n, const char* w)
{
	u32 i = 0;
	while (i < n && w[i] && s[i] == w[i])
		i++;
	return i == n && w[i] == 0;
}
//(the generic rows take kHNone , no classes : a pointer compared to null isn't constant under gcc's sanitizers)
static constexpr hdesc kHNone = {};
static constexpr u32 h_reg(const hdesc* d, const char* s, u32 n)
{
	u32 r = HR_NONE;
	for (u32 c = 0; c < d->ncls && r == HR_NONE; c++)
		for (u32 k = 0; k < d->cls[c].nregs && r == HR_NONE; k++)
			if (h_eq(s, n, d->cls[c].rname[k]))
				r = (c << 5) | k;
	return r;
}
static constexpr u64 h_units(const hdesc* d, u32 h)
{
	return (d->cls[h >> 5].units >= 64 ? ~0ull : ((1ull << d->cls[h >> 5].units) - 1)) << ((h & 31) * d->cls[h >> 5].units);
}
static constexpr hop_info hop_row(const char* c, const hdesc* d, u8 tgt, u8 hf, u8 maxsz)
{
	hop_info h = { 0, tgt, hf, maxsz, { { 0, 0, 0 }, { 0, 0, 0 }, { 0, 0, 0 } }, { { 0, 0, 0 }, { 0, 0, 0 } }, { 0, 0, 0, 0 } };
	for (u32 k = 0; k < 3; k++)
		h.a[k].cls = HC_NONE;
	for (u32 k = 0; k < 2; k++)
		h.r[k].cls = HC_NONE;
	u32 sec = 0, na = 0, nr = 0, i = 0;
	while (c[i])
	{
		u32 j = i;
		while (c[j] && c[j] != ' ')
			j++;
		const char* t = c + i;
		u32 n = j - i;
		if (n == 0)
			j++;
		else if (n == 1 && t[0] == '>')
		{
			if (sec != 0)
				h.bad = 1;
			sec = 1;
		}
		else if (n == 1 && t[0] == '!')
		{
			if (sec == 2)
				h.bad = 1;
			sec = 2;
		}
		else if (sec == 2)
		{
			if (h_eq(t, n, "call"))
				h.hf |= HF_CALL;
			else
			{
				u32 r = h_reg(d, t, n);
				if (r == HR_NONE)
					h.bad = 1;
				else
					h.clob[d->cls[r >> 5].bank] |= h_units(d, r);
			}
		}
		else
		{
			hcon k = { HK_NONE, HC_NONE, 0 };
			if (h_eq(t, n, "-"))
				k.k = HK_NONE;
			else if (h_eq(t, n, "r"))
				k.k = HK_REG;
			else if (t[0] == '=' && n == 2 && sec == 1 && t[1] >= '0' && t[1] <= '2')
			{
				k.k = HK_TIED;
				k.reg = (u8)(t[1] - '0');
			}
			else
			{
				u32 r = h_reg(d, t, n);
				if (r == HR_NONE)
					h.bad = 1;
				k.k = HK_FIX;
				k.cls = (u8)(r >> 5);
				k.reg = (u8)(r & 31);
			}
			if (sec == 0)
			{
				if (na >= 3)
					h.bad = 1;
				else
					h.a[na++] = k;
			}
			else if (nr >= 2)
				h.bad = 1;
			else
				h.r[nr++] = k;
		}
		i = j;
	}
	return h;
}

constexpr hop_info kHops[OP_COUNT - OP_H_FIRST] = {
#define HG(n, s, f, c, h) hop_row(c, &kHNone, HT_ANY, h, 0),
#define HX(n, s, f, c, h, z) hop_row(c, &kX64, HT_X64, h, z),
#define HA(n, s, f, c, h, z) hop_row(c, &kA32, HT_A32, h, z),
#include "ops_h.def"
#include "ops_x64.def"
#include "ops_a32.def"
#undef HG
#undef HX
#undef HA
};
static constexpr bool hops_ok()
{
	bool ok = true;
	for (u32 i = 0; i < OP_COUNT - OP_H_FIRST; i++)
	{
		const hop_info& h = kHops[i];
		if (h.bad)
			ok = false;
		//a tied result names an operand that wants a register
		for (u32 r = 0; r < 2; r++)
			if (h.r[r].k == HK_TIED && h.a[h.r[r].reg].k == HK_NONE)
				ok = false;
	}
	return ok;
}
static_assert(hops_ok(), "an H row's constraint string doesn't parse (ops_h.def , ops_x64.def , ops_a32.def)");

//---- names ----
const char* hr_name(const hdesc* d, u32 h, char* buf)
{
	if (h == HR_NONE)
		return "-";
	if (d && hr_cls(h) < d->ncls && hr_reg(h) < d->cls[hr_cls(h)].nregs)
		return d->cls[hr_cls(h)].rname[hr_reg(h)];
	snprintf(buf, 8, "h%u.%u", hr_cls(h), hr_reg(h));
	return buf;
}

u32 hr_find(const hdesc* d, const char* name, u32 len)
{
	u32 r = h_reg(d ? d : &kHNone, name, len);
	//h<cls>.<reg> , the form w/o a description
	if (r == HR_NONE && len >= 4 && name[0] == 'h' && name[2] == '.' && name[1] >= '0' && name[1] <= '7')
	{
		u32 v = 0, i = 3;
		while (i < len && name[i] >= '0' && name[i] <= '9')
			v = v * 10 + (name[i++] - '0');
		if (i == len && v < 32)
			r = mk_hr(name[1] - '0', v);
	}
	return r;
}

const hdesc* hd_find(const char* name, u32 len)
{
	static const hdesc* const all[] = { &kX64, &kA32 };
	for (u32 i = 0; i < sizeof(all) / sizeof(all[0]); i++)
		if (strlen(all[i]->name) == len && memcmp(all[i]->name, name, len) == 0)
			return all[i];
	return 0;
}

//---- H checks ----
static bool h_err(char* err, u32 errcap, const char* fmt, ...) NGC_PRINTF(3, 4);
static bool h_err(char* err, u32 errcap, const char* fmt, ...)
{
	if (errcap)
	{
		va_list ap;
		va_start(ap, fmt);
		vsnprintf(err, errcap, fmt, ap);
		va_end(ap);
	}
	return false;
}

bool h_validate(const nfn& f, char* err, u32 errcap)
{
	const hdesc* d = f.hd;
	if (!d)
		return h_err(err, errcap, "H level w/o a register description (nfn.hd)");
	for (u32 b = 0; b < f.nb; b++)
	{
		bool flags = false;
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
		{
			u32 id = f.seq[i];
			const irn& n = f.n[id];
			if (!is_hop(n.op))
				return h_err(err, errcap, "%%%u %s: not an H row in an H region", id, op_name(n.op));
			if (is_xv(n.op))
				return h_err(err, errcap, "%%%u %s: a vertex kernel's row in a guest's region", id, op_name(n.op));
			const hop_info& h = hopi(n.op);
			if (h.tgt != HT_ANY && h.tgt != d->tgt)
				return h_err(err, errcap, "%%%u %s: a row of another host (%s region)", id, op_name(n.op), d->name);
			if ((h.hf & HF_RF) && !flags)
				return h_err(err, errcap, "%%%u %s: reads the host flags , nothing before it in b%u writes them", id, op_name(n.op), b);
			if (h.hf & (HF_WF | HF_CALL))
				flags = true;
			if (!(f.props & P_RA))
				continue;
			const op_info& o = kOps[n.op];
			for (u32 r = 0; r < o.nr; r++)
			{
				u32 hr = f.hreg[id][r];
				const u32 fix = h_fix_r(f, id, r);
				u32 c = hd_cls(*d, res_ty(n, r));
				if (hr == HR_NONE)
				{
					if (fix != HR_NONE)
						return h_err(err, errcap, "%%%u %s: result %u has no register , the row fixes one", id, op_name(n.op), r);
					continue;
				}
				if (hr_cls(hr) != c || hr_reg(hr) >= d->cls[c].nregs)
					return h_err(err, errcap, "%%%u %s: result %u in a register of the wrong class", id, op_name(n.op), r);
				if (fix != HR_NONE && hr != fix)
					return h_err(err, errcap, "%%%u %s: result %u not in its fixed register", id, op_name(n.op), r);
				if (h.r[r].k == HK_TIED)
				{
					opnd a = n.a[h.r[r].reg];
					if (okind(a) == K_VAL && f.hreg[val_id(a)][val_res(a)] != hr)
						return h_err(err, errcap, "%%%u %s: result %u not in operand %u's register", id, op_name(n.op), r, h.r[r].reg);
				}
			}
			for (u32 a = 0; a < o.na; a++)
			{
				opnd v = n.a[a];
				if (okind(v) != K_VAL || h.a[a].k == HK_NONE)
					continue;
				u32 hr = f.hreg[val_id(v)][val_res(v)];
				if (hr == HR_NONE)
					return h_err(err, errcap, "%%%u %s: operand %u (%%%u) has no register", id, op_name(n.op), a, val_id(v));
				if (h_fix_a(f, id, a) != HR_NONE && hr != h_fix_a(f, id, a))
					return h_err(err, errcap, "%%%u %s: operand %u not in its fixed register", id, op_name(n.op), a);
			}
		}
	}
	return true;
}
