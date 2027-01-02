// nullGC.cpp : Defines the entry point for the console application.
//
#include "types.h"
#include "gc/gc.h"
#include "gc/mem/gmem.h"
#include "gc/gx/meas/gx_rec.h"
#if NGC_GX_REC && defined(__linux__)
#include "gc/gx/meas/gx_ideal.h"
#include "gc/gx/clipper/clipper.h"
#include "gc/host/fpga_irq.h"
#define GX_IDEAL
#endif
#include "gc/gx/meas/gx_count.h"
#include "gc/gc_config.h"
#include "gc/host/video_out.h"
#include "gc/host/shot.h"
#include "gc/host/fpga_irq.h"
#include "gc/host/time_rec.h"
#include "gc/mmio.h"
#include "gc/mem/mem.h"
#include "gc/bootrom/boot.h"
#include "gc/gx/backend.h"
#include "gc/gx/clipper/crl_enc.h"
#include "gc/gx/xf/xf.h"
#include "gc/gx/xf/xk.h"
#include "gc/pe/pe.h"
#include "platform/plat.h"
#include "platform/plat_a9_timer.h"
#include "platform/plat_pin.h"
#include "gc/host/pad_evdev.h"
#include "gc/jit/idle.h"
#include "gc/jit/rt.h"
#include "gc/jit/cpu_jit.h"
#include "gc/jit/pass.h"
#include "gc/jit/jit.h"
#if NGC_AOT_RUN
#include "gc/aot/aot_file.h"
#include "gc/aot/aot_run.h"
#endif
#if NGC_AOT
#include "gc/aot/aot.h"
extern const char* int_pc_counts;//gekko_int.cpp
#endif
#ifndef __PSL1GHT__
#include <signal.h>
#endif
#ifdef NGC_FRONTEND_SDL
#include "frontend/sdl/sdl_frontend.h"
#endif

//hw-tests result block , see hw-tests/test.h
#define T_RESULT	0x80002000
#define T_MAGIC		0x4E474354
#define T_LOG_MAX	64

#ifndef __PSL1GHT__
//SIGINT / SIGTERM / SIGHUP : before the cpu is reset only noted , gc_stop once it can be (then the run ends at
//once , the backend's term and the launcher's restore as usual)
static volatile sig_atomic_t sig_seen, sig_live;
static void on_sig(int)
{
	sig_seen = 1;
	if (sig_live)
		gc_stop();//a store to cpu_running , signal safe
}
#endif

static int hdmi_mode_arg(const char* s)
{
	static const char* const n[] = { "1080p", "480p", "576p", "guest", "480i", "576i", "guest15" };//HDMI_*
	for (int i = 0; i < 7; i++)
		if (!strcmp(s, n[i]))
			return i;
	return -1;
}

#ifdef GX_IDEAL
static void* ideal_open()
{
	static gx_ideal io;
	io.done = [] { fpga_irq_raise(FPGA_IRQ_GX); };
	io.ver = gc_cfg.clipper_strips ? GV_VERSION_RECS : GV_VERSION_COMPACT;
	return io.open() ? &io : 0;
}
#endif

static void usage()
{
	printf("usage: nullGC [options] [file.dol]\n");
	printf("  --headless          no window (nullGC_headless always)\n");
	printf("  --max-cycles N      stop after N cpu cycles\n");
	printf("  --test              stop on 'b .' , print the hw-tests result block , exit 0 pass / 1 fail / 2 no result\n");
	printf("  --known-fail ids    with --test , these failing check ids (and only these) still count as a pass\n");
	printf("  --halt-on-invalid   log + stop on an invalid/unimplemented opcode instead of a program exception , exit 4 (--test does this)\n");
	printf("  --cpu-exact-events  deliver events/interrupts after any instruction , not only between guest blocks\n");
	printf("  --idle-skip off|normal|aggressive  irint / jit : an idle loop (loads , compares , a branch back) skips to the\n");
	printf("                      next event (normal , the default) ; aggressive also jumps 1000 cycles a time\n");
	printf("                      dependent iteration (vi position polls ..) , not interpreter exact\n");
	printf("  --smc none|flush|full  jit : when a block checks that its guest code didn't change : never (icbi and disc\n");
	printf("                      loads still drop the blocks they change) , after an icache flash invalidate (default , as\n");
	printf("                      the hw) , at every entry (default w/ --test)\n");
	printf("  --jit-regions on|off  jit on 32 bit arm : hot code as regions of several blocks w/ guest registers kept in host ones\n");
	printf("  --cycle-checks reduced|full  regions : look for events where they are entered and at loops , or at every block (default reduced)\n");
	printf("  --jit-irq-regs keep|drop  regions : registers the code writes again before it reads them , right when an interrupt comes or not (default drop)\n");
	printf("  --jit-alias-guard on|off  regions : loaded values stay over stores to other places , checked once on entry (default off)\n");
	printf("  --fp fast|safe|exact  jit , irint : the cpu's floating point . fast , safe : the host's plain ops ; fast (default on\n");
	printf("                      32 bit arm) : quicker ones too that may give another nan , sign of a zero or last bit . exact :\n");
	printf("                      the hw's results and flags to the bit (default elsewhere , w/ --test and lockstep)\n");
	printf("                      --aot-build , --analyze : what the code is for (default fast)\n");
	printf("  --disc-speed N      the disc drive N times faster than the real one (1 , default , .. 1000)\n");
	printf("  --speed-log S       a speed line every S seconds : guest speed , fields / frames a second , idle skipped ; the threads' waits\n");
	printf("  --cpu name          cpu core : interp (default) , irint (regions lifted to nir , ir interpreted) ,\n");
	printf("                      jit (x86-64 and armv7 (A32) hosts)\n");
	printf("  --jit-lockstep      --cpu jit , every block checked against the interpreter (stops at a divergence , exit 3)\n");
	printf("  --trace-mmio        print every hw register access\n");
	printf("  --frames N          stop after N vi fields\n");
	printf("  --dump-frame N f    write vi field N (0 based) to f as a ppm\n");
	printf("  --screenshot-dir d  Print Screen (F12 too in the window , a pad's ButtonScreenshot) saves the picture there as a png\n");
	printf("  --frame-crc         print a crc32 of every presented vi field\n");
	printf("  --unthrottled       no realtime pacing in the window\n");
	printf("  --throttle          realtime pacing without a window too\n");
	printf("  --time-rec m        guest time : video (default , the cycles executed) or audio (follows the real time , however\n");
	printf("                      slow the host : the sound keeps its speed , frames are dropped ; no window or --throttle pacing)\n");
	printf("  --fps-target n      --time-rec video : auto (default) or 60 , 50 , 30 , 25 : the first draw done / token interrupt\n");
	printf("                      of a frame no earlier than that rate has it (neither is for --test , --frame-crc , lockstep , tapes)\n");
	printf("  --pads N            standard controllers on ports 1..N (default 1)\n");
	printf("  --input file        scripted pad input (see gc/host/pad_in.h)\n");
	printf("  --pad-map file      evdev pads , the map (see gc/host/pad_evdev.h) , connects ports 1..the highest it maps\n");
	printf("  --pad-evdev devs    evdev devices , paths joined by ',' , auto (every one the map names , default) or none\n");
	printf("  --usbgecko          usb gecko in memory card slot b\n");
	printf("  --rtc SECONDS       rtc at reset , seconds since 2000-01-01 (default : host time)\n");
	printf("  --sram file         load/save the sram there\n");
	printf("  --ipl-font-off      no ipl rom fonts (the whole rom reads 0)\n");
	printf("  --wii-fifo          pi/cp fifo regs w/ the wii's widths (29 bit , wrap flag bit 29) , default 26 / bit 26\n");
	printf("  --gx-inline         run the gx fifo consumer on the cpu thread (deterministic)\n");
	printf("  --gx-sync m         threaded gx : relaxed (interrupt checks don't wait for the gx thread ; the default on 32 bit\n");
	printf("                      arm , not w/ --frame-crc) or strict (deterministic , the default elsewhere)\n");
	printf("  --gx-wait           w/ --gx-sync relaxed : its interrupt checks wait for the gx thread all the same (deterministic)\n");
	printf("  --pin on|off        A32 w/ 2 cpus , threaded gx : the cpu thread stays on cpu 1 , the gx thread on 0 (default on)\n");
	printf("  --gx-spin US        threaded gx : spin up to US us (<= 10000) before sleeping on a handoff (default : auto ; A32 never sleeps)\n");
	printf("  --pe-finish-delay N cycles from a draw done the cpu syncs w/ to the pe finish (default %u , 0 none ; not w/ --fpga-irq async)\n", PE_FINISH_DELAY);
	printf("  --gx-backend name   gx backend : sw (default) , null , nodraw (null , vertices skipped) , clipper , webgpu , sw+webgpu (compare , webgpu builds)\n");
	printf("  --gx-compare m      sw+webgpu : compare the efbs after every draw/op/sync (every) or sync (sync , default)\n");
	printf("  --gx-compare-dump p sw+webgpu : dump both efbs as p_sw.ppm , p_webgpu.ppm (+ _z) on the first mismatch\n");
	printf("  --gx-trace file     sw backend : write the render trace there (docs/fpga/TRACE.md)\n");
	printf("  --gx-trace-frames s:n  trace only after s xfb copies , n of them (0 : to the end)\n");
	printf("  --gx-golden file    sw backend : write fpga golden vectors there (docs/fpga/GOLDEN.md)\n");
	printf("  --gx-golden-frames s:n  golden vectors after s xfb copies , n of them (0 : to the end)\n");
	printf("  --gx-verts v        compact prims : fast (default , neon) , single (each draw alone) or old (one vertex at a time)\n");
	printf("  --gx-kernels v      w/ --gx-verts fast , 32 bit arm : on (default there) : code for each type of vertex , made while\n");
	printf("                      the threads wait , drawn the other way until then (what was made is in the log at the end) , or\n");
	printf("                      off ; tests : sync (the draw waits for it)\n");
	printf("  --gx-prims f        the prims of --gx-golden and --clipper-io tape: : records (default) , compact (the core's\n");
	printf("                      setup unit , COMMANDS.md 5.4) or strips (records of up to 8 triangles , 5.4.2) ; w/ a core its\n");
	printf("                      VERSION says which\n");
	printf("  --gx-profile file   gx workload profile + fpga cache models , report there (gx/prof/prf.h , implies --gx-inline)\n");
	printf("  --gx-profile-from F --gx-profile-to G  profile vi fields F..G (G 0 : to the end)\n");
#if NGC_GX_REC
	printf("  --gx-rec file       clipper backend : record what the gx thread does there (gx/meas/gx_rec.h , gxreplay runs it)\n");
	printf("  --gx-rec-frames s:n  after s xfb copies , n of them (default 0:30)\n");
	printf("  --gx-rec-go file    the file that starts a recording when it appears , in it 'n [file]' (default /tmp/gxrec.go)\n");
	printf("  --gx-rec-max mb     a recording ends before it gets bigger (default 120 , less when there's no room)\n");
#ifdef GX_IDEAL
	printf("  --gx-ideal          --clipper-io sim w/ a core that is through w/ everything at once , w/o a board (gx/meas/gx_ideal.h)\n");
#endif
#endif
#if NGC_GX_COUNT
	printf("  --gx-count file     vertex reuse , draws , what changes between them (gx/meas/gx_count.h) , the report there (- : here)\n");
#endif
	printf("  --xf-fast           transform/lighting in plain f32 (faster , not the hw's bits ; the default on 32 bit arm)\n");
	printf("  --xf-exact          transform/lighting w/ the hw's bits (the default elsewhere)\n");
	printf("  --gx-sw-generic     sw backend : no fast paths (the same bits , slower , to check them)\n");
	printf("  --gx-sw-threads n   sw backend : raster threads (deferred , tile parallel , the same bits) , 1 serial ,\n");
	printf("                      default the host cpus left after the cpu (and gx) thread , at most 8\n");
	printf("  --clipper-io io     --gx-backend clipper (clipper-rtl-lite , the de10-nano's fpga) : hw (/dev/mem , the default\n");
#ifdef NGC_CLIPPER_SIM
	printf("                      on arm) , sim (the verilated core) , tape:file (the commands as a golden vector file)\n");
#else
	printf("                      on arm) , tape:file (the commands as a golden vector file)\n");
#endif
	printf("  --clipper-mhz f     the core's clock in MHz for the board's timeouts (default : the board's CLK_KHZ\n");
	printf("                      of the clock running , else 75)\n");
	printf("  --clipper-mem m     guest ram : window (in the core's ddr3 , mem_wc.ko's cached + write combining views ,\n");
	printf("                      the default on hw when it's loaded) or mirror (uploads , read backs ; the default else)\n");
	printf("  --clipper-strips s  auto (default) : the core's VERSION says which prims it takes , one that says 2\n");
	printf("                      is asked at the start (the first trial bitstreams take strip and list records) . on : a core\n");
	printf("                      w/o those isn't started\n");
	printf("  --clipper-clock c   base (default) or oc : the core clock (oc : the overclock , not timing closed)\n");
	printf("  --hdmi-mode m       the board's HDMI out : 1080p (default) , 480p (59.94 Hz) , 576p (50 Hz) , a line a line , or guest :\n");
	printf("                      480p or 576p at the rate of the game's own video , line for line (a bitstream that has\n");
	printf("                      them , else 1080p and a line that says so) . 15 kHz , for an HDMI to VGA adapter and a CRT TV or\n");
	printf("                      monitor : 480i , 576i , or guest15 : the game's own 480i , 240p , 576i or 288p (a bitstream w/o\n");
	printf("                      them : it doesn't start . no other rate till it's unloaded)\n");
	printf("  --interlaced m      guest15's interlaced games : native (default , 480i / 576i) or progressive (480p / 576p , 31 kHz :\n");
	printf("                      only for a monitor that takes both , it can damage a 15 kHz one)\n");
	printf("  --hdmi-sync m       15 kHz : separate (default) or composite (csync on the hsync pin)\n");
	printf("  --av-lock m         on (default) or off : w/ --time-rec audio or --throttle , where the game's field rate is the output's (guest ,\n");
	printf("                      guest15 , 480p w/ an ntsc game ..) : the output's lines a pixel longer or shorter for a frame when it\n");
	printf("                      drifts , so each field is shown once (a bitstream w/ the sound counter , its clock is the game's either way)\n");
	printf("  --fpga-irq m        gx and dsp completion : async (the fpga's interrupts , mem_wc.ko ; the default on the board\n");
	printf("                      w/ a relaxed gx thread) or sync (waited for , polled ; always w/ --test , --frame-crc ,\n");
	printf("                      --jit-lockstep , --gx-inline , --gx-sync strict)\n");
	printf("  --scanlines m       the clipper VI , interlaced modes : off (default) or fields (each field's lines on their own\n");
	printf("                      places , the other field's black)\n");
	printf("  --deinterlace m     the clipper VI , w/o --scanlines fields : auto (default , 480i as 480p , 576i as 576p when both fields are in\n");
	printf("                      one frame buffer) or off (field after field)\n");
	printf("  --stats-band        the clipper VI's stats band above the picture (speed , fields / s , copies / s ,\n");
	printf("                      core busy , max wait , max core frame , clock , cpu)\n");
	printf("  --disc image        gcm disc image , boots it when no dol is given\n");
	printf("  --dsp core          audio dsp : hle (default , answers for the ucodes , no sound) , lle (runs them , slow) ,\n");
	printf("                      fpga (the one in clipper's bitstream runs them : --gx-backend clipper in its window\n");
	printf("                      mode , both rom images ; hle when something is missing)\n");
	printf("  --dsp-sync m        --dsp fpga : loose (default) , the game's time may be up to 2.5 ms ahead of the dsp , its answers come\n");
	printf("                      when they come ; or strict , never ahead : the game waits (always w/ --test , --frame-crc ,\n");
	printf("                      --jit-lockstep)\n");
	printf("  --dsp-rom file      lle , fpga : an instruction rom image of yours (8192 bytes) , lle : else our own boot loader ,\n");
	printf("                      the rom's routines do nothing then (some games are silent)\n");
	printf("  --dsp-coef file     lle , fpga : a coefficient rom image of yours (4096 bytes) , lle : else its reads give 0 (some\n");
	printf("                      games are silent)\n");
	printf("  --dsp-stats         lle : what ran , at the end ; fpga : its memory port's counters every 4 s too\n");
	printf("  --dsp-trace file    lle : every instruction w/ the registers (large)\n");
	printf("  --dsp-dump prefix   lle : writes the images loaded into iram\n");
	printf("  --wav file          write the audio output there\n");
	printf("  --audio-stretch m   on (default) or off : the sound played is as slow as the guest is (1/5 at least) , the pitch\n");
	printf("                      stays , w/o a speed limit as fast too (3 times at most) ; off : gaps , or what is too much\n");
	printf("                      dropped (always w/ the deterministic modes ; --wav is never stretched)\n");
#if NGC_AOT_RUN
	printf("  --aot m             on : the cpu runs the program's aot file (docs/dynarec/AOT-FILE.md) , w/o one that fits nullGC doesn't\n");
	printf("                      start (exit 3) ; off (default) : the jit alone , nothing of the cpu's is taken from a file\n");
	printf("  --aot-kernels m     on (default) : the vertex kernels of the program's aot file are used , --aot on or off (off : if there is\n");
	printf("                      a file that fits , nothing else of it) ; off : all of them are made while it runs . 32 bit arm , w/ --gx-kernels\n");
	printf("  --aot-cache dir     where the files are (default : aotcache/ beside the program) , looked for beside the program first\n");
	printf("  --aot-version       the version of the code generator and the options its code is for\n");
	printf("  --aot-side-room KB  room for side entries (where interrupted code goes on) , each is loaded when somebody goes there first\n");
	printf("                      (default : for all of them , as far as the jit can spare it) . no more : the end , exit 3\n");
	printf("  --aot-check         the code is compared w/ the file again when it is in its place : each word , where each relocated one leads\n");
	printf("  --aot-count file    counts each way round the dispatcher by place , and the accesses that weren't ram , as lines for\n");
	printf("                      --aot-config ; to file (docs/dynarec/AOT.md , tools/aot_weigh.py) . slower\n");
	printf("  --aot-fp-on         aot code takes float as on while msr[fp] is off . for measuring only : a system that switches the float\n");
	printf("                      registers when a thread uses them first goes wrong\n");
#endif
#if NGC_AOT
	printf("  --aot-build dir     no emulation : the program's aot file for the MiSTer into dir , for a run w/ the same --fp , --gx-sync\n");
	printf("  --aot-keep-going    --aot-build : what is refused is left to the jit , exit 1\n");
	printf("  --aot-progress      --aot-build : a line a second for a program to read , aot-progress: PERCENT SECONDS REST STAGE ; stopped\n");
	printf("                      by a signal it leaves nothing behind (docs/dynarec/AOT-FILE.md 8.1)\n");
	printf("  --analyze out       no emulation : the executable's functions as ir for the MiSTer to out , headers and totals to out.sum\n                      (docs/dynarec/AOT.md ; tools/aot_diff.py compares two .sum)\n");
	printf("  --aot-config file   --analyze , --aot-build : assumptions , names , constants , targets (docs/dynarec/AOT.md)\n");
	printf("  --aot-crossings file --analyze : what --aot-count wrote of a run : the .sum says what leaving the aot's code cost there\n");
	printf("  --aot-elf file      --analyze , --aot-build : function names from the symbols of an elf of the same program\n");
	printf("  --aot-nojit         --analyze : without what the jit makes of each function (.cost , half of the time)\n");
	printf("  --aot-entry-noram   --analyze : the ways in don't ask whether a pointer is in ram (counted : left out)\n");
	printf("  --aot-only a[-b]    --analyze : only the ir of the functions at a (.. b) , hex\n");
	printf("  --pc-counts prefix  --cpu interp : how often each instruction ran so far to prefix.NNN every 5 guest seconds ,\n                      to prefix.end at the end (tools/aot_weigh.py)\n");
#endif
}

static bool in_list(u32* list, u32 cnt, u32 v)
{
	for (u32 i = 0; i < cnt; i++)
		if (list[i] == v)
			return true;
	return false;
}

//reads the result block the test dol left in ram
static int test_result(u32* known, u32 known_cnt)
{
	if (ReadMem32(T_RESULT + 0x00) != T_MAGIC)
	{
		printf("test: no result block at 0x%08X\n", T_RESULT);
		return 2;
	}

	u32 total = ReadMem32(T_RESULT + 0x04);
	u32 passed = ReadMem32(T_RESULT + 0x08);
	u32 failed = ReadMem32(T_RESULT + 0x0C);
	u32 first = ReadMem32(T_RESULT + 0x10);
	printf("test: total %u passed %u failed %u first failed %u\n", total, passed, failed, first);

	u32 logged = failed < T_LOG_MAX ? failed : T_LOG_MAX;
	bool unexpected = failed > T_LOG_MAX;
	u32 known_hit = 0;
	for (u32 i = 0; i < logged; i++)
	{
		u32 e = T_RESULT + 0x20 + i * 12;
		u32 id = ReadMem32(e);
		bool k = in_list(known, known_cnt, id);
		printf("  fail id %u: got 0x%08X want 0x%08X%s\n", id, ReadMem32(e + 4), ReadMem32(e + 8), k ? " (known)" : "");
		if (k)
			known_hit++;
		else
			unexpected = true;
	}

	if (failed == 0 && known_cnt == 0)
	{
		printf("test: PASS\n");
		return 0;
	}
	if (!unexpected && known_hit == known_cnt)
	{
		printf("test: PASS (only the %u known failures)\n", known_cnt);
		return 0;
	}
	if (!unexpected)
		printf("test: FAIL , some known failures now pass , update --known-fail\n");
	else
		printf("test: FAIL\n");
	return 1;
}

//the 24 mb of mem1 , guest byte order
static bool dump_ram(const char* file)
{
	FILE* f = fopen(file, "wb");
	if (!f)
		return false;
	bool ok = true;
	u8 b[4096];
	for (u32 a = 0; a < 0x01800000 && ok; a += sizeof(b))
	{
		for (u32 i = 0; i < sizeof(b); i++)
			b[i] = ReadMem8(0x80000000 + a + i);
		ok = fwrite(b, 1, sizeof(b), f) == sizeof(b);
	}
	return fclose(f) == 0 && ok;
}

//strtoul w/ the whole string a number
static bool num_arg(const char* a, u64* v)
{
	char* e;
	*v = strtoull(a, &e, 0);
	return *a && *e == 0;
}

static void on_shot()
{
	shot_request();
}

#ifdef __arm__
#include <signal.h>
#include <ucontext.h>
#include <unistd.h>
extern "C" char __executable_start, etext;
//a fault nobody takes : where , for addr2line (code of ours : pc < etext , the stack's words that point into it too) , then the
//default's way (the access faults again)
static void on_crash(int sig, siginfo_t* si, void* ctx)
{
	const mcontext_t& m = ((ucontext_t*)ctx)->uc_mcontext;
	const u32* r = (const u32*)&m.arm_r0;
	char b[1200];
	int n = snprintf(b, sizeof(b), "crash : signal %d , address %08X , pc %08X , lr %08X , ram at %08X\ncrash :", sig, (u32)(uintptr_t)si->si_addr, (u32)m.arm_pc, (u32)m.arm_lr,
	                 (u32)(uintptr_t)mem_base);
	for (u32 i = 0; i < 15; i++)
		n += snprintf(b + n, sizeof(b) - n, " %08X", r[i]);
	n += snprintf(b + n, sizeof(b) - n, "\ncrash : stack");
	const u32* sp = (const u32*)(m.arm_sp & ~3u);
	//(up to its page's end : what is past that may not be there)
	for (u32 i = 0, k = 0; i < (4096 - ((uintptr_t)sp & 4095)) / 4 && k < 24; i++)
		if (sp[i] >= (u32)(uintptr_t)&__executable_start && sp[i] < (u32)(uintptr_t)&etext)
		{
			n += snprintf(b + n, sizeof(b) - n, " %08X", sp[i]);
			k++;
		}
	n += snprintf(b + n, sizeof(b) - n, "\n");
	if (write(1, b, n) < 0)
		n = 0;
	signal(sig, SIG_DFL);
}
#endif

int main(int argc, char* argv[])
{
#ifdef __arm__
	struct sigaction ca;
	memset(&ca, 0, sizeof(ca));
	ca.sa_sigaction = on_crash;
	ca.sa_flags = SA_SIGINFO;
	sigaction(SIGSEGV, &ca, 0);
	sigaction(SIGBUS, &ca, 0);
	sigaction(SIGILL, &ca, 0);
#endif
	bool headless = false;
	bool test = false;
	bool halt_invalid = false;
	bool pads_given = false;
	u32 core = GC_CPU_INTERPRETER;
	u64 max_cycles = 0;
	const char* ram_file = 0;
	u32 known[64];
	u32 known_cnt = 0;
	gc_config* cfg = &gc_cfg;
	gc_config_init(cfg);
#ifdef __arm__
	xk_mode = XKM_ON;
#endif
	//t&l : plain f32 by default on 32 bit arm (mister , rpi) , the hw's bits elsewhere and for --test (the hw tests
	//check the hw's results) ; --xf-fast / --xf-exact say which
	s32 xf = -1;
	//--smc , -1 : not given
	s32 smc = -1;
	//--fp , -1 : not given
	s32 fpf = -1;
	s32 gxs = -1;
	bool pin = true;
	s32 fiq = -1, dsy = -1;
	bool tr_audio = false, exact_ev = false, a_str = true, av_lock = true;
#if NGC_AOT_RUN
	bool aot_ver = false;
	bool aot_kern = true;
#endif
	u32 fps = 0;
#if NGC_AOT
	aot_args aot;
	memset(&aot, 0, sizeof(aot));
#endif

#ifndef NGC_FRONTEND_SDL
	headless = true;
#endif

	for (int i = 1; i < argc; i++)
	{
		const char* a = argv[i];
		bool more = i + 1 < argc;
		u64 n = 0;
		if (strcmp(a, "--headless") == 0)
			headless = true;
#if NGC_AOT_RUN
		else if (strcmp(a, "--aot") == 0 && more && (strcmp(argv[i + 1], "on") == 0 || strcmp(argv[i + 1], "off") == 0))
			cfg->aot = strcmp(argv[++i], "on") == 0;
		else if (strcmp(a, "--aot-kernels") == 0 && more && (strcmp(argv[i + 1], "on") == 0 || strcmp(argv[i + 1], "off") == 0))
			aot_kern = strcmp(argv[++i], "on") == 0;
		else if (strcmp(a, "--aot-cache") == 0 && more)
			cfg->aot_cache = argv[++i];
		else if (strcmp(a, "--aot-version") == 0)
			aot_ver = true;
		else if (strcmp(a, "--aot-side-room") == 0 && more && num_arg(argv[i + 1], &n) && n && n <= RT_TCB_SIZE >> 10)
		{
			cfg->aot_side_room = (u32)n << 10;
			i++;
		}
		else if (strcmp(a, "--aot-check") == 0)
			cfg->aot_check = true;
		else if (strcmp(a, "--aot-fp-on") == 0)
			cfg->aot_fp_on = true;
		else if (strcmp(a, "--aot-count") == 0 && more)
			cfg->aot_count = argv[++i];
#endif
#if NGC_AOT
		else if (strcmp(a, "--aot-build") == 0 && more)
			aot.build = argv[++i];
		else if (strcmp(a, "--aot-keep-going") == 0)
			aot.keep_going = true;
		else if (strcmp(a, "--aot-progress") == 0)
			aot.watch = true;
		else if (strcmp(a, "--analyze") == 0 && more)
			aot.out = argv[++i];
		else if (strcmp(a, "--aot-config") == 0 && more)
			aot.config = argv[++i];
		else if (strcmp(a, "--aot-crossings") == 0 && more)
			aot.crossings = argv[++i];
		else if (strcmp(a, "--aot-elf") == 0 && more)
			aot.elf = argv[++i];
		else if (strcmp(a, "--aot-nojit") == 0)
			aot.nojit = true;
		else if (strcmp(a, "--aot-entry-noram") == 0)
			an_noram = true;
		else if (strcmp(a, "--pc-counts") == 0 && more)
			int_pc_counts = argv[++i];
		else if (strcmp(a, "--aot-only") == 0 && more && aot_only_arg(argv[i + 1], &aot.only_lo, &aot.only_hi))
			i++;
#endif
		else if (strcmp(a, "--test") == 0)
			test = true;
		else if (strcmp(a, "--dump-ram") == 0 && more)
			ram_file = argv[++i];
		else if (strcmp(a, "--halt-on-invalid") == 0)
			halt_invalid = true;
		else if (strcmp(a, "--cpu-exact-events") == 0)
		{
			gc_set_exact_events(true);
			exact_ev = true;
		}
		else if (strcmp(a, "--idle-skip") == 0 && more && (strcmp(argv[i + 1], "off") == 0 || strcmp(argv[i + 1], "normal") == 0 || strcmp(argv[i + 1], "aggressive") == 0))
		{
			i++;
			jit_idle_skip = strcmp(argv[i], "off") == 0 ? IDLE_OFF : strcmp(argv[i], "normal") == 0 ? IDLE_NORMAL
			                                                                                        : IDLE_AGGR;
		}
		else if (strcmp(a, "--smc") == 0 && more && (strcmp(argv[i + 1], "none") == 0 || strcmp(argv[i + 1], "flush") == 0 || strcmp(argv[i + 1], "full") == 0))
		{
			i++;
			smc = strcmp(argv[i], "none") == 0 ? SMC_NONE : strcmp(argv[i], "flush") == 0 ? SMC_FLUSH
			                                                                              : SMC_FULL;
		}
		else if (strcmp(a, "--fp") == 0 && more && (strcmp(argv[i + 1], "fast") == 0 || strcmp(argv[i + 1], "safe") == 0 || strcmp(argv[i + 1], "exact") == 0))
		{
			i++;
			fpf = strcmp(argv[i], "fast") == 0 ? FP_FAST : strcmp(argv[i], "safe") == 0 ? FP_SAFE
			                                                                            : FP_EXACT;
		}
		else if (strcmp(a, "--jit-regions") == 0 && more && (strcmp(argv[i + 1], "on") == 0 || strcmp(argv[i + 1], "off") == 0))
			jit_regions = strcmp(argv[++i], "on") == 0;
		else if (strcmp(a, "--cycle-checks") == 0 && more && (strcmp(argv[i + 1], "reduced") == 0 || strcmp(argv[i + 1], "full") == 0))
			jit_cycle_full = strcmp(argv[++i], "full") == 0;
		else if (strcmp(a, "--jit-irq-regs") == 0 && more && (strcmp(argv[i + 1], "keep") == 0 || strcmp(argv[i + 1], "drop") == 0))
			jit_irq_regs = strcmp(argv[++i], "keep") == 0;
		else if (strcmp(a, "--jit-alias-guard") == 0 && more && (strcmp(argv[i + 1], "on") == 0 || strcmp(argv[i + 1], "off") == 0))
			jit_alias_guard = strcmp(argv[++i], "on") == 0;
		else if (strcmp(a, "--disc-speed") == 0 && more && num_arg(argv[i + 1], &n) && n >= 1 && n <= 1000)
		{
			gc_cfg.disc_speed = (u32)n;
			i++;
		}
		else if (strcmp(a, "--speed-log") == 0 && more && num_arg(argv[i + 1], &n) && n <= 0xFFFFFFFF)
		{
			gc_cfg.speed_log = (u32)n;
			i++;
		}
		else if (strcmp(a, "--cpu") == 0 && more && (strcmp(argv[i + 1], "interp") == 0 || strcmp(argv[i + 1], "irint") == 0))
			core = strcmp(argv[++i], "irint") == 0 ? GC_CPU_IRINT : GC_CPU_INTERPRETER;
		else if ((strcmp(a, "--cpu") == 0 && more && strcmp(argv[i + 1], "jit") == 0) || strcmp(a, "--jit-lockstep") == 0)
		{
			if (!gc_jit_available())
			{
				printf("%s: the jit runs on x86-64 and armv7 (A32) hosts only\n", a);
				return 2;
			}
			if (strcmp(a, "--cpu") == 0)
				i++;
			else
				gc_set_jit_lockstep(true);
			core = GC_CPU_JIT;
		}
		else if (strcmp(a, "--trace-mmio") == 0)
			mmio_trace = true;
		else if (strcmp(a, "--frame-crc") == 0)
			cfg->frame_crc = true;
		else if (strcmp(a, "--unthrottled") == 0)
			cfg->unthrottled = true;
		else if (strcmp(a, "--throttle") == 0)
			cfg->throttle = true;
		else if (strcmp(a, "--av-lock") == 0 && more && (strcmp(argv[i + 1], "on") == 0 || strcmp(argv[i + 1], "off") == 0))
			av_lock = strcmp(argv[++i], "on") == 0;
		else if (strcmp(a, "--time-rec") == 0 && more && (!strcmp(argv[i + 1], "video") || !strcmp(argv[i + 1], "audio")))
			tr_audio = !strcmp(argv[++i], "audio");
		else if (strcmp(a, "--fps-target") == 0 && more && !strcmp(argv[i + 1], "auto"))
		{
			fps = 0;
			i++;
		}
		else if (strcmp(a, "--fps-target") == 0 && more && num_arg(argv[i + 1], &n) && (n == 60 || n == 50 || n == 30 || n == 25))
		{
			fps = (u32)n;
			i++;
		}
		else if (strcmp(a, "--usbgecko") == 0)
			cfg->usbgecko = true;
		else if (strcmp(a, "--ipl-font-off") == 0)
			cfg->ipl_font_off = true;
		else if (strcmp(a, "--wii-fifo") == 0)
			cfg->wii_fifo = true;
		else if (strcmp(a, "--gx-inline") == 0)
			cfg->gx_inline = true;
		else if (strcmp(a, "--gx-wait") == 0)
			cfg->gx_wait = true;
		else if (strcmp(a, "--gx-sync") == 0 && more && (strcmp(argv[i + 1], "strict") == 0 || strcmp(argv[i + 1], "relaxed") == 0))
			gxs = strcmp(argv[++i], "relaxed") == 0;
		else if (strcmp(a, "--pin") == 0 && more && (strcmp(argv[i + 1], "on") == 0 || strcmp(argv[i + 1], "off") == 0))
			pin = strcmp(argv[++i], "on") == 0;
		else if (strcmp(a, "--gx-spin") == 0 && more && num_arg(argv[i + 1], &n) && n <= 10000)
		{
			cfg->gx_spin = (s32)n;
			i++;
		}
		else if (strcmp(a, "--pe-finish-delay") == 0 && more && num_arg(argv[i + 1], &n) && n <= 0xFFFFFFFF)
		{
			cfg->pe_finish_delay = (u32)n;
			i++;
		}
		else if (strcmp(a, "--gx-backend") == 0 && more)
			cfg->gx_backend = argv[++i];
		else if (strcmp(a, "--gx-compare") == 0 && more)
			cfg->gx_compare = argv[++i];
		else if (strcmp(a, "--gx-compare-dump") == 0 && more)
			cfg->gx_compare_dump = argv[++i];
		else if (strcmp(a, "--gx-trace") == 0 && more)
			cfg->gx_trace = argv[++i];
		else if (strcmp(a, "--gx-trace-frames") == 0 && more && sscanf(argv[i + 1], "%u:%u", &cfg->gx_trace_skip, &cfg->gx_trace_count) == 2)
			i++;
		else if (strcmp(a, "--gx-golden") == 0 && more)
			cfg->gx_golden = argv[++i];
		else if (strcmp(a, "--gx-golden-frames") == 0 && more && sscanf(argv[i + 1], "%u:%u", &cfg->gx_golden_skip, &cfg->gx_golden_count) == 2)
			i++;
		else if (strcmp(a, "--gx-profile") == 0 && more)
		{
			cfg->gx_profile = argv[++i];
			cfg->gx_inline = true;
		}
		else if (strcmp(a, "--gx-profile-from") == 0 && more && num_arg(argv[i + 1], &n) && n <= 0xFFFFFFFF)
		{
			cfg->gx_profile_from = (u32)n;
			i++;
		}
		else if (strcmp(a, "--gx-profile-to") == 0 && more && num_arg(argv[i + 1], &n) && n <= 0xFFFFFFFF)
		{
			cfg->gx_profile_to = (u32)n;
			i++;
		}
#if NGC_GX_REC
		else if (strcmp(a, "--gx-rec") == 0 && more)
			gxr_file = argv[++i];
		else if (strcmp(a, "--gx-rec-frames") == 0 && more && sscanf(argv[i + 1], "%u:%u", &gxr_skip, &gxr_count) == 2 && gxr_count)
			i++;
		else if (strcmp(a, "--gx-rec-go") == 0 && more)
			gxr_go = argv[++i];
#ifdef GX_IDEAL
		else if (strcmp(a, "--gx-ideal") == 0)
		{
			gx_clipper_sim_open = ideal_open;
			cfg->clipper_io = "sim";
			cfg->clipper_mem = "window";
		}
#endif
		else if (strcmp(a, "--gx-rec-max") == 0 && more && num_arg(argv[i + 1], &n) && n >= 1 && n <= 2000)
		{
			gxr_max_mb = (u32)n;
			i++;
		}
#endif
#if NGC_GX_COUNT
		else if (strcmp(a, "--gx-count") == 0 && more)
			gxc_file = argv[++i];
#endif
		else if (strcmp(a, "--gx-sw-generic") == 0)
			cfg->gx_sw_generic = true;
		else if (strcmp(a, "--xf-fast") == 0)
			xf = 1;
		else if (strcmp(a, "--xf-exact") == 0)
			xf = 0;
		else if (strcmp(a, "--gx-sw-threads") == 0 && more && num_arg(argv[i + 1], &n) && n >= 1 && n <= 64)
		{
			cfg->gx_sw_threads = (u32)n;
			i++;
		}
#ifdef NGC_CLIPPER_SIM
		else if (strcmp(a, "--clipper-io") == 0 && more && (!strcmp(argv[i + 1], "hw") || !strcmp(argv[i + 1], "sim") || !strncmp(argv[i + 1], "tape:", 5)))
#else
		else if (strcmp(a, "--clipper-io") == 0 && more && (!strcmp(argv[i + 1], "hw") || !strncmp(argv[i + 1], "tape:", 5)))
#endif
			cfg->clipper_io = argv[++i];
		else if (strcmp(a, "--gx-verts") == 0 && more && (!strcmp(argv[i + 1], "fast") || !strcmp(argv[i + 1], "single") || !strcmp(argv[i + 1], "old")))
		{
			cfg->gx_old_verts = !strcmp(argv[++i], "old");
			xf_no_join = !strcmp(argv[i], "single");
		}
		else if (strcmp(a, "--gx-kernels") == 0 && more && xk_mode_by(argv[i + 1]))
			i++;
		else if (strcmp(a, "--gx-prims") == 0 && more && (!strcmp(argv[i + 1], "records") || !strcmp(argv[i + 1], "compact") || !strcmp(argv[i + 1], "strips")))
		{
			i++;
			cfg->gx_compact = !strcmp(argv[i], "strips") ? CRL_RECS : !strcmp(argv[i], "compact") ? CRL_COMPACT
			                                                                                      : CRL_RECORDS;
		}
		else if (strcmp(a, "--clipper-strips") == 0 && more && (!strcmp(argv[i + 1], "auto") || !strcmp(argv[i + 1], "on")))
			cfg->clipper_strips = !strcmp(argv[++i], "on");
		else if (strcmp(a, "--clipper-mhz") == 0 && more && atof(argv[i + 1]) > 0)
			cfg->clipper_mhz = atof(argv[++i]);
		else if (strcmp(a, "--clipper-mem") == 0 && more && (!strcmp(argv[i + 1], "window") || !strcmp(argv[i + 1], "mirror")))
			cfg->clipper_mem = argv[++i];
		else if (strcmp(a, "--clipper-clock") == 0 && more && (!strcmp(argv[i + 1], "base") || !strcmp(argv[i + 1], "oc")))
			cfg->clipper_clock = !strcmp(argv[++i], "oc");
		else if (strcmp(a, "--hdmi-mode") == 0 && more && hdmi_mode_arg(argv[i + 1]) >= 0)
			cfg->hdmi_mode = (u32)hdmi_mode_arg(argv[++i]);
		else if (strcmp(a, "--interlaced") == 0 && more && (!strcmp(argv[i + 1], "native") || !strcmp(argv[i + 1], "progressive")))
			cfg->hdmi_conv = !strcmp(argv[++i], "progressive");
		else if (strcmp(a, "--hdmi-sync") == 0 && more && (!strcmp(argv[i + 1], "separate") || !strcmp(argv[i + 1], "composite")))
			cfg->hdmi_csync = !strcmp(argv[++i], "composite");
		else if (strcmp(a, "--fpga-irq") == 0 && more && (!strcmp(argv[i + 1], "async") || !strcmp(argv[i + 1], "sync")))
			fiq = !strcmp(argv[++i], "async");
		else if (strcmp(a, "--dsp-sync") == 0 && more && (!strcmp(argv[i + 1], "loose") || !strcmp(argv[i + 1], "strict")))
			dsy = !strcmp(argv[++i], "loose");
		else if (strcmp(a, "--scanlines") == 0 && more && (!strcmp(argv[i + 1], "off") || !strcmp(argv[i + 1], "fields")))
			cfg->scan_fields = !strcmp(argv[++i], "fields");
		else if (strcmp(a, "--deinterlace") == 0 && more && (!strcmp(argv[i + 1], "auto") || !strcmp(argv[i + 1], "off")))
			cfg->no_weave = !strcmp(argv[++i], "off");
		else if (strcmp(a, "--stats-band") == 0)
			cfg->stats_band = true;
		else if (strcmp(a, "--max-cycles") == 0 && more && num_arg(argv[i + 1], &n))
		{
			max_cycles = n;
			i++;
		}
		else if (strcmp(a, "--frames") == 0 && more && num_arg(argv[i + 1], &n) && n <= 0xFFFFFFFF)
		{
			cfg->frames = (u32)n;
			i++;
		}
		else if (strcmp(a, "--dump-frame") == 0 && i + 2 < argc && num_arg(argv[i + 1], &n) && n <= 0xFFFFFFFF)
		{
			cfg->dump_frame = (s64)n;
			cfg->dump_file = argv[i + 2];
			i += 2;
		}
		else if (strcmp(a, "--screenshot-dir") == 0 && more && argv[i + 1][0])
			cfg->shot_dir = argv[++i];
		else if (strcmp(a, "--pads") == 0 && more && num_arg(argv[i + 1], &n) && n <= 4)
		{
			cfg->pads = (u32)n;
			pads_given = true;
			i++;
		}
		else if (strcmp(a, "--rtc") == 0 && more && num_arg(argv[i + 1], &n) && n <= 0xFFFFFFFF)
		{
			cfg->rtc_set = true;
			cfg->rtc = (u32)n;
			i++;
		}
		else if (strcmp(a, "--input") == 0 && more)
			cfg->input_file = argv[++i];
		else if (strcmp(a, "--pad-map") == 0 && more)
			cfg->pad_map = argv[++i];
		else if (strcmp(a, "--pad-evdev") == 0 && more)
			cfg->pad_evdev = argv[++i];
		else if (strcmp(a, "--sram") == 0 && more)
			cfg->sram_file = argv[++i];
		else if (strcmp(a, "--disc") == 0 && more)
			cfg->disc_file = argv[++i];
		else if (strcmp(a, "--wav") == 0 && more)
			cfg->wav_file = argv[++i];
		else if (strcmp(a, "--audio-stretch") == 0 && more && (strcmp(argv[i + 1], "on") == 0 || strcmp(argv[i + 1], "off") == 0))
			a_str = strcmp(argv[++i], "on") == 0;
		else if (strcmp(a, "--dsp") == 0 && more && (strcmp(argv[i + 1], "hle") == 0 || strcmp(argv[i + 1], "lle") == 0 || strcmp(argv[i + 1], "fpga") == 0))
		{
			cfg->dsp_lle = strcmp(argv[++i], "lle") == 0;
			cfg->dsp_fpga = strcmp(argv[i], "fpga") == 0;
		}
		else if (strcmp(a, "--dsp-rom") == 0 && more)
			cfg->dsp_rom = argv[++i];
		else if (strcmp(a, "--dsp-coef") == 0 && more)
			cfg->dsp_coef = argv[++i];
		else if (strcmp(a, "--dsp-stats") == 0)
			cfg->dsp_stats = true;
		else if (strcmp(a, "--dsp-trace") == 0 && more)
			cfg->dsp_trace = argv[++i];
		else if (strcmp(a, "--dsp-dump") == 0 && more)
			cfg->dsp_dump = argv[++i];
		else if (strcmp(a, "--known-fail") == 0 && more)
		{
			char* p = argv[++i];
			while (*p && known_cnt < 64)
			{
				char* s = p;
				u32 id = (u32)strtoul(p, &p, 0);
				if (p == s)
					break;
				if (!in_list(known, known_cnt, id))
					known[known_cnt++] = id;
				while (*p == ',')
					p++;
			}
		}
		else if (a[0] != '-' && !cfg->dol_file)
			cfg->dol_file = a;
		else
		{
			usage();
			return 2;
		}
	}

#if NGC_AOT_RUN
	const bool aot_only = aot_ver && !cfg->dol_file && !cfg->disc_file;
#else
	const bool aot_only = false;
#endif
	if (!cfg->dol_file && !cfg->disc_file && !aot_only)
	{
		usage();
		return 2;
	}
#if NGC_AOT
	if ((aot.out && aot.build) || (aot.build && aot.only_lo))
	{
		printf("--aot-build : all of the program , not w/ --analyze or --aot-only\n");
		return 2;
	}
	//(what the code is for , as the run that is to use it has it)
	aot.fp = fpf >= 0 ? (u32)fpf : FP_FAST;
	aot.cycles_full = jit_cycle_full;
	aot.irq_keep = jit_irq_regs;
	aot.gx_strict = gxs == 0 || cfg->gx_inline;
	if (aot.watch && !aot.build)
	{
		printf("--aot-progress : w/ --aot-build\n");
		return 2;
	}
	if (aot.out || aot.build)
	{
		aot.dol = cfg->dol_file;
		aot.disc = cfg->disc_file;
		if (aot.build && (jit_alias_guard || cfg->wii_fifo || mmio_trace))
		{
			printf("--aot-build : there is no code for --jit-alias-guard on , --wii-fifo , --trace-mmio\n");
			return 2;
		}
		//(a function within another has no way out for a look at each block ; the facts of a whole function are w/o the kept registers)
		if (aot.build && (jit_cycle_full || jit_irq_regs))
		{
			printf("--aot-build : there is no code for --cycle-checks full , --jit-irq-regs keep\n");
			return 2;
		}
		return aot.watch ? aot_watch(aot) : aot_main(aot);
	}
#endif
#if defined(__arm__)
	jit_fp_set(fpf >= 0 ? (u32)fpf : !test && !jit_lockstep ? FP_FAST
	                                                        : FP_EXACT);
#else
	jit_fp_set(fpf >= 0 ? (u32)fpf : FP_EXACT);
#endif
	if (!cfg->dsp_lle && !cfg->dsp_fpga && (cfg->dsp_rom || cfg->dsp_coef || cfg->dsp_stats))
		printf("--dsp-rom , -coef , -stats do nothing w/o --dsp lle or fpga\n");
	if (!cfg->dsp_lle && (cfg->dsp_trace || cfg->dsp_dump))
		printf("--dsp-trace , -dump do nothing w/o --dsp lle\n");
	jit_smc = smc >= 0 ? (u32)smc : test ? SMC_FULL
	                                     : SMC_FLUSH;
#if defined(__arm__)
	cfg->xf_fast = xf < 0 ? !test : xf != 0;
	cfg->gx_relaxed = gxs < 0 ? !test && !jit_lockstep && !cfg->frame_crc : gxs != 0;
#else
	cfg->xf_fast = xf > 0;
	cfg->gx_relaxed = gxs > 0;
#endif
	{
#if defined(__arm__) || defined(__aarch64__)
		bool board = true;
#else
		//(asked for by name there : --clipper-io hw)
		bool board = cfg->clipper_io != 0;
#endif
		const char* why;
		cfg->fpga_irq = fpga_irq_mode(cfg, fiq, board, test || jit_lockstep || cfg->frame_crc, &why);
		if (why)
			printf("--fpga-irq async : %s ; sync\n", why);
		cfg->dsp_loose = dsy != 0 && !(test || jit_lockstep || cfg->frame_crc);
		if (dsy > 0 && !cfg->dsp_loose)
			printf("--dsp-sync loose : --test , --jit-lockstep and --frame-crc are deterministic ; strict\n");
		if (dsy >= 0 && !cfg->dsp_fpga)
			printf("--dsp-sync does nothing w/o --dsp fpga\n");
		bool tape = cfg->clipper_io && !strncmp(cfg->clipper_io, "tape:", 5);
		bool det = test || jit_lockstep || cfg->frame_crc || exact_ev || tape || cfg->gx_trace || cfg->gx_golden || cfg->gx_profile;
		cfg->audio_stretch = a_str && !det;
		cfg->av_clock = !det;
		cfg->av_lock = av_lock && !det;
		trec_mode(cfg, tr_audio, fps, det, &why);
		if (why)
			printf("time : %s\n", why);
	}

#if NGC_AOT_RUN
	if (aot_ver)
	{
		char t[256];
#if NGC_AOT
		//(what a file made here is for)
		aot_board_config();
		aot_options(aot);
#endif
		aot_flags_text(t, sizeof(t));
		printf("version: %s\nflags: %s\nformat: %u\n", aot_version(), t, AF_FORMAT);
		return 0;
	}
	//(before anything is touched)
	const aot_mod* am = 0;
	if (cfg->aot)
	{
		if (core != GC_CPU_JIT || jit_lockstep || exact_ev)
		{
			printf("aot: --aot on needs --cpu jit , w/o --jit-lockstep and --cpu-exact-events\n");
			return 3;
		}
		am = aot_open();
		if (!am)
			return 3;
		if (!NGC_JIT_A32)
		{
			printf("aot: the file fits , but its code is for ARM and this nullGC isn't (an ARM build runs under qemu-arm)\n");
			return 3;
		}
	}
	//(who has none of them doesn't look)
	const aot_mod* av = 0;
	if (NGC_JIT_A32 && aot_kern && xk_mode != XKM_OFF && cfg->xf_fast)
	{
		bool bad = false;
		av = am ? am : aot_open_verts(&bad);
		if (bad)
			return 3;
		if (av)
			xk_file_use(av->vert, av->nvert);
		if (am)
			printf("aot: vertex kernels : %u types\n", aot_file_types(am));
	}
#endif

#ifdef __arm__
	if (pin && !cfg->gx_inline && plat_pins_on())
		printf("threads : the cpu's on cpu %u , the gx's on cpu %u\n", PIN_CPU, PIN_GX);
#else
	(void)pin;
#endif

	//sw raster threads : the cpus the cpu thread (and the gx consumer) leave , 1 (serial) w/ 1-2 cpus inline ,
	//1-3 threaded (mister's 2 cores : the sw backend is a fallback there , serial stays lean) ; at most 8 (a frame
	//has ~340 tiles , more threads mostly add wake ups : gl2gears runs slower on 8 than on 2)
	if (!cfg->gx_sw_threads)
	{
		u32 nc = plat_cpu_count(), used = cfg->gx_inline ? 1 : 2;
		cfg->gx_sw_threads = nc > used ? nc - used : 1;
		if (cfg->gx_sw_threads > 8)
			cfg->gx_sw_threads = 8;
	}

#ifndef __PSL1GHT__
	//from here on , init (the clipper backend's on the board) and the pads included ; a second one kills ; sdl
	//leaves a handler that isn't the default alone (its quit event does the same)
	static const int sigs[3] = { SIGINT, SIGTERM, SIGHUP };
	struct sigaction sa_old[3];
	{
		struct sigaction sa;
		memset(&sa, 0, sizeof(sa));
		sa.sa_handler = on_sig;
		sa.sa_flags = SA_RESETHAND | SA_RESTART;
		sigemptyset(&sa.sa_mask);
		for (u32 i = 0; i < 3; i++)
			sigaction(sigs[i], &sa, &sa_old[i]);
	}
#endif

	//tests must end , even if they never reach 'b .'
	if (test && max_cycles == 0)
		max_cycles = 1000000000;

	gc_set_cpu_core(core);
	cfg->cpu_name = core == GC_CPU_JIT ? "jit" : core == GC_CPU_IRINT ? "irint"
	                                                                  : "interp";

	plat_a9_timer_init();
	if (!gc_init())
	{
		gc_term();
		return 2;
	}

	gc_reset(0x80003100);

	if (!bootrom_boot())
	{
		gc_term();
		return 2;
	}
#if NGC_AOT_RUN
	if (char err[256]; am && !aot_start(am, err, sizeof(err)))
	{
		printf("aot: %s\n", err);
		gc_term();
		aot_file_free(am);
		return 3;
	}
#endif
	gc_set_test_mode(test, max_cycles);
	if (halt_invalid)
		gc_set_halt_on_invalid(true);

	//evdev pads : the map before the cpu runs (the ports it connects) , the reader after gc_start
	bool evdev = cfg->pad_map || cfg->pad_evdev;
	if (evdev)
	{
		if (!pad_evdev_init(cfg->pad_map, cfg->pad_evdev))
		{
			pad_evdev_stop();
			gc_term();
			return 2;
		}
		if (!pads_given)
			cfg->pads = pad_evdev_ports();
	}

#ifdef NGC_FRONTEND_SDL
	bool sdl = !headless && sdl_frontend_init();
#else
	(void)headless;
	bool sdl = false;
#endif
	if (!sdl && cfg->throttle)
		vo_set_pacing(true);

	//the cpu is reset (bootrom_boot too) : a signal noted until now stops it before its first slice
#ifndef __PSL1GHT__
	sig_live = 1;
	if (sig_seen)
		gc_stop();
#endif

#if NGC_GX_COUNT
	if (gxc_file)
		gxc_open();
#endif

	//emulation on its own thread , the window (if any) on this one
	gc_start();

	if (evdev && !pad_evdev_start(gc_stop, on_shot))
		printf("pad: can't start the evdev reader\n");
#ifdef NGC_FRONTEND_SDL
	if (sdl)
		sdl_frontend_run();
#endif

	gc_waitend();

#ifndef __PSL1GHT__
	sig_live = 0;
	for (u32 i = 0; i < 3; i++)
		sigaction(sigs[i], &sa_old[i], 0);
#endif
	if (evdev)
		pad_evdev_stop();

	ngc_log("gc thead exited");

	int rv = 0;
	if (test)
		rv = test_result(known, known_cnt);
	else if (gc_halted_invalid())
		rv = 4;
	if (gx_be_failed)
	{
		printf("gx: backend failed (see above)\n");
		rv = 3;
	}
	if (gc_jit_lockstep_failed())
		rv = 3;
#if NGC_AOT_RUN
	if (!aot_say())
		rv = 3;
	aot_stop();
#endif
	if (ram_file && !dump_ram(ram_file))
	{
		printf("can't write %s\n", ram_file);
		rv = 2;
	}

#ifdef NGC_FRONTEND_SDL
	if (sdl)
		sdl_frontend_term();
#endif

	gc_term();
#if NGC_AOT_RUN
	//(the vertex kernels' table had it until now)
	xk_file_use(0, 0);
	if (av != am)
		aot_file_free(av);
	aot_file_free(am);
#endif

	return rv;
}
