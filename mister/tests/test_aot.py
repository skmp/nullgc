import hashlib
import os
import stat
import unittest
from unittest import mock

from launcher import L, Sandbox, exists

VERSION = "ab" * 32
FLAGS = "a32 fp=fast hptr=2"


def aot_file(game="GXXE01", title="A Game", version=VERSION, flags=FLAGS,
             tail=b"\0" * 100, **other):
    """A file as nullGC_headless --aot-build writes one, junk behind its
    text."""
    names = [("game", game), ("title", title), ("dol-sha256", "12" * 32),
             ("dol-bytes", "1234"), ("version", version), ("flags", flags),
             ("config-sha256", "34" * 32), ("binary-offset", "4096"),
             ("binary-bytes", str(len(tail))),
             ("binary-sha256", hashlib.sha256(tail).hexdigest()),
             ("module", "main"), ("functions", "7"),
             ("built", "2026-12-27T10:00:00Z"), ("config", "1")]
    names = [(n, other.get(n.replace("-", "_"), v)) for n, v in names]
    text = "ngcaot 1\n" + "".join("%s: %s\n" % n for n in names if n[1]) + \
        "| game: ZZZE01\nend\n"
    return text.encode("ascii").ljust(4096, b"\n") + tail


class AotTests(Sandbox):
    def setUp(self):
        Sandbox.setUp(self)
        self.sd = self.fat / "games" / "GameCube"
        self.cache = self.sd / "aotcache"
        self.cache.mkdir(parents=True)
        self.store = L.open_store()
        self.cfg = L.global_view(self.store)

    def put(self, name, data, d=None):
        p = (d or self.cache) / name
        p.write_bytes(data)
        return str(p)

    def nullgc(self, text):
        """A nullGC_headless that says text and notes its arguments."""
        d = self.fat / "nullGC"
        d.mkdir(parents=True, exist_ok=True)
        p = d / "nullGC_headless"
        p.write_text("#!/bin/sh\necho \"$@\" > %s\n%s" %
                     (self.root / "args", text))
        p.chmod(p.stat().st_mode | stat.S_IXUSR)

    def test_header(self):
        p = self.put("a.ngcaot", aot_file())
        lines, names, why = L.read_aot_header(p)
        self.assertIsNone(why)
        self.assertEqual((lines[0], lines[-1]), ("ngcaot 1", "end"))
        # a config's line isn't the header's
        self.assertEqual(names["game"], "GXXE01")
        self.assertEqual(names["version"], VERSION)

    def test_header_wrong(self):
        good = aot_file()
        for data, say in (
                (b"", "no aot file"), (b"\x7fELF" + good, "no aot file"),
                (good.replace(b"ngcaot 1", b"ngcaot 2"), "no aot file"),
                (good[:-1], "damaged (4195 bytes"), (good + b"x", "damaged ("),
                (good[:120], "damaged"), (good.replace(b"\nend\n", b"\nxnd\n"),
                                          "damaged"),
                (aot_file(flags=""), "damaged"),
                (aot_file(binary_bytes="ten"), "damaged"),
                (b"ngcaot 1\n" + b"x" * (L.AOT_TEXT_MAX + 10), "damaged")):
            why = L.read_aot_header(self.put("a.ngcaot", data))[2]
            self.assertIn(say, why or "")
        self.assertIn("can't be read",
                      L.read_aot_header(str(self.cache / "none"))[2])
        # nothing that isn't text gets to the screen
        lines = L.read_aot_header(self.put(
            "a.ngcaot", good.replace(b"A Game", b"\x1b[2J\xff!")))[0]
        self.assertTrue(all(" " <= c <= "~" for c in "".join(lines)))

    def test_status(self):
        def why(data, build=(VERSION, FLAGS)):
            return L.AotFile(self.put("a.ngcaot", data), build).status()
        self.assertEqual(why(aot_file()), "usable")
        self.assertIn("another version", why(aot_file(version="cd" * 32)))
        for fp in ("safe", "exact"):
            self.assertIn("other options", why(aot_file(
                flags=FLAGS.replace("fp=fast", "fp=" + fp))))
        self.assertIn("damaged", why(aot_file()[:-1]))
        self.assertIn("this nullGC has no aot", why(aot_file(), None))
        # its size is right, its code isn't (nullGC refuses it too)
        self.assertIn("damaged", why(aot_file()[:-1] + b"x"))
        self.assertIn("damaged", why(aot_file(binary_sha256="")))
        self.assertEqual(why(aot_file()), "usable")

    def test_scan(self):
        self.put("b.ngcaot", aot_file(game="GBBE01"))
        self.put("a.ngcaot", aot_file(game="GCCE01"))
        self.put("c.ngcaot.123.tmp", aot_file())
        self.put("junk.txt", b"x")
        (self.cache / "d.ngcaot").mkdir()
        usb = self.root / "media" / "usb0" / "games" / "GameCube"
        (usb / "aotcache").mkdir(parents=True)
        self.put("u.ngcaot", aot_file(game="GAAE01"), usb / "aotcache")
        files = L.scan_aot(self.cfg, (VERSION, FLAGS))
        self.assertEqual([f.name for f in files],
                         ["u.ngcaot", "b.ngcaot", "a.ngcaot"])
        self.assertEqual(files[0].game(), "GAAE01 A Game")
        self.assertEqual((files[0].size, files[0].date), (4196, "2026-12-27"))

    def test_games_skip_the_aot_dirs(self):
        for d in ("aotcache", "aotconfig", "AotCache"):
            (self.sd / "x" / d).mkdir(parents=True, exist_ok=True)
            (self.sd / "x" / d / "no.iso").write_bytes(b"")
        (self.sd / "aotcache" / "no.iso").write_bytes(b"")
        (self.sd / "x" / "yes.iso").write_bytes(b"")
        self.assertEqual([g[0] for g in L.scan_games([str(self.sd)])],
                         [os.path.join("x", "yes.iso")])

    def test_build(self):
        self.assertIsNone(L.aot_build_of(self.cfg))
        self.nullgc("echo version: %s\necho flags: %s\necho format: 1\n" %
                    (VERSION, FLAGS))
        self.assertEqual(L.aot_build_of(self.cfg), (VERSION, FLAGS))
        args = (self.root / "args").read_text().split()
        # the options the code depends on, as a game gets them
        cmd = L.nullgc_command(self.cfg, "/g.iso", "75", 1)
        for o in ("--cpu", "--fp", "--cycle-checks", "--jit-irq-regs",
                  "--gx-sync"):
            self.assertEqual(args[args.index(o) + 1], cmd[cmd.index(o) + 1])
        self.assertEqual(args[-1], "--aot-version")
        # an older one: usage, 2
        self.nullgc("echo usage: nullGC\nexit 2\n")
        self.assertIsNone(L.aot_build_of(self.cfg))

    def test_command(self):
        game = str(self.sd / "x" / "g.iso")
        # off: said, and where the file with the vertex kernels may be
        cmd = L.nullgc_command(self.cfg, game, "75", 1)
        i = cmd.index("--aot")
        self.assertEqual(cmd[i:i + 4],
                         ["--aot", "off", "--aot-cache", str(self.cache)])
        self.assertNotIn("--aot-side-room", cmd)
        v = L.game_view(self.store, game)
        L.set_option_value(v, L.AOT_OPT, "on")
        L.save_cfg(v)
        v = L.game_view(self.store, game)
        cmd = L.nullgc_command(v, game, "75", 1)
        i = cmd.index("--aot")
        self.assertEqual(cmd[i:i + 4],
                         ["--aot", "on", "--aot-cache", str(self.cache)])
        # that game only
        self.assertEqual(L.AOT_OPT.current(
            L.game_view(self.store, "/other.iso")), "off")
        # a game dir's own comes first, w/o one the microSD's
        usb = self.root / "media" / "usb0" / "games" / "GameCube"
        usb.mkdir(parents=True)
        self.assertEqual(L.aot_cache_dir(v, str(usb / "g.iso")),
                         str(self.cache))
        (usb / "aotcache").mkdir()
        self.assertEqual(L.aot_cache_dir(v, str(usb / "g.iso")),
                         str(usb / "aotcache"))

    def test_on_needs_the_jit(self):
        L.set_option_value(self.cfg, L.AOT_OPT, "on")
        self.assertEqual(L.aot_error(self.cfg), [])
        L.set_option_value(self.cfg, L.CPU_OPT, "interp")
        self.assertIn("CPU Core isn't JIT", L.aot_error(self.cfg)[0])
        L.save_cfg(self.cfg)
        self.assertEqual(L.launch(self.store, "/g.iso"), 1)
        self.assertIn("CPU Core isn't JIT", "\n".join(L.last_run_lines()))
        L.set_option_value(self.cfg, L.CPU_OPT, "jit")
        L.set_option_value(self.cfg, L.CYC_OPT, "full")
        self.assertIn("Cycle Checks isn't Reduced", L.aot_error(self.cfg)[0])
        L.set_option_value(self.cfg, L.CYC_OPT, "reduced")
        L.set_option_value(self.cfg, L.IRQ_OPT, "keep")
        self.assertIn("IRQ Registers isn't Fast", L.aot_error(self.cfg)[0])
        L.set_option_value(self.cfg, L.AOT_OPT, "off")
        self.assertEqual(L.aot_error(self.cfg), [])

    def drive(self, picks, yes):
        """aot_screen, ENTER on each row of picks (a kind or a file's name),
        then Back; the texts drawn and asked."""
        shown = []

        def list_screen(scr, subtitle, rows, render, sel=0, footer=""):
            with mock.patch.object(L, "draw_row",
                                   lambda scr, y, text, value, *a:
                                   shown.append(text.strip() + "|" + value)):
                for i, r in enumerate(rows):
                    if r[0] != "header":
                        render(r, i, False)
            want = picks.pop(0) if picks else "back"
            for i, r in enumerate(rows):
                if r[0] == want or (r[0] == "file" and r[1].name == want):
                    return 10, 0, i
            self.fail("no row %s" % want)

        def confirm(scr, lines, *a, **k):
            shown.extend(lines)
            return yes
        with mock.patch.object(L, "list_screen", list_screen), \
                mock.patch.object(L, "confirm_screen", confirm), \
                mock.patch.object(L, "draw_title"), \
                mock.patch.object(L, "text_screen",
                                  lambda scr, sub, lines:
                                  shown.extend(lines)), \
                mock.patch.object(L, "error_screen",
                                  lambda scr, lines: shown.extend(lines)), \
                mock.patch.object(L, "aot_build_of",
                                  return_value=(VERSION, FLAGS)):
            L.aot_screen(mock.Mock(), self.cfg)
        return shown

    def test_screen(self):
        good = self.put("good.ngcaot", aot_file())
        old = self.put("old.ngcaot", aot_file(version="cd" * 32))
        cut = self.put("cut.ngcaot", aot_file()[:-1])
        s = self.drive(["good.ngcaot", "inspect", "back"], True)
        self.assertIn("version: " + VERSION, s)
        self.assertTrue(any("usable" in x and "2026-12-27" in x and
                            "4.2 kB" in x for x in s))
        self.assertTrue(any("another version" in x for x in s))
        # asked first, all three ways
        for picks in (["good.ngcaot", "delete", "back"], ["bad"], ["all"]):
            self.drive(list(picks), False)
            self.assertTrue(all(map(exists, (good, old, cut))))
        self.assertIn("Delete 2 file(s)?", self.drive(["bad"], True))
        self.assertEqual([exists(p) for p in (good, old, cut)],
                         [True, False, False])
        old = self.put("old.ngcaot", aot_file(version="cd" * 32))
        self.drive(["good.ngcaot", "delete"], True)
        self.assertEqual([exists(p) for p in (good, old)], [False, True])
        self.drive(["all"], True)
        self.assertFalse(exists(old))
        # nothing there: Back only
        self.assertEqual(self.drive([], True), ["Back|"])

    def test_delete_error(self):
        f = L.AotFile(self.put("a.ngcaot", aot_file()), None)
        os.unlink(f.path)
        self.assertIn("a.ngcaot", L.delete_aot([f])[0])


if __name__ == "__main__":
    unittest.main()
