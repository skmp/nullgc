//dsp assembler / disassembler (gc/dsp/dsp_isa.h) , big endian images
//dspasm in.s out.bin | dspasm -d in.bin [base]
#include "gc/dsp/dsp_isa.h"
#include <string>

static bool load(const char* n, std::string* s)
{
	FILE* f = strcmp(n, "-") ? fopen(n, "rb") : stdin;
	if (!f)
	{
		printf("dspasm: can't open %s\n", n);
		return false;
	}
	char b[4096];
	size_t k;
	while ((k = fread(b, 1, sizeof(b), f)) != 0)
		s->append(b, k);
	if (f != stdin)
		fclose(f);
	return true;
}

int main(int argc, char** argv)
{
	std::string s;
	if (argc >= 3 && strcmp(argv[1], "-d") == 0)
	{
		if (!load(argv[2], &s))
			return 1;
		u32 base = argc > 3 ? (u32)strtoul(argv[3], 0, 0) : 0, n = (u32)s.size() / 2;
		auto w = [&](u32 i) { return (u16)(i < n ? (u8)s[i * 2] << 8 | (u8)s[i * 2 + 1] : 0); };
		for (u32 i = 0; i < n;)
		{
			char t[128];
			u32 l = dsp_dis(w(i), w(i + 1), t, sizeof(t));
			if (l == 2)
				printf("%04X  %04X %04X  %s\n", base + i, w(i), w(i + 1), t);
			else
				printf("%04X  %04X       %s\n", base + i, w(i), t);
			i += l;
		}
		return 0;
	}
	if (argc != 3)
	{
		printf("dspasm in.s out.bin | dspasm -d in.bin [base]\n");
		return 1;
	}
	static u16 out[0x10000];
	char err[256];
	if (!load(argv[1], &s))
		return 1;
	s32 n = dsp_asm(s.c_str(), out, 0x10000, err, sizeof(err));
	if (n < 0)
	{
		printf("%s: %s\n", argv[1], err);
		return 1;
	}
	FILE* f = fopen(argv[2], "wb");
	if (!f)
	{
		printf("dspasm: can't write %s\n", argv[2]);
		return 1;
	}
	for (s32 i = 0; i < n; i++)
	{
		fputc(out[i] >> 8, f);
		fputc(out[i] & 0xFF, f);
	}
	fclose(f);
	return 0;
}
