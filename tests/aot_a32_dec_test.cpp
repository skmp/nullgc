//the checker's decoder (gc/aot/aot_a32_dec.cpp) against objdump : a word it takes means what objdump says , to the letter . words of
//every form the compiler makes , words by lot , and the code in the file NGC_AD_CODE (words)
#include "unit.h"
#if NGC_AOT
#include "gc/aot/aot_a32_dec.h"
#include <stdlib.h>
#include <string>
#include <string.h>
#include <vector>
#include <unistd.h>

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d : %s\n",__FILE__,__LINE__,#c); } } while(0)

static u32 s_ = 1;
static u32 rnd()
{
	s_ = s_ * 1664525u + 1013904223u;
	const u32 h = s_ ^ s_ >> 15;
	return h * 0x2C1B3C6Du ^ h >> 12;
}
//the forms (the encoder's table : only to have words of each , what they mean is up to the two)
static const struct
{
	const char *n, *p;
} form[] = {
#define AE(n, p) { #n, p },
#include "gc/jit/a32_enc.def"
#undef AE
};
static u32 word_of(const char* p)
{
	u32 w = 0;
	for (; *p; p++)
		if (*p != ' ')
			w = w << 1 | (*p == '1' || (*p != '0' && (rnd() >> 7 & 1)));
	return w;
}
static const char* tool()
{
	static const char* const t[] = { "arm-linux-gnueabihf-objdump", "arm-none-linux-gnueabihf-objdump", "arm-none-eabi-objdump" };
	for (const char* n : t)
		if (!system(("command -v " + std::string(n) + " >/dev/null 2>&1").c_str()))
			return n;
	return 0;
}
//objdump's lines for w , w/o their notes . blanks as one
static bool dumped(const char* n, const std::vector<u32>& w, std::vector<std::string>* o)
{
	const char* const d = getenv("TMPDIR");
	std::string f = std::string(d ? d : "/tmp") + "/ngc_adXXXXXX";
	const int h = mkstemp(&f[0]);
	if (h < 0)
		return false;
	bool ok = write(h, w.data(), 4 * w.size()) == (ssize_t)(4 * w.size());
	close(h);
	FILE* p = ok ? popen((std::string(n) + " -D -z -b binary -marm " + f).c_str(), "r") : 0;
	char l[512];
	while (p && fgets(l, sizeof(l), p))
	{
		const char* c = strchr(l, ':');
		const char* t = c ? strchr(c, '\t') : 0;
		t = t ? strchr(t + 1, '\t') : 0;
		if (!t || l[0] != ' ')
			continue;
		o->push_back(t + 1);
	}
	ok = p && !pclose(p) && o->size() == w.size();
	unlink(f.c_str());
	return ok;
}
//(a note goes , but for an immediate's value where the text has its bits)
static std::string plain(std::string s)
{
	if (const size_t k = s.find('@'); k != std::string::npos)
		s.resize(s.compare(0, 4, "vmov") && s.compare(0, 4, "vmvn") ? k : k + 12);
	std::string o;
	for (char c : s)
		if (c == '\t' || c == ' ' || c == '\n')
			o += !o.empty() && o.back() != ' ' ? " " : "";
		else
			o += c;
	while (!o.empty() && o.back() == ' ')
		o.pop_back();
	return o;
}
static int t_dec()
{
	fails = 0;
	const char* const n = tool();
	if (!n)
	{
		printf("  aot_a32_dec : no objdump , skipped\n");
		return 0;
	}
	std::vector<u32> w;
	std::vector<u32> of;//its form , ~0 : by lot
	const u32 each = 300;
	for (u32 i = 0; i < sizeof(form) / sizeof(form[0]); i++)
		for (u32 k = 0; k < each; k++)
			w.push_back(word_of(form[i].p)), of.push_back(i);
	for (u32 k = 0; k < 60000; k++)
		w.push_back(rnd()), of.push_back(~0u);
	u32 ncode = 0;
	if (const char* e = getenv("NGC_AD_CODE"))
		if (FILE* h = fopen(e, "rb"))
		{
			for (u32 x; fread(&x, 4, 1, h) == 1; ncode++)
				w.push_back(x), of.push_back(~1u);
			fclose(h);
		}
	std::vector<std::string> o;
	CHECK(dumped(n, w, &o));
	std::vector<u32> took(sizeof(form) / sizeof(form[0]));
	u32 lot = 0, code = 0, none = 0, bad = 0;
	for (size_t i = 0; i < o.size() && i < w.size(); i++)
	{
		ad_insn d;
		if (!ad_decode(w[i], &d))
		{
			if (of[i] == ~1u && none++ < 8)
				printf("  %08X in the code isn't taken : %s\n", w[i], o[i].c_str());
			continue;
		}
		(of[i] == ~0u ? lot : of[i] == ~1u ? code
		                                   : took[of[i]])++;
		char t[256];
		ad_text(d, 4 * (u32)i, t, sizeof(t));
		if (const std::string a = plain(t), b = plain(o[i]); a != b && bad++ < 60)
			printf("  %08X : %s , objdump %s\n", w[i], a.c_str(), b.c_str());
	}
	CHECK(!bad);
	for (u32 i = 0; i < took.size(); i++)
		if (took[i] < each / 8)
		{
			fails++;
			printf("  form %s : %u of %u words taken\n", form[i].n, took[i], each);
		}
	printf("  aot_a32_dec : %u forms , %u words by lot taken , %u of %u words of code ; %u told otherwise by objdump\n", (u32)took.size(), lot, code, ncode, bad);
	return fails;
}
UNIT_TEST(aot_a32_dec, t_dec);
#endif
