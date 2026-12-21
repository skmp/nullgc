//host code disassembly for reports (jit.h jit_dis) : objdump (x86-64) or llvm-mc (A32) when the host has them (popen ,
//a temp file for the bytes) , else a hex dump . no in-tree disassembler (design sec. 21.10)
#include "jit.h"
#if defined(__unix__) || defined(__APPLE__)
#include <unistd.h>
#define DIS_POPEN 1
#else
#define DIS_POPEN 0
#endif

static u32 hexdump(const u8* p, u32 len, u64 addr, char* buf, u32 cap)
{
	u32 o = 0;
	for (u32 i = 0; i < len && o + 64 < cap; i += 16)
	{
		o += snprintf(buf + o, cap - o, "  %012llX:", (unsigned long long)(addr + i));
		for (u32 k = i; k < len && k < i + 16 && o + 8 < cap; k++)
			o += snprintf(buf + o, cap - o, " %02X", p[k]);
		o += snprintf(buf + o, cap - o, "\n");
	}
	return o;
}

const char* jit_llvm_mc()
{
#if DIS_POPEN
	static char name[64];
	static u8 done;
	if (!done)
	{
		done = 1;
		const char* e = getenv("NGC_LLVM_MC");
		char cand[64], cmd[160];
		//NGC_LLVM_MC , llvm-mc , llvm-mc-21 .. llvm-mc-14
		for (s32 v = -2; v <= 21 - 14 && !name[0]; v++)
		{
			cand[0] = 0;
			if (v == -2 && e && *e && strlen(e) < sizeof(cand))
				snprintf(cand, sizeof(cand), "%s", e);
			else if (v == -1)
				snprintf(cand, sizeof(cand), "llvm-mc");
			else if (v >= 0)
				snprintf(cand, sizeof(cand), "llvm-mc-%d", 21 - v);
			snprintf(cmd, sizeof(cmd), "%s --version > /dev/null 2>&1", cand);
			if (cand[0] && system(cmd) == 0)
				snprintf(name, sizeof(name), "%s", cand);
		}
	}
	return name[0] ? name : 0;
#else
	return 0;
#endif
}

#if DIS_POPEN && (NGC_JIT_X64 || NGC_JIT_A32)
//the bytes into a temp file (text : "0xNN" tokens , llvm-mc --disassemble's input) , its name in tmp , false if
//that failed
static bool dis_file(const u8* p, u32 len, char* tmp, u32 cap, bool text)
{
	const char* td = getenv("TMPDIR");
	snprintf(tmp, cap, "%s/ngc_dis_XXXXXX", td && strlen(td) < 40 ? td : "/tmp");
	int fd = mkstemp(tmp);
	if (fd < 0)
		return false;
	bool ok = true;
	if (!text)
		ok = write(fd, p, len) == (ssize_t)len;
	else
	{
		char l[80];
		for (u32 i = 0; i < len && ok; i += 4)
		{
			u32 n = 0;
			for (u32 k = i; k < len && k < i + 4; k++)
				n += snprintf(l + n, sizeof(l) - n, "0x%02x ", p[k]);
			l[n++] = '\n';
			ok = write(fd, l, n) == (ssize_t)n;
		}
	}
	close(fd);
	if (!ok)
		unlink(tmp);
	return ok;
}
#endif

#if DIS_POPEN && NGC_JIT_A32
static u32 le32(const u8* p)
{
	return p[0] | (p[1] << 8) | (p[2] << 16) | ((u32)p[3] << 24);
}

//llvm-mc w/ the encodings shown , each insn on its own line at its address ; words it doesn't decode (exit records ,
//pool words) as .word . NGC_JIT_DIS : another command (the file name appended) , its output as is
static u32 dis_a32(const u8* p, u32 len, u64 addr, char* buf, u32 cap)
{
	const char* mc = jit_llvm_mc();
	const char* ov = getenv("NGC_JIT_DIS");
	bool own = ov && *ov;
	if ((!mc && !own) || len < 4)
		return 0;
	char tmp[64], cmd[320];
	if (!dis_file(p, len, tmp, sizeof(tmp), true))
		return 0;
	if (own)
		snprintf(cmd, sizeof(cmd), "%s %s 2>/dev/null", ov, tmp);
	else
		snprintf(cmd, sizeof(cmd), "%s --disassemble -triple=armv7a-linux-gnueabihf -mattr=+neon,+vfp3 --show-encoding %s 2>/dev/null", mc, tmp);
	FILE* pf = popen(cmd, "r");
	u32 o = 0, at = 0;
	if (pf)
	{
		char line[256];
		while (fgets(line, sizeof(line), pf))
		{
			if (own)
			{
				u32 n = strlen(line);
				if (o + n + 1 >= cap)
					break;
				memcpy(buf + o, line, n + 1);
				o += n;
				continue;
			}
			const char* e = strstr(line, "encoding: [");
			u8 b[4];
			u32 n = 0;
			for (const char* q = e ? e + 11 : ""; *q && *q != ']' && n < 4;)
			{
				if (q[0] == '0' && q[1] == 'x')
					b[n++] = (u8)strtoul(q, (char**)&q, 16);
				else
					q++;
			}
			//the next word w/ these bytes ; the ones skipped didn't decode
			u32 k = at;
			while (n == 4 && k + 4 <= len && memcmp(p + k, b, 4) != 0)
				k += 4;
			if (n != 4 || k + 4 > len)
				continue;
			//the text w/o the encoding comment , tabs to spaces
			char* x = line;
			while (*x == ' ' || *x == '\t')
				x++;
			char* sc = strstr(x, "@ encoding");
			if (sc)
				*sc = 0;
			for (char* t = x; *t; t++)
				if (*t == '\t' || *t == '\n')
					*t = ' ';
			for (char* t = x + strlen(x); t > x && t[-1] == ' ';)
				*--t = 0;
			for (; at < k && o + 64 < cap; at += 4)
				o += snprintf(buf + o, cap - o, "  %012llX: %08X  .word\n", (unsigned long long)(addr + at), le32(p + at));
			if (o + 64 + strlen(x) >= cap)
				break;
			o += snprintf(buf + o, cap - o, "  %012llX: %08X  %s\n", (unsigned long long)(addr + at), le32(p + at), x);
			at += 4;
		}
		pclose(pf);
		for (; !own && at + 4 <= len && o + 64 < cap; at += 4)
			o += snprintf(buf + o, cap - o, "  %012llX: %08X  .word\n", (unsigned long long)(addr + at), le32(p + at));
	}
	unlink(tmp);
	return o;
}
#endif

const char* jit_dis(const u8* p, u32 len, u64 addr, char* buf, u32 cap)
{
	if (!cap)
		return buf;
	buf[0] = 0;
#if DIS_POPEN && NGC_JIT_X64
	if (len)
	{
		//objdump reads a file : the bytes into a temp one
		char tmp[64];
		if (dis_file(p, len, tmp, sizeof(tmp), false))
		{
			char cmd[256];
			snprintf(cmd, sizeof(cmd), "objdump -D -b binary -m i386:x86-64 -M intel --adjust-vma=0x%llX %s 2>/dev/null", (unsigned long long)addr, tmp);
			FILE* pf = popen(cmd, "r");
			u32 o = 0;
			if (pf)
			{
				char line[256];
				bool body = false;
				while (fgets(line, sizeof(line), pf))
				{
					//skip objdump's header up to the first address line
					if (!body && !strstr(line, ">:"))
						continue;
					body = true;
					u32 n = strlen(line);
					if (o + n + 1 >= cap)
						break;
					memcpy(buf + o, line, n + 1);
					o += n;
				}
				pclose(pf);
			}
			unlink(tmp);
			if (o)
				return buf;
		}
	}
#elif DIS_POPEN && NGC_JIT_A32
	if (dis_a32(p, len, addr, buf, cap))
		return buf;
#endif
	hexdump(p, len, addr, buf, cap);
	return buf;
}
