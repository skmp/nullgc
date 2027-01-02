//--aot-elf : function names from the symbols of an elf (32 bit , big endian , powerpc) . only if every section of it that has
//bytes in memory has the ones that are there . names , nothing else : no fact comes from it
#include "aot.h"
#include <algorithm>
#include "gc/bootrom/boot.h"
#include "gc/mem/gmem.h"

struct esec
{
	u32 type, flags, addr, ofs, size, link;
};
static bool sec(const u8* f, u32 n, u32 sh, u32 i, esec* s)
{
	const u64 o = (u64)sh + 40ull * i;
	if (o + 40 > n)
		return false;
	s->type = boot_be32(f + o + 4);
	s->flags = boot_be32(f + o + 8);
	s->addr = boot_be32(f + o + 12);
	s->ofs = boot_be32(f + o + 16);
	s->size = boot_be32(f + o + 20);
	s->link = boot_be32(f + o + 24);
	return s->type == 8 || (u64)s->ofs + s->size <= n;//(8 : nobits)
}
static const char* parse(aot_prog& p, const u8* f, u32 n)
{
	static const u8 id[7] = { 0x7F, 'E', 'L', 'F', 1, 2, 1 };
	if (n < 52 || memcmp(f, id, 7) || f[18] != 0 || f[19] != 20)
		return "not a 32 bit big endian powerpc elf";
	const u32 sh = boot_be32(f + 32), ns = f[48] << 8 | f[49];
	esec s, t;
	u32 code = 0, sym = 0;
	for (u32 i = 0; i < ns; i++)
	{
		if (!sec(f, n, sh, i, &s))
			return "a section is outside of the file";
		sym = s.type == 2 ? i : sym;
		//(progbits , alloc)
		if (s.type != 1 || !(s.flags & 2) || !s.size)
			continue;
		const aot_sect* m = aot_sect_at(p, s.addr);
		if (!m || m->kind == AX_BSS || s.size > m->size - (s.addr - m->addr))
			return "a section of it isn't in the program";
		for (u32 k = 0; k < s.size; k++)
			if (g_r8((s.addr & 0x01FFFFFF) + k) != f[s.ofs + k])
				return "its bytes aren't the program's";
		code += s.flags & 4 ? s.size : 0;
	}
	if (!code)
		return "no code in it";
	if (!sym || !sec(f, n, sh, sym, &s) || s.link >= ns || !sec(f, n, sh, s.link, &t) || !t.size || t.type == 8 || f[t.ofs + t.size - 1])
		return "no symbols";
	//functions , then labels w/o a type (assembler)
	for (u32 pass = 0; pass < 2; pass++)
		for (u32 k = 0; k + 16 <= s.size; k += 16)
		{
			const u8* y = f + s.ofs + k;
			const u32 nm = boot_be32(y), a = boot_be32(y + 4), sx = y[14] << 8 | y[15];
			esec x;
			if ((y[12] & 15) != (pass ? 0 : 2) || nm >= t.size || !f[t.ofs + nm] || !sx || sx >= ns || !sec(f, n, sh, sx, &x) || !(x.flags & 4))
				continue;
			aot_nm& e = av_add(p.nm);
			e.pc = a;
			e.at = p.nms.n;
			for (const char* c = (const char*)f + t.ofs + nm; *c; c++)
				av_add(p.nms) = *c > ' ' && *c != '=' ? *c : '_';
			av_add(p.nms);
		}
	//(two of one address : the first)
	std::stable_sort(p.nm.p, p.nm.p + p.nm.n, [](const aot_nm& a, const aot_nm& b) { return a.pc < b.pc; });
	u32 o = 0;
	for (u32 i = 0; i < p.nm.n; i++)
		if (!o || p.nm[o - 1].pc != p.nm[i].pc)
			p.nm[o++] = p.nm[i];
	p.nm.n = o;
	return o ? 0 : "no function symbols";
}
bool aot_elf(aot_prog& p, const char* path, char* err, u32 errcap)
{
	FILE* f = fopen(path, "rb");
	const long n = f && fseek(f, 0, SEEK_END) == 0 ? ftell(f) : 0;
	u8* b = n > 0 && n < 1 << 28 ? (u8*)malloc((size_t)n) : 0;
	const char* e = "can't read it";
	if (b && fseek(f, 0, SEEK_SET) == 0 && fread(b, 1, (size_t)n, f) == (size_t)n)
		e = parse(p, b, (u32)n);
	free(b);
	if (f)
		fclose(f);
	if (e)
	{
		p.nm.n = p.nms.n = 0;
		snprintf(err, errcap, "%s", e);
	}
	return !e;
}
const char* aot_name(const aot_prog& p, u32 pc)
{
	const aot_cfn* c = aot_config_fn(*p.cfg, pc);
	if (c && c->name[0])
		return c->name;
	u32 a = 0, b = p.nm.n;
	while (a < b)
	{
		const u32 m = (a + b) / 2;
		if (p.nm[m].pc < pc)
			a = m + 1;
		else
			b = m;
	}
	return a < p.nm.n && p.nm[a].pc == pc ? &p.nms[p.nm[a].at] : "-";
}
