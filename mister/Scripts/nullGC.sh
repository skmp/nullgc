#!/usr/bin/env python3
"""nullGC - terminal UI launcher for nullGC on clipper-rtl-lite (MiSTer).

Python 3.9 / curses, stdlib only. Scans the GameCube game dirs for raw .iso /
.gcm images, lets the user tweak the global and per-game settings (nullGC.CFG)
and the evdev pad mappings, then loads the clipper-rtl-lite bitstream and runs
nullGC_headless on it (docs/de10/DE10.md 6).

Structure, config store, game scan, evdev access and the MiSTer take-over are
after DreamSTer Scripts/DreamSTer.sh (owner code). Before anything is touched
the payload and /proc/iomem are checked; on failure MiSTer keeps running. Once
the MiSTer main binary is killed it is ALWAYS brought back on exit (menu.rbf
reloaded, MiSTer restarted), on every path: exceptions, a failed launch,
SIGTERM / SIGHUP (turned into SystemExit so the finally runs), a dead tty
(output dropped, never raised). The children run in their own sessions and
the way back has timeouts.

Writes only STORE_PATH (through STORE_PATH.tmp), SAVES_DIR, TMP_DIR and
/tmp/CORENAME (plus the cpufreq knobs while Overclock is on, put back);
nullGC itself writes the screenshots, in SHOT_DIR.
"""

# NOTE: despite the ".sh" extension this file is Python 3 (as DreamSTer.sh).
# Keep the executable bit and the shebang above as the first line.
import configparser
import curses
import fcntl
import glob
import os
import re
import select
import signal
import struct
import subprocess
import sys
import time

TITLE = "nullGC"
# the release: make-dist.sh stamps the zip's copy (r<release> <commit>)
NULLGC_VERSION = "dev"
# [nullgc] Version, the store's format (not the release); a store without
# exactly this value is reset (after a warning) before the UI runs
CFG_VERSION = "r1"

# every path a module constant, so the tests point them elsewhere; derived
# paths are functions of these, read at call time
SYSTEM_DIR = "/media/fat/games/GameCube"
USB_GAME_DIR_GLOB = "/media/usb*/games/GameCube"
STARTUP_STORAGE_READY_AT = 30.0
STORAGE_POLL_INTERVAL = 0.5
UPTIME_PATH = "/proc/uptime"

STORE_PATH = "/media/fat/config/nullGC.CFG"
GLOBAL_SECTION = "global"
SAVES_DIR = "/media/fat/saves/nullGC"
# nullGC makes it at the first screenshot
SHOT_DIR = "/media/fat/screenshots/GameCube"
TMP_DIR = "/tmp/nullGC"
CORENAME_PATH = "/tmp/CORENAME"

NULLGC_DIR = "/media/fat/nullGC"
MISTER_BIN = "/media/fat/MiSTer"
MENU_RBF = "/media/fat/menu.rbf"
INPUT_GLOB = "/dev/input/event*"
IOMEM_PATH = "/proc/iomem"
# the core's ddr3 (BOARD.md 9.5 / 9.6): linux must not own any of it
WINDOW_LO = 0x30000000
WINDOW_HI = 0x40000000

CPUFREQ_DIR = "/sys/devices/system/cpu/cpu0/cpufreq"
# MiSTer's cpufreq driver; its 1 GHz step is a boost frequency
CPUFREQ_MODULE = "socfpga-cpufreq"
CPUFREQ_BOOST = "/sys/devices/system/cpu/cpufreq/boost"
STOCK_MAX_FREQ = "800000"
MEM_WC_SYS = "/sys/module/mem_wc"
# nullGC's mem_wc.ko (mister/mem_wc, DE10.md 3.1) says its sources' hash
# here and in the .ko ("build=" modinfo); a loaded one that differs
# (mister-utils', another core's, an older nullGC's) is swapped for ours
MEM_WC_BUILD_PARAM = "parameters/build"
# /dev/mem_wb (cached) maps the clipper window only
MEM_WC_ARGS = ["wb_base=0x30000000", "wb_size=0x06000000"]


def nullgc_path(name):
    return os.path.join(NULLGC_DIR, name)


def nullgc_bin():
    return nullgc_path("nullGC_headless")


def clipper_rbf():
    return nullgc_path("clipper.rbf")


def clipper_mhz_path():
    return nullgc_path("clipper.mhz")


def clipper_strips_path():
    return nullgc_path("clipper.strips")


# the audio dsp's rom images, the user's own dumps: name, bytes
DSP_ROMS = (("dsp_rom.bin", 8192), ("dsp_coef.bin", 4096))


def clipper_load():
    return nullgc_path("clipper-load")


def mem_wc_ko():
    return nullgc_path("mem_wc.ko")


def pads_cfg_path():
    return os.path.join(TMP_DIR, "pads.cfg")


def log_path():
    return os.path.join(TMP_DIR, "nullGC.log")


def sram_path():
    return os.path.join(SAVES_DIR, "sram.bin")


def launch_files():
    """Everything a launch and the way back need, checked before MiSTer is
    killed."""
    return (nullgc_bin(), clipper_rbf(), clipper_mhz_path(), clipper_load(),
            MENU_RBF, MISTER_BIN)


_FONT = {
    "n": (".....", "####.", "#...#", "#...#", "#...#", "#...#"),
    "u": (".....", "#...#", "#...#", "#...#", "#...#", ".####"),
    "l": (".##..", "..#..", "..#..", "..#..", "..#..", ".###."),
    "G": (".####", "#....", "#....", "#..##", "#...#", ".####"),
    "C": (".####", "#....", "#....", "#....", "#....", ".####"),
}
_ART = tuple(" ".join(_FONT[ch][y].replace(".", " ") for ch in "nullGC")
             for y in range(6))

KEY_ENTER = (curses.KEY_ENTER, 10, 13)


def write_text_file(path, text):
    """Write text to path; return True on success. Never raises."""
    try:
        with open(path, "w") as fh:
            fh.write(text)
        return True
    except OSError:
        return False


def write_corename():
    return write_text_file(CORENAME_PATH, "GAMECUBE\n")


DEFAULT_CFG = """\
[nullgc]
ContentPath =
Cpu = jit
GuestRam = window
GxThread = threaded
IdleSkip = normal
Overclock = off
ClipperClock = base
HdmiMode = 1080p
Interlaced = native
Sync15k = separate
Scanlines = off
Deinterlace = auto
Stats = off
Pads = auto
Version = __CFG_VERSION__
"""
DEFAULT_CFG = DEFAULT_CFG.replace("__CFG_VERSION__", CFG_VERSION)


# ---------------------------------------------------------------- config ---

class Option:
    def __init__(self, label, key, choices, default, section="nullgc"):
        self.label = label
        self.section = section
        self.key = key
        self.choices = choices  # list of (value, display)
        self.default = default

    def enabled(self, cfg):
        return True

    def flat_keys(self):
        return ["%s.%s" % (self.section, self.key)]

    def current(self, cfg):
        val = cfg.get(self.section, self.key, fallback=self.default).strip()
        return val if val in [v for v, _ in self.choices] else self.default

    def display(self, cfg):
        val = self.current(cfg)
        for v, name in self.choices:
            if v == val:
                return name
        return "? (%s)" % val

    def set(self, cfg, value):
        if not cfg.has_section(self.section):
            cfg.add_section(self.section)
        cfg.set(self.section, self.key, value)


CPU_OPT = Option("CPU Core", "Cpu",
                 [("jit", "JIT"), ("interp", "Interpreter"),
                  ("irint", "IR Interpreter")],
                 "jit")
# the ir cores' (jit , irint) idle loop skip : aggressive is faster , not
# interpreter exact (nullGC --idle-skip)
IDLE_OPT = Option("Idle Skip", "IdleSkip",
                  [("normal", "Normal"), ("aggressive", "Aggressive"),
                   ("off", "Off")], "normal")
# when the jit looks for changed guest code (nullGC --smc)
SMC_OPT = Option("Code Checks", "Smc",
                 [("flush", "On Flush"), ("full", "Full"), ("none", "None")],
                 "flush")
# the cpu's floating point (nullGC --fp)
FP_OPT = Option("CPU Float", "Fp",
                [("fast", "Fast"), ("safe", "Safe"), ("exact", "Exact")],
                "fast")
# times the real drive's speed (nullGC --disc-speed)
DISC_OPT = Option("Disc Speed", "DiscSpeed",
                  [("16", "Fast"), ("1", "Real")], "16")
# hot code as regions of several blocks (nullGC --jit-regions)
RGN_OPT = Option("JIT Regions", "JitRegions",
                 [("on", "On"), ("off", "Off")], "on")
# where regions look for interrupts (nullGC --cycle-checks)
CYC_OPT = Option("Cycle Checks", "CycleChecks",
                 [("reduced", "Reduced"), ("full", "Full")], "reduced")
# registers the game overwrites unread : right at interrupts or not (nullGC
# --jit-irq-regs)
IRQ_OPT = Option("IRQ Registers", "JitIrqRegs",
                 [("drop", "Fast"), ("keep", "Exact")], "drop")
# null : nothing is drawn, the core isn't loaded, the draws' vertices are
# skipped (what the cpu side alone can do : nullGC's nodraw)
GXB_OPT = Option("GX Backend", "GxBackend",
                 [("fpga", "FPGA"), ("null", "Null (no picture)")], "fpga")
GX_OPT = Option("GX Thread", "GxThread",
                [("threaded", "Threaded"), ("inline", "Inline")], "threaded")
# threaded : the interrupt checks wait for the gx thread or not (nullGC --gx-sync)
GXS_OPT = Option("GX Sync", "GxSync",
                 [("relaxed", "Relaxed"), ("strict", "Strict")], "relaxed")
# threaded , relaxed : the core and its dsp say when they are done, or nullGC
# waits and looks (nullGC --fpga-irq ; mem_wc.ko's interrupts)
FIQ_OPT = Option("FPGA Completion", "FpgaIrq",
                 [("async", "Interrupts"), ("sync", "Polling")], "async")
PADS_OPT = Option("Controllers", "Pads",
                  [("auto", "Auto (mapped ports)"), ("1", "1"), ("2", "2"),
                   ("3", "3"), ("4", "4")], "auto")
OVERCLOCK_OPT = Option("Overclock", "Overclock",
                       [("off", "No overclock"), ("on", "1 GHz")], "off")
# guest ram in the core's ddr3 (mem_wc.ko's two views) or mirrored there
GRAM_OPT = Option("Guest RAM", "GuestRam",
                  [("window", "Window"), ("mirror", "Mirror")], "window")
CLIPPER_CLOCK_OPT = Option("Clipper Clock", "ClipperClock",
                           [("base", "Normal"), ("oc", "Overclock")], "base")


# what goes out over hdmi (nullGC --hdmi-mode ; guest : 480p or 576p, at the
# rate of the game's own video ; the last three 15 kHz, for a CRT behind an
# hdmi to vga adapter)
class HdmiOption(Option):
    """The core's output: nothing to choose w/o the core."""
    def enabled(self, cfg):
        return GXB_OPT.current(cfg) == "fpga"


HDMI_OPT = HdmiOption("HDMI Mode", "HdmiMode",
                      [("1080p", "1080p"), ("480p", "480p"), ("576p", "576p"),
                       ("guest", "Match Guest"), ("480i", "480i (15 kHz)"),
                       ("576i", "576i (15 kHz)"),
                       ("guest15", "Match Guest (15 kHz)")], "1080p")


def hdmi_15k(cfg):
    return HDMI_OPT.current(cfg) in ("480i", "576i", "guest15")


# match guest at 15 kHz : an interlaced game as it is, or at 31 kHz (nullGC
# --interlaced)
class InterlacedOption(Option):
    """Match Guest (15 kHz) only"""
    def enabled(self, cfg):
        return HDMI_OPT.enabled(cfg) and HDMI_OPT.current(cfg) == "guest15"


ILACE_OPT = InterlacedOption("Interlaced Games", "Interlaced",
                             [("native", "Native 480i / 576i"),
                              ("progressive", "Convert to 480p / 576p")],
                             "native")


class SyncOption(Option):
    """15 kHz only"""
    def enabled(self, cfg):
        return HDMI_OPT.enabled(cfg) and hdmi_15k(cfg)


# composite : csync on the hsync pin, for scart / rgbs (nullGC --hdmi-sync)
SYNC_OPT = SyncOption("15 kHz Sync", "Sync15k",
                      [("separate", "Separate"), ("composite", "Composite")],
                      "separate")
# compact triangles : the neon code or the one before it (nullGC --gx-verts)
VERTS_OPT = Option("Vertex Code", "GxVerts",
                   [("fast", "Fast"), ("old", "Old")], "fast")
# the core's audio dsp : it runs with rom images of the user's own
# (DSP_ROMS), next to the binary or in a game dir
DSP_OPT = Option("Audio DSP", "Dsp",
                 [("hle", "Off (HLE)"), ("fpga", "FPGA (needs ROMs)")], "hle")
# guest time : the cycles that ran, or the wall clock (nullGC --time-rec ; as
# DreamSTer's)
TIMEREC_OPT = Option("Time Reconciliation", "TimeRec",
                     [("video", "Prefer Video"), ("audio", "Prefer Audio")],
                     "video")

# prefer video : a frame's first interrupt no earlier than this rate has it
# (nullGC --fps-target)
class FpsOption(Option):
    """Prefer Audio has no use for it: the wall clock says when."""
    def enabled(self, cfg):
        return TIMEREC_OPT.current(cfg) == "video"


FPS_OPT = FpsOption("FPS Target", "FpsTarget",
                    [("auto", "Auto"), ("60", "60 FPS"), ("50", "50 FPS"),
                     ("30", "30 FPS"), ("25", "25 FPS")], "auto")
# no faster than the console, or as fast as it goes (nullGC --throttle)
LIMIT_OPT = Option("Speed Limit", "SpeedLimit",
                   [("on", "100%"), ("off", "Off")], "on")


# the game's fields and the output's in step, by lines a pixel longer or
# shorter now and then (nullGC --av-lock)
class LockOption(Option):
    """Not at 1080p (no game's rate), and only w/ the game held at real
    time."""
    def enabled(self, cfg):
        return HDMI_OPT.enabled(cfg) and HDMI_OPT.current(cfg) != "1080p" \
            and (LIMIT_OPT.current(cfg) == "on" or
                 TIMEREC_OPT.current(cfg) == "audio")


LOCK_OPT = LockOption("Picture Lock", "AvLock",
                      [("on", "On"), ("off", "Off")], "on")
# the sound as slow as the game is (as fast too, w/o the limit), the pitch
# stays (nullGC --audio-stretch)
STRETCH_OPT = Option("Audio Stretch", "AudioStretch",
                     [("on", "On"), ("off", "Off")], "on")
# interlaced games : each field's lines at their own places, the other field's
# black (nullGC --scanlines)
class ScanOption(Option):
    """At 15 kHz the display does it."""
    def enabled(self, cfg):
        return not hdmi_15k(cfg)


SCAN_OPT = ScanOption("Scanlines", "Scanlines",
                      [("off", "Off"), ("fields", "Alternating Fields")],
                      "off")


class WeaveOption(Option):
    """Scanlines Off only, not at 15 kHz (Interlaced Games there)"""
    def enabled(self, cfg):
        return SCAN_OPT.current(cfg) == "off" and not hdmi_15k(cfg)


# interlaced games w/ both fields in one frame buffer shown as 480p, 576i as
# 576p (nullGC
# --deinterlace)
WEAVE_OPT = WeaveOption("480i to 480p", "Deinterlace",
                        [("auto", "On"), ("off", "Off")], "auto")
STATS_OPT = Option("Show Stats", "Stats", [("off", "Off"), ("on", "On")],
                   "off")
ALL_OPTIONS = [CPU_OPT, IDLE_OPT, FP_OPT, SMC_OPT, RGN_OPT, CYC_OPT,
               IRQ_OPT,
               DISC_OPT, GXB_OPT, GX_OPT,
               GXS_OPT, FIQ_OPT, PADS_OPT,
               OVERCLOCK_OPT, GRAM_OPT,
               CLIPPER_CLOCK_OPT, HDMI_OPT, ILACE_OPT, SYNC_OPT, LOCK_OPT,
               SCAN_OPT, WEAVE_OPT, STATS_OPT, VERTS_OPT,
               DSP_OPT,
               TIMEREC_OPT, FPS_OPT, LIMIT_OPT, STRETCH_OPT]


# -------------------------------------------------------- config storage ---
# after DreamSTer Scripts/DreamSTer.sh: nullGC.CFG keeps flat "section.key"
# names, [global] plus one section of overrides per game (named by its path).
# The screens work on views: the global view is [global]; a game view is
# [global] with the game's overrides on top. A view carries
#   _store  the ConfigStore
#   _game   None for the global view, else the game path
#   _over   game views only: {"section.key": value}

INPUT_MAPPING_KEY = "nullgc.InputMapping"
_INPUT_SECTION_KEY = re.compile(r"input\d+\.")
USE_GLOBAL = object()


def _view_parser():
    cfg = configparser.ConfigParser(interpolation=None)
    cfg.optionxform = str
    return cfg


def _store_parser():
    # "=" only: values hold ':' (mappings, device ids)
    parser = configparser.ConfigParser(interpolation=None, strict=False,
                                       delimiters=("=",))
    parser.optionxform = str
    # a game's path is a section's name: up to the line's last "]" (Python
    # 3.9's own goes to the first, "Game [!].iso" lost its settings)
    parser.SECTCRE = re.compile(r"\[(?P<header>.+)\]")
    return parser


def flatten(cfg):
    return {"%s.%s" % (section, key): value
            for section in cfg.sections()
            for key, value in cfg.items(section, raw=True)}


def apply_flat(cfg, flat):
    for name, value in flat.items():
        section, _, key = name.partition(".")
        if not section or not key:
            continue
        if not cfg.has_section(section):
            cfg.add_section(section)
        cfg.set(section, key, value)


def merge_flat(global_flat, over):
    flat = dict(global_flat)
    if over.get(INPUT_MAPPING_KEY) == "game":
        for name in [n for n in flat if _INPUT_SECTION_KEY.match(n)]:
            del flat[name]
    flat.update(over)
    return flat


class ConfigStore:
    def __init__(self, path=None):
        self.path = path or STORE_PATH
        self.parser = _store_parser()

    def read(self):
        try:
            with open(self.path, encoding="utf-8",
                      errors="surrogateescape") as f:
                self.parser.read_file(f)
            return True
        except (configparser.Error, OSError, ValueError):
            self.parser = _store_parser()
            return False

    def _get(self, section):
        if not self.parser.has_section(section):
            return {}
        return dict(self.parser.items(section, raw=True))

    def _put(self, section, flat):
        if self.parser.has_section(section):
            for key in list(self.parser.options(section)):
                self.parser.remove_option(section, key)
        else:
            self.parser.add_section(section)
        for key, value in flat.items():
            self.parser.set(section, key, value)

    def global_flat(self):
        return self._get(GLOBAL_SECTION)

    def set_global(self, flat):
        self._put(GLOBAL_SECTION, flat)

    def game_flat(self, game):
        return self._get(game)

    def set_game(self, game, flat):
        if flat:
            self._put(game, flat)
        else:
            self.parser.remove_section(game)

    def games(self):
        return [s for s in self.parser.sections() if s != GLOBAL_SECTION]

    def reset(self, global_flat):
        self.parser = _store_parser()
        self._put(GLOBAL_SECTION, global_flat)

    def save(self):
        """Through a temp file, so a power cut cannot leave it half
        written. False on failure."""
        tmp = self.path + ".tmp"
        try:
            os.makedirs(os.path.dirname(self.path), exist_ok=True)
            with open(tmp, "w", encoding="utf-8",
                      errors="surrogateescape") as f:
                self.parser.write(f)
                f.flush()
                os.fsync(f.fileno())
            os.replace(tmp, self.path)
            return True
        except OSError:
            try:
                os.unlink(tmp)
            except OSError:
                pass
            return False


def default_flat():
    cfg = _view_parser()
    cfg.read_string(DEFAULT_CFG)
    return flatten(cfg)


def open_store(path=None):
    """Loads nullGC.CFG; a missing or unreadable one starts from the
    template (written back)."""
    store = ConfigStore(path)
    if os.path.isfile(store.path) and store.read():
        return store
    store.reset(default_flat())
    store.save()
    return store


def global_view(store):
    cfg = _view_parser()
    apply_flat(cfg, store.global_flat())
    if not cfg.has_section("nullgc"):
        cfg.add_section("nullgc")
    cfg._store, cfg._game, cfg._over = store, None, None
    return cfg


def game_view(store, game):
    cfg = _view_parser()
    cfg._store, cfg._game, cfg._over = store, game, store.game_flat(game)
    rebuild_view(cfg)
    return cfg


def rebuild_view(cfg):
    for section in cfg.sections():
        cfg.remove_section(section)
    apply_flat(cfg, merge_flat(cfg._store.global_flat(), cfg._over))
    if not cfg.has_section("nullgc"):
        cfg.add_section("nullgc")


def save_cfg(cfg):
    store = cfg._store
    if cfg._game is None:
        store.set_global(flatten(cfg))
    else:
        if cfg._over.get(INPUT_MAPPING_KEY) == "game":
            for name in [n for n in cfg._over if _INPUT_SECTION_KEY.match(n)]:
                del cfg._over[name]
            cfg._over.update((n, v) for n, v in flatten(cfg).items()
                             if _INPUT_SECTION_KEY.match(n))
        store.set_game(cfg._game, cfg._over)
    return store.save()


def is_overridden(cfg, opt):
    return cfg._game is not None and any(n in cfg._over
                                         for n in opt.flat_keys())


def option_value(cfg, opt):
    if cfg._game is not None and not is_overridden(cfg, opt):
        return USE_GLOBAL
    return opt.current(cfg)


def option_display(cfg, opt):
    if option_value(cfg, opt) is USE_GLOBAL:
        return "Use Global (%s)" % opt.display(cfg)
    return opt.display(cfg)


def next_option_value(cfg, opt, step):
    values = [v for v, _ in opt.choices]
    if cfg._game is not None:
        values = [USE_GLOBAL] + values
    cur = option_value(cfg, opt)
    idx = values.index(cur) if cur in values else -1
    return values[(idx + step) % len(values)]


def set_option_value(cfg, opt, value):
    if value is USE_GLOBAL:
        for name in opt.flat_keys():
            cfg._over.pop(name, None)
        rebuild_view(cfg)
        return
    opt.set(cfg, value)
    if cfg._game is not None:
        for name in opt.flat_keys():
            section, _, key = name.partition(".")
            if cfg.has_option(section, key):
                cfg._over[name] = cfg.get(section, key)


def input_mapping_per_game(cfg):
    return cfg._game is not None and cfg._over.get(INPUT_MAPPING_KEY) == "game"


def set_input_mapping_per_game(cfg, per_game):
    for name in [n for n in cfg._over
                 if n == INPUT_MAPPING_KEY or _INPUT_SECTION_KEY.match(n)]:
        del cfg._over[name]
    if per_game:
        cfg._over[INPUT_MAPPING_KEY] = "game"
        cfg._over.update((n, v) for n, v in cfg._store.global_flat().items()
                         if _INPUT_SECTION_KEY.match(n))
    rebuild_view(cfg)
    PADS.clear()
    load_input_config(cfg)


def restore_defaults(cfg):
    """Global view: options and every mapping back to stock."""
    for opt in ALL_OPTIONS:
        opt.set(cfg, opt.default)
    for section in list(cfg.sections()):
        if re.match(r"input\d+$", section):
            cfg.remove_section(section)
    PADS.clear()
    save_input_config(cfg, scan_devices())


def clear_game_overrides(cfg):
    cfg._over.clear()
    rebuild_view(cfg)
    PADS.clear()
    load_input_config(cfg)
    save_cfg(cfg)


def reset_all_configuration(store):
    """Version mismatch: [global] from the template, the games' overrides
    dropped. Returns (view, saved)."""
    store.reset(default_flat())
    cfg = global_view(store)
    PADS.clear()
    save_input_config(cfg, scan_devices())
    return cfg, save_cfg(cfg)


# ----------------------------------------------------------------- games ---
# after DreamSTer Scripts/DreamSTer.sh: configured roots ([nullgc]
# ContentPath, ';' separated), else the first USB/NVMe games/GameCube, else
# the microSD's; at boot an empty microSD dir waits for USB storage

def _existing_absolute_dirs(paths):
    directories = []
    seen = set()
    for path in paths:
        path = path.strip()
        if not path:
            continue
        path = os.path.normpath(path)
        if not os.path.isabs(path) or path in seen or not os.path.isdir(path):
            continue
        seen.add(path)
        directories.append(path)
    return directories


def _configured_game_dirs(cfg):
    paths = cfg.get("nullgc", "ContentPath", fallback="") \
        if cfg.has_section("nullgc") else ""
    return _existing_absolute_dirs(paths.split(";"))


def _first_external_game_dir(usb_glob=None):
    external = _existing_absolute_dirs(
        sorted(glob.glob(usb_glob or USB_GAME_DIR_GLOB)))
    return external[0] if external else None


def resolve_game_dirs(cfg, system_dir=None, usb_glob=None):
    configured = _configured_game_dirs(cfg)
    if configured:
        return configured
    external = _first_external_game_dir(usb_glob)
    if external:
        return [external]
    return [os.path.normpath(system_dir or SYSTEM_DIR)]


def dsp_rom_dirs(cfg):
    """Where the dsp's rom images are looked for: next to nullGC, the
    microSD's games/GameCube, then the game dirs in use."""
    dirs = []
    for d in [NULLGC_DIR, os.path.normpath(SYSTEM_DIR)] + \
            resolve_game_dirs(cfg):
        if d not in dirs:
            dirs.append(d)
    return dirs


def find_dsp_roms(cfg):
    """(the images' paths, what is wrong): a path is None when there is no
    file of that name and size; a file of another size is passed over."""
    paths, problems = [], []
    for name, size in DSP_ROMS:
        path, bad = None, None
        for d in dsp_rom_dirs(cfg):
            p = os.path.join(d, name)
            try:
                n = os.path.getsize(p) if os.path.isfile(p) else None
            except OSError:
                n = None
            if n == size:
                path = p
                break
            if n is not None and bad is None:
                bad = "%s has %d bytes, not %d" % (p, n, size)
        paths.append(path)
        if path is None:
            problems.append(bad or "missing: %s (%d bytes)" % (name, size))
    return paths, problems


def dsp_error(view):
    """Audio DSP is FPGA and can't run: the error's lines, else []."""
    if GXB_OPT.current(view) != "fpga" or DSP_OPT.current(view) != "fpga":
        return []
    problems = find_dsp_roms(view)[1]
    if problems:
        problems += ["", "Looked in:"] + dsp_rom_dirs(view)
    if GRAM_OPT.current(view) != "window":
        problems.append("it needs Guest RAM: Window")
    if not problems:
        return []
    return ["ERROR: Audio DSP is set to FPGA, but"] + problems + \
        ["", "Fix this or set Audio DSP to Off (HLE)"]


def should_wait_for_external(cfg, game_dirs, games, system_dir=None):
    return (not _configured_game_dirs(cfg) and not games and
            game_dirs == [os.path.normpath(system_dir or SYSTEM_DIR)])


def startup_storage_wait_seconds(uptime_path=None, ready_at=None):
    if ready_at is None:
        ready_at = STARTUP_STORAGE_READY_AT
    try:
        with open(uptime_path or UPTIME_PATH, "r", encoding="ascii") as f:
            uptime = float(f.read().split()[0])
    except (OSError, ValueError, IndexError):
        return 0.0
    return max(0.0, ready_at - uptime)


def wait_for_external_game_dir(timeout, usb_glob=None, poll_interval=None,
                               clock_func=time.monotonic,
                               sleep_func=time.sleep):
    if timeout <= 0:
        return None
    if poll_interval is None:
        poll_interval = STORAGE_POLL_INTERVAL
    deadline = clock_func() + timeout
    while True:
        external = _first_external_game_dir(usb_glob)
        if external:
            return external
        remaining = deadline - clock_func()
        if remaining <= 0:
            return None
        sleep_func(min(poll_interval, remaining))


PRUNED_DIR_NAMES = frozenset((
    "#recycle", "$recycle.bin", "recycle", ".trash-1000", ".trash-0",
    ".trash", "lost+found", ".system_volume_info", ".fseventsd",
))
# what --disc reads: gcm images, nkit .iso / .gcm included (its fst is a
# gcm's; the retail images nullGC boots are nkit), no ciso, gcz, rvz
GAME_EXTENSIONS = (".iso", ".gcm")


def is_game_file(name):
    return name.lower().endswith(GAME_EXTENSIONS)


def scan_games(game_dirs):
    """[(label relative to its root, absolute path)], sorted."""
    games = []
    seen = set()
    for game_dir in game_dirs:
        game_dir = os.path.normpath(game_dir)
        for root, dirs, files in os.walk(game_dir):
            dirs[:] = sorted(d for d in dirs
                             if d.lower() not in PRUNED_DIR_NAMES
                             and not d.startswith("."))
            for name in sorted(files):
                if name.startswith(".") or not is_game_file(name):
                    continue
                path = os.path.abspath(os.path.join(root, name))
                key = os.path.normcase(os.path.realpath(path))
                if key not in seen:
                    seen.add(key)
                    games.append((os.path.relpath(path, game_dir), path))
    games.sort(key=lambda g: (g[0].lower(), g[1].lower()))
    return games


# ----------------------------------------------------------------- evdev ---
# after DreamSTer Scripts/DreamSTer.sh: raw ioctls, stdlib only (32-bit ARM)

CAPTURE_SECONDS = 5
# a captured key waits that long for an axis of the same pull: some triggers
# report both, the key first
CAPTURE_AXIS_WAIT = 0.5
EV_KEY = 0x01
EV_ABS = 0x03
EVENT_FMT = "llHHi"  # struct input_event, native long timeval
EVENT_SIZE = struct.calcsize(EVENT_FMT)


def _ioc_read(nr, size):
    return (2 << 30) | (size << 16) | (ord("E") << 8) | nr


EVIOCGID = _ioc_read(0x02, 8)


def EVIOCGNAME(length):
    return _ioc_read(0x06, length)


def EVIOCGUNIQ(length):
    return _ioc_read(0x08, length)


def EVIOCGBIT(ev, length):
    return _ioc_read(0x20 + ev, length)


def EVIOCGABS(code):
    return _ioc_read(0x40 + code, 24)


def test_bit(buf, bit):
    return bool(buf[bit // 8] >> (bit % 8) & 1)


KEY_NAMES = {}
for _i, _c in enumerate("1234567890"):
    KEY_NAMES[2 + _i] = "KEY_" + _c
for _i, _c in enumerate("QWERTYUIOP"):
    KEY_NAMES[16 + _i] = "KEY_" + _c
for _i, _c in enumerate("ASDFGHJKL"):
    KEY_NAMES[30 + _i] = "KEY_" + _c
for _i, _c in enumerate("ZXCVBNM"):
    KEY_NAMES[44 + _i] = "KEY_" + _c
for _i in range(10):
    KEY_NAMES[59 + _i] = "KEY_F%d" % (_i + 1)
KEY_NAMES.update({
    1: "KEY_ESC", 14: "KEY_BACKSPACE", 15: "KEY_TAB", 28: "KEY_ENTER",
    29: "KEY_LEFTCTRL", 42: "KEY_LEFTSHIFT", 54: "KEY_RIGHTSHIFT",
    56: "KEY_LEFTALT", 57: "KEY_SPACE", 87: "KEY_F11", 88: "KEY_F12",
    97: "KEY_RIGHTCTRL", 100: "KEY_RIGHTALT", 103: "KEY_UP", 105: "KEY_LEFT",
    106: "KEY_RIGHT", 108: "KEY_DOWN",
    0x110: "BTN_LEFT", 0x111: "BTN_RIGHT", 0x112: "BTN_MIDDLE",
    0x120: "BTN_TRIGGER", 0x121: "BTN_THUMB", 0x122: "BTN_THUMB2",
    0x123: "BTN_TOP", 0x124: "BTN_TOP2", 0x125: "BTN_PINKIE",
    0x126: "BTN_BASE", 0x127: "BTN_BASE2", 0x128: "BTN_BASE3",
    0x129: "BTN_BASE4", 0x12a: "BTN_BASE5", 0x12b: "BTN_BASE6",
    0x130: "BTN_SOUTH(A)", 0x131: "BTN_EAST(B)", 0x133: "BTN_NORTH(X)",
    0x134: "BTN_WEST(Y)", 0x135: "BTN_Z", 0x136: "BTN_TL", 0x137: "BTN_TR",
    0x138: "BTN_TL2", 0x139: "BTN_TR2", 0x13a: "BTN_SELECT",
    0x13b: "BTN_START", 0x13c: "BTN_MODE", 0x13d: "BTN_THUMBL",
    0x13e: "BTN_THUMBR",
    0x220: "BTN_DPAD_UP", 0x221: "BTN_DPAD_DOWN", 0x222: "BTN_DPAD_LEFT",
    0x223: "BTN_DPAD_RIGHT",
})
ABS_NAMES = {
    0: "ABS_X", 1: "ABS_Y", 2: "ABS_Z", 3: "ABS_RX", 4: "ABS_RY",
    5: "ABS_RZ", 6: "ABS_THROTTLE", 7: "ABS_RUDDER", 8: "ABS_WHEEL",
    9: "ABS_GAS", 10: "ABS_BRAKE",
    16: "ABS_HAT0X", 17: "ABS_HAT0Y", 18: "ABS_HAT1X", 19: "ABS_HAT1Y",
}


def key_name(code):
    return KEY_NAMES.get(code, "KEY_%d" % code)


def abs_name(code):
    return ABS_NAMES.get(code, "ABS_%d" % code)


def device_kind(has_abs, has_rel, keybits):
    if has_abs and keybits and (test_bit(keybits, 0x130)
                                or test_bit(keybits, 0x120)):
        return "gamepad"
    if has_rel or (keybits and (test_bit(keybits, 0x110)
                                or test_bit(keybits, 0x14a))):
        return "mouse"
    if keybits and test_bit(keybits, 30):  # KEY_A
        return "keyboard"
    return "other"


class Device:
    def __init__(self, path, name="?", dev_id="", kind="other",
                 abs_codes=()):
        self.path = path
        self.name = name
        self.id = dev_id
        self.kind = kind
        self.abs_codes = list(abs_codes)

    @classmethod
    def probe(cls, path):
        fd = os.open(path, os.O_RDONLY | os.O_NONBLOCK)
        try:
            raw = fcntl.ioctl(fd, EVIOCGNAME(256), b"\0" * 256)
            name = raw.split(b"\0", 1)[0].decode(errors="replace") or "?"
            # the id nullGC's pad_evdev builds the same way (DE10.md 5)
            bus, vid, pid, ver = struct.unpack(
                "HHHH", fcntl.ioctl(fd, EVIOCGID, b"\0" * 8))
            dev_id = "%04x:%04x:%04x:%04x" % (bus, vid, pid, ver)
            try:
                raw = fcntl.ioctl(fd, EVIOCGUNIQ(64), b"\0" * 64)
                uniq = raw.split(b"\0", 1)[0].decode(errors="replace")
                if uniq:
                    dev_id += ":" + uniq
            except OSError:
                pass
            ev = fcntl.ioctl(fd, EVIOCGBIT(0, 8), b"\0" * 8)
            has_key = test_bit(ev, EV_KEY)
            has_rel = test_bit(ev, 0x02)
            has_abs = test_bit(ev, EV_ABS)
            abs_codes = []
            if has_abs:
                bits = fcntl.ioctl(fd, EVIOCGBIT(EV_ABS, 8), b"\0" * 8)
                abs_codes = [c for c in range(64) if test_bit(bits, c)]
            keybits = b""
            if has_key:
                keybits = fcntl.ioctl(fd, EVIOCGBIT(EV_KEY, 96), b"\0" * 96)
            kind = device_kind(has_abs, has_rel, keybits)
        finally:
            os.close(fd)
        return cls(path, name, dev_id, kind, abs_codes)


def event_index(path):
    digits = path.rsplit("event", 1)[-1]
    return int(digits) if digits.isdigit() else 0


def dedup_device_ids(path_ids):
    """[(path, id)] in eventN order -> ids; a repeated id gets
    "#event<N>" from its own node (DE10.md 5), so unplugging one twin does
    not rename the other."""
    seen = set()
    out = []
    for path, dev_id in path_ids:
        if dev_id in seen:
            out.append("%s#event%d" % (dev_id, event_index(path)))
        else:
            seen.add(dev_id)
            out.append(dev_id)
    return out


def scan_devices():
    devs = []
    for path in sorted(glob.glob(INPUT_GLOB), key=event_index):
        try:
            devs.append(Device.probe(path))
        except (OSError, ValueError, struct.error):
            continue
    ids = dedup_device_ids([(d.path, d.id) for d in devs])
    for dev, dev_id in zip(devs, ids):
        dev.id = dev_id
    return devs


def read_absinfo(fd, code):
    """(value, min, max, fuzz, flat, resolution)"""
    raw = fcntl.ioctl(fd, EVIOCGABS(code), b"\0" * 24)
    return struct.unpack("6i", raw)


def read_events(fd):
    """[(type, code, value)], or None when the device is gone."""
    try:
        data = os.read(fd, EVENT_SIZE * 64)
    except (BlockingIOError, InterruptedError):
        return []
    except OSError:
        return None
    out = []
    for off in range(0, len(data) - EVENT_SIZE + 1, EVENT_SIZE):
        _, _, etype, code, value = struct.unpack_from(EVENT_FMT, data, off)
        out.append((etype, code, value))
    return out


def drain(fd):
    while True:
        try:
            if not os.read(fd, 4096):
                return
        except OSError:
            return


# ------------------------------------------------------------ pad mapping ---
# the targets, in the file order of DE10.md 5 (the key is the map file's)

TARGETS = [
    ("DpadUp", "Dpad Up"),
    ("DpadDown", "Dpad Down"),
    ("DpadLeft", "Dpad Left"),
    ("DpadRight", "Dpad Right"),
    ("ButtonA", "Button A"),
    ("ButtonB", "Button B"),
    ("ButtonX", "Button X"),
    ("ButtonY", "Button Y"),
    ("ButtonZ", "Button Z"),
    ("ButtonStart", "Button Start"),
    ("ButtonL", "Button L (digital)"),
    ("ButtonR", "Button R (digital)"),
    ("TriggerL", "Trigger L (0..255)"),
    ("TriggerR", "Trigger R (0..255)"),
    ("StickX", "Stick X  (right +)"),
    ("StickY", "Stick Y  (up +)"),
    ("CStickX", "C-Stick X (right +)"),
    ("CStickY", "C-Stick Y (up +)"),
    ("ButtonExit", "Exit Emulator"),
    # (a keyboard's Print Screen does it w/o a mapping: nullGC's own)
    ("ButtonScreenshot", "Screenshot"),
]
TARGET_KEYS = [k for k, _ in TARGETS]
AXES = ("StickX", "StickY", "CStickX", "CStickY")
TRIGGERS = ("TriggerL", "TriggerR")
DEFAULT_DEADZONE = 12

# capture prompts name the direction to actuate; for the sticks the prompt
# is the POSITIVE end (right / up, pad_in.h's larger values), so an axis
# capture keeps its detected sign and a key capture is the positive half of
# a key pair, the negative asked second
CAPTURE_PROMPTS = {
    "DpadUp": "Press Up",
    "DpadDown": "Press Down",
    "DpadLeft": "Press Left",
    "DpadRight": "Press Right",
    "TriggerL": "Pull L",
    "TriggerR": "Pull R",
    "StickX": "Move Right",
    "StickY": "Move Up",
    "CStickX": "Move Right",
    "CStickY": "Move Up",
}
AXIS_NEG_PROMPTS = {"StickX": "Move Left", "StickY": "Move Down",
                    "CStickX": "Move Left", "CStickY": "Move Down"}


def _key(code):
    return {"kind": "key", "code": code}


def _abs(code, direction):
    return {"kind": "abs", "code": code, "dir": direction}


def _keys(neg, pos):
    return {"kind": "keypair", "neg": neg, "pos": pos}


DEFAULTS = {
    "gamepad": {
        "DpadUp": _abs(17, -1),         # ABS_HAT0Y
        "DpadDown": _abs(17, 1),
        "DpadLeft": _abs(16, -1),       # ABS_HAT0X
        "DpadRight": _abs(16, 1),
        "ButtonA": _key(0x130),         # BTN_SOUTH
        "ButtonB": _key(0x131),         # BTN_EAST
        "ButtonX": _key(0x133),         # BTN_NORTH
        "ButtonY": _key(0x134),         # BTN_WEST
        "ButtonZ": _key(0x137),         # BTN_TR
        "ButtonStart": _key(0x13b),     # BTN_START
        "TriggerL": _abs(2, 1),         # ABS_Z
        "TriggerR": _abs(5, 1),         # ABS_RZ
        "StickX": _abs(0, 1),           # ABS_X
        "StickY": _abs(1, -1),          # ABS_Y grows down
        "CStickX": _abs(3, 1),          # ABS_RX
        "CStickY": _abs(4, -1),         # ABS_RY
        "ButtonExit": _key(0x13c),      # BTN_MODE
    },
    "keyboard": {
        "DpadUp": _key(103),            # arrows
        "DpadDown": _key(108),
        "DpadLeft": _key(105),
        "DpadRight": _key(106),
        "ButtonA": _key(45),            # X
        "ButtonB": _key(44),            # Z
        "ButtonX": _key(31),            # S
        "ButtonY": _key(30),            # A
        "ButtonZ": _key(32),            # D
        "ButtonStart": _key(28),        # ENTER
        "ButtonL": _key(16),            # Q
        "ButtonR": _key(17),            # W
        "StickX": _keys(33, 35),        # F / H
        "StickY": _keys(34, 20),        # G / T
        "CStickX": _keys(36, 38),       # J / L
        "CStickY": _keys(37, 23),       # K / I
        "ButtonExit": _key(88),         # F12
    },
}


def default_mappings(kind):
    return dict(DEFAULTS.get(kind, {}))


def mapping_text(m):
    if m is None:
        return "-"
    if m["kind"] == "key":
        return key_name(m["code"])
    if m["kind"] == "keypair":
        neg = key_name(m["neg"]) if m["neg"] is not None else "-"
        pos = key_name(m["pos"]) if m["pos"] is not None else "-"
        return "%s / %s" % (neg, pos)
    return "%s %s" % (abs_name(m["code"]), "+" if m["dir"] > 0 else "-")


# DE10.md 5's values:
#   key:<code>                     a button / key
#   keys:<neg>:<pos>               a key pair driving an axis (-1 = unset)
#   abs:<code>:<dir>[:<min>:<max>] an absolute axis, dir 1 / -1, optional range

def encode_mapping(m):
    if m["kind"] == "key":
        return "key:%d" % m["code"]
    if m["kind"] == "keypair":
        return "keys:%d:%d" % (m["neg"] if m["neg"] is not None else -1,
                               m["pos"] if m["pos"] is not None else -1)
    lo, hi = m.get("min"), m.get("max")
    if lo is not None and hi is not None:
        return "abs:%d:%d:%d:%d" % (m["code"], m["dir"], lo, hi)
    return "abs:%d:%d" % (m["code"], m["dir"])


def decode_mapping(text):
    parts = text.strip().split(":")
    try:
        if parts[0] == "key" and len(parts) == 2:
            return _key(int(parts[1]))
        if parts[0] == "keys" and len(parts) == 3:
            neg, pos = int(parts[1]), int(parts[2])
            return _keys(neg if neg >= 0 else None, pos if pos >= 0 else None)
        if parts[0] == "abs" and len(parts) in (3, 5):
            m = _abs(int(parts[1]), 1 if int(parts[2]) >= 0 else -1)
            if len(parts) == 5:
                lo, hi = int(parts[3]), int(parts[4])
                if hi > lo:
                    m["min"], m["max"] = lo, hi
            return m
    except ValueError:
        pass
    return None


class PadMap:
    """device id -> mappings / port / deadzone. A device without an entry
    uses its kind's defaults; an empty mapping dict (after "Remove
    configuration") means not used. Stored as [inputN] sections."""

    def __init__(self):
        self.clear()

    def clear(self):
        self.config = {}
        self.ports = {}
        self.deadzones = {}

    def port(self, dev_id):
        return self.ports.get(dev_id, 0)

    def deadzone(self, dev_id):
        return self.deadzones.get(dev_id, DEFAULT_DEADZONE)

    def effective(self, dev):
        if dev.id in self.config:
            return self.config[dev.id]
        return default_mappings(dev.kind)

    def materialize(self, devices):
        """Connected devices w/o an entry get their kind's defaults."""
        for dev in devices:
            if dev.id not in self.config:
                d = default_mappings(dev.kind)
                if d:
                    self.config[dev.id] = d

    def entries(self):
        """[(id, port, deadzone, mappings)] of the devices in use."""
        return [(i, self.port(i), self.deadzone(i), m)
                for i, m in self.config.items() if m]


PADS = PadMap()


def _int_field(text, default, lo, hi):
    try:
        v = int(text)
    except (TypeError, ValueError):
        return default
    return v if lo <= v <= hi else default


def load_input_config(cfg, pads=None):
    pads = pads or PADS
    for section in cfg.sections():
        if not re.match(r"input\d+$", section):
            continue
        dev_id = cfg.get(section, "DeviceId", fallback="")
        if not dev_id:
            continue
        mappings = {}
        for target in TARGET_KEYS:
            val = cfg.get(section, target, fallback=None)
            if val:
                m = decode_mapping(val)
                if m is not None:
                    mappings[target] = m
        pads.config[dev_id] = mappings
        pads.ports[dev_id] = _int_field(cfg.get(section, "Port", fallback="0"),
                                        0, 0, 3)
        pads.deadzones[dev_id] = _int_field(
            cfg.get(section, "Deadzone", fallback=""), DEFAULT_DEADZONE, 0, 90)


def store_input_config(cfg, pads=None):
    """Rewrites the view's [inputN] sections from pads (no save)."""
    pads = pads or PADS
    for section in list(cfg.sections()):
        if re.match(r"input\d+$", section):
            cfg.remove_section(section)
    for n, (dev_id, mappings) in enumerate(pads.config.items()):
        section = "input%d" % n
        cfg.add_section(section)
        cfg.set(section, "DeviceId", dev_id)
        cfg.set(section, "Port", str(pads.port(dev_id)))
        cfg.set(section, "Deadzone", str(pads.deadzone(dev_id)))
        for target in TARGET_KEYS:
            m = mappings.get(target)
            if m is not None:
                cfg.set(section, target, encode_mapping(m))


def save_input_config(cfg, devices, pads=None):
    pads = pads or PADS
    pads.materialize(devices)
    store_input_config(cfg, pads)
    return save_cfg(cfg)


def pads_cfg_text(entries):
    """The --pad-map file (DE10.md 5): one [inputN] per device in use, every
    target listed, empty when unmapped."""
    out = []
    for n, (dev_id, port, deadzone, mappings) in enumerate(entries):
        if n:
            out.append("")
        out.append("[input%d]" % n)
        out.append("DeviceId = %s" % dev_id)
        out.append("Port = %d" % port)
        out.append("Deadzone = %d" % deadzone)
        for target in TARGET_KEYS:
            m = mappings.get(target)
            out.append(("%s = %s" % (target, encode_mapping(m))) if m
                       else "%s =" % target)
    return "\n".join(out) + "\n" if out else ""


def pads_count(setting, entries):
    """--pads: the setting, or auto = up to the highest mapped port."""
    if setting in ("1", "2", "3", "4"):
        return int(setting)
    return max([p for _, p, _, _ in entries] + [0]) + 1


def axis_capture(target, capture):
    """A stick target from capture(prompt) -> mapping or None: an axis keeps
    its sign (the prompt was the positive end); a key is the positive half
    of a key pair and the negative one is asked next."""
    m = capture(CAPTURE_PROMPTS[target])
    if m is None or m["kind"] != "key":
        return m
    m2 = capture(AXIS_NEG_PROMPTS[target])
    neg = m2["code"] if m2 is not None and m2["kind"] == "key" else None
    return _keys(neg, m["code"])


class InputDetector:
    """The first significant input (axis noise ignored), an axis before a
    key."""

    def __init__(self, fd, dev):
        self.fd = fd
        self.key = None         # the first key, and until when it waits
        self.key_until = 0
        self.abs_info = {}
        self.abs_base = {}
        for code in dev.abs_codes:
            try:
                info = read_absinfo(fd, code)
            except OSError:
                continue
            self.abs_info[code] = info
            self.abs_base[code] = info[0]

    def check(self, etype, code, value):
        if etype == EV_KEY and value == 1:
            return _key(code)
        if etype == EV_ABS:
            info = self.abs_info.get(code)
            if info is None:
                try:
                    info = read_absinfo(self.fd, code)
                except OSError:
                    return None
                self.abs_info[code] = info
                self.abs_base[code] = info[0]
            delta = value - self.abs_base[code]
            if abs(delta) >= max(1, (info[2] - info[1]) * 0.2):
                return {"kind": "abs", "code": code,
                        "dir": 1 if delta > 0 else -1,
                        "min": info[1], "max": info[2]}
        return None

    def feed(self, evs, now):
        """The events read (none: only the time) -> mapping or None yet."""
        for etype, code, value in evs:
            m = self.check(etype, code, value)
            if m is None:
                continue
            if m["kind"] == "abs":
                return m
            if self.key is None:
                self.key = m
                self.key_until = now + CAPTURE_AXIS_WAIT
        return self.key if now >= self.key_until else None


def capture_mapping(scr, dev, render, prompt="Waiting"):
    """Up to CAPTURE_SECONDS for an input on dev -> mapping or None."""
    try:
        fd = os.open(dev.path, os.O_RDONLY | os.O_NONBLOCK)
    except OSError:
        render("[error: cannot open device]")
        scr.refresh()
        time.sleep(1.0)
        return None
    try:
        drain(fd)
        det = InputDetector(fd, dev)
        scr.nodelay(True)
        deadline = time.monotonic() + CAPTURE_SECONDS
        while True:
            now = time.monotonic()
            if now >= deadline:
                return det.key
            render("[%s ... %d]" % (prompt, int(deadline - now) + 1))
            scr.refresh()
            scr.getch()  # the tty drained, captured keys don't reach menus
            r, _, _ = select.select([fd], [], [], 0.05)
            evs = read_events(fd) if r else []
            if evs is None:
                return None
            m = det.feed(evs, time.monotonic())
            if m:
                return m
    finally:
        scr.nodelay(False)
        os.close(fd)


class PadState:
    """A device's mappings applied to its events: the GC pad as the menus
    and the test screen see it."""

    def __init__(self, dev, fd, mappings):
        self.cfg = mappings
        self.absrange = {}
        for code in dev.abs_codes:
            try:
                info = read_absinfo(fd, code)
                self.absrange[code] = (info[1], info[2])
            except OSError:
                pass
        self.buttons = set()
        self.analog = dict((a, 0) for a in AXES)
        self.trig = dict((t, 0) for t in TRIGGERS)
        self.kp = {}
        self.by_key = {}
        self.by_abs = {}
        for target, m in mappings.items():
            if m["kind"] == "key":
                self.by_key.setdefault(m["code"], []).append((target, None))
            elif m["kind"] == "keypair":
                if m["neg"] is not None:
                    self.by_key.setdefault(m["neg"], []).append((target, 0))
                if m["pos"] is not None:
                    self.by_key.setdefault(m["pos"], []).append((target, 1))
            elif m["kind"] == "abs":
                self.by_abs.setdefault(m["code"], []).append((target, m))

    def feed(self, etype, code, value):
        if etype == EV_KEY:
            for target, side in self.by_key.get(code, []):
                if side is not None:
                    st = self.kp.setdefault(target, [False, False])
                    st[side] = bool(value)
                    self.analog[target] = (-127 if st[0] and not st[1] else
                                           127 if st[1] and not st[0] else 0)
                elif target in self.trig:
                    self.trig[target] = 255 if value else 0
                elif target in self.analog:
                    pass
                elif value:
                    self.buttons.add(target)
                else:
                    self.buttons.discard(target)
        elif etype == EV_ABS:
            for target, m in self.by_abs.get(code, []):
                lo, hi = m.get("min"), m.get("max")
                if lo is None or hi is None or hi <= lo:
                    lo, hi = self.absrange.get(code, (-32768, 32767))
                if hi <= lo:
                    continue
                norm = (value - lo) / float(hi - lo) * 2.0 - 1.0
                if m["dir"] < 0:
                    norm = -norm
                if target in self.analog:
                    self.analog[target] = max(-127, min(127,
                                                        int(round(norm * 127))))
                elif target in self.trig:
                    self.trig[target] = max(0, min(255, int(round(
                        (norm + 1) / 2 * 255))))
                elif norm > 0.5:
                    self.buttons.add(target)
                else:
                    self.buttons.discard(target)


# --------------------------------------------------------- evdev menu nav ---
# after DreamSTer Scripts/DreamSTer.sh NavPump: the mapped dpad moves, A
# confirms. Keyboards are not read here (their keys reach the tty already).
# A gamepad also takes the fallbacks below whose codes its map leaves free:
# a pad w/ BTN_DPAD_* instead of a hat, or a DirectInput pad (BTN_TRIGGER ..,
# no BTN_SOUTH) gets to Pad Mapping w/o a keyboard.

NAV_KEYS = {
    "DpadUp": curses.KEY_UP,
    "DpadDown": curses.KEY_DOWN,
    "DpadLeft": curses.KEY_LEFT,
    "DpadRight": curses.KEY_RIGHT,
    "ButtonA": 10,
}
NAV_FALLBACK_KEYS = (
    (0x220, "DpadUp"), (0x221, "DpadDown"),             # BTN_DPAD_*
    (0x222, "DpadLeft"), (0x223, "DpadRight"),
    (0x130, "ButtonA"), (0x120, "ButtonA"),             # BTN_SOUTH, TRIGGER
    (0x121, "ButtonA"),                                 # BTN_THUMB
)
NAV_FALLBACK_ABS = (
    ("DpadUp", _abs(17, -1)), ("DpadDown", _abs(17, 1)),    # ABS_HAT0Y
    ("DpadLeft", _abs(16, -1)), ("DpadRight", _abs(16, 1)),  # ABS_HAT0X
)
NAV_REPEAT = ("DpadUp", "DpadDown", "DpadLeft", "DpadRight")
NAV_REPEAT_DELAY = 0.40
NAV_REPEAT_RATE = 0.11


def nav_fallbacks(mappings):
    """([(key code, target)], [(target, abs mapping)]): the fallbacks whose
    codes the map does not use."""
    keys, axes = set(), set()
    for m in mappings.values():
        if m["kind"] == "key":
            keys.add(m["code"])
        elif m["kind"] == "keypair":
            keys.update(c for c in (m["neg"], m["pos"]) if c is not None)
        elif m["kind"] == "abs":
            axes.add(m["code"])
    return ([(c, t) for c, t in NAV_FALLBACK_KEYS if c not in keys],
            [(t, m) for t, m in NAV_FALLBACK_ABS if m["code"] not in axes])


def nav_state(dev, fd, mappings):
    """The PadState the menus read: the map, plus the fallbacks on a
    gamepad."""
    st = PadState(dev, fd, mappings)
    if dev.kind == "gamepad":
        keys, axes = nav_fallbacks(mappings)
        for code, target in keys:
            st.by_key.setdefault(code, []).append((target, None))
        for target, m in axes:
            st.by_abs.setdefault(m["code"], []).append((target, m))
    return st


class NavPump:
    def __init__(self):
        self.states = {}
        self.queue = []
        self.held = {}
        for dev in scan_devices():
            if dev.kind == "keyboard":
                continue
            mappings = PADS.effective(dev)
            if dev.kind != "gamepad" and \
                    not any(t in mappings for t in NAV_KEYS):
                continue
            try:
                fd = os.open(dev.path, os.O_RDONLY | os.O_NONBLOCK)
            except OSError:
                continue
            drain(fd)
            self.states[fd] = nav_state(dev, fd, mappings)

    def close(self):
        for fd in self.states:
            os.close(fd)
        self.states = {}
        self.queue = []
        self.held = {}

    def fds(self):
        return list(self.states)

    def pump(self):
        now = time.monotonic()
        for fd in list(self.states):
            st = self.states[fd]
            evs = read_events(fd)
            if evs is None:
                os.close(fd)
                del self.states[fd]
                continue
            if not evs:
                continue
            before = set(st.buttons)
            for etype, code, value in evs:
                st.feed(etype, code, value)
            for target in st.buttons - before:
                if target in NAV_KEYS:
                    self.queue.append(NAV_KEYS[target])
                    if target in NAV_REPEAT:
                        self.held[(fd, target)] = now + NAV_REPEAT_DELAY
        for key in list(self.held):
            fd, target = key
            st = self.states.get(fd)
            if st is None or target not in st.buttons:
                del self.held[key]
            elif now >= self.held[key]:
                self.queue.append(NAV_KEYS[target])
                self.held[key] = now + NAV_REPEAT_RATE

    def next_key(self):
        self.pump()
        return self.queue.pop(0) if self.queue else None

    def flush(self):
        self.pump()
        self.queue = []
        self.held = {}


NAV = [None]


def nav_flush():
    if NAV[0] is not None:
        NAV[0].flush()


def rebuild_nav():
    if NAV[0] is not None:
        NAV[0].close()
        NAV[0] = NavPump()


def nav_getch(scr):
    """Blocking getch that also takes evdev navigation."""
    nav = NAV[0]
    empty = 0
    while True:
        if nav is not None:
            ch = nav.next_key()
            if ch is not None:
                return ch
        rl = [0] + (nav.fds() if nav else [])
        timeout = 0.05 if (nav and nav.held) else 1.0
        try:
            r, _, _ = select.select(rl, [], [], timeout)
        except OSError:
            r = []
        scr.timeout(60 if 0 in r else 0)
        ch = scr.getch()
        scr.timeout(-1)
        if ch != -1:
            return ch
        # stdin at EOF reads ready forever: back off
        empty = empty + 1 if 0 in r else 0
        if empty >= 4:
            time.sleep(0.05)


# -------------------------------------------------------------- curses ui ---

C_TITLE = 1
C_ERROR = 2
C_SEL = 3
C_HEADER = 4
C_DIM = 5
C_VALUE = 6
C_LOGO = 7


def init_colors():
    if not curses.has_colors():
        return
    curses.start_color()
    curses.use_default_colors()

    def pair(idn, fg, bg):
        try:
            curses.init_pair(idn, fg, bg)
        except curses.error:
            pass

    pair(C_TITLE, curses.COLOR_CYAN, -1)
    pair(C_ERROR, curses.COLOR_RED, -1)
    pair(C_SEL, curses.COLOR_BLACK, curses.COLOR_CYAN)
    pair(C_HEADER, curses.COLOR_YELLOW, -1)
    pair(C_DIM, curses.COLOR_WHITE, -1)
    pair(C_VALUE, curses.COLOR_GREEN, -1)
    pair(C_LOGO, curses.COLOR_MAGENTA, -1)


def color(pair, extra=0):
    if curses.has_colors():
        return curses.color_pair(pair) | extra
    return extra


def safe_addstr(scr, y, x, text, attr=0):
    h, w = scr.getmaxyx()
    if y < 0 or y >= h or x >= w:
        return
    try:
        scr.addstr(y, x, text[: max(0, w - x - 1)], attr)
    except curses.error:
        pass


def draw_title(scr, subtitle="", art=False):
    _, w = scr.getmaxyx()
    scr.erase()
    if art:
        for y, line in enumerate(_ART):
            safe_addstr(scr, y, max(0, (w - len(line)) // 2), line,
                        color(C_LOGO, curses.A_BOLD))
        y = len(_ART)
        ver = "%s on clipper-rtl-lite" % NULLGC_VERSION
        safe_addstr(scr, y, max(0, (w - len(ver)) // 2), ver, color(C_DIM))
        y += 1
    else:
        safe_addstr(scr, 0, max(0, (w - len(TITLE)) // 2), TITLE,
                    color(C_TITLE, curses.A_BOLD))
        y = 1
    if subtitle:
        safe_addstr(scr, y, max(0, (w - len(subtitle)) // 2), subtitle,
                    color(C_DIM))
    safe_addstr(scr, y + 1, 0, "-" * (w - 1), color(C_DIM))


def draw_row(scr, y, text, value, selected, enabled=True):
    _, w = scr.getmaxyx()
    if not enabled:
        safe_addstr(scr, y, 4, ("> " if selected else "  ") + text,
                    color(C_DIM))
        if value:
            safe_addstr(scr, y, 6 + len(text) + 2, value, color(C_DIM))
    elif selected:
        safe_addstr(scr, y, 1, " " * (w - 3), color(C_SEL))
        safe_addstr(scr, y, 4, "> " + text, color(C_SEL, curses.A_BOLD))
        if value:
            safe_addstr(scr, y, 6 + len(text) + 2, value,
                        color(C_SEL, curses.A_BOLD))
    else:
        safe_addstr(scr, y, 6, text)
        if value:
            safe_addstr(scr, y, 6 + len(text) + 2, value, color(C_VALUE))


def error_screen(scr, lines):
    draw_title(scr)
    h, w = scr.getmaxyx()
    y = h // 2 - len(lines) // 2
    for i, line in enumerate(lines):
        safe_addstr(scr, y + i, max(0, (w - len(line)) // 2), line,
                    color(C_ERROR, curses.A_BOLD))
    msg = "Press any button"
    safe_addstr(scr, y + len(lines) + 2, max(0, (w - len(msg)) // 2), msg,
                color(C_DIM))
    scr.refresh()
    nav_getch(scr)


def text_screen(scr, subtitle, lines):
    """Lines as they are (cut at the width), any button back."""
    draw_title(scr, subtitle)
    h, w = scr.getmaxyx()
    for i, line in enumerate(lines[:max(0, h - 5)]):
        safe_addstr(scr, 3 + i, 1, line[:max(0, w - 2)],
                    curses.A_BOLD if i == 0 else 0)
    safe_addstr(scr, h - 1, 1, "Press any button", color(C_DIM))
    scr.refresh()
    nav_getch(scr)


def confirm_screen(scr, lines, subtitle="Are you sure?", yes="Yes", no="No"):
    """Two-way dialog, True on yes; starts on no."""
    sel = 1
    while True:
        draw_title(scr, subtitle)
        h, w = scr.getmaxyx()
        y = max(4, h // 2 - len(lines) // 2 - 2)
        for i, line in enumerate(lines):
            safe_addstr(scr, y + i, max(0, (w - len(line)) // 2), line,
                        curses.A_BOLD if i == 0 else 0)
        yb = min(h - 3, y + len(lines) + 2)
        x = max(0, w // 2 - 14)
        for i, lab in enumerate(("  %s  " % yes, "  %s  " % no)):
            if i == sel:
                safe_addstr(scr, yb, x, "> " + lab, color(C_SEL, curses.A_BOLD))
            else:
                safe_addstr(scr, yb, x, "  " + lab)
            x += len(lab) + 8
        safe_addstr(scr, h - 1, 1, "LEFT/RIGHT: select   ENTER/A: confirm",
                    color(C_DIM))
        scr.refresh()
        ch = nav_getch(scr)
        if ch in (curses.KEY_LEFT, curses.KEY_RIGHT, curses.KEY_UP,
                  curses.KEY_DOWN):
            sel ^= 1
        elif ch in KEY_ENTER:
            return sel == 0


def list_screen(scr, subtitle, rows, render, sel=0, footer=""):
    """A scrolling list. rows: tuples whose [0] is the kind ("header" rows
    are not selectable); render(row, y, selected) draws one. Returns
    (key, row index) for each key; the caller loops."""
    selectable = [i for i, r in enumerate(rows) if r[0] != "header"]
    top = 0
    while True:
        draw_title(scr, subtitle)
        h, _ = scr.getmaxyx()
        list_top = 3
        list_h = max(1, h - list_top - 2)
        cur = selectable[sel]
        if cur < top:
            top = cur
        if cur >= top + list_h:
            top = cur - list_h + 1
        top = max(0, min(top, max(0, len(rows) - list_h)))
        for i in range(top, min(len(rows), top + list_h)):
            y = list_top + i - top
            if rows[i][0] == "header":
                safe_addstr(scr, y, 2, "[ %s ]" % rows[i][1],
                            color(C_HEADER, curses.A_BOLD))
            else:
                render(rows[i], y, i == cur)
        safe_addstr(scr, h - 1, 1, footer or
                    "UP/DOWN: select   LEFT/RIGHT/ENTER/A: change",
                    color(C_DIM))
        scr.refresh()
        ch = nav_getch(scr)
        if ch == curses.KEY_UP:
            sel = (sel - 1) % len(selectable)
        elif ch == curses.KEY_DOWN:
            sel = (sel + 1) % len(selectable)
        else:
            return ch, sel, selectable[sel]


def main_menu_screen(scr, games, game_dirs):
    """("configure",), ("lastrun",), ("game", label, path) or None to
    exit."""
    system_rows = [("configure", "Configure")]
    if last_run_lines():
        system_rows.append(("lastrun", "Last Run"))
    system_rows.append(("exit", "Exit To MiSTer"))
    sel = len(system_rows) if games else 0
    game_top = 0
    while True:
        source = (game_dirs[0] if len(game_dirs) == 1
                  else "%d folders" % len(game_dirs))
        draw_title(scr, "%d game(s) found in %s" % (len(games), source),
                   art=True)
        h, w = scr.getmaxyx()
        list_top = len(_ART) + 3
        game_header_y = list_top + len(system_rows) + 1
        game_list_top = game_header_y + 1
        game_list_h = max(1, h - game_list_top - 2)
        if sel >= len(system_rows):
            gs = sel - len(system_rows)
            if gs < game_top:
                game_top = gs
            elif gs >= game_top + game_list_h:
                game_top = gs - game_list_h + 1
            game_top = max(0, min(game_top, max(0, len(games) - game_list_h)))
        safe_addstr(scr, list_top, 2, "[ System ]",
                    color(C_HEADER, curses.A_BOLD))
        for i, (_, text) in enumerate(system_rows):
            draw_row(scr, list_top + i + 1, text, "", i == sel)
        safe_addstr(scr, game_header_y, 2, "[ Disc Images ]",
                    color(C_HEADER, curses.A_BOLD))
        if not games:
            safe_addstr(scr, game_list_top, 6,
                        "(no .iso / .gcm under %s)" % source, color(C_DIM))
        for i in range(game_top, min(len(games), game_top + game_list_h)):
            draw_row(scr, game_list_top + i - game_top, games[i][0], "",
                     i + len(system_rows) == sel)
        safe_addstr(scr, h - 1, 1,
                    "UP/DOWN: select   LEFT/RIGHT: page   ENTER/A: select",
                    color(C_DIM))
        scr.refresh()
        n = len(system_rows) + len(games)
        ch = nav_getch(scr)
        if ch == curses.KEY_UP:
            sel = (sel - 1) % n
        elif ch == curses.KEY_DOWN:
            sel = (sel + 1) % n
        elif ch in (curses.KEY_LEFT, curses.KEY_RIGHT) and \
                sel >= len(system_rows):
            delta = max(1, game_list_h // 2)
            gs = sel - len(system_rows) + (-delta if ch == curses.KEY_LEFT
                                           else delta)
            sel = len(system_rows) + max(0, min(len(games) - 1, gs))
        elif ch in KEY_ENTER:
            if sel < len(system_rows):
                kind = system_rows[sel][0]
                return None if kind == "exit" else (kind,)
            label, path = games[sel - len(system_rows)]
            return ("game", label, path)


OVERCLOCK_WARNING = [
    "Enable the 1 GHz CPU overclock?",
    "",
    "This runs the DE10-Nano's HPS above its stock",
    "800 MHz. It may be unstable on some boards.",
    "The stock clock is restored when nullGC exits.",
]
CLIPPER_OC_WARNING = [
    "Run the clipper core overclocked?",
    "",
    "The FPGA renderer runs about 40% above the clock",
    "its timing is closed at. It is not timing closed",
    "there: glitches, wrong pixels or hangs are",
    "possible. Set Clipper Clock back to Normal to",
    "return to the timing-closed clock.",
]
ILACE_WARNING = [
    "Send interlaced games at 31 kHz?",
    "",
    "Only for a monitor that takes both 15 kHz and",
    "31 kHz. The output changes between the two by",
    "itself, with the game. 31 kHz can damage a TV",
    "or monitor that is made for 15 kHz only.",
]
RESTORE_WARNING = [
    "Restore all global settings to their defaults?",
    "",
    "Every option and all saved pad mappings are",
    "reset. This cannot be undone.",
]
RESET_TO_GLOBAL_WARNING = [
    "Reset this game's settings?",
    "",
    "Every option and the pad mappings go back to",
    "Use Global. This cannot be undone.",
]
VERSION_WARNING = [
    "Configuration reset required",
    "",
    "nullGC.CFG was written by a different release",
    "(expected version %s)." % CFG_VERSION,
    "",
    "OK resets ALL nullGC configuration to defaults.",
    "Exit returns to MiSTer, leaving it untouched.",
]


def test_screen(scr, devices, subtitle):
    """Live view of the mapped GC pads."""
    fds = {}
    for dev in devices:
        try:
            fd = os.open(dev.path, os.O_RDONLY | os.O_NONBLOCK)
        except OSError:
            continue
        drain(fd)
        fds[fd] = (dev, PadState(dev, fd, PADS.effective(dev)))
    scr.nodelay(True)
    a_prev = {}
    try:
        while True:
            if scr.getch() in KEY_ENTER:
                return
            if fds:
                r, _, _ = select.select(list(fds), [], [], 0.05)
                for fd in r:
                    evs = read_events(fd)
                    if evs is None:
                        os.close(fd)
                        del fds[fd]
                        continue
                    for etype, code, value in evs:
                        fds[fd][1].feed(etype, code, value)
            else:
                time.sleep(0.05)
            # a fresh A press leaves (armed once A was seen released)
            for fd, (_, st) in fds.items():
                a_now = "ButtonA" in st.buttons
                if a_now and not a_prev.get(fd, True):
                    return
                a_prev[fd] = a_now
            draw_title(scr, subtitle)
            h, _ = scr.getmaxyx()
            safe_addstr(scr, 3, 2, "> Back", color(C_SEL, curses.A_BOLD))
            y = 5
            for dev, st in fds.values():
                safe_addstr(scr, y, 2, "%s  [%s]  %s" % (
                    dev.name[:40], dev.id, "Port %d" % (PADS.port(dev.id) + 1)
                    if st.cfg else "(not used)"), curses.A_BOLD)
                y += 1
                held = " ".join(t.replace("Button", "").replace("Dpad", "D-")
                                for t in TARGET_KEYS if t in st.buttons)
                safe_addstr(scr, y, 4, "Held: %s" % (held or "-"))
                y += 1
                safe_addstr(scr, y, 4, "Stick %+4d %+4d  C %+4d %+4d  "
                            "L %3d R %3d" % (
                                st.analog["StickX"], st.analog["StickY"],
                                st.analog["CStickX"], st.analog["CStickY"],
                                st.trig["TriggerL"], st.trig["TriggerR"]),
                            color(C_VALUE))
                y += 2
            safe_addstr(scr, h - 1, 1, "Press buttons / move sticks   "
                        "ENTER/A: back", color(C_DIM))
            scr.refresh()
    finally:
        scr.nodelay(False)
        for fd in fds:
            os.close(fd)


def device_screen(scr, dev, cfg, devices):
    rows = [("back",), ("header", "General"), ("test",), ("port",),
            ("deadzone",), ("header", "Mappings")]
    rows += [("map", key, label) for key, label in TARGETS]
    rows += [("header", "Danger Zone"), ("remove",)]
    capture = {"idx": None, "text": ""}
    state = {"sel": 0}

    def render(row, y, selected):
        mappings = PADS.effective(dev)
        kind = row[0]
        if kind == "back":
            draw_row(scr, y, "Back", "", selected)
        elif kind == "test":
            draw_row(scr, y, "Test this device", "", selected)
        elif kind == "port":
            draw_row(scr, y, "%-24s" % "GC Port",
                     "< Port %d >" % (PADS.port(dev.id) + 1), selected)
        elif kind == "deadzone":
            draw_row(scr, y, "%-24s" % "Stick Deadzone",
                     "< %d%% >" % PADS.deadzone(dev.id), selected)
        elif kind == "remove":
            draw_row(scr, y, "Remove configuration", "", selected)
        else:
            value = mapping_text(mappings.get(row[1]))
            if rows.index(row) == capture["idx"]:
                value = capture["text"]
            draw_row(scr, y, "%-24s" % row[2], value, selected)

    def own():
        if dev.id not in PADS.config:
            PADS.config[dev.id] = default_mappings(dev.kind)
        return PADS.config[dev.id]

    while True:
        ch, state["sel"], idx = list_screen(
            scr, "%s  [%s]" % (dev.name, dev.id), rows, render, state["sel"],
            "UP/DOWN: select   ENTER/A: map   LEFT/RIGHT: port / deadzone")
        row = rows[idx]
        lr = ch in (curses.KEY_LEFT, curses.KEY_RIGHT)
        step = -1 if ch == curses.KEY_LEFT else 1
        if row[0] == "port" and (lr or ch in KEY_ENTER):
            own()
            PADS.ports[dev.id] = (PADS.port(dev.id) + step) % 4
            save_input_config(cfg, devices)
        elif row[0] == "deadzone" and (lr or ch in KEY_ENTER):
            own()
            PADS.deadzones[dev.id] = max(0, min(50, PADS.deadzone(dev.id)
                                                + 2 * step))
            save_input_config(cfg, devices)
        elif ch not in KEY_ENTER:
            continue
        elif row[0] == "back":
            return
        elif row[0] == "test":
            test_screen(scr, [dev], "Testing: %s" % dev.name)
            nav_flush()
        elif row[0] == "remove":
            PADS.config[dev.id] = {}
            save_input_config(cfg, devices)
        elif row[0] == "map":
            target = row[1]

            def cap(prompt):
                def show(text):
                    capture["idx"], capture["text"] = idx, text
                    draw_title(scr, dev.name)
                    render(row, 4, True)
                return capture_mapping(scr, dev, show, prompt)

            if target in AXES:
                m = axis_capture(target, cap)
            else:
                m = cap(CAPTURE_PROMPTS.get(target, "Press"))
            capture["idx"] = None
            if m is not None:
                own()[target] = m
                save_input_config(cfg, devices)
            nav_flush()


def input_mapper(scr, cfg):
    while True:
        devices = scan_devices()
        rows = [("back",), ("test",), ("header", "Input Devices")]
        rows += [("dev", d) for d in devices]

        def render(row, y, selected):
            if row[0] == "back":
                draw_row(scr, y, "Back", "", selected)
            elif row[0] == "test":
                draw_row(scr, y, "Test (all devices)", "", selected)
            else:
                d = row[1]
                active = ("[Port %d]" % (PADS.port(d.id) + 1)
                          if PADS.effective(d) else "")
                draw_row(scr, y, "%-30s %-9s %s" % (d.name[:30], d.kind,
                                                    active), "", selected)

        ch, _, idx = list_screen(scr, "%d input device(s)" % len(devices),
                                 rows, render, 0,
                                 "UP/DOWN: select   ENTER/A: open   "
                                 "(changes save automatically)")
        if ch not in KEY_ENTER:
            continue
        row = rows[idx]
        if row[0] == "back":
            return
        if row[0] == "test":
            test_screen(scr, devices, "Testing all devices")
            nav_flush()
        else:
            device_screen(scr, row[1], cfg, devices)


def configure_screen(scr, cfg, subtitle, launch=False):
    """Options on the global or a game view; with launch=True a Launch row
    on top: True to launch."""
    game_scope = cfg._game is not None
    rows = [("launch",)] if launch else []
    rows += [("back",), ("header", "nullGC"), ("opt", CPU_OPT),
             ("opt", IDLE_OPT), ("opt", FP_OPT), ("opt", SMC_OPT),
             ("opt", RGN_OPT), ("opt", CYC_OPT), ("opt", IRQ_OPT),
             ("opt", DISC_OPT),
             ("opt", GXB_OPT), ("opt", GX_OPT), ("opt", GXS_OPT),
             ("opt", FIQ_OPT),
             ("header", "Controllers"), ("opt", PADS_OPT)]
    if game_scope:
        rows += [("inputsrc",)]
    rows += [("inputmap",), ("header", "DE10-Nano"), ("opt", OVERCLOCK_OPT),
             ("opt", GRAM_OPT),
             ("opt", CLIPPER_CLOCK_OPT), ("opt", HDMI_OPT),
             ("opt", ILACE_OPT), ("opt", SYNC_OPT),
             ("opt", LOCK_OPT),
             ("opt", SCAN_OPT),
             ("opt", WEAVE_OPT), ("opt", STATS_OPT),
             ("opt", VERTS_OPT), ("opt", DSP_OPT),
             ("opt", TIMEREC_OPT), ("opt", FPS_OPT), ("opt", LIMIT_OPT),
             ("opt", STRETCH_OPT),
             ("header", "Danger Zone"), ("restore",)]
    state = {"sel": 0}

    def enabled(row):
        if row[0] == "inputmap" and game_scope:
            return input_mapping_per_game(cfg)
        if row[0] == "opt":
            return row[1].enabled(cfg)
        return True

    def render(row, y, selected):
        kind = row[0]
        if kind == "launch":
            draw_row(scr, y, "Launch", "", selected)
        elif kind == "back":
            draw_row(scr, y, "Back", "", selected)
        elif kind == "inputmap":
            draw_row(scr, y, "Pad Mapping ...", "", selected, enabled(row))
        elif kind == "restore":
            draw_row(scr, y, "Reset To Global Settings" if game_scope
                     else "Restore Defaults", "", selected)
        elif kind == "inputsrc":
            draw_row(scr, y, "%-24s" % "Pad Mapping Source",
                     "< %s >" % ("Per Game" if input_mapping_per_game(cfg)
                                 else "Use Global"), selected)
        else:
            draw_row(scr, y, "%-24s" % row[1].label,
                     "< %s >" % option_display(cfg, row[1]), selected,
                     enabled(row))

    while True:
        ch, state["sel"], idx = list_screen(scr, subtitle, rows, render,
                                            state["sel"])
        row = rows[idx]
        if ch in KEY_ENTER and row[0] == "launch":
            return True
        if ch in KEY_ENTER and row[0] == "back":
            return False
        if ch in KEY_ENTER and row[0] == "inputmap":
            if enabled(row):
                input_mapper(scr, cfg)
                rebuild_nav()
        elif ch in KEY_ENTER and row[0] == "restore":
            if game_scope:
                if confirm_screen(scr, RESET_TO_GLOBAL_WARNING, "Danger Zone"):
                    clear_game_overrides(cfg)
                    rebuild_nav()
            elif confirm_screen(scr, RESTORE_WARNING, "Danger Zone"):
                restore_defaults(cfg)
                rebuild_nav()
        elif ch in (curses.KEY_LEFT, curses.KEY_RIGHT) or ch in KEY_ENTER:
            if row[0] == "inputsrc":
                set_input_mapping_per_game(cfg,
                                           not input_mapping_per_game(cfg))
                rebuild_nav()
                save_cfg(cfg)
            elif row[0] == "opt" and enabled(row):
                opt = row[1]
                new = next_option_value(cfg, opt,
                                        -1 if ch == curses.KEY_LEFT else 1)
                if opt is OVERCLOCK_OPT and new == "on" and not confirm_screen(
                        scr, OVERCLOCK_WARNING, "DE10-Nano Overclock"):
                    continue
                if opt is CLIPPER_CLOCK_OPT and new == "oc" and \
                        not confirm_screen(scr, CLIPPER_OC_WARNING,
                                           "Clipper Overclock"):
                    continue
                if opt is ILACE_OPT and new == "progressive" and \
                        not confirm_screen(scr, ILACE_WARNING,
                                           "Interlaced Games"):
                    continue
                set_option_value(cfg, opt, new)
                save_cfg(cfg)


def ui(scr):
    """The curses UI: (store, game path) to launch, or None."""
    curses.curs_set(0)
    scr.keypad(True)
    try:
        curses.set_escdelay(50)
    except AttributeError:
        pass
    init_colors()
    NAV[0] = NavPump()
    try:
        return ui_loop(scr)
    finally:
        if NAV[0] is not None:
            NAV[0].close()
            NAV[0] = None


NO_EXIT_ERROR = [
    "No connected controller has Exit Emulator mapped:",
    "the game could only be stopped over ssh.",
    "Configure -> Pad Mapping: map Exit Emulator first.",
]


def exit_mapped(view):
    """A connected device w/ Exit Emulator in view's map (PADS left as
    launch() sets it up)."""
    PADS.clear()
    load_input_config(view)
    devices = scan_devices()
    PADS.materialize(devices)
    return bool(exit_devices(devices))


def ui_loop(scr):
    store = open_store()
    cfg = global_view(store)
    if cfg.get("nullgc", "Version", fallback="").strip() != CFG_VERSION:
        if not confirm_screen(scr, VERSION_WARNING, "Configuration Reset",
                              yes="OK", no="Exit"):
            return None
        cfg, ok = reset_all_configuration(store)
        if not ok:
            error_screen(scr, ["ERROR: cannot write", STORE_PATH,
                               "(read-only media?)"])
            return None
    PADS.clear()
    load_input_config(cfg)
    rebuild_nav()

    game_dirs = resolve_game_dirs(cfg)
    games = scan_games(game_dirs)
    if should_wait_for_external(cfg, game_dirs, games):
        wait = startup_storage_wait_seconds()
        if wait > 0:
            draw_title(scr, "Waiting for USB/NVMe game storage...")
            scr.refresh()
            external = wait_for_external_game_dir(wait)
            if external:
                game_dirs = [external]
                games = scan_games(game_dirs)

    while True:
        PADS.clear()
        load_input_config(cfg)
        res = main_menu_screen(scr, games, game_dirs)
        if res is None:
            return None
        if res[0] == "configure":
            configure_screen(scr, cfg, "Configure")
            continue
        if res[0] == "lastrun":
            text_screen(scr, "Last Run (%s)" % log_path(), last_run_lines())
            continue
        view = game_view(store, res[2])
        PADS.clear()
        load_input_config(view)
        if configure_screen(scr, view, res[1], launch=True):
            if not over_ssh() and not exit_mapped(view):
                error_screen(scr, NO_EXIT_ERROR)
                continue
            err = dsp_error(view)
            if err:
                error_screen(scr, err)
                continue
            return store, res[2]


def run_ui():
    try:
        return curses.wrapper(ui)
    except curses.error as e:
        # a signal's SystemExit (a dropped ssh: the tty is gone) makes the
        # wrapper's nocbreak fail; the exit is what goes on
        if isinstance(e.__context__, (SystemExit, KeyboardInterrupt)):
            raise e.__context__
        raise


# ---------------------------------------------------------------- launch ---

CHILD = [None]  # the running child, killed on every way out
TIMED_OUT = 124  # run()'s status when the child did not end in time
# the way out's own timeouts (a stalled lw bridge read must not hang it)
LOAD_TIMEOUT = 60.0
POST_TIMEOUT = 20.0


def _stdio_to_devnull():
    """The tty is gone (ssh dropped): 0 / 1 / 2 to /dev/null, so later
    output (ours, the children's) goes nowhere instead of failing."""
    try:
        fd = os.open(os.devnull, os.O_RDWR)
    except OSError:
        return
    for n in (0, 1, 2):
        try:
            os.dup2(fd, n)
        except OSError:
            pass
    if fd > 2:
        os.close(fd)


STDIO_FD_SWAP = [True]  # the tests keep their own fds


def say(*args, **kw):
    """print, never raising: the way back must not die on a dead tty (EIO
    once ssh drops)."""
    try:
        print(*args, **kw)
        sys.stdout.flush()
    except (OSError, ValueError):
        if STDIO_FD_SWAP[0]:
            _stdio_to_devnull()


def stop_child(timeout=5.0):
    """SIGTERM (nullGC: gc_stop, the core idled, VI off), then SIGKILL; a
    child stuck in the kernel (D state) is given up on."""
    p = CHILD[0]
    if p is None:
        return
    CHILD[0] = None
    if p.poll() is not None:
        return
    try:
        p.terminate()
        p.wait(timeout)
    except subprocess.TimeoutExpired:
        try:
            p.kill()
            p.wait(timeout)
        except (subprocess.TimeoutExpired, OSError):
            say("pid %d does not die, left behind" % p.pid)
    except OSError:
        pass


def run(cmd, timeout=None, **kw):
    """Runs cmd, returns its status (TIMED_OUT when it was stopped after
    timeout s). A signal / exception while it runs stops it before the
    exception goes on. The child is in its own session, stdin /dev/null:
    a tty hangup is ours to handle (SIGTERM to it), not the default
    action's."""
    say("+ " + " ".join(cmd))
    kw.setdefault("stdin", subprocess.DEVNULL)
    kw.setdefault("start_new_session", True)
    CHILD[0] = subprocess.Popen(cmd, **kw)
    try:
        status = CHILD[0].wait(timeout)
    except subprocess.TimeoutExpired:
        say("%s: no answer in %gs, stopped" % (cmd[0], timeout))
        stop_child()
        return TIMED_OUT
    except BaseException:
        stop_child()
        raise
    CHILD[0] = None
    return status


def start_detached(cmd, cwd):
    with open(os.devnull, "rb+") as devnull:
        subprocess.Popen(cmd, cwd=cwd, stdin=devnull, stdout=devnull,
                         stderr=devnull, start_new_session=True)


# after DreamSTer Scripts/DreamSTer.sh: the MiSTer that launched us is our
# parent; else killall / MISTER_BIN
MISTER = {"pid": None, "exe": None}


def detect_parent_mister():
    ppid = os.getppid()
    try:
        exe = os.readlink("/proc/%d/exe" % ppid)
    except OSError:
        return
    exe = exe.replace(" (deleted)", "")
    if os.path.basename(exe) == os.path.basename(MISTER_BIN):
        MISTER["pid"] = ppid
        MISTER["exe"] = exe


def _proc_running(pid):
    try:
        with open("/proc/%d/stat" % pid) as f:
            return f.read().rsplit(") ", 1)[1][0] != "Z"
    except (OSError, IndexError):
        return False


def mister_running():
    if MISTER["pid"] is not None:
        return _proc_running(MISTER["pid"])
    return subprocess.call(["pidof", "MiSTer"], stdout=subprocess.DEVNULL,
                           stderr=subprocess.DEVNULL) == 0


def kill_mister():
    pid = MISTER["pid"]
    if pid is not None:
        try:
            os.kill(pid, signal.SIGTERM)
        except OSError:
            pass
        for _ in range(20):
            if not _proc_running(pid):
                return
            time.sleep(0.1)
        try:
            os.kill(pid, signal.SIGKILL)
        except OSError:
            pass
        return
    subprocess.call(["killall", "MiSTer"], stdout=subprocess.DEVNULL,
                    stderr=subprocess.DEVNULL)
    for _ in range(20):
        if not mister_running():
            return
        time.sleep(0.1)


def restart_mister():
    """menu.rbf back in the FPGA (clipper-load: any rbf, MiSTer's header
    too), MiSTer back up. Never raises."""
    say("\nrestarting MiSTer...")
    try:
        if run([clipper_load(), MENU_RBF], timeout=LOAD_TIMEOUT,
               cwd=NULLGC_DIR):
            say("menu core reload failed (a reboot gives MiSTer back)")
    except Exception as e:
        say("menu core reload failed: %s (a reboot gives MiSTer back)" % e)
    mister = MISTER["exe"] or MISTER_BIN
    try:
        if mister_running():
            say("MiSTer still running, not started again")
            return
        start_detached([mister], os.path.dirname(mister))
    except Exception as e:
        say("MiSTer restart failed: %s" % e)


def _cpufreq_read(name):
    try:
        with open(os.path.join(CPUFREQ_DIR, name)) as f:
            return f.read().strip()
    except OSError:
        return None


def _cpufreq_write(name, value):
    try:
        with open(os.path.join(CPUFREQ_DIR, name), "w") as f:
            f.write(value)
        return True
    except OSError as e:
        say("cpufreq: %s <- %s failed: %s" % (name, value, e))
        return False


def overclock_on():
    """after DreamSTer Scripts/DreamSTer.sh: boost on, 1 GHz, performance;
    returns what overclock_off puts back."""
    try:
        run(["modprobe", CPUFREQ_MODULE], timeout=POST_TIMEOUT)
    except OSError as e:
        say("overclock: modprobe %s failed: %s" % (CPUFREQ_MODULE, e))
    prev = (_cpufreq_read(CPUFREQ_BOOST), _cpufreq_read("scaling_governor"),
            _cpufreq_read("scaling_max_freq"))
    say("overclock: boost on, CPU -> 1 GHz, governor -> performance")
    _cpufreq_write(CPUFREQ_BOOST, "1")
    _cpufreq_write("scaling_governor", "performance")
    _cpufreq_write("scaling_max_freq", "1000000")
    return prev


def overclock_off(prev):
    """Never raises (the way back)."""
    boost, gov, fmax = prev
    say("overclock: restoring the CPU clock")
    for name, value in (("scaling_max_freq", fmax or STOCK_MAX_FREQ),
                        ("scaling_governor", gov or "conservative"),
                        (CPUFREQ_BOOST, boost or "0")):
        try:
            _cpufreq_write(name, value)
        except Exception:
            pass


def read_mhz():
    """clipper.mhz (the rbf's core clock), or None when it is not a
    number."""
    try:
        with open(clipper_mhz_path()) as f:
            text = f.read().strip()
    except OSError:
        return None
    return text if re.match(r"^\d{1,3}(\.\d+)?$", text) and \
        float(text) > 0 else None


def read_strips():
    """clipper.strips, the rbf's note for --clipper-strips: "on" for a trial
    bitstream that takes strip and list records but says VERSION 2, else
    (no file too) "auto". The wrong one: nullGC doesn't start the core and
    says why."""
    try:
        with open(clipper_strips_path()) as f:
            return "on" if f.read().strip() == "on" else "auto"
    except OSError:
        return "auto"


def nullgc_command(view, game, mhz, pads, pad_map=True):
    """nullGC_headless's command line (DE10.md 6). No --pad-map when no
    device is mapped (an empty map is an error to nullGC: exit 2). No
    --clipper-mhz: nullGC reads the clock off the bitstream (CLK_KHZ), mhz
    (clipper.mhz) is the payload's note only. The core's options only when
    it draws (GX Backend FPGA)."""
    fpga = GXB_OPT.current(view) == "fpga"
    cmd = [nullgc_bin(), "--gx-backend",
           "clipper" if fpga else "nodraw"]
    if fpga:
        cmd += ["--clipper-io", "hw",
                "--clipper-clock", CLIPPER_CLOCK_OPT.current(view),
                "--hdmi-mode", HDMI_OPT.current(view)]
        if read_strips() == "on":
            cmd += ["--clipper-strips", "on"]
        if ILACE_OPT.enabled(view):
            cmd += ["--interlaced", ILACE_OPT.current(view)]
        if SYNC_OPT.enabled(view):
            cmd += ["--hdmi-sync", SYNC_OPT.current(view)]
        if LOCK_OPT.enabled(view):
            cmd += ["--av-lock", LOCK_OPT.current(view)]
        # --deinterlace w/ scanlines too: a bitstream without them falls back
        # to it
        cmd += ["--scanlines", SCAN_OPT.current(view),
                "--deinterlace", WEAVE_OPT.current(view)]
        if STATS_OPT.current(view) == "on":
            cmd.append("--stats-band")
        cmd += ["--gx-verts", VERTS_OPT.current(view)]
        if LIMIT_OPT.current(view) == "on":
            cmd.append("--throttle")
        cmd += ["--audio-stretch", STRETCH_OPT.current(view)]
        if DSP_OPT.current(view) == "fpga":
            # (launch() doesn't come here without the images: dsp_error)
            rom, coef = find_dsp_roms(view)[0]
            cmd += ["--dsp", "fpga", "--dsp-stats"]
            if rom and coef:
                cmd += ["--dsp-rom", rom, "--dsp-coef", coef]
    if pad_map:
        cmd += ["--pad-map", pads_cfg_path()]
    cmd += ["--pads", str(pads), "--sram", sram_path()]
    cmd += ["--screenshot-dir", SHOT_DIR]
    if GX_OPT.current(view) == "inline":
        cmd.append("--gx-inline")
    # interp is nullGC's default, no --cpu for it
    if CPU_OPT.current(view) != "interp":
        cmd += ["--cpu", CPU_OPT.current(view),
                "--idle-skip", IDLE_OPT.current(view),
                "--fp", FP_OPT.current(view)]
    if CPU_OPT.current(view) == "jit":
        cmd += ["--smc", SMC_OPT.current(view)]
        cmd += ["--jit-regions", RGN_OPT.current(view)]
        cmd += ["--cycle-checks", CYC_OPT.current(view)]
        cmd += ["--jit-irq-regs", IRQ_OPT.current(view)]
    cmd += ["--disc-speed", DISC_OPT.current(view)]
    cmd += ["--time-rec", TIMEREC_OPT.current(view)]
    if FPS_OPT.enabled(view):
        cmd += ["--fps-target", FPS_OPT.current(view)]
    if GX_OPT.current(view) == "threaded":
        cmd += ["--gx-sync", GXS_OPT.current(view)]
        # (strict and inline are polled always)
        if fpga and GXS_OPT.current(view) == "relaxed":
            cmd += ["--fpga-irq", FIQ_OPT.current(view)]
    # window is nullGC's default on the board when mem_wc.ko can (else it
    # says why and mirrors)
    if fpga and GRAM_OPT.current(view) == "mirror":
        cmd += ["--clipper-mem", "mirror"]
    # a speed line every 5 s in the log (Last Run)
    cmd += ["--speed-log", "5"]
    return cmd + ["--disc", game]


EXIT_MEANINGS = {
    # nullGC.cpp's: 2 for anything before the run, 3 for a failed backend
    2: "bad arguments, the image could not load, the clipper io (/dev/mem, "
       "no NGX1 core?) or the pad map / evdev devices could not open",
    3: "the clipper backend failed during the run (core error / timeout)",
    4: "the cpu hit an invalid instruction",
}


def log_tail(path, n=15):
    try:
        with open(path, errors="replace") as f:
            return f.read().splitlines()[-n:]
    except OSError:
        return []


def signal_name(n):
    try:
        return signal.Signals(n).name
    except ValueError:
        return "?"


def status_path():
    return os.path.join(TMP_DIR, "status")


def status_text(status):
    """launch()'s status (a signal already the shell's 128 + N) told."""
    if status > 128 and signal_name(status - 128) != "?":
        return "nullGC was killed by signal %d (%s)" % (
            status - 128, signal_name(status - 128))
    return "nullGC exited with status %d%s" % (
        status, (": " + EXIT_MEANINGS[status]) if status in EXIT_MEANINGS
        else "")


def last_run_lines(n=15):
    """The last launch's status and log tail (TMP_DIR, kept until a
    reboot): what an HDMI user never sees, MiSTer is back right after.
    [] when there was none."""
    try:
        with open(status_path()) as f:
            status = int(f.read().strip())
    except (OSError, ValueError):
        return []
    return [status_text(status), ""] + log_tail(log_path(), n)


def launch_failed(status, msg):
    """A launch that ends before nullGC runs: told, and kept for Last
    Run."""
    say(msg)
    try:
        os.makedirs(TMP_DIR, exist_ok=True)
    except OSError:
        pass
    write_text_file(log_path(), msg + "\n")
    write_text_file(status_path(), "%d\n" % status)
    return status


def over_ssh():
    return bool(os.environ.get("SSH_CONNECTION") or os.environ.get("SSH_TTY"))


def exit_devices(devices, pads=None):
    """The connected devices whose map has Exit Emulator (materialized:
    the defaults of a device w/o an entry count)."""
    pads = pads or PADS
    return [d for d in devices
            if (pads.config.get(d.id) or {}).get("ButtonExit")]


def ko_build(path):
    """A mem_wc.ko's build (its "build=" modinfo), None w/o one."""
    try:
        with open(path, "rb") as f:
            m = re.search(rb"\0build=([0-9A-Za-z]+)\0", f.read())
    except OSError:
        return None
    return m.group(1).decode() if m else None


def load_mem_wc():
    """The release's mem_wc.ko in: a loaded mem_wc of another build (or
    none: mister-utils', another core's) is unloaded first. A failure is
    said here; nullGC says it mirrors guest ram then."""
    ko = mem_wc_ko()
    if not os.path.isfile(ko):
        return
    if os.path.isdir(MEM_WC_SYS):
        want = ko_build(ko)
        try:
            with open(os.path.join(MEM_WC_SYS, MEM_WC_BUILD_PARAM)) as f:
                have = f.read().strip()
        except OSError:
            have = ""
        if want and have == want:
            return
        status = run(["rmmod", "mem_wc"], timeout=POST_TIMEOUT,
                     cwd=NULLGC_DIR)
        if status:
            say("mem_wc: the loaded module (build %s) not unloaded (rmmod "
                "%s, in use?): nullGC does what it can with it"
                % (have or "none", status))
            return
    status = run(["insmod", ko] + MEM_WC_ARGS, timeout=POST_TIMEOUT,
                 cwd=NULLGC_DIR)
    if status:
        say("mem_wc: insmod %s failed (%s): guest ram mirrored, no "
            "interrupts"
            % (ko, status))


def load_core():
    """mem_wc.ko and the clipper bitstream in, the core answering: 0, or
    the failed launch's status."""
    load_mem_wc()
    status = run([clipper_load(), clipper_rbf()], timeout=LOAD_TIMEOUT,
                 cwd=NULLGC_DIR)
    if status:
        return launch_failed(status, "ERROR: clipper-load %s failed (%d)"
                             % (clipper_rbf(), status))
    status = run([clipper_load(), "--post"], timeout=POST_TIMEOUT,
                 cwd=NULLGC_DIR)
    if status:
        return launch_failed(status, "ERROR: clipper-load --post failed "
                             "(%d): not the clipper bitstream, or the "
                             "core does not answer" % status)
    return 0


def launch(store, game):
    say("\n=== %s ===" % TITLE)
    say("Launching: %s\n" % game)
    for path in (status_path(), log_path()):
        try:
            os.remove(path)
        except OSError:
            pass
    view = game_view(store, game)
    err = dsp_error(view)
    if err:
        return launch_failed(1, "\n".join(err))
    PADS.clear()
    load_input_config(view)
    devices = scan_devices()
    PADS.materialize(devices)
    entries = PADS.entries()
    mhz = read_mhz()
    if mhz is None:
        return launch_failed(1, "ERROR: %s is not a clock in MHz"
                             % clipper_mhz_path())
    try:
        os.makedirs(TMP_DIR, exist_ok=True)
        os.makedirs(SAVES_DIR, exist_ok=True)
    except OSError as e:
        return launch_failed(1, "ERROR: %s" % e)
    if not write_text_file(pads_cfg_path(), pads_cfg_text(entries)):
        return launch_failed(1, "ERROR: cannot write %s" % pads_cfg_path())
    if not entries:
        say("warning: no pad mapped (Configure -> Pad Mapping)")
    if not exit_devices(devices):
        say("warning: no connected device has Exit Emulator mapped: stop "
            "nullGC over ssh (pkill -f Scripts/nullGC.sh)")
    cmd = nullgc_command(view, game, mhz,
                         pads_count(PADS_OPT.current(view), entries),
                         pad_map=bool(entries))
    overclock = OVERCLOCK_OPT.current(view) == "on"
    prev = overclock_on() if overclock else None
    try:
        if GXB_OPT.current(view) == "fpga":
            status = load_core()
            if status:
                return status
        else:
            say("GX Backend is Null: no picture, the speed is in the log "
                "(Last Run)")
        say("log: %s" % log_path())
        with open(log_path(), "w") as log:
            status = run(cmd, cwd=NULLGC_DIR, stdout=log,
                         stderr=subprocess.STDOUT)
    finally:
        if overclock:
            overclock_off(prev)
    for line in log_tail(log_path()):
        say("  | " + line)
    if status < 0:
        # Popen's -N: killed by signal N; the shell's 128 + N from here on
        status = 128 - status
    say(status_text(status))
    write_text_file(status_path(), "%d\n" % status)
    return status


# ------------------------------------------------------------- preflight ---

_IOMEM_LINE = re.compile(r"^\s*([0-9a-fA-F]+)-([0-9a-fA-F]+)\s*:\s*(.*?)\s*$")


def parse_iomem(text):
    """/proc/iomem -> [(start, end, name)], every level."""
    out = []
    for line in text.splitlines():
        m = _IOMEM_LINE.match(line)
        if m:
            out.append((int(m.group(1), 16), int(m.group(2), 16), m.group(3)))
    return out


def iomem_problem(text, lo=None, hi=None):
    """None when no System RAM touches [lo, hi), else why not."""
    lo = WINDOW_LO if lo is None else lo
    hi = WINDOW_HI if hi is None else hi
    ram = [r for r in parse_iomem(text) if r[2] == "System RAM"]
    if not ram or all(s == 0 and e == 0 for s, e, _ in ram):
        return "cannot read the System RAM ranges (not root?)"
    for s, e, _ in ram:
        if s < hi and e >= lo:
            return ("System RAM %08x-%08x reaches the core's memory at "
                    "%08x: this kernel is not MiSTer's (BOARD.md 9.6)"
                    % (s, e, lo))
    return None


def preflight():
    """Every reason not to start, before anything is touched."""
    problems = ["missing: %s" % p for p in launch_files()
                if not os.path.isfile(p)]
    if os.path.isfile(clipper_mhz_path()) and read_mhz() is None:
        problems.append("%s is not a clock in MHz" % clipper_mhz_path())
    try:
        with open(IOMEM_PATH) as f:
            why = iomem_problem(f.read())
    except OSError as e:
        why = "cannot read %s: %s" % (IOMEM_PATH, e)
    if why:
        problems.append(why)
    return problems


# ------------------------------------------------------------------ main ---

TAKEOVER_SIGNALS = (signal.SIGTERM, signal.SIGHUP)


def on_signal(signum, frame):
    # SystemExit, so every finally runs (the child stopped, MiSTer back)
    raise SystemExit(128 + signum)


def on_held_signal(signum, frame):
    """The way back: a signal is dropped. A handler, not SIG_IGN: an
    ignored disposition survives exec, and the restarted MiSTer would never
    see a killall again."""


def hold_signals():
    for s in TAKEOVER_SIGNALS + (signal.SIGINT,):
        signal.signal(s, on_held_signal)


def install_signal_handlers():
    """Returns the previous handlers (SIGINT's too: the way back ignores
    it)."""
    prev = {signal.SIGINT: signal.getsignal(signal.SIGINT)}
    prev.update((s, signal.signal(s, on_signal)) for s in TAKEOVER_SIGNALS)
    return prev


def main():
    # MiSTer pins Scripts entries to core 1: both cores for nullGC
    try:
        os.sched_setaffinity(0, {0, 1})
    except (OSError, AttributeError):
        pass
    problems = preflight()
    if problems:
        say("nullGC: not starting, MiSTer left untouched:")
        for p in problems:
            say("  %s" % p)
        return 1
    prev = install_signal_handlers()
    try:
        if not write_corename():
            say("warning: could not write %s" % CORENAME_PATH)
        detect_parent_mister()
        # from here on, whatever happens, MiSTer comes back
        try:
            kill_mister()
            picked = run_ui()
            if picked is not None:
                return launch(*picked)
            return 0
        finally:
            # nothing may cut the way back short
            hold_signals()
            try:
                stop_child()
            finally:
                restart_mister()
    finally:
        for s, h in prev.items():
            if h is not None:
                signal.signal(s, h)


if __name__ == "__main__":
    sys.exit(main())
