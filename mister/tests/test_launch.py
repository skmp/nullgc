import io
from pathlib import Path
import os
import signal
import subprocess
import sys
import threading
import time
import unittest
from unittest import mock

from launcher import IOMEM_MISTER, L, Sandbox, exists, read

GAME = "/media/fat/games/GameCube/Foo (USA)/foo.iso"
PAD = "0003:045e:028e:0110"


class CommandLineTests(Sandbox):
    def view(self, **opts):
        store = L.open_store()
        v = L.game_view(store, GAME)
        for opt, val in opts.items():
            L.set_option_value(v, getattr(L, opt), val)
        return v

    def test_defaults(self):
        n = self.paths["NULLGC_DIR"]
        self.assertEqual(L.nullgc_command(self.view(), GAME, "75", 1), [
            os.path.join(n, "nullGC_headless"), "--gx-backend", "clipper",
            "--clipper-io", "hw", "--clipper-clock", "base",
            "--hdmi-mode", "1080p",
            "--scanlines", "off", "--deinterlace", "auto",
            "--gx-verts", "fast", "--throttle", "--audio-stretch", "on",
            "--pad-map", os.path.join(self.paths["TMP_DIR"], "pads.cfg"),
            "--pads", "1",
            "--sram", os.path.join(self.paths["SAVES_DIR"], "sram.bin"),
            "--screenshot-dir", self.paths["SHOT_DIR"],
            "--cpu", "jit", "--idle-skip", "normal", "--fp", "fast",
            "--smc", "flush", "--jit-regions", "on",
            "--cycle-checks", "reduced",
            "--jit-irq-regs", "drop",
            "--aot", "off", "--aot-cache",
            os.path.join(self.paths["SYSTEM_DIR"], "aotcache"),
            "--disc-speed", "16",
            "--time-rec", "video", "--fps-target", "auto",
            "--gx-sync", "relaxed",
            "--fpga-irq", "async",
            "--speed-log", "5",
            "--disc", GAME])

    def test_clipper_strips(self):
        def cmd(**o):
            return L.nullgc_command(self.view(**o), GAME, "75", 1)
        p = L.clipper_strips_path()
        self.assertNotIn("--clipper-strips", cmd())
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, "w") as f:
            f.write("on\n")
        c = cmd()
        self.assertEqual(c[c.index("--clipper-strips") + 1], "on")
        self.assertNotIn("--clipper-strips", cmd(GXB_OPT="null"))
        with open(p, "w") as f:
            f.write("auto\n")
        self.assertNotIn("--clipper-strips", cmd())

    def test_idle_skip(self):
        cmd = L.nullgc_command(self.view(IDLE_OPT="aggressive"), GAME, "75", 1)
        self.assertEqual(cmd[cmd.index("--idle-skip") + 1], "aggressive")
        cmd = L.nullgc_command(self.view(CPU_OPT="interp"), GAME, "75", 1)
        self.assertNotIn("--idle-skip", cmd)

    def test_fpga_irq(self):
        def cmd(**o):
            return L.nullgc_command(self.view(**o), GAME, "75", 1)
        c = cmd(FIQ_OPT="sync")
        self.assertEqual(c[c.index("--fpga-irq") + 1], "sync")
        # nothing to choose: polled (nullGC's own default there), no core
        for o in ({"GXS_OPT": "strict"}, {"GX_OPT": "inline"},
                  {"GXB_OPT": "null"}):
            self.assertNotIn("--fpga-irq", cmd(**o))

    def test_fpga_irq_per_game(self):
        store = L.open_store()
        g, v = L.global_view(store), L.game_view(store, GAME)
        self.assertEqual(L.FIQ_OPT.display(v), "Interrupts")
        L.set_option_value(v, L.FIQ_OPT, "sync")
        L.save_cfg(v)
        self.assertEqual(L.FIQ_OPT.display(L.game_view(store, GAME)),
                         "Polling")
        self.assertEqual(L.FIQ_OPT.current(g), "async")

    def test_time_rec_and_fps_target(self):
        def cmd(**o):
            return L.nullgc_command(self.view(**o), GAME, "75", 1)
        c = cmd(FPS_OPT="30")
        self.assertEqual(c[c.index("--time-rec") + 1], "video")
        self.assertEqual(c[c.index("--fps-target") + 1], "30")
        # Prefer Audio: no target, the one chosen is kept for later
        c = cmd(TIMEREC_OPT="audio", FPS_OPT="30")
        self.assertEqual(c[c.index("--time-rec") + 1], "audio")
        self.assertNotIn("--fps-target", c)
        self.assertFalse(L.FPS_OPT.enabled(self.view(TIMEREC_OPT="audio")))

    def test_audio_stretch(self):
        def cmd(**o):
            return L.nullgc_command(self.view(**o), GAME, "75", 1)
        c = cmd(STRETCH_OPT="off", LIMIT_OPT="off")
        self.assertEqual(c[c.index("--audio-stretch") + 1], "off")
        # no core, no sound
        self.assertNotIn("--audio-stretch", cmd(GXB_OPT="null"))
        store = L.open_store()
        g, v = L.global_view(store), L.game_view(store, GAME)
        L.set_option_value(v, L.STRETCH_OPT, "off")
        L.save_cfg(v)
        self.assertEqual(L.STRETCH_OPT.display(L.game_view(store, GAME)),
                         "Off")
        self.assertEqual(L.STRETCH_OPT.current(g), "on")

    def test_av_lock(self):
        def cmd(**o):
            return L.nullgc_command(self.view(**o), GAME, "75", 1)
        for mode in ("480p", "576p", "guest", "480i", "576i", "guest15"):
            c = cmd(HDMI_OPT=mode)
            self.assertEqual(c[c.index("--av-lock") + 1], "on")
            c = cmd(HDMI_OPT=mode, LOCK_OPT="off")
            self.assertEqual(c[c.index("--av-lock") + 1], "off")
        # Prefer Audio is at real time w/o the limit
        c = cmd(HDMI_OPT="guest", LIMIT_OPT="off", TIMEREC_OPT="audio")
        self.assertIn("--av-lock", c)
        # nothing to lock
        for o in ({"HDMI_OPT": "1080p"},
                  {"HDMI_OPT": "guest", "LIMIT_OPT": "off"},
                  {"HDMI_OPT": "guest", "GXB_OPT": "null"}):
            self.assertNotIn("--av-lock", cmd(LOCK_OPT="off", **o))
            self.assertFalse(L.LOCK_OPT.enabled(self.view(**o)))
        store = L.open_store()
        g, v = L.global_view(store), L.game_view(store, GAME)
        L.set_option_value(v, L.LOCK_OPT, "off")
        L.save_cfg(v)
        self.assertEqual(L.LOCK_OPT.display(L.game_view(store, GAME)), "Off")
        self.assertEqual(L.LOCK_OPT.current(g), "on")
        # a store from before the option
        g.remove_option("nullgc", "AvLock")
        self.assertEqual(L.LOCK_OPT.current(g), "on")

    def test_time_rec_per_game(self):
        store = L.open_store()
        g, v = L.global_view(store), L.game_view(store, GAME)
        L.set_option_value(v, L.TIMEREC_OPT, "audio")
        L.set_option_value(v, L.FPS_OPT, "25")
        L.save_cfg(v)
        v = L.game_view(store, GAME)
        self.assertEqual(L.TIMEREC_OPT.display(v), "Prefer Audio")
        self.assertEqual(L.FPS_OPT.display(v), "25 FPS")
        self.assertEqual(L.TIMEREC_OPT.current(g), "video")
        self.assertEqual(L.FPS_OPT.current(g), "auto")

    def test_fp(self):
        self.assertEqual([k for k, _ in L.FP_OPT.choices],
                         ["fast", "safe", "exact"])
        for fp in ("fast", "safe", "exact"):
            cmd = L.nullgc_command(self.view(FP_OPT=fp), GAME, "75", 1)
            self.assertEqual(cmd[cmd.index("--fp") + 1], fp)

    def test_smc_and_disc_speed(self):
        cmd = L.nullgc_command(self.view(SMC_OPT="none", DISC_OPT="1"), GAME,
                               "75", 1)
        self.assertEqual(cmd[cmd.index("--smc") + 1], "none")
        self.assertEqual(cmd[cmd.index("--fp") + 1], "fast")
        self.assertEqual(cmd[cmd.index("--disc-speed") + 1], "1")
        cmd = L.nullgc_command(self.view(GXS_OPT="strict"), GAME, "75", 1)
        self.assertEqual(cmd[cmd.index("--gx-sync") + 1], "strict")
        cmd = L.nullgc_command(self.view(GX_OPT="inline"), GAME, "75", 1)
        self.assertNotIn("--gx-sync", cmd)
        cmd = L.nullgc_command(self.view(CPU_OPT="irint"), GAME, "75", 1)
        self.assertNotIn("--smc", cmd)
        self.assertNotIn("--jit-regions", cmd)
        cmd = L.nullgc_command(self.view(RGN_OPT="off"), GAME, "75", 1)
        self.assertEqual(cmd[cmd.index("--jit-regions") + 1], "off")
        cmd = L.nullgc_command(self.view(CYC_OPT="full"), GAME, "75", 1)
        self.assertEqual(cmd[cmd.index("--cycle-checks") + 1], "full")
        cmd = L.nullgc_command(self.view(IRQ_OPT="keep"), GAME, "75", 1)
        self.assertEqual(cmd[cmd.index("--jit-irq-regs") + 1], "keep")

    def test_inline_and_irint(self):
        cmd = L.nullgc_command(self.view(GX_OPT="inline", CPU_OPT="irint"),
                               GAME, "62.5", 3)
        self.assertEqual(cmd[cmd.index("--pads") + 1], "3")
        self.assertNotIn("--clipper-mhz", cmd)
        self.assertIn("--gx-inline", cmd)
        self.assertEqual(cmd[cmd.index("--cpu") + 1], "irint")
        self.assertEqual(cmd[-2:], ["--disc", GAME])

    def test_scanlines_and_deinterlace(self):
        def of(**o):
            return L.nullgc_command(self.view(**o), GAME, "75", 1)
        cmd = of(WEAVE_OPT="off")
        self.assertEqual(cmd[cmd.index("--scanlines") + 1], "off")
        self.assertEqual(cmd[cmd.index("--deinterlace") + 1], "off")
        # w/ scanlines too: an older bitstream falls back to it
        for weave in ("auto", "off"):
            cmd = of(SCAN_OPT="fields", WEAVE_OPT=weave)
            self.assertEqual(cmd[cmd.index("--scanlines") + 1], "fields")
            self.assertEqual(cmd[cmd.index("--deinterlace") + 1], weave)
        # an unknown value in the store is the default
        cmd = of(SCAN_OPT="crt")
        self.assertEqual(cmd[cmd.index("--scanlines") + 1], "off")

    def test_hdmi_mode(self):
        def of(**o):
            return L.nullgc_command(self.view(**o), GAME, "75", 1)
        self.assertEqual(L.HDMI_OPT.choices,
                         [("1080p", "1080p"), ("480p", "480p"),
                          ("576p", "576p"), ("guest", "Match Guest"),
                          ("480i", "480i (15 kHz)"),
                          ("576i", "576i (15 kHz)"),
                          ("guest15", "Match Guest (15 kHz)")])
        for m, _ in L.HDMI_OPT.choices:
            cmd = of(HDMI_OPT=m)
            self.assertEqual(cmd[cmd.index("--hdmi-mode") + 1], m)
        # an unknown value in the store is the default
        cmd = of(HDMI_OPT="720p")
        self.assertEqual(cmd[cmd.index("--hdmi-mode") + 1], "1080p")
        # no core, no picture: nothing to choose
        self.assertNotIn("--hdmi-mode", of(HDMI_OPT="480p", GXB_OPT="null"))
        self.assertTrue(L.HDMI_OPT.enabled(self.view()))
        self.assertFalse(L.HDMI_OPT.enabled(self.view(GXB_OPT="null")))

    def test_15k(self):
        def of(**o):
            cmd = L.nullgc_command(self.view(**o), GAME, "75", 1)
            return tuple(cmd[cmd.index(x) + 1] if x in cmd else None
                         for x in ("--interlaced", "--hdmi-sync"))
        for m in ("1080p", "480p", "576p", "guest"):
            self.assertEqual(of(HDMI_OPT=m, ILACE_OPT="progressive",
                                SYNC_OPT="composite"), (None, None))
        for m in ("480i", "576i"):
            self.assertEqual(of(HDMI_OPT=m, ILACE_OPT="progressive"),
                             (None, "separate"))
        self.assertEqual(of(HDMI_OPT="guest15"), ("native", "separate"))
        self.assertEqual(of(HDMI_OPT="guest15", ILACE_OPT="progressive",
                            SYNC_OPT="composite"),
                         ("progressive", "composite"))
        self.assertEqual(of(HDMI_OPT="guest15", GXB_OPT="null"), (None, None))
        # an unknown value is never the 31 kHz one
        self.assertEqual(of(HDMI_OPT="guest15", ILACE_OPT="yes"),
                         ("native", "separate"))

    def test_clipper_clock_and_stats(self):
        cmd = L.nullgc_command(self.view(CLIPPER_CLOCK_OPT="oc",
                                         STATS_OPT="on"), GAME, "75", 1)
        self.assertEqual(cmd[cmd.index("--clipper-clock") + 1], "oc")
        self.assertIn("--stats-band", cmd)
        cmd = L.nullgc_command(self.view(), GAME, "75", 1)
        self.assertNotIn("--stats-band", cmd)

    def dsp_roms(self, d, sizes=(8192, 4096)):
        os.makedirs(str(d), exist_ok=True)
        paths = []
        for (name, _), n in zip(L.DSP_ROMS, sizes):
            paths.append(os.path.join(str(d), name))
            with open(paths[-1], "wb") as f:
                f.write(b"\0" * n)
        return paths

    def test_dsp_roms_places(self):
        view = self.view(DSP_OPT="fpga")
        self.assertEqual(L.find_dsp_roms(view)[0], [None, None])
        usb = self.root / "media" / "usb0" / "games" / "GameCube"
        # the last place first: each one found hides those behind it
        for d in (usb, self.paths["SYSTEM_DIR"], self.paths["NULLGC_DIR"]):
            want = self.dsp_roms(d)
            self.assertEqual(L.find_dsp_roms(view), (want, []))
            self.assertEqual(L.dsp_error(view), [])
        # one file here, the other there; a wrong size is passed over
        os.remove(want[0])
        with open(want[1], "wb") as f:
            f.write(b"x")
        self.assertEqual(L.find_dsp_roms(view)[0],
                         [os.path.join(self.paths["SYSTEM_DIR"], n)
                          for n, _ in L.DSP_ROMS])

    def test_dsp_error(self):
        err = "\n".join(L.dsp_error(self.view(DSP_OPT="fpga")))
        for s in ("missing: dsp_rom.bin", "missing: dsp_coef.bin",
                  self.paths["NULLGC_DIR"], self.paths["SYSTEM_DIR"]):
            self.assertIn(s, err)
        self.dsp_roms(self.paths["SYSTEM_DIR"], (8192, 100))
        err = "\n".join(L.dsp_error(self.view(DSP_OPT="fpga")))
        self.assertNotIn("dsp_rom.bin", err)
        self.assertIn("dsp_coef.bin has 100 bytes, not 4096", err)
        self.dsp_roms(self.paths["SYSTEM_DIR"])
        self.assertEqual(L.dsp_error(self.view(DSP_OPT="fpga")), [])
        self.assertIn("it needs Guest RAM: Window", L.dsp_error(
            self.view(DSP_OPT="fpga", GRAM_OPT="mirror")))

    def test_dsp_error_only_when_used(self):
        self.assertEqual(L.dsp_error(self.view()), [])
        self.assertEqual(L.dsp_error(self.view(DSP_OPT="fpga",
                                               GXB_OPT="null")), [])

    def test_launch_stops_without_dsp_roms(self):
        store = L.open_store()
        self.payload()
        g = L.global_view(store)
        L.set_option_value(g, L.DSP_OPT, "fpga")
        L.save_cfg(g)
        with mock.patch.object(L, "run") as run, \
                mock.patch.object(L, "say"):
            self.assertEqual(L.launch(store, GAME), 1)
        run.assert_not_called()
        self.assertIn("missing: dsp_rom.bin", read(L.log_path()))

    def test_menu_shows_dsp_error(self):
        """The error on the screen and back to the menu; with the images
        the game is picked."""
        self.payload()
        store = L.open_store()
        g = L.global_view(store)
        L.set_option_value(g, L.DSP_OPT, "fpga")
        L.save_cfg(g)
        shown = []
        with mock.patch.object(L, "main_menu_screen",
                               side_effect=[("game", "Test", GAME), None,
                                            ("game", "Test", GAME)]), \
                mock.patch.object(L, "scan_games", return_value=[]), \
                mock.patch.object(L, "startup_storage_wait_seconds",
                                  return_value=0), \
                mock.patch.object(L, "configure_screen", return_value=True), \
                mock.patch.object(L, "over_ssh", return_value=True), \
                mock.patch.object(L, "confirm_screen", return_value=True), \
                mock.patch.object(L, "error_screen",
                                  side_effect=lambda _, e: shown.extend(e)):
            self.assertIsNone(L.ui_loop(None))
            self.assertIn("missing: dsp_rom.bin (8192 bytes)", shown)
            del shown[:]
            self.dsp_roms(self.paths["SYSTEM_DIR"])
            self.assertEqual(L.ui_loop(None)[1], GAME)
            self.assertEqual(shown, [])

    def test_verts_and_dsp(self):
        cmd = L.nullgc_command(self.view(LIMIT_OPT="off"), GAME, "75", 1)
        self.assertNotIn("--throttle", cmd)
        cmd = L.nullgc_command(self.view(GXB_OPT="null"), GAME, "75", 1)
        self.assertNotIn("--throttle", cmd)
        cmd = L.nullgc_command(self.view(VERTS_OPT="old"), GAME, "75", 1)
        self.assertEqual(cmd[cmd.index("--gx-verts") + 1], "old")
        self.assertNotIn("--dsp", cmd)
        rom, coef = self.dsp_roms(self.paths["NULLGC_DIR"])
        cmd = L.nullgc_command(self.view(DSP_OPT="fpga"), GAME, "75", 1)
        self.assertEqual(cmd[cmd.index("--dsp") + 1], "fpga")
        self.assertEqual(cmd[cmd.index("--dsp-sync") + 1], "loose")
        self.assertEqual(cmd[cmd.index("--dsp-rom") + 1], rom)
        self.assertEqual(cmd[cmd.index("--dsp-coef") + 1], coef)
        cmd = L.nullgc_command(self.view(DSP_OPT="fpga", GXB_OPT="null"),
                               GAME, "75", 1)
        self.assertNotIn("--dsp", cmd)
        self.assertNotIn("--dsp-sync", cmd)
        cmd = L.nullgc_command(self.view(DSP_OPT="fpga", DSYNC_OPT="strict"),
                               GAME, "75", 1)
        self.assertEqual(cmd[cmd.index("--dsp-sync") + 1], "strict")

    def test_dsp_sync_greyed_out(self):
        self.assertFalse(L.DSYNC_OPT.enabled(self.view()))
        self.assertTrue(L.DSYNC_OPT.enabled(self.view(DSP_OPT="fpga")))
        self.assertFalse(L.DSYNC_OPT.enabled(self.view(DSP_OPT="fpga",
                                                       GXB_OPT="null")))

    def test_null_backend(self):
        cmd = L.nullgc_command(self.view(GXB_OPT="null", STATS_OPT="on",
                                         GRAM_OPT="mirror"), GAME, "75", 1)
        self.assertEqual(cmd[1:3], ["--gx-backend", "nodraw"])
        for a in ("--clipper-io", "--clipper-clock", "--hdmi-mode",
                  "--clipper-mem",
                  "--stats-band", "--scanlines", "--deinterlace"):
            self.assertNotIn(a, cmd)
        self.assertEqual(cmd[cmd.index("--speed-log") + 1], "5")

    def test_global_setting_reaches_the_game(self):
        store = L.open_store()
        g = L.global_view(store)
        L.set_option_value(g, L.GX_OPT, "inline")
        L.save_cfg(g)
        cmd = L.nullgc_command(L.game_view(store, GAME), GAME, "75", 1)
        self.assertIn("--gx-inline", cmd)
        self.assertEqual(cmd[cmd.index("--cpu") + 1], "jit")

    def test_guest_ram_mirror(self):
        cmd = L.nullgc_command(self.view(GRAM_OPT="mirror"), GAME, "75", 1)
        self.assertEqual(cmd[cmd.index("--clipper-mem") + 1], "mirror")
        cmd = L.nullgc_command(self.view(GRAM_OPT="window"), GAME, "75", 1)
        self.assertNotIn("--clipper-mem", cmd)

    def test_interp_has_no_cpu_arg(self):
        cmd = L.nullgc_command(self.view(CPU_OPT="interp"), GAME, "75", 1)
        self.assertNotIn("--cpu", cmd)

    def test_no_pad_map_without_devices(self):
        cmd = L.nullgc_command(self.view(), GAME, "75", 1, pad_map=False)
        self.assertNotIn("--pad-map", cmd)
        self.assertEqual(cmd[cmd.index("--pads") + 1], "1")

    def test_mhz_file(self):
        self.payload(mhz="75\n")
        self.assertEqual(L.read_mhz(), "75")
        for bad in ("", "fast", "0", "75 MHz", "-3", "1e3"):
            self.payload(mhz=bad)
            self.assertIsNone(L.read_mhz(), bad)


class IomemTests(unittest.TestCase):
    def test_mister_map_passes(self):
        self.assertIsNone(L.iomem_problem(IOMEM_MISTER))
        self.assertIsNone(L.iomem_problem(
            "00000000-1effffff : System RAM\n"
            "  00008000-00800000 : Kernel code\n"
            "20000000-2fffffff : reserved\n"))

    def test_ram_covering_the_window_fails(self):
        for text in ("00000000-3fffffff : System RAM\n",
                     "00000000-1fffffff : System RAM\n"
                     "30000000-35ffffff : System RAM\n",
                     "00000000-30000000 : System RAM\n",
                     "00000000-1fffffff : System RAM\n"
                     "3f000000-3fffffff : System RAM\n"):
            self.assertIn("reaches", L.iomem_problem(text), text)

    def test_ram_above_the_window_is_fine(self):
        self.assertIsNone(L.iomem_problem(
            "00000000-2fffffff : System RAM\n"
            "40000000-7fffffff : System RAM\n"))

    def test_unreadable(self):
        # not root: the kernel shows zeros
        self.assertIn("cannot", L.iomem_problem(
            "00000000-00000000 : System RAM\n"))
        self.assertIn("cannot", L.iomem_problem(""))

    def test_parse(self):
        self.assertEqual(L.parse_iomem(
            "00000000-1fffffff : System RAM\n  00008000-00afffff : Kernel code"
            "\nnonsense\n"), [(0, 0x1fffffff, "System RAM"),
                             (0x8000, 0xafffff, "Kernel code")])


class Fakes:
    """What main() does to the box, recorded."""

    def __init__(self, test, ui=None, codes=None, on_run=None):
        self.events = []
        self.cmds = []
        self.devices = [L.Device("/dev/input/event0", "pad", PAD, "gamepad")]
        self.ui = ui
        self.codes = codes or {}
        self.on_run = on_run
        self.test = test

    def run(self, cmd, **kw):
        name = os.path.basename(cmd[0])
        arg = os.path.basename(cmd[1]) if len(cmd) > 1 else ""
        self.events.append("run %s %s" % (name, arg))
        self.cmds.append(list(cmd))
        if self.on_run:
            self.on_run(name, arg)
        return self.codes.get((name, arg), 0)

    def kill(self):
        self.events.append("kill")

    def spawn(self, cmd, cwd):
        self.events.append("spawn %s" % os.path.basename(cmd[0]))

    def run_ui(self):
        self.events.append("ui")
        return self.ui() if self.ui else None

    def patches(self):
        return [
            mock.patch.object(L, "run", self.run),
            mock.patch.object(L, "kill_mister", self.kill),
            mock.patch.object(L, "start_detached", self.spawn),
            mock.patch.object(L, "run_ui", self.run_ui),
            mock.patch.object(L, "mister_running", lambda: False),
            mock.patch.object(L, "detect_parent_mister", lambda: None),
            mock.patch.object(L, "scan_devices", lambda: self.devices),
            mock.patch("os.sched_setaffinity", lambda *a: None),
        ]

    def main(self):
        for p in self.patches():
            p.start()
            self.test.addCleanup(p.stop)
        return L.main()


RESTORE = ["run clipper-load menu.rbf", "spawn MiSTer"]


class MainBase(Sandbox):
    def setUp(self):
        Sandbox.setUp(self)
        self.handlers = dict((s, signal.getsignal(s)) for s in
                             (signal.SIGTERM, signal.SIGHUP, signal.SIGINT))

    def tearDown(self):
        for s, h in self.handlers.items():
            signal.signal(s, h)
        Sandbox.tearDown(self)

    def assertHandlersBack(self):
        for s, h in self.handlers.items():
            self.assertEqual(signal.getsignal(s), h)

    def quiet(self):
        p = mock.patch("sys.stdout", new_callable=io.StringIO)
        p.start()
        self.addCleanup(p.stop)

    def pick(self):
        return L.open_store(), GAME


class MainTests(MainBase):
    # -- refused before anything is touched

    def test_missing_payload_never_kills_mister(self):
        self.quiet()
        self.payload()
        n = self.paths["NULLGC_DIR"]
        for path in [os.path.join(n, x) for x in (
                "nullGC_headless", "clipper.rbf", "clipper.mhz",
                "clipper-load")] + [
                self.paths["MENU_RBF"], self.paths["MISTER_BIN"]]:
            os.rename(path, path + ".away")
            f = Fakes(self)
            self.assertEqual(f.main(), 1, path)
            self.assertEqual(f.events, [], path)
            self.assertFalse(exists(self.paths["CORENAME_PATH"]))
            self.assertHandlersBack()
            os.rename(path + ".away", path)

    def test_iomem_conflict_never_kills_mister(self):
        self.quiet()
        self.payload(iomem="00000000-3fffffff : System RAM\n")
        f = Fakes(self)
        self.assertEqual(f.main(), 1)
        self.assertEqual(f.events, [])

    def test_bad_mhz_never_kills_mister(self):
        self.quiet()
        self.payload(mhz="seventy five")
        f = Fakes(self)
        self.assertEqual(f.main(), 1)
        self.assertEqual(f.events, [])

    # -- restored on every path

    def test_exit_from_the_menu(self):
        self.quiet()
        self.payload()
        f = Fakes(self)
        self.assertEqual(f.main(), 0)
        self.assertEqual(f.events, ["kill", "ui"] + RESTORE)
        self.assertEqual(read(self.paths["CORENAME_PATH"]), "GAMECUBE\n")
        self.assertHandlersBack()

    def test_exception_in_the_ui(self):
        self.quiet()
        self.payload()

        def boom():
            raise RuntimeError("ui")
        f = Fakes(self, ui=boom)
        with self.assertRaises(RuntimeError):
            f.main()
        self.assertEqual(f.events, ["kill", "ui"] + RESTORE)
        self.assertHandlersBack()

    def test_exception_in_kill(self):
        self.quiet()
        self.payload()
        f = Fakes(self)

        def kill():
            raise OSError("kill")
        f.kill = kill
        with self.assertRaises(OSError):
            f.main()
        self.assertEqual(f.events, RESTORE)

    def test_launch(self):
        self.quiet()
        self.payload(mhz="70\n")
        f = Fakes(self, ui=self.pick, codes={("nullGC_headless", "--gx-backend"): 3})
        self.assertEqual(f.main(), 3)
        self.assertEqual(f.events, [
            "kill", "ui",
            "run clipper-load clipper.rbf",
            "run clipper-load --post",
            "run nullGC_headless --gx-backend"] + RESTORE)
        pads = read(os.path.join(self.paths["TMP_DIR"], "pads.cfg"))
        self.assertIn("DeviceId = %s\n" % PAD, pads)
        self.assertIn("ButtonExit = key:316\n", pads)
        self.assertTrue(os.path.isdir(self.paths["SAVES_DIR"]))
        self.assertEqual(read(os.path.join(self.paths["TMP_DIR"], "status")),
                         "3\n")

    def test_launch_null_backend(self):
        """The core and mem_wc.ko stay out, MiSTer comes back as ever."""
        self.quiet()
        self.payload()
        (self.fat / "nullGC" / "mem_wc.ko").write_bytes(b"\x7fELF\0")

        def pick():
            store = L.open_store()
            g = L.global_view(store)
            L.set_option_value(g, L.GXB_OPT, "null")
            L.save_cfg(g)
            return store, GAME
        f = Fakes(self, ui=pick)
        self.assertEqual(f.main(), 0)
        self.assertEqual(f.events, [
            "kill", "ui", "run nullGC_headless --gx-backend"] + RESTORE)

    def mem_wc_launch(self, loaded=None, codes=None):
        """A launch w/ mem_wc.ko (build abc123) in the release; loaded: None,
        "old" (no build parameter), another build or "abc123"."""
        self.quiet()
        self.payload()
        (self.fat / "nullGC" / "mem_wc.ko").write_bytes(
            b"\x7fELF\0license=Dual MIT/GPL\0build=abc123\0parm=build:x\0")
        sysm = Path(self.paths["MEM_WC_SYS"])
        if loaded:
            (sysm / "parameters").mkdir(parents=True)
            (sysm / "parameters" / "abi").write_text("2\n")
            if loaded != "old":
                (sysm / "parameters" / "build").write_text(loaded + "\n")
        f = Fakes(self, ui=self.pick, codes=codes)
        self.assertEqual(f.main(), 0)
        self.said = sys.stdout.getvalue()
        self.cmds = f.cmds
        return f.events[f.events.index("ui") + 1:
                        f.events.index("run clipper-load clipper.rbf")]

    def test_mem_wc_loaded(self):
        self.assertEqual(self.mem_wc_launch(), ["run insmod mem_wc.ko"])
        # /dev/mem_wb : the clipper window only
        ins = [c for c in self.cmds if c[0] == "insmod"][0]
        self.assertEqual(ins[2:], ["wb_base=0x30000000",
                                   "wb_size=0x06000000"])

    def test_older_mem_wc_swapped(self):
        self.assertEqual(self.mem_wc_launch("old"),
                         ["run rmmod mem_wc", "run insmod mem_wc.ko"])

    def test_other_build_swapped(self):
        self.assertEqual(self.mem_wc_launch("fff000"),
                         ["run rmmod mem_wc", "run insmod mem_wc.ko"])

    def test_our_mem_wc_kept(self):
        self.assertEqual(self.mem_wc_launch("abc123"), [])

    def test_busy_mem_wc_said(self):
        self.assertEqual(self.mem_wc_launch(
            "fff000", codes={("rmmod", "mem_wc"): 1}), ["run rmmod mem_wc"])
        self.assertIn("mem_wc: the loaded module (build fff000) not unloaded",
                      self.said)

    def test_failed_insmod_said(self):
        self.mem_wc_launch(codes={("insmod", "mem_wc.ko"): 1})
        self.assertIn("mem_wc: insmod", self.said)
        self.assertIn("failed (1): guest ram mirrored", self.said)

    def test_no_mem_wc_in_the_release(self):
        self.quiet()
        self.payload()
        f = Fakes(self, ui=self.pick)
        self.assertEqual(f.main(), 0)
        self.assertNotIn("run insmod mem_wc.ko", f.events)

    def test_failed_clipper_load_post(self):
        self.quiet()
        self.payload()
        f = Fakes(self, ui=self.pick,
                  codes={("clipper-load", "--post"): 1})
        self.assertEqual(f.main(), 1)
        self.assertEqual(f.events, [
            "kill", "ui", "run clipper-load clipper.rbf",
            "run clipper-load --post"] + RESTORE)

    def test_failed_bitstream_load(self):
        self.quiet()
        self.payload()
        f = Fakes(self, ui=self.pick,
                  codes={("clipper-load", "clipper.rbf"): 1})
        self.assertEqual(f.main(), 1)
        self.assertEqual(f.events, [
            "kill", "ui", "run clipper-load clipper.rbf"] + RESTORE)

    def test_exception_in_launch(self):
        self.quiet()
        self.payload()

        def on_run(name, arg):
            if name == "nullGC_headless":
                raise OSError("exec format error")
        f = Fakes(self, ui=self.pick, on_run=on_run)
        with self.assertRaises(OSError):
            f.main()
        self.assertEqual(f.events[-2:], RESTORE)
        self.assertIn("run nullGC_headless --gx-backend", f.events)

    def test_sigterm_in_the_ui(self):
        self.quiet()
        self.payload()

        def term():
            os.kill(os.getpid(), signal.SIGTERM)
            time.sleep(5)
            self.fail("SIGTERM did not end the ui")
        f = Fakes(self, ui=term)
        with self.assertRaises(SystemExit) as cm:
            f.main()
        self.assertEqual(cm.exception.code, 128 + signal.SIGTERM)
        self.assertEqual(f.events, ["kill", "ui"] + RESTORE)
        self.assertHandlersBack()

    def test_sighup_while_nullgc_runs(self):
        self.quiet()
        self.payload()

        def on_run(name, arg):
            if name == "nullGC_headless":
                os.kill(os.getpid(), signal.SIGHUP)
        f = Fakes(self, ui=self.pick, on_run=on_run)
        with self.assertRaises(SystemExit) as cm:
            f.main()
        self.assertEqual(cm.exception.code, 128 + signal.SIGHUP)
        self.assertEqual(f.events[-2:], RESTORE)

    def test_signal_during_the_way_back_is_ignored(self):
        self.quiet()
        self.payload()

        def on_run(name, arg):
            if arg == "menu.rbf":
                os.kill(os.getpid(), signal.SIGTERM)
        f = Fakes(self, on_run=on_run)
        self.assertEqual(f.main(), 0)
        self.assertEqual(f.events, ["kill", "ui"] + RESTORE)

    def test_overclock_restored_after_a_failed_launch(self):
        self.quiet()
        self.payload()
        cf = self.root / "cpufreq"
        cf.mkdir()
        (cf / "boost").write_text("0")
        (cf / "scaling_governor").write_text("ondemand")
        (cf / "scaling_max_freq").write_text("800000")
        store = L.open_store()
        g = L.global_view(store)
        L.set_option_value(g, L.OVERCLOCK_OPT, "on")
        L.save_cfg(g)
        seen = {}

        def on_run(name, arg):
            if name == "clipper-load" and arg == "--post":
                seen["max"] = read(cf / "scaling_max_freq")
        f = Fakes(self, ui=self.pick, on_run=on_run,
                  codes={("clipper-load", "--post"): 1})
        self.assertEqual(f.main(), 1)
        self.assertEqual(seen["max"], "1000000")
        self.assertEqual(read(cf / "scaling_max_freq"), "800000")
        self.assertEqual(read(cf / "scaling_governor"), "ondemand")
        self.assertEqual(read(cf / "boost"), "0")
        self.assertIn("run modprobe socfpga-cpufreq", f.events)


class DeadTty(io.TextIOBase):
    """stdout once ssh dropped: every write is EIO."""

    def writable(self):
        return True

    def write(self, text):
        raise OSError(5, "Input/output error")


class DeadTtyTests(MainBase):
    def setUp(self):
        MainBase.setUp(self)
        for p in (mock.patch("sys.stdout", new=DeadTty()),
                  mock.patch.object(L, "STDIO_FD_SWAP", [False])):
            p.start()
            self.addCleanup(p.stop)

    def test_say_never_raises(self):
        L.say("x")

    def test_sighup_restores_on_a_dead_tty(self):
        self.payload()
        cf = self.root / "cpufreq"
        cf.mkdir()
        (cf / "boost").write_text("0")
        (cf / "scaling_governor").write_text("conservative")
        (cf / "scaling_max_freq").write_text("800000")
        store = L.open_store()
        g = L.global_view(store)
        L.set_option_value(g, L.OVERCLOCK_OPT, "on")
        L.save_cfg(g)

        def on_run(name, arg):
            if name == "nullGC_headless":
                os.kill(os.getpid(), signal.SIGHUP)
        f = Fakes(self, ui=self.pick, on_run=on_run)
        with self.assertRaises(SystemExit) as cm:
            f.main()
        self.assertEqual(cm.exception.code, 128 + signal.SIGHUP)
        self.assertEqual(f.events[-2:], RESTORE)
        self.assertEqual(read(cf / "scaling_max_freq"), "800000")
        self.assertEqual(read(cf / "scaling_governor"), "conservative")
        self.assertEqual(read(cf / "boost"), "0")
        self.assertHandlersBack()

    def test_dead_tty_after_the_ui(self):
        self.payload()
        f = Fakes(self)
        self.assertEqual(f.main(), 0)
        self.assertEqual(f.events, ["kill", "ui"] + RESTORE)


class MoreLaunchTests(MainBase):
    def test_no_device_no_pad_map(self):
        self.quiet()
        self.payload()
        f = Fakes(self, ui=self.pick)
        f.devices = []
        self.assertEqual(f.main(), 0)
        cmd = [c for c in f.cmds if c[0].endswith("nullGC_headless")][0]
        self.assertNotIn("--pad-map", cmd)

    def test_killed_by_a_signal(self):
        self.quiet()
        self.payload()
        f = Fakes(self, ui=self.pick,
                  codes={("nullGC_headless", "--gx-backend"): -11})
        self.assertEqual(f.main(), 128 + 11)
        self.assertIn("SIGSEGV", sys.stdout.getvalue())
        self.assertEqual(read(os.path.join(self.paths["TMP_DIR"], "status")),
                         "139\n")

    def test_the_way_back_has_timeouts(self):
        self.quiet()
        self.payload()
        seen = {}
        f = Fakes(self, ui=self.pick)
        run = f.run

        def timed(cmd, **kw):
            seen[os.path.basename(cmd[-1])] = kw.get("timeout")
            return run(cmd, **kw)
        f.run = timed
        f.main()
        for k in ("menu.rbf", "clipper.rbf", "--post"):
            self.assertTrue(seen[k], k)

    def test_ui_cleanup_error_keeps_the_signal_exit(self):
        def wrapper(fn):
            try:
                raise SystemExit(129)
            finally:
                raise L.curses.error("nocbreak() returned ERR")
        with mock.patch.object(L.curses, "wrapper", wrapper):
            with self.assertRaises(SystemExit) as cm:
                L.run_ui()
        self.assertEqual(cm.exception.code, 129)

    def test_ui_error_alone_still_raises(self):
        def wrapper(fn):
            raise L.curses.error("x")
        with mock.patch.object(L.curses, "wrapper", wrapper):
            with self.assertRaises(L.curses.error):
                L.run_ui()


    def test_last_run(self):
        self.quiet()
        self.payload()
        self.assertEqual(L.last_run_lines(), [])
        f = Fakes(self, ui=self.pick,
                  codes={("nullGC_headless", "--gx-backend"): 3})
        self.assertEqual(f.main(), 3)
        lines = L.last_run_lines()
        self.assertIn("status 3", lines[0])
        self.assertIn("clipper backend failed", lines[0])

    def test_last_run_of_a_failed_load(self):
        self.quiet()
        self.payload()
        (Path(self.paths["TMP_DIR"])).mkdir(parents=True)
        Path(L.status_path()).write_text("0\n")
        f = Fakes(self, ui=self.pick, codes={("clipper-load", "--post"): 1})
        self.assertEqual(f.main(), 1)
        lines = L.last_run_lines()
        self.assertIn("status 1", lines[0])
        self.assertIn("clipper-load --post failed", "\n".join(lines))

    def test_status_text(self):
        self.assertIn("SIGSEGV", L.status_text(139))
        self.assertIn("invalid instruction", L.status_text(4))
        self.assertEqual(L.status_text(0), "nullGC exited with status 0")

    def test_no_exit_mapped_warns(self):
        self.quiet()
        self.payload()
        f = Fakes(self, ui=self.pick)
        f.devices = [L.Device("/dev/input/event0", "pad", PAD, "other")]
        f.main()
        self.assertIn("no connected device has Exit Emulator",
                      sys.stdout.getvalue())


class ExitMappedTests(Sandbox):
    def view(self):
        return L.game_view(L.open_store(), GAME)

    def test_gamepad_defaults_exit(self):
        dev = L.Device("/dev/input/event0", "pad", PAD, "gamepad")
        with mock.patch.object(L, "scan_devices", lambda: [dev]):
            self.assertTrue(L.exit_mapped(self.view()))

    def test_none_without_exit(self):
        for devs in ([], [L.Device("/dev/input/event0", "x", PAD, "other")]):
            with mock.patch.object(L, "scan_devices", lambda: devs):
                self.assertFalse(L.exit_mapped(self.view()))

    def test_a_map_without_exit(self):
        m = L.default_mappings("gamepad")
        del m["ButtonExit"]
        dev = L.Device("/dev/input/event0", "pad", PAD, "gamepad")
        L.PADS.config[PAD] = m
        self.assertEqual(L.exit_devices([dev]), [])
        L.PADS.config[PAD]["ButtonExit"] = L._key(0x12b)
        self.assertEqual(L.exit_devices([dev]), [dev])

    def test_ssh(self):
        with mock.patch.dict(os.environ, {"SSH_CONNECTION": "a b c d"}):
            self.assertTrue(L.over_ssh())
        env = dict((k, v) for k, v in os.environ.items()
                   if not k.startswith("SSH_"))
        with mock.patch.dict(os.environ, env, clear=True):
            self.assertFalse(L.over_ssh())


class RunTests(Sandbox):
    def setUp(self):
        Sandbox.setUp(self)
        self.prev = signal.signal(signal.SIGTERM, L.on_signal)
        p = mock.patch("sys.stdout", new_callable=io.StringIO)
        p.start()
        self.addCleanup(p.stop)

    def tearDown(self):
        signal.signal(signal.SIGTERM, self.prev)
        Sandbox.tearDown(self)

    def test_status(self):
        self.assertEqual(L.run([sys.executable, "-c", "raise SystemExit(4)"]),
                         4)
        self.assertIsNone(L.CHILD[0])

    def test_signal_stops_the_child(self):
        t = threading.Timer(0.3, os.kill, (os.getpid(), signal.SIGTERM))
        t.start()
        started = time.monotonic()
        with self.assertRaises(SystemExit):
            L.run([sys.executable, "-c", "import time; time.sleep(30)"])
        t.join()
        self.assertLess(time.monotonic() - started, 10)
        self.assertIsNone(L.CHILD[0])

    def test_timeout(self):
        started = time.monotonic()
        self.assertEqual(L.run([sys.executable, "-c",
                                "import time; time.sleep(30)"], timeout=0.3),
                         L.TIMED_OUT)
        self.assertLess(time.monotonic() - started, 10)
        self.assertIsNone(L.CHILD[0])

    def test_child_in_its_own_session(self):
        out = os.path.join(self.paths["TMP_DIR"] + ".sid")
        L.run([sys.executable, "-c", "import os; open(%r, 'w').write("
               "str(os.getsid(0)))" % out])
        self.assertNotEqual(int(read(out)), os.getsid(0))

    @unittest.skipUnless(os.path.exists("/proc/self/status"), "linux")
    def test_held_signals_are_not_inherited(self):
        prev = dict((s, signal.getsignal(s)) for s in
                    (signal.SIGTERM, signal.SIGHUP, signal.SIGINT))
        try:
            L.hold_signals()
            out = self.paths["TMP_DIR"] + ".ign"
            L.run([sys.executable, "-c", "import re; open(%r, 'w').write("
                   "re.search(r'SigIgn:\\s*(\\w+)', open('/proc/self/"
                   "status').read()).group(1))" % out])
            mask = int(read(out), 16)
        finally:
            for s, h in prev.items():
                signal.signal(s, h)
        for s in (signal.SIGHUP, signal.SIGINT, signal.SIGTERM):
            self.assertFalse(mask & (1 << (s - 1)), s)

    def test_stop_child_kills_a_stubborn_one(self):
        p = subprocess.Popen([sys.executable, "-c",
                              "import signal, time, sys\n"
                              "signal.signal(signal.SIGTERM, signal.SIG_IGN)\n"
                              "print('ready', flush=True)\n"
                              "time.sleep(30)"], stdout=subprocess.PIPE)
        p.stdout.readline()
        L.CHILD[0] = p
        L.stop_child(timeout=0.3)
        self.assertIsNotNone(p.poll())
        p.stdout.close()


if __name__ == "__main__":
    unittest.main()
