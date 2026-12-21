//x64 module : the x86-64 back end (src/gc/jit/x64.h) . the encoder against an oracle (design sec. 21.6) : every case
//has its intel text and the bytes llvm-mc gave for it ; the emitters must give those bytes on every host , and where
//llvm-mc is installed (x86-64 dev boxes , ci) the text is assembled again and compared too . select / emit tests
//come w/ the module (TODO x64 module : native rows on real regions , layout , the emitted block run under rt)
#include "unit.h"
#include "gc/jit/x64_enc.h"
#include "gc/jit/x64.h"
#include "gc/jit/jit.h"
#include "gc/jit/rt.h"
#include "gc/gekko/gisa.h"
#include "gc/gc_context.h"
#include "jit_fuzz.h"
#if NGC_JIT_X64
#include <unistd.h>
#endif

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d : %s\n",__FILE__,__LINE__,#c); } } while(0)

struct ecase
{
	const char* text;//intel syntax , 0 : bytes only (branches)
	void (*emit)(cbuf& c);
	const char* hex;
};
static const ecase ecases[] = {
	{ "mov eax, ecx", [](cbuf& c) { x_mov(c, 32, X_RAX, X_RCX); }, "89 c8" },
	{ "mov r8, r15", [](cbuf& c) { x_mov(c, 64, X_R8, X_R15); }, "4d 89 f8" },
	{ "mov r12d, 0x12345678", [](cbuf& c) { x_mov_ri(c, 32, X_R12, 0x12345678); }, "41 bc 78 56 34 12" },
	{ "mov rax, -1", [](cbuf& c) { x_mov_ri(c, 64, X_RAX, ~0ull); }, "48 c7 c0 ff ff ff ff" },
	{ "movabs r9, 0x123456789A", [](cbuf& c) { x_mov_ri(c, 64, X_R9, 0x123456789Aull); }, "49 b9 9a 78 56 34 12 00 00 00" },
	{ "mov eax, dword ptr [r15 + 0x2fc]", [](cbuf& c) { x_ld(c, 32, X_RAX, xm_b(X_R15, 0x2fc)); }, "41 8b 87 fc 02 00 00" },
	{ "mov dword ptr [rsp + 8], r13d", [](cbuf& c) { x_st(c, 32, xm_b(X_RSP, 8), X_R13); }, "44 89 6c 24 08" },
	{ "mov qword ptr [r13], rax", [](cbuf& c) { x_st(c, 64, xm_b(X_R13, 0), X_RAX); }, "49 89 45 00" },
	{ "mov dword ptr [r12 + 4], 7", [](cbuf& c) { x_st_i(c, 32, xm_b(X_R12, 4), 7); }, "41 c7 44 24 04 07 00 00 00" },
	{ "mov eax, dword ptr [r12]", [](cbuf& c) { x_ld(c, 32, X_RAX, xm_b(X_R12, 0)); }, "41 8b 04 24" },
	{ "mov eax, dword ptr [rbp]", [](cbuf& c) { x_ld(c, 32, X_RAX, xm_b(X_RBP, 0)); }, "8b 45 00" },
	{ "mov ecx, dword ptr [rax + 8*r13 + 0x40]", [](cbuf& c) { x_ld(c, 32, X_RCX, xm_bi(X_RAX, X_R13, 3, 0x40)); }, "42 8b 4c e8 40" },
	{ "mov edx, dword ptr [0x1000]", [](cbuf& c) { x_ld(c, 32, X_RDX, xm_b(XR_NONE, 0x1000)); }, "8b 14 25 00 10 00 00" },
	{ "add ecx, edx", [](cbuf& c) { x_alu(c, XA_ADD, 32, X_RCX, X_RDX); }, "01 d1" },
	{ "sub r10, r11", [](cbuf& c) { x_alu(c, XA_SUB, 64, X_R10, X_R11); }, "4d 29 da" },
	{ "cmp eax, 5", [](cbuf& c) { x_alu_ri(c, XA_CMP, 32, X_RAX, 5); }, "83 f8 05" },
	{ "and esi, 0x12345", [](cbuf& c) { x_alu_ri(c, XA_AND, 32, X_RSI, 0x12345); }, "81 e6 45 23 01 00" },
	{ "xor r8d, r8d", [](cbuf& c) { x_alu(c, XA_XOR, 32, X_R8, X_R8); }, "45 31 c0" },
	{ "add dword ptr [r15 + 0x300], -64", [](cbuf& c) { x_alu_mi(c, XA_ADD, 32, xm_b(X_R15, 0x300), -64); }, "41 83 87 00 03 00 00 c0" },
	{ "sub dword ptr [r15 + 0x300], 1000", [](cbuf& c) { x_alu_mi(c, XA_SUB, 32, xm_b(X_R15, 0x300), 1000); }, "41 81 af 00 03 00 00 e8 03 00 00" },
	{ "cmp dword ptr [r15 + 0x300], 0", [](cbuf& c) { x_alu_mi(c, XA_CMP, 32, xm_b(X_R15, 0x300), 0); }, "41 83 bf 00 03 00 00 00" },
	{ "add eax, dword ptr [r15 + 0x10]", [](cbuf& c) { x_alu_rm(c, XA_ADD, 32, X_RAX, xm_b(X_R15, 0x10)); }, "41 03 47 10" },
	{ "or qword ptr [rsp + 0x20], rbx", [](cbuf& c) { x_alu_mr(c, XA_OR, 64, xm_b(X_RSP, 0x20), X_RBX); }, "48 09 5c 24 20" },
	{ "lea rdi, [rsp + 0x10]", [](cbuf& c) { x_lea(c, 64, X_RDI, xm_b(X_RSP, 0x10)); }, "48 8d 7c 24 10" },
	{ "lea eax, [rbx + 4*rcx - 8]", [](cbuf& c) { x_lea(c, 32, X_RAX, xm_bi(X_RBX, X_RCX, 2, -8)); }, "8d 44 8b f8" },
	{ "test eax, eax", [](cbuf& c) { x_test(c, 32, X_RAX, X_RAX); }, "85 c0" },
	{ "shl edx, cl", [](cbuf& c) { x_shift(c, XS_SHL, 32, X_RDX); }, "d3 e2" },
	{ "sar r9, 3", [](cbuf& c) { x_shift_i(c, XS_SAR, 64, X_R9, 3); }, "49 c1 f9 03" },
	{ "shr eax, 31", [](cbuf& c) { x_shift_i(c, XS_SHR, 32, X_RAX, 31); }, "c1 e8 1f" },
	{ "neg r11", [](cbuf& c) { x_neg(c, 64, X_R11); }, "49 f7 db" },
	{ "not ecx", [](cbuf& c) { x_not(c, 32, X_RCX); }, "f7 d1" },
	{ "sete al", [](cbuf& c) { x_setcc(c, XC_E, X_RAX); }, "0f 94 c0" },
	{ "setl sil", [](cbuf& c) { x_setcc(c, XC_L, X_RSI); }, "40 0f 9c c6" },
	{ "setb r10b", [](cbuf& c) { x_setcc(c, XC_B, X_R10); }, "41 0f 92 c2" },
	{ "movzx eax, sil", [](cbuf& c) { x_movzx8(c, X_RAX, X_RSI); }, "40 0f b6 c6" },
	{ "movzx r9d, al", [](cbuf& c) { x_movzx8(c, X_R9, X_RAX); }, "44 0f b6 c8" },
	{ "push rbx", [](cbuf& c) { x_push(c, X_RBX); }, "53" },
	{ "push r15", [](cbuf& c) { x_push(c, X_R15); }, "41 57" },
	{ "pop r12", [](cbuf& c) { x_pop(c, X_R12); }, "41 5c" },
	{ "call qword ptr [r15 + 0x10]", [](cbuf& c) { x_call_m(c, xm_b(X_R15, 0x10)); }, "41 ff 57 10" },
	{ "jmp rax", [](cbuf& c) { x_jmp_r(c, X_RAX); }, "ff e0" },
	{ "call rcx", [](cbuf& c) { x_call_r(c, X_RCX); }, "ff d1" },
	{ "ret", [](cbuf& c) { x_ret(c); }, "c3" },
	{ "int3", [](cbuf& c) { x_int3(c); }, "cc" },
	//x64 module : the rows select's emitters use
	{ "imul ecx, edx", [](cbuf& c) { x_imul(c, 32, X_RCX, X_RDX); }, "0f af ca" },
	{ "imul r9, rax", [](cbuf& c) { x_imul(c, 64, X_R9, X_RAX); }, "4c 0f af c8" },
	{ "imul eax, ecx, 0x08040201", [](cbuf& c) { x_imul_ri(c, 32, X_RAX, X_RCX, 0x08040201); }, "69 c1 01 02 04 08" },
	{ "imul esi, r12d, -3", [](cbuf& c) { x_imul_ri(c, 32, X_RSI, X_R12, -3); }, "41 6b f4 fd" },
	{ "mul ecx", [](cbuf& c) { x_grp3(c, XG_MUL, 32, X_RCX); }, "f7 e1" },
	{ "imul r11d", [](cbuf& c) { x_grp3(c, XG_IMUL, 32, X_R11); }, "41 f7 eb" },
	{ "div ecx", [](cbuf& c) { x_grp3(c, XG_DIV, 32, X_RCX); }, "f7 f1" },
	{ "idiv r8d", [](cbuf& c) { x_grp3(c, XG_IDIV, 32, X_R8); }, "41 f7 f8" },
	{ "cdq", [](cbuf& c) { x_cdq(c); }, "99" },
	{ "cmovne eax, r10d", [](cbuf& c) { x_cmov(c, XC_NE, 32, X_RAX, X_R10); }, "41 0f 45 c2" },
	{ "cmovl r13, rbx", [](cbuf& c) { x_cmov(c, XC_L, 64, X_R13, X_RBX); }, "4c 0f 4c eb" },
	{ "bsr edx, esi", [](cbuf& c) { x_bsr(c, 32, X_RDX, X_RSI); }, "0f bd d6" },
	{ "bt r9d, 3", [](cbuf& c) { x_bt_i(c, 32, X_R9, 3); }, "41 0f ba e1 03" },
	{ "movsx eax, sil", [](cbuf& c) { x_movsx8(c, X_RAX, X_RSI); }, "40 0f be c6" },
	{ "movsx r8d, al", [](cbuf& c) { x_movsx8(c, X_R8, X_RAX); }, "44 0f be c0" },
	{ "movsx edx, cx", [](cbuf& c) { x_movsx16(c, X_RDX, X_RCX); }, "0f bf d1" },
	{ "movzx ecx, r14w", [](cbuf& c) { x_movzx16(c, X_RCX, X_R14); }, "41 0f b7 ce" },
	{ "movsxd rax, ecx", [](cbuf& c) { x_movsxd(c, X_RAX, X_RCX); }, "48 63 c1" },
	{ "movsxd r10, r10d", [](cbuf& c) { x_movsxd(c, X_R10, X_R10); }, "4d 63 d2" },
	{ "movzx eax, byte ptr [r15 + 0x287]", [](cbuf& c) { x_ld8zx(c, X_RAX, xm_b(X_R15, 0x287)); }, "41 0f b6 87 87 02 00 00" },
	{ "mov byte ptr [r15 + 0x287], sil", [](cbuf& c) { x_st8(c, xm_b(X_R15, 0x287), X_RSI); }, "41 88 b7 87 02 00 00" },
	{ "mov byte ptr [r15 + 0x10], al", [](cbuf& c) { x_st8(c, xm_b(X_R15, 0x10), X_RAX); }, "41 88 47 10" },
	{ "mov byte ptr [r15 - 8], 1", [](cbuf& c) { x_st8_i(c, xm_b(X_R15, -8), 1); }, "41 c6 47 f8 01" },
	{ "setl byte ptr [r15 + 0x284]", [](cbuf& c) { x_setcc_m(c, XC_L, xm_b(X_R15, 0x284)); }, "41 0f 9c 87 84 02 00 00" },
	{ "test edi, 0x7fffffff", [](cbuf& c) { x_test_ri(c, 32, X_RDI, 0x7FFFFFFF); }, "f7 c7 ff ff ff 7f" },
	{ "movsd xmm3, qword ptr [r15 + 0x100]", [](cbuf& c) { x_movsd_ld(c, 3, xm_b(X_R15, 0x100)); }, "f2 41 0f 10 9f 00 01 00 00" },
	{ "movsd qword ptr [rsp + 8], xmm9", [](cbuf& c) { x_movsd_st(c, xm_b(X_RSP, 8), 9); }, "f2 44 0f 11 4c 24 08" },
	{ "movaps xmm1, xmm12", [](cbuf& c) { x_movaps(c, 1, 12); }, "41 0f 28 cc" },
	{ "movzx esi, al", [](cbuf& c) { x_movzx8(c, X_RSI, X_RAX); }, "0f b6 f0" },
	{ "lea eax, [r13 + 4*r12]", [](cbuf& c) { x_lea(c, 32, X_RAX, xm_bi(X_R13, X_R12, 2, 0)); }, "43 8d 44 a5 00" },
	{ "lea ecx, [8*rdx]", [](cbuf& c) { x_lea(c, 32, X_RCX, xm_bi(XR_NONE, X_RDX, 3, 0)); }, "8d 0c d5 00 00 00 00" },
	//branches : relative to the buffer's address (at = 0x1000)
	{ 0, [](cbuf& c) { u32 f = x_jcc32(c, XC_NE); x_nop(c, 2); cb_bind32(c, f); }, "0f 85 02 00 00 00 66 90" },
	{ 0, [](cbuf& c) { x_jcc(c, XC_LE, c.at - 0x10); }, "7e ee" },
	{ 0, [](cbuf& c) { x_jcc(c, XC_G, c.at + 0x400); }, "0f 8f fa 03 00 00" },
	{ 0, [](cbuf& c) { x_call(c, c.at + 0x105); }, "e8 00 01 00 00" },
	{ 0, [](cbuf& c) { x_jmp(c, c.at); }, "e9 fb ff ff ff" },
	{ 0, [](cbuf& c) { u32 f = x_jcc8(c, XC_B); x_nop(c, 3); cb_rel8(c, f, cb_pc(c)); }, "72 03 0f 1f 00" },
	{ 0, [](cbuf& c) { u32 f = x_jmp8(c); cb_rel8(c, f, c.at); }, "eb fe" },
};
#define NCASES (sizeof(ecases) / sizeof(ecases[0]))

static u32 unhex(const char* h, u8* out)
{
	u32 n = 0;
	while (*h)
	{
		if (*h == ' ')
		{
			h++;
			continue;
		}
		out[n++] = (u8)strtoul(h, (char**)&h, 16);
	}
	return n;
}

static void t_known()
{
	u8 buf[64], want[64];
	for (u32 i = 0; i < NCASES; i++)
	{
		cbuf c;
		cb_init(c, buf, sizeof(buf), 0x1000);
		ecases[i].emit(c);
		u32 n = unhex(ecases[i].hex, want);
		bool ok = !c.oflow && c.len == n && memcmp(buf, want, n) == 0;
		if (!ok)
		{
			printf("  enc %s : want %s , got", ecases[i].text ? ecases[i].text : "(branch)", ecases[i].hex);
			for (u32 k = 0; k < c.len && k < sizeof(buf); k++)
				printf(" %02x", buf[k]);
			printf("\n");
		}
		CHECK(ok);
	}
	//rows parse (static_assert'd) , a full buffer flags oflow
	u8 small[3];
	cbuf c;
	cb_init(c, small, sizeof(small), 0);
	x_ld(c, 32, X_RAX, xm_b(X_R15, 0x2fc));
	CHECK(c.oflow && c.len == 7);
}

//the oracle : llvm-mc assembles the texts , its encodings must be the table's
static void t_oracle()
{
#if NGC_JIT_X64
	const char* mc = jit_llvm_mc();
	if (!mc)
	{
		printf("  llvm-mc not found , the oracle check is skipped (the known bytes were checked)\n");
		return;
	}
	char src[64], cmd[256];
	const char* td = getenv("TMPDIR");
	snprintf(src, sizeof(src), "%s/ngc_enc_XXXXXX", td && strlen(td) < 40 ? td : "/tmp");
	int fd = mkstemp(src);
	if (fd < 0)
		return;
	FILE* f = fdopen(fd, "w");
	u32 nt = 0;
	for (u32 i = 0; i < NCASES; i++)
		if (ecases[i].text)
		{
			fprintf(f, "%s\n", ecases[i].text);
			nt++;
		}
	fclose(f);
	snprintf(cmd, sizeof(cmd), "%s -triple=x86_64 -x86-asm-syntax=intel -show-encoding %s 2>&1", mc, src);
	FILE* p = popen(cmd, "r");
	u32 k = 0, seen = 0;
	char line[512];
	while (p && fgets(line, sizeof(line), p))
	{
		const char* e = strstr(line, "encoding: [");
		if (!e)
			continue;
		while (k < NCASES && !ecases[k].text)
			k++;
		if (k >= NCASES)
			break;
		u8 got[32], want[32];
		u32 n = 0;
		for (const char* q = e + 11; *q && *q != ']' && n < sizeof(got);)
		{
			if (q[0] == '0' && q[1] == 'x')
				got[n++] = (u8)strtoul(q, (char**)&q, 16);
			else
				q++;
		}
		u32 m = unhex(ecases[k].hex, want);
		bool ok = n == m && memcmp(got, want, n) == 0;
		if (!ok)
			printf("  oracle : llvm-mc and the table differ for '%s'\n", ecases[k].text);
		CHECK(ok);
		k++;
		seen++;
	}
	if (p)
		pclose(p);
	unlink(src);
	CHECK(seen == nt);
	printf("  oracle : %u encodings checked against llvm-mc\n", seen);
#else
	printf("  not an x86-64 host , the oracle check is skipped (the known bytes were checked)\n");
#endif
}

//the row tables of the module (ops_x64.def) : every x64 row is HT_X64 , fixed registers are in kX64's classes
static void t_rows()
{
	for (u32 op = OP_H_FIRST; op < OP_COUNT; op++)
	{
		const hop_info& h = hopi(op);
		if (h.tgt != HT_X64)
			continue;
		CHECK(strncmp(op_name(op), "x64_", 4) == 0);
		CHECK(h.maxsz > 0);
		for (u32 k = 0; k < 3; k++)
			if (h.a[k].k == HK_FIX)
				CHECK(h.a[k].cls < kX64.ncls && h.a[k].reg < kX64.cls[h.a[k].cls].nregs);
	}
}

//---- select + emit against the interpreter (the differential fuzz w/ the jit run , jit_fuzz.h) ----
//edge values in the registers : the divide guards , 6 bit shift counts , carries , the overflow / sign cases
static void tw_edge(u32 gop, u32* w, u32 it)
{
	static const u32 edge[] = { 0, 1, 2, 31, 32, 33, 63, 64, 0x7FFFFFFF, 0x80000000, 0x80000001, 0xFFFFFFFF, 0xFFFFFFFE, 0xFFFF, 0x8000, 0xFF, 0x80 };
	gc_context* c = gc_ctx();
	const gisa::op_desc& d = gisa::desc(gop);
	bool mem = (d.flags & (gisa::F_LOAD | gisa::F_STORE | gisa::F_CACHE)) || d.mem;
	u32 n = mem ? 0 : fz_rnd() % 6;
	for (u32 i = 0; i < n; i++)
	{
		//r0-r26 (r27-r31 are the memory bases / index)
		u32 r = fz_rnd() % 27;
		c->gpr[r] = edge[fz_rnd() % (sizeof(edge) / 4)];
	}
	//rD = rA = rB aliasing now and then (fields 21 , 16 , 11 ; loads / stores keep their bases)
	if (!mem && (fz_rnd() & 3) == 0)
	{
		u32 x = *w, k = (x >> 21) & 31;
		if (fz_rnd() & 1)
			x = (x & ~(31u << 16)) | (k << 16);
		else
			x = (x & ~(31u << 11)) | (k << 11);
		if (gisa::decode(x) == gop)
			*w = x;
	}
	if (fz_rnd() & 1)
		c->xer.ca = fz_rnd() & 1;
	if ((fz_rnd() & 7) == 0)
		c->xer.so = 1;
}

static bool want_all(u32 gop)
{
	return fz_safe(gop);
}

static void t_fuzz()
{
	//translated x86-64 code : the x64 host only
	if (jit_host().hd != &kX64)
	{
		printf("  not the x64 host , the jit fuzz is skipped\n");
		return;
	}
	bool mine = !rt_ready();
	if (mine && !rt_init())
	{
		printf("  no runtime here , the jit fuzz is skipped\n");
		return;
	}
	fz_cfg c;
	fz_default(c);
	c.nprof = 1;
	c.prof[0] = &kIrint;
	c.jit = true;
	c.verbose = 0;
	c.tweak = tw_edge;
	c.iters = 60;
	u64 r0 = fz_jit_runs, s0 = fz_jit_skips;
	u32 bad = fz_ops(want_all, c);
	CHECK(bad == 0);
	//integer sequences (carry chains , cr0 , so across insns) w/ memory between
	using namespace gisa;
	static const u32 ops[] = { GOP_addi, GOP_addis, GOP_mulli, GOP_addic, GOP_addic_dot, GOP_subfic, GOP_ori, GOP_xoris, GOP_andi_dot, GOP_cmp, GOP_cmpi, GOP_cmpl, GOP_cmpli, GOP_addx, GOP_subfx, GOP_addcx, GOP_subfcx, GOP_addex, GOP_addzex, GOP_addmex, GOP_subfex, GOP_subfzex, GOP_subfmex, GOP_negx, GOP_mullwx, GOP_mulhwx, GOP_mulhwux, GOP_divwx, GOP_divwux, GOP_andx, GOP_orx, GOP_xorx, GOP_andcx, GOP_orcx, GOP_nandx, GOP_norx, GOP_eqvx, GOP_slwx, GOP_srwx, GOP_srawx, GOP_srawix, GOP_cntlzwx, GOP_extsbx, GOP_extshx, GOP_rlwinmx, GOP_rlwnmx, GOP_rlwimix, GOP_crand, GOP_cror, GOP_crxor, GOP_crnand, GOP_crnor, GOP_creqv, GOP_crandc, GOP_crorc, GOP_mcrf, GOP_mfcr, GOP_mtcrf, GOP_mcrxr, GOP_lwz, GOP_stw, GOP_lbzu, GOP_sth, GOP_lha, GOP_stbu };
	c.iters = 120;
	for (u32 len = 2; len <= 32; len *= 2)
		bad += fz_seq(ops, sizeof(ops) / 4, len, c);
	CHECK(bad == 0);
	static const u32 ch[] = { GOP_addcx, GOP_addex, GOP_addzex, GOP_addmex, GOP_subfcx, GOP_subfex, GOP_subfzex, GOP_subfmex, GOP_addic, GOP_subfic, GOP_srawix, GOP_cmpl, GOP_cmp };
	CHECK(fz_seq(ch, sizeof(ch) / 4, 16, c) == 0);
	u64 runs = fz_jit_runs - r0, skips = fz_jit_skips - s0;
	printf("  fuzz : %llu jit runs , %llu skipped\n", (unsigned long long)runs, (unsigned long long)skips);
	printf("  x64 : %llu M nodes selected , %llu evcalls , %llu fused , %llu lea pairs , %llu blocks , %llu body bytes\n", (unsigned long long)x64_st.sel_nodes, (unsigned long long)x64_st.evcalls, (unsigned long long)x64_st.fused, (unsigned long long)x64_st.peep, (unsigned long long)x64_st.blocks, (unsigned long long)x64_st.bytes);
	//every region compiles (a validator / select refusal is a failure , not lost coverage)
	CHECK(runs > 0 && skips == 0);
	if (mine)
		rt_term();
}

static int t_x64()
{
	fails = 0;
	t_known();
	t_oracle();
	t_rows();
	t_fuzz();
	return fails;
}
UNIT_TEST(jit_x64, t_x64);
