//clipper-load : loads a clipper-rtl-lite rbf into the DE10-Nano's FPGA from the HPS's Linux (docs/fpga/BOARD.md 9.3),
//through the FPGA manager's registers on /dev/mem, w/o the MiSTer main program (stop it first: it owns the FPGA
//otherwise). In order:
//  1. the core held in reset (FPGA manager gpo bits 31:30 = 01: crl_de10's handshake; the F2SDRAM terminator ends
//     any burst), 10 ms;
//  2. the bridges into reset (rstmgr brgmodrst), hidden (l3 remap), the FPGA-to-SDRAM ports' resets held (sdr
//     fpgaportrst);
//  3. the FPGA manager: HPS drives the configuration, the width and clock ratio for the board's MSEL, nCONFIG pulled
//     (reset phase), released (configuration phase), the rbf written to the data port, CONF_DONE awaited, DCLKs for
//     the initialization, user mode awaited, the pins handed back;
//  4. the bridges out of reset and visible (l3 remap), the FPGA-to-SDRAM ports out of reset (sdr fpgaportrst);
//  5. the core released (gpo 00, then 10).
//Register addresses and fields from the Cyclone V HPS technical reference manual (fpgamgr, rstmgr, l3regs, sdr).
//  make -C fpga/board/de10nano   (static; the MiSTer toolchain from ~/toolchains or /opt if present, else arm-linux-gnueabihf-)
//  clipper-load clipper.rbf     (as root)
//  clipper-load --reset         (only steps 1 and 5: crl_core and the board's logic reset, the bitstream kept)
//  clipper-load --post          (no programming: the FPGA-to-SDRAM ports out of reset when they are not, then
//                                CLIPPER_ID and BOARD_REV read through the lightweight bridge; exit 0 only on NGX1:
//                                the launcher's check after the load, mister/)
//  clipper-load --check f.rbf   (no /dev/mem: the file read and its payload told, as a load would take it)
//Any rbf, MiSTer's menu.rbf too (the launcher's way back): a file that starts "MiSTer" has a 16 byte header, the
//bitstream's byte count at 12 (little endian), the bitstream after it.
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#define FPGAMGR 0xFF706000u//stat 0x00, ctrl 0x04, dclkcnt 0x08, dclkstat 0x0C, gpo 0x10, gpi 0x14; mon at 0x800
#define FPGAMGR_DATA 0xFFB90000u
#define RSTMGR 0xFFD05000u//brgmodrst 0x1C
#define L3REGS 0xFF800000u//remap 0x00
#define SDR 0xFFC25000u//fpgaportrst 0x080
#define LWBRIDGE 0xFF200000u//crl_core 0x000 , crl_board 0x100 (clipper_regs.h)
#define LW_ID 0x000u
#define LW_BOARD_REV 0x11Cu
#define ID_NGX1 0x4E475831u

#define ST_MODE(s) ((s) & 7u)
#define ST_MSEL(s) (((s) >> 3) & 0x1Fu)
#define M_RESET 1u
#define M_CFG 2u
#define M_USER 4u
#define C_EN (1u << 0)
#define C_NCONFIGPULL (1u << 2)
#define C_CDRATIO(x) ((x) << 6)
#define C_AXICFGEN (1u << 8)
#define C_CFGWDTH32 (1u << 9)
#define MON_EOI 0x84Cu
#define MON_EXT 0x850u//bit 0 nSTATUS, bit 1 CONF_DONE, bit 2 INIT_DONE

static volatile uint32_t* map(int fd, uint32_t pa)
{
	void* p = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, pa);
	if (p == MAP_FAILED)
	{
		perror("clipper-load: mmap");
		exit(1);
	}
	return (volatile uint32_t*)p;
}
static void ms(int n)
{
	struct timespec t = { n / 1000, (n % 1000) * 1000000L };
	nanosleep(&t, 0);
}
//polls until (*r & mask) == want, up to n ms
static int wait_for(volatile uint32_t* r, uint32_t mask, uint32_t want, int n)
{
	for (int i = 0; i < n * 10; i++)
	{
		if ((*r & mask) == want)
			return 0;
		usleep(100);
	}
	return -1;
}

//the core's reset through the handshake: 01 asserts, 00 -> 10 releases
static void core_reset(volatile uint32_t* fm, int on)
{
	uint32_t g = fm[0x10 / 4] & 0x3FFFFFFFu;
	if (on)
		fm[0x10 / 4] = g | 0x40000000u;
	else
	{
		fm[0x10 / 4] = g;
		ms(1);
		fm[0x10 / 4] = g | 0x80000000u;
	}
}

static void on_bus(int sig)
{
	(void)sig;
	static const char m[] = "clipper-load: bus error on the lightweight bridge: no core behind it\n";
	ssize_t r = write(2, m, sizeof(m) - 1);
	(void)r;
	_exit(1);
}

//--post : after a load (this one's, or another loader's that releases the bridges and the core): step 4's
//FPGA-to-SDRAM ports when they are still in reset, then the core asked who it is
static int post(int fd, volatile uint32_t* fm)
{
	volatile uint32_t* rm = map(fd, RSTMGR);
	volatile uint32_t* sdr = map(fd, SDR);
	if (ST_MODE(fm[0]) != M_USER)
	{
		fprintf(stderr, "clipper-load: the fpga is not in user mode (stat 0x%08x): no bitstream loaded\n", fm[0]);
		return 1;
	}
	//brgmodrst bit 1 : lwhps2fpga ; a read through a bridge in reset never completes
	if (rm[0x1C / 4] & 2u)
	{
		fprintf(stderr, "clipper-load: the lightweight bridge is in reset (brgmodrst 0x%x)\n", rm[0x1C / 4]);
		return 1;
	}
	uint32_t pr = sdr[0x80 / 4];
	if ((pr & 0x3FFFu) != 0x3FFFu)
	{
		sdr[0x80 / 4] = 0x3FFF;
		printf("clipper-load: fpga2sdram ports out of reset (fpgaportrst 0x%x -> 0x3fff)\n", pr);
	}
	signal(SIGBUS, on_bus);
	volatile uint32_t* lw = map(fd, LWBRIDGE);
	uint32_t id = lw[LW_ID / 4], rev = lw[LW_BOARD_REV / 4];
	char s[5];
	for (int i = 0; i < 4; i++)
	{
		char c = (char)(id >> (24 - 8 * i));
		s[i] = c >= 0x20 && c < 0x7F ? c : '.';
	}
	s[4] = 0;
	printf("clipper-load: CLIPPER_ID 0x%08x (%s), BOARD_REV 0x%x\n", id, s, rev);
	if (id != ID_NGX1)
	{
		fprintf(stderr, "clipper-load: not a clipper-rtl-lite core (want 0x%08x NGX1)\n", ID_NGX1);
		return 1;
	}
	return 0;
}

//the file, its payload at *off, *n bytes (a MiSTer header skipped); 0 when it can't be read or isn't sane
static uint8_t* read_rbf(const char* fn, long* off, long* n)
{
	FILE* f = fopen(fn, "rb");
	if (!f)
	{
		perror("clipper-load: rbf");
		return 0;
	}
	fseek(f, 0, SEEK_END);
	long sz = ftell(f);
	fseek(f, 0, SEEK_SET);
	//zero padded to the next word, the data port takes words
	uint8_t* b = sz > 0 ? calloc((size_t)(sz + 3) / 4 + 1, 4) : 0;
	if (!b || fread(b, 1, (size_t)sz, f) != (size_t)sz)
	{
		fprintf(stderr, "clipper-load: cannot read %s\n", fn);
		fclose(f);
		free(b);
		return 0;
	}
	fclose(f);
	*off = 0;
	*n = sz;
	if (sz >= 16 && !memcmp(b, "MiSTer", 6))
	{
		uint32_t m = b[12] | (uint32_t)b[13] << 8 | (uint32_t)b[14] << 16 | (uint32_t)b[15] << 24;
		if (!m || m > (uint32_t)(sz - 16))
		{
			fprintf(stderr, "clipper-load: %s: MiSTer header w/ %u bytes, the file has %ld after it\n", fn, m, sz - 16);
			free(b);
			return 0;
		}
		*off = 16;
		*n = m;
		//the bytes after the payload (the header's count short of the file) are not sent
		memset(b + 16 + m, 0, (size_t)(sz - 16 - m));
	}
	return b;
}

int main(int argc, char** argv)
{
	if (argc == 3 && !strcmp(argv[1], "--check"))
	{
		long off, n;
		uint8_t* b = read_rbf(argv[2], &off, &n);
		if (!b)
			return 1;
		printf("clipper-load: %s: %ld bytes at %ld%s\n", argv[2], n, off, off ? " (MiSTer header)" : "");
		free(b);
		return 0;
	}
	if (argc != 2)
	{
		fprintf(stderr, "usage: clipper-load file.rbf | --reset | --post | --check file.rbf\n");
		return 2;
	}
	int fd = open("/dev/mem", O_RDWR | O_SYNC);
	if (fd < 0)
	{
		perror("clipper-load: /dev/mem");
		return 1;
	}
	volatile uint32_t* fm = map(fd, FPGAMGR);
	if (!strcmp(argv[1], "--reset"))
	{
		core_reset(fm, 1);
		ms(10);
		core_reset(fm, 0);
		printf("clipper-load: core reset\n");
		return 0;
	}
	if (!strcmp(argv[1], "--post"))
		return post(fd, fm);
	long off, n;
	uint8_t* buf = read_rbf(argv[1], &off, &n);
	if (!buf)
		return 1;
	//16 byte aligned (calloc), the payload at 0 or 16: words
	const uint32_t* rbf = (const uint32_t*)(buf + off);
	volatile uint32_t* fd_data = map(fd, FPGAMGR_DATA);
	volatile uint32_t* rm = map(fd, RSTMGR);
	volatile uint32_t* l3 = map(fd, L3REGS);
	volatile uint32_t* sdr = map(fd, SDR);

	uint32_t st = fm[0];
	uint32_t msel = ST_MSEL(st);
	printf("clipper-load: %s, %ld bytes, msel %u, mode %u\n", argv[1], n, msel, ST_MODE(st));
	//msel: bit 3 the 32-bit width; bits 0-1: 0 plain (x1), 1 AES (x2 / x4), 2 AES or compressed (x4 / x8)
	uint32_t w32 = (msel & 8u) != 0, cd;
	switch (msel & 3u)
	{
	case 0:
		cd = 0;
		break;
	case 1:
		cd = w32 ? 2 : 1;
		break;
	case 2:
		cd = w32 ? 3 : 2;
		break;
	default:
		fprintf(stderr, "clipper-load: msel %u is not a passive parallel mode\n", msel);
		return 1;
	}

	//1, 2: the core, then the bridges into reset
	if (ST_MODE(st) == M_USER)
	{
		core_reset(fm, 1);
		ms(10);
	}
	rm[0x1C / 4] = 7;
	l3[0] = 1;
	sdr[0x80 / 4] = 0;

	//3: configuration
	uint32_t c = C_EN | C_CDRATIO(cd) | (w32 ? C_CFGWDTH32 : 0);
	fm[1] = c;
	fm[1] = c | C_NCONFIGPULL;
	if (wait_for(fm, 7, M_RESET, 1000))
	{
		fprintf(stderr, "clipper-load: no reset phase (stat 0x%08x)\n", fm[0]);
		return 1;
	}
	fm[1] = c;
	if (wait_for(fm, 7, M_CFG, 1000))
	{
		fprintf(stderr, "clipper-load: no configuration phase (stat 0x%08x)\n", fm[0]);
		return 1;
	}
	fm[MON_EOI / 4] = 0xFFF;
	fm[1] = c | C_AXICFGEN;
	for (long i = 0; i < (n + 3) / 4; i++)
		*fd_data = rbf[i];
	if (wait_for(fm + MON_EXT / 4, 3, 3, 1000))
	{
		fprintf(stderr, "clipper-load: no CONF_DONE (mon 0x%08x): not an rbf for this device / msel?\n", fm[MON_EXT / 4]);
		fm[1] = c & ~C_EN;
		return 1;
	}
	fm[1] = c;
	fm[0x0C / 4] = 1;//dcntdone cleared
	fm[0x08 / 4] = 4;
	wait_for(fm + 0x0C / 4, 1, 1, 100);
	if (wait_for(fm, 7, M_USER, 1000))
	{
		fprintf(stderr, "clipper-load: not in user mode (stat 0x%08x)\n", fm[0]);
		fm[1] = c & ~C_EN;
		return 1;
	}
	fm[1] = c & ~(C_EN | C_AXICFGEN);

	//4: the bridges (lightweight, HPS-to-FPGA, FPGA-to-HPS) and the FPGA-to-SDRAM ports
	rm[0x1C / 4] = 0;
	l3[0] = 0x19;//mpuzero, hps2fpga and lwhps2fpga visible
	sdr[0x80 / 4] = 0x3FFF;
	//5: the core
	core_reset(fm, 0);
	printf("clipper-load: user mode; bridges and fpga2sdram ports out of reset, core released\n");
	free(buf);
	return 0;
}
