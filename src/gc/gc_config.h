#pragma once
#include "types.h"

//run configuration , filled from the command line (nullGC.cpp) before gc_init , read only after
//the blocks read what they need in their _init/_reset
//gc_config's hdmi_mode : the first three as the driver's CLIPPER_1080P .. ; HDMI_GUEST : 480p or 576p as the game's vi runs ; from
//HDMI_480I on 15 kHz : HDMI_GUEST15 the game's own 480i , 240p , 576i , 288p
#define HDMI_1080P 0
#define HDMI_480P 1
#define HDMI_576P 2
#define HDMI_GUEST 3
#define HDMI_480I 4
#define HDMI_576I 5
#define HDMI_GUEST15 6

struct gc_config
{
	//video (host/video_out)
	u32 frames;//--frames N : stop after N presented vi fields , 0 = run
	s64 dump_frame;//--dump-frame N file.ppm : field N (0 based) as a ppm , -1 = off
	u32 disc_speed;//--disc-speed N : the drive N times faster than the real one , 0 / 1 = real
	u32 speed_log;//--speed-log S : a speed line every S seconds (video_out) , 0 = off
	const char* dump_file;
	const char* shot_dir;//--screenshot-dir dir : where screenshots go (host/shot.h) , 0 = none are taken
	bool frame_crc;//--frame-crc : "vi: field N crc 0x........" per presented field
	bool time_rec_audio;//--time-rec audio : guest time follows the wall clock (host/time_rec.h) , video (default) : the executed cycles
	u32 fps_target;//--fps-target 60|50|30|25 : the pe's first interrupt after an xfb copy no earlier than that (pe/pe_gate.h) , 0 = auto
	bool unthrottled;//--unthrottled : no realtime pacing
	bool av_clock;//the board's sound counter is the clock of what is held at real time (host/av_clock.h) , where it has one : not w/ the deterministic modes
	bool av_lock;//--av-lock on|off : the screen's rate is trimmed so a field of the game is one of its own (gx/clipper/cb_sync.h)
	bool throttle;//--throttle : realtime pacing w/o a window too

	//si / pads (host/pad_in)
	u32 pads;//--pads N : standard controllers on ports 1..N (0-4) , default 1
	const char* input_file;//--input file : scripted pad input (headless)
	const char* pad_map;//--pad-map file : evdev pads , the launcher's map (host/pad_evdev.h) , 0 = off
	const char* pad_evdev;//--pad-evdev dev[,dev..] | auto | none : the evdev devices , 0 = auto w/ a map

	//exi
	bool usbgecko;//--usbgecko : usb gecko on slot b (ch1 dev0)
	bool rtc_set;//--rtc SECONDS : rtc value (seconds since 2000-01-01) at reset instead of host time
	u32 rtc;
	const char* sram_file;//--sram file : sram load/save
	bool ipl_font_off;//--ipl-font-off : the ipl rom fonts read 0 like the rest of the rom

	//gx
	bool gx_inline;//--gx-inline : the cp fifo consumer runs on the cpu thread (deterministic) , default threaded
	s32 gx_spin;//--gx-spin US : threaded , how long each side spins before it sleeps on a handoff , -1 = auto
	const char* gx_backend;//--gx-backend name : sw (default) , null , webgpu , sw+webgpu (NGC_GX_WEBGPU builds)
	const char* gx_compare;//--gx-compare every|sync : sw+webgpu compares the efbs after every draw/op/sync or every sync
	const char* gx_compare_dump;//--gx-compare-dump prefix : sw+webgpu dumps both efbs on the first mismatch
	const char* gx_trace;//--gx-trace file : the sw renderer's trace (docs/fpga/TRACE.md) , 0 = off
	u32 gx_trace_skip, gx_trace_count;//--gx-trace-frames skip:count : xfb copies before the trace starts , how many it keeps (0 all)
	u32 pe_finish_delay;//--pe-finish-delay N : cycles from a draw done taken by the cpu to the pe finish , default PE_FINISH_DELAY (async : unused)
	const char* gx_golden;//--gx-golden file : fpga golden vectors from the sw renderer (docs/fpga/GOLDEN.md) , 0 = off
	u32 gx_golden_skip, gx_golden_count;//--gx-golden-frames skip:count : xfb copies before recording , how many it keeps (0 all)
	bool gx_old_verts;//--gx-verts old : compact prims the scalar way (to compare)
	u32 gx_compact;//--gx-prims records|compact|strips (CRL_*) : what --gx-golden and --clipper-io tape: write (docs/fpga/COMMANDS.md 5.4) ; a core says its own (VERSION)
	bool clipper_strips;//--clipper-strips auto|on : on : a core whose VERSION says 2 has to take strip and list records (the first trial bitstreams) , else it isn't started
	const char* clipper_io;//--clipper-io hw|sim|tape:file : the clipper backend's io (gx/clipper/clipper.h) , 0 : hw on arm
	f64 clipper_mhz;//--clipper-mhz f : the core's clock (the board's timeouts , the stats) , 0 : CLK_KHZ's , else 75
	const char* clipper_mem;//--clipper-mem window|mirror : guest ram in the core's window or mirrored there (DE10.md 3.1) , 0 : window when the io can (hw w/ mem_wc.ko) , else mirror
	u32 clipper_clock;//--clipper-clock base|oc : the core clock the board runs (0 base , 1 the overclock)
	bool hdmi_conv;//--interlaced native|progressive : guest15's interlaced games as 480p / 576p (31 kHz) , its others at 15 kHz still
	bool hdmi_csync;//--hdmi-sync separate|composite : 15 kHz w/ composite sync on hsync's pin
	u32 hdmi_mode;//--hdmi-mode 1080p|480p|576p|guest|480i|576i|guest15 : the board's HDMI out (HDMI_* , clipper's HDMI_MODE , docs/fpga/BOARD.md 9.9)
	bool fpga_irq;//--fpga-irq async / sync : gx and dsp completion by the fpga's interrupts (host/fpga_irq.h) , off : waited for and polled . on by default on the board (threaded , relaxed ; not w/ --test , the lockstep or --frame-crc)
	bool scan_fields;//--scanlines off|fields : the clipper VI shows each field's lines on their own places , black between them (interlaced modes)
	bool no_weave;//--deinterlace auto|off : off : the clipper VI shows the fields one by one , never the frame both are in (vo_scan_out)
	bool stats_band;//--stats-band : the clipper VI's stats band (speed , fields , copies , core busy , waits)
	const char* cpu_name;//the cpu core's name (the stats) , 0 : interp
	const char* gx_profile;//--gx-profile file : gx workload profile + cache models (gx/prof/prf.h) , 0 = off , needs gx_inline
	u32 gx_profile_from, gx_profile_to;//--gx-profile-from F --gx-profile-to G : the window in vi fields (G 0 : to the end)
	bool gx_relaxed;//--gx-sync relaxed / strict : threaded , the interrupt checks don't wait for the gx thread (gx.h gx_poll_irq) . on by default on 32 bit arm (the frontend , not w/ --test , the lockstep or --frame-crc)
	bool gx_wait;//--gx-wait : relaxed , but its interrupt checks wait as strict's do (its code , the same frames each time : tests)
	bool xf_fast;//--xf-fast / --xf-exact : transform/lighting in plain f32 , not the hw's bits (gx/xf/xf_fp.h) . on by default on 32 bit arm (the frontend , not w/ --test)
	bool gx_sw_generic;//--gx-sw-generic : the sw renderer w/o its fast paths (same bits , for comparing them)
	u32 gx_sw_threads;//--gx-sw-threads n : sw renderer raster threads (deferred , tile parallel) , 0/1 serial ; the frontend's default : host cpus - the cpu (and gx) thread , <= 8

	//pi / cp
	bool wii_fifo;//--wii-fifo : the fifo regs w/ the wii's widths (29 bit , wrap flag bit 29) , default the gamecube's (pi.h)

	//di
	const char* disc_file;//--disc image : gcm image

	//dsp (dsp/dsp_lle.h)
	bool dsp_lle;//--dsp lle : run the games' audio ucodes , default hle (answers for them , no sound)
	bool dsp_fpga;//--dsp fpga : the dsp in clipper's bitstream runs them (dsp/dsp_fpga.cpp) ; hle when it isn't there
	const char* dsp_rom;//--dsp-rom file : an instruction rom image of the user's (8 KB) , 0 : our own boot loader , its routines just return
	const char* dsp_coef;//--dsp-coef file : a coefficient rom image of the user's (4 KB) , 0 : reads give 0
	bool dsp_loose;//--dsp-sync loose / strict : w/ dsp_fpga , the guest's time may be ahead of the dsp for a while (dsp/dsp_fpga.cpp) . the frontend's default (not w/ --test , the lockstep or --frame-crc)
	bool dsp_stats;//--dsp-stats : what the ucodes ran , at the end
	const char* dsp_trace;//--dsp-trace file : every instruction (large)
	const char* dsp_dump;//--dsp-dump prefix : the images the ucodes load , <prefix><crc>.bin

	//audio (host/audio_out)
	const char* wav_file;//--wav file : also write the audio sink stream
	bool audio_stretch;//--audio-stretch on|off : the played sound follows the guest's speed (host/audio_stretch.h)

	//ahead of time code (docs/dynarec/AOT-FILE.md 7)
	bool aot;//--aot on|off : the cpu runs the program's aot file , w/o one the emulator doesn't start
	const char* aot_cache;//--aot-cache DIR : where the files are , 0 : beside the game , then aotcache/
	u32 aot_side_room;//--aot-side-room KB : bytes for the side entries that are loaded on their first use at most , 0 : what the tcb has
	bool aot_check;//--aot-check : its code is checked once more as it lies in memory , relocated
	const char* aot_count;//--aot-count FILE : each way in and out by place , the accesses that weren't ram , for a config and aot_weigh.py
	bool aot_fp_on;//--aot-fp-on : aot code runs as if msr[fp] was on (wrong for lazy float switching , for measuring)

	//boot
	const char* dol_file;//dol to boot , 0 = boot the disc
};

extern gc_config gc_cfg;

//defaults
void gc_config_init(gc_config* c);
