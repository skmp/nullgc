"""AOT files made by the launcher: what fits a game, the questions, the build
with its screen. A fake nullGC_aot; the screens in a real terminal (a pty)."""

import fcntl
import hashlib
import json
import os
from pathlib import Path
import pty
import select
import signal
import stat
import struct
import subprocess
import sys
import termios
import time
import unittest
from unittest import mock

from launcher import L, Sandbox, exists
from test_aot import FLAGS, VERSION, aot_file

ENTER, UP, DOWN, LEFT = "\r", "\x1b[A", "\x1b[B", "\x1b[D"

# --aot-version for the options it gets, as nullGC has it
NULLGC = """#!/bin/sh
fp=fast
while [ $# -gt 0 ]; do [ "$1" = --fp ] && fp=$2; shift; done
echo version: %s
echo "flags: a32 fp=$fp hptr=2"
""" % VERSION
# what root/mode says ; root/made is the file it makes
AOT = """#!/bin/sh
cd "$(dirname "$0")/../../.."
echo "$@" > args
while [ $# -gt 0 ]; do [ "$1" = --aot-build ] && dir=$2; shift; done
echo "aot-progress: 0.0 0 100 start"
echo "aot: GXXE01 : config none"
echo "aot-progress: 42.7 60 80 code"
tmp="$dir/GXXE01-x-y.ngcaot.$$.tmp"
end() { rm -f "$tmp"; echo "aot: stopped by a signal"; echo gone > stopped; exit 143; }
case $(cat mode) in
ok) cp made "$dir/GXXE01-new.ngcaot"; echo "aot: $dir/GXXE01-new.ngcaot"; exit 0;;
refused) echo "aot: refused : 80003100.0  insns 7 : a register"; echo "aot: stopped : 1 refused , no file is written"; exit 3;;
args) echo "aot: x.cfg: line 3 : unknown line"; exit 2;;
full) echo "aot: stopped : the file : can't write x : No space left on device"; exit 5;;
image) echo "aot: x: no executable in it"; exit 6;;
memory) echo "aot: stopped : not enough memory (it had 300 mb)"; exit 7;;
killed) : > "$tmp"; kill -9 $$;;
hang) trap end TERM; : > "$tmp"; echo $$ > pid; while :; do sleep 0.05; done;;
esac
"""


def disc(gid=b"GXXE01", title=b"A Game", body=b"code" * 100, magic=True):
    dol = bytearray(0x100)
    struct.pack_into(">I", dol, 0, 0x100)
    struct.pack_into(">I", dol, 0x48, 0x80003100)
    struct.pack_into(">I", dol, 0x90, len(body))
    head = bytearray(0x2440)
    head[:6] = gid
    if magic:
        head[0x1C:0x20] = b"\xc2\x33\x9f\x3d"
    head[0x20:0x20 + len(title)] = title
    struct.pack_into(">I", head, 0x420, 0x2440)
    dol = bytes(dol) + body
    return bytes(head) + dol + b"junk", hashlib.sha256(dol).hexdigest()


class AotBuildBase(Sandbox):
    def setUp(self):
        Sandbox.setUp(self)
        self.payload()
        self.sd = self.fat / "games" / "GameCube"
        self.cache = self.sd / "aotcache"
        self.cache.mkdir(parents=True)
        self.game = self.sd / "sub" / "a game.iso"
        self.game.parent.mkdir()
        data, self.dol = disc()
        self.game.write_bytes(data)
        self.tool("nullGC_headless", NULLGC)
        self.tool("nullGC_aot", AOT)
        self.meminfo = self.root / "proc" / "meminfo"
        self.meminfo.write_text("MemTotal: 502860 kB\n"
                                "MemAvailable:   400000 kB\n")
        self.paths["MEMINFO_PATH"] = str(self.meminfo)
        p = mock.patch.object(L, "MEMINFO_PATH", str(self.meminfo))
        p.start()
        self.addCleanup(p.stop)
        self.store = L.open_store()
        g = L.global_view(self.store)
        L.set_option_value(g, L.AOT_OPT, "on")
        self.assertTrue(L.save_cfg(g))
        self.made()

    def tool(self, name, text):
        p = self.fat / "nullGC" / name
        p.write_text(text)
        p.chmod(p.stat().st_mode | stat.S_IXUSR)

    def data(self, config=b"", **kw):
        kw.setdefault("dol_sha256", self.dol)
        return aot_file(config_sha256=L.aot_config_hash(config), **kw)

    def made(self, **kw):
        """What a build makes from here on."""
        (self.root / "made").write_bytes(self.data(**kw))

    def put(self, name, **kw):
        p = self.cache / name
        p.write_bytes(self.data(**kw))
        return p

    def state(self):
        return L.AotState(L.game_view(self.store, str(self.game)),
                          str(self.game))


class FitTests(AotBuildBase):
    def test_program(self):
        p = L.aot_program(str(self.game))
        self.assertEqual((p["game"], p["title"], p["dol"], p["bytes"]),
                         ("GXXE01", "A Game", self.dol, 0x100 + 400))
        for data in (b"", disc(magic=False)[0], disc()[0][:0x2450],
                     disc()[0][:0x2600]):
            self.game.write_bytes(data)
            with self.assertRaises(ValueError):
                L.aot_program(str(self.game))
            self.assertIn("can't read the game", self.state().text())
        self.game.write_bytes(disc(gid=b"G/X.\xe9\x01")[0])
        self.assertEqual(L.aot_program(str(self.game))["game"], "G_X___")
        os.unlink(str(self.game))
        self.assertIn("can't read the game (No such file", self.state().error)

    def test_config_hash(self):
        # aot_text_make's rules ; aot_file_cli.py compares with nullGC's own
        def h(b):
            return L.aot_config_hash(b)
        self.assertEqual(h(b""), hashlib.sha256(b"").hexdigest())
        self.assertEqual(h(b"# x\n\n  \r\n"), h(b""))
        self.assertEqual(h(b"  a b # c\r\nd\te"), h(b"a b\nd e\n"))
        self.assertEqual(h(b"a b\nd e\n"),
                         hashlib.sha256(b"a b\nd e\n").hexdigest())
        self.assertEqual(h(b"\xff"), hashlib.sha256(b"\\xff\n").hexdigest())
        self.assertNotEqual(h(b"a\nb"), h(b"b\na"))

    def test_config_find(self):
        self.assertIsNone(self.state().config)
        want = []
        for d in (self.sd, self.game.parent):
            (d / "aotconfig").mkdir()
            for n in ("GXXE01.cfg", "GXXE01-%s.cfg" % self.dol[:16]):
                (d / "aotconfig" / n).write_text("left 80003100\n")
                want.append(str(d / "aotconfig" / n))
                self.assertEqual(self.state().config, want[-1])

    def test_config_types(self):
        """The config's vertex lines: counted for the time, said."""
        self.assertEqual(L.aot_config_types(
            b"# vertex a\nvertex a # b\r\n\tvertex\tb\nleft 80003100\n"
            b"vertexx c\n"), 2)
        self.assertEqual(L.aot_config_types(b""), 0)
        st = self.state()
        self.assertEqual(st.types, 0)
        s0 = st.seconds()
        (self.sd / "aotconfig").mkdir()
        cfg = self.sd / "aotconfig" / "GXXE01.cfg"
        cfg.write_text("vertex a\n" * 40)
        st = self.state()
        self.assertEqual(st.seconds() - s0, 40 * L.AOT_SECONDS_PER_TYPE)
        self.assertIn("(40 vertex types)", st.config_text())
        cfg.write_text("vertex a\n")
        self.assertIn("(1 vertex type)", self.state().config_text())
        cfg.write_text("left 80003100\n")
        self.assertEqual(self.state().config_text(), "Config: %s" % cfg)
        # a type more is another config: the file doesn't fit any more
        self.put("GXXE01-a.ngcaot", config=b"left 80003100\n")
        self.assertIn("fits", self.state().text())
        cfg.write_text("left 80003100\nvertex a\n")
        self.assertIn("another config", self.state().text())

    def test_fit(self):
        self.assertEqual(self.state().text(), "none")
        f = self.put("GXXE01-a.ngcaot")
        self.assertIn("fits", self.state().text())
        for kw, why in (({"version": "cd" * 32}, "another version"),
                        ({"flags": FLAGS.replace("fast", "safe")},
                         "other options"),
                        ({"dol_sha256": "ef" * 32},
                         L.AOT_OTHER_DISC)):
            self.put("GXXE01-a.ngcaot", **kw)
            self.assertIn(why, self.state().files[0].why)
            self.assertEqual(self.state().fit, [])
            # another disc's is none of this one's
            self.assertEqual(self.state().text(), "none" if "dol_sha256" in kw
                             else "doesn't match: " + why)
        # one byte of its code
        f.write_bytes(self.data()[:-1] + b"x")
        self.assertIn("damaged", self.state().text())
        # without a config the file's own lines hold (nullGC says so too)
        self.put("GXXE01-a.ngcaot", config=b"left 80003100\n")
        self.assertIn("fits", self.state().text())
        (self.sd / "aotconfig").mkdir()
        cfg = self.sd / "aotconfig" / "GXXE01.cfg"
        cfg.write_text("left 80003100 # why\n")
        self.assertIn("fits", self.state().text())
        cfg.write_text("left 80003104\n")
        self.assertIn("another config", self.state().text())
        # another game's isn't looked at
        os.rename(str(f), str(self.cache / "GYYE01-a.ngcaot"))
        self.assertEqual(self.state().text(), "none")

    def test_two_fit(self):
        self.put("GXXE01-a.ngcaot")
        self.put("GXXE01-b.ngcaot", config=b"left 80003100\n")
        self.assertEqual(self.state().text(), "2 fit, one has to go")
        # next to the game comes first, alone it is no question
        d = self.game.parent / "aotcache"
        d.mkdir()
        (d / "GXXE01-c.ngcaot").write_bytes(self.data())
        self.assertEqual([f.name for f in self.state().fit],
                         ["GXXE01-c.ngcaot"])

    def test_beside(self):
        """What a new file wouldn't replace by its name."""
        self.put("GXXE01-a.ngcaot")
        self.assertEqual(self.state().beside(), [])
        self.put("GXXE01-b.ngcaot", config=b"left 80003100\n")
        self.put("GXXE01-c.ngcaot", config=b"x\n", version="cd" * 32)
        d = self.game.parent / "aotcache"
        d.mkdir()
        (d / "GXXE01-d.ngcaot").write_bytes(self.data())
        self.assertEqual([f.name for f in self.state().beside()],
                         ["GXXE01-d.ngcaot", "GXXE01-b.ngcaot"])
        # one dir by two names is one
        (d / "GXXE01-d.ngcaot").unlink()
        d.rmdir()
        d.symlink_to(self.cache)
        self.assertEqual([f.name for f in self.state().beside()],
                         ["GXXE01-b.ngcaot"])

    def test_games_other_disc(self):
        """AOT Cache: a file is judged by a game with its program only."""
        two, dol2 = disc(body=b"two!" * 100)
        f2 = self.put("GXXE01-2.ngcaot", dol_sha256=dol2,
                      flags=FLAGS.replace("fast", "safe"))
        old2 = self.put("GXXE01-3.ngcaot", dol_sha256=dol2,
                        version="cd" * 32)
        cfg = L.global_view(self.store)
        games = [("a game", str(self.game))]

        def status():
            return {f.path: f.status()
                    for f in L.AotGames(cfg, self.store, games).scan()}
        # its disc isn't there: only what no setting changes counts
        self.assertEqual(status()[str(f2)], L.AOT_NO_DISC)
        self.assertIn("another version", status()[str(old2)])
        g2 = self.sd / "two.iso"
        g2.write_bytes(two)
        games.append(("two", str(g2)))
        self.assertIn("other options", status()[str(f2)])
        v = L.game_view(self.store, str(g2))
        L.set_option_value(v, L.FP_OPT, "safe")
        self.assertTrue(L.save_cfg(v))
        self.assertEqual(status()[str(f2)], "usable")

    def test_command(self):
        v = L.game_view(self.store, str(self.game))
        L.set_option_value(v, L.FP_OPT, "safe")
        L.set_option_value(v, L.CYC_OPT, "full")
        L.set_option_value(v, L.IRQ_OPT, "keep")
        L.set_option_value(v, L.GXS_OPT, "strict")
        cmd = L.aot_command(v, L.AotState(v, str(self.game)))
        run = L.nullgc_command(v, str(self.game), "75", 1)
        for o in ("--fp", "--cycle-checks", "--jit-irq-regs", "--gx-sync"):
            self.assertEqual(cmd[cmd.index(o) + 1], run[run.index(o) + 1])
        self.assertEqual(cmd[-5:], ["--aot-progress", "--aot-build",
                                    str(self.cache), "--disc",
                                    str(self.game)])
        L.set_option_value(v, L.GX_OPT, "inline")
        self.assertIn("--gx-inline", L.aot_options(v))

    def test_sweep(self):
        for n in ("a.ngcaot.12.tmp", "a.ngcaot", "b.tmp"):
            (self.cache / n).write_text("x")
        L.aot_sweep(str(self.cache))
        self.assertEqual(sorted(os.listdir(str(self.cache))),
                         ["a.ngcaot", "b.tmp"])

    def test_getch_waits(self):
        scr = mock.Mock()
        scr.getch.return_value = -1
        r, w = os.pipe()
        self.addCleanup(os.close, r)
        self.addCleanup(os.close, w)
        t = time.monotonic()
        real = select.select
        with mock.patch.object(L.select, "select", lambda a, b, c, d:
                               real([x for x in a if x], b, c, d)):
            self.assertEqual(L.nav_getch(scr, 0.1), -1)
            self.assertLess(time.monotonic() - t, 5)
            os.write(w, b"x")
            t = time.monotonic()
            self.assertEqual(L.nav_getch(scr, 60, [r]), -1)
            self.assertLess(time.monotonic() - t, 5)
            # a pad's button
            nav = mock.Mock(held={})
            nav.fds.return_value = []
            nav.next_key.return_value = 10
            with mock.patch.object(L, "NAV", [nav]):
                self.assertEqual(L.nav_getch(scr, 60), 10)


class ScreenTests(AotBuildBase):
    """ui() itself on a pty."""

    def start(self, rows=30, cols=90, **more):
        self.screen, self.out = self.root / "screen", self.root / "out"
        for p in (self.screen, self.out):
            if p.exists():
                p.unlink()
        conf = dict(more, paths=self.paths, screen=str(self.screen),
                    out=str(self.out))
        (self.root / "conf").write_text(json.dumps(conf))
        self.fd, tty = pty.openpty()
        fcntl.ioctl(tty, termios.TIOCSWINSZ,
                    struct.pack("HHHH", rows, cols, 0, 0))
        env = dict(os.environ, TERM="linux", SSH_TTY="x")
        env.pop("LINES", None)
        env.pop("COLUMNS", None)
        self.p = subprocess.Popen(
            [sys.executable, "-B", str(Path(__file__).with_name(
                "aot_child.py")), str(self.root / "conf")],
            stdin=tty, stdout=tty, stderr=subprocess.PIPE, env=env,
            start_new_session=True)
        os.close(tty)
        self.addCleanup(self.stop, self.p, self.fd)

    def stop(self, p, fd):
        if p.poll() is None:
            p.kill()
            p.wait()
        p.stderr.close()
        os.close(fd)

    def drain(self):
        while select.select([self.fd], [], [], 0)[0]:
            try:
                if not os.read(self.fd, 65536):
                    return
            except OSError:
                return

    def see(self, *texts):
        """Waits for a screen with all of texts."""
        end = time.monotonic() + 20
        t = ""
        while time.monotonic() < end:
            self.drain()
            try:
                t = self.screen.read_text()
            except OSError:
                pass
            if all(x in t for x in texts):
                return t
            if self.p.poll() is not None:
                self.fail("it ended: %s\n%s" % (
                    self.p.stderr.read().decode(), t))
            time.sleep(0.01)
        self.fail("not seen: %r on\n%s" % (texts, t))

    def keys(self, *ks):
        for k in ks:
            os.write(self.fd, k.encode())
            time.sleep(0.12)
            self.drain()

    def result(self):
        end = time.monotonic() + 20
        while self.p.poll() is None and time.monotonic() < end:
            self.drain()
            time.sleep(0.01)
        self.assertEqual(self.p.returncode, 0,
                         self.p.returncode and self.p.stderr.read())
        return json.loads(self.out.read_text())

    def mode(self, m):
        (self.root / "mode").write_text(m)

    def to_question(self, **kw):
        """The game's page, Launch, the question."""
        self.start(**kw)
        self.see("Configure")
        self.keys(ENTER)
        self.see("Launch", "AOT File")
        self.keys(ENTER)

    def leave(self):
        self.p.send_signal(signal.SIGTERM)
        self.assertEqual(self.result(), {"exit": 143})

    def test_ok_then_the_game(self):
        self.mode("ok")
        self.to_question()
        self.see("Make it now?", "GXXE01 A Game", "less than a minute",
                 "none, only what is proven", "> ")
        self.keys(ENTER)
        self.assertEqual(self.result(), {"picked": str(self.game)})
        self.assertTrue(exists(self.cache / "GXXE01-new.ngcaot"))
        args = (self.root / "args").read_text()
        self.assertIn("--fp fast", args)
        self.assertIn("--aot-progress --aot-build %s" % self.cache, args)
        log = Path(L.aot_log_path()).read_text()
        self.assertIn("config none", log)
        self.assertNotIn("aot-progress:", log)

    def test_there_is_one(self):
        self.put("GXXE01-a.ngcaot")
        self.to_question()
        self.assertEqual(self.result(), {"picked": str(self.game)})
        self.assertFalse(exists(self.root / "args"))

    def test_no(self):
        self.to_question()
        self.see("Make it now?")
        self.keys(LEFT, ENTER)
        self.see("Disc Images")
        self.assertFalse(exists(self.root / "args"))
        self.leave()

    def test_failures(self):
        for m, texts in (("refused", ("nullGC refused the code", "a register")),
                         ("args", ("config or the options", "unknown line")),
                         ("full", ("no space", "No space left on device")),
                         ("image", ("program can't be read", "no executable")),
                         ("memory", ("not enough memory", "300 mb")),
                         ("killed", ("killed by signal 9 (SIGKILL)",))):
            with self.subTest(m):
                self.mode(m)
                self.to_question()
                self.see("Make it now?")
                self.keys(ENTER)
                self.see("Not made: ", "aot.log", *texts)
                self.assertEqual(os.listdir(str(self.cache)), [])
                self.keys(ENTER)
                # back, no game ; the log stays
                self.see("Disc Images")
                self.keys(UP, UP, UP, ENTER)
                self.leave()

    def test_cancel(self):
        self.mode("hang")
        self.to_question()
        self.see("Make it now?")
        self.keys(ENTER)
        self.see("Making the code", "42 %", "1:00 so far, about 1:20 to go",
                 "> Cancel")
        self.assertEqual(len(os.listdir(str(self.cache))), 1)
        # asked, starts on no
        self.keys(ENTER)
        self.see("Stop making")
        self.keys(ENTER)
        self.see("Making the code")
        self.keys(ENTER)
        self.see("Stop making")
        self.keys(LEFT, ENTER)
        self.see("Disc Images")
        self.assertEqual(os.listdir(str(self.cache)), [])
        self.assertTrue(exists(self.root / "stopped"))
        self.leave()

    def test_signal(self):
        """The launcher told to go: the build goes with it."""
        self.mode("hang")
        self.to_question()
        self.see("Make it now?")
        self.keys(ENTER)
        self.see("Making the code")
        self.leave()
        self.assertTrue(exists(self.root / "stopped"))
        self.assertEqual(os.listdir(str(self.cache)), [])

    def test_small_terminal(self):
        self.mode("hang")
        self.to_question(rows=12, cols=40)
        self.see("Make It")
        self.keys(ENTER)
        self.see("Making the code", "42 %", "> Cancel", "1:00 so far")
        self.keys(ENTER)
        self.see("Stop")
        self.leave()

    def test_no_space_no_start(self):
        self.to_question(space=1 << 20)
        self.see("not enough space", "1.0 MB free")
        self.keys(ENTER)
        self.see("Disc Images")
        self.leave()

    def test_left_over_is_no_space(self):
        """What a power cut left goes before the space is looked at."""
        (self.cache / "GXXE01-x.ngcaot.77.tmp").write_text("x")
        self.to_question(space=1 << 20)
        self.see("not enough space")
        self.assertEqual(os.listdir(str(self.cache)), [])
        self.leave()

    def test_name_no_utf8(self):
        g = os.fsencode(str(self.game.parent)) + b"/caf\xe9 [!] 100% #1 ;.iso"
        try:
            os.rename(str(self.game), g)
        except OSError:
            self.skipTest("no such names here")
        self.mode("ok")
        self.to_question()
        self.see("Make it now?")
        self.keys(ENTER)
        self.assertEqual(self.result(), {"picked": os.fsdecode(g)})

    def test_other_disc_kept(self):
        """Another disc with the same id: its file is not this game's."""
        f2 = self.put("GXXE01-2.ngcaot", dol_sha256="ef" * 32)
        old = self.put("GXXE01-old.ngcaot", version="cd" * 32)
        self.mode("ok")
        self.to_question()
        self.see("Make it now?", "doesn't match: another version)")
        self.keys(ENTER)
        self.see("Delete this game's old files?", "1 that don't match")
        self.keys(LEFT, ENTER)
        self.assertEqual(self.result(), {"picked": str(self.game)})
        self.assertTrue(exists(f2))
        self.assertFalse(exists(old))
        # alone it is no old file, nothing to ask
        os.unlink(str(self.cache / "GXXE01-new.ngcaot"))
        self.to_question()
        self.assertNotIn("there is one", self.see("Make it now?"))
        self.keys(ENTER)
        self.assertEqual(self.result(), {"picked": str(self.game)})
        self.assertTrue(exists(f2))

    def test_again_replaces(self):
        """One that fits by its own config lines, made again without: said,
        starts on Back, one is left, the game starts."""
        pc = self.put("GXXE01-pc.ngcaot", config=b"left 80003100\n")
        self.mode("ok")
        for go in (False, True):
            self.start()
            self.see("Disc Images")
            self.keys(ENTER)
            self.see("AOT File ...", "fits")
            self.keys(DOWN, DOWN, DOWN, DOWN, ENTER)
            self.see("Build Again")
            self.keys(DOWN, ENTER)
            self.see("Make this game's", "The new one replaces",
                     ">   Back")
            self.keys(*([LEFT, ENTER] if go else [ENTER]))
            self.see("AOT File ...", "fits (")
            self.assertEqual(exists(pc), not go)
            self.leave()
        self.assertEqual(os.listdir(str(self.cache)), ["GXXE01-new.ngcaot"])
        self.to_question()
        self.assertEqual(self.result(), {"picked": str(self.game)})

    def test_damaged_is_made_again(self):
        f = self.put("GXXE01-new.ngcaot")
        f.write_bytes(f.read_bytes()[:-1] + b"x")
        self.mode("ok")
        self.to_question()
        self.see("Make it now?", "doesn't match: damaged")
        self.keys(ENTER)
        self.assertEqual(self.result(), {"picked": str(self.game)})

    def test_question_40x12(self):
        """All of the question can be read, nothing under the buttons."""
        data, self.dol = disc(title=b"A Game With Quite A Long Title Of Its "
                              b"Own: The Second Part")
        self.game.write_bytes(data)
        self.put("GXXE01-old.ngcaot", version="cd" * 32)
        self.meminfo.write_text("MemAvailable: 51200 kB\n")
        self.to_question(rows=12, cols=40)
        seen = []
        for i in range(30):
            t = self.see("UP/DOWN: more text (%d/" % (i + 1))
            rows = t.split("\n")
            self.assertEqual(rows[9].split(), [">", "Make", "It", "Back"])
            for r in rows[3:9]:
                if r.strip() and r.strip() not in seen:
                    seen.append(r.strip())
            if "(%d/%d)" % (i + 1, i + 1) in t:
                break
            self.keys(DOWN)
        text = " ".join(seen)
        for x in ("Make it now?", "Of Its Own: The Second Part",
                  "another version)", "The game starts after it.",
                  "it could fail.", "only what is proven is used"):
            self.assertIn(x, text)
        self.keys(LEFT, ENTER)
        self.see("game(s) found")
        self.leave()

    def test_little_memory(self):
        self.meminfo.write_text("MemAvailable: 51200 kB\n")
        self.to_question()
        self.see("Only 50 MB of memory", "it could fail", "Make It")
        self.leave()

    def test_busy(self):
        self.to_question(busy="nullGC_headless")
        self.see("nullGC_headless is running")
        self.leave()

    def test_unreadable_game(self):
        self.game.write_bytes(b"\0" * 5000)
        self.to_question()
        self.see("can't read the game (no disc image)")
        self.leave()

    def test_config_changed(self):
        (self.sd / "aotconfig").mkdir()
        cfg = self.sd / "aotconfig" / "GXXE01.cfg"
        cfg.write_text("left 80003104\n")
        old = self.put("GXXE01-old.ngcaot", config=b"left 80003100\n")
        self.made(config=b"left 80003104\n")
        self.mode("ok")
        self.to_question()
        self.see("doesn't match: another config", "GXXE01.cfg")
        self.keys(ENTER)
        self.see("Delete this game's old files?", "1 that don't match",
                 "Keep in ")
        self.keys(LEFT, ENTER)
        self.assertEqual(self.result(), {"picked": str(self.game)})
        self.assertFalse(exists(old))
        self.assertTrue(exists(self.cache / "GXXE01-new.ngcaot"))

    def test_made_for_another(self):
        self.made(version="cd" * 32)
        self.mode("ok")
        self.to_question()
        self.see("Make it now?")
        self.keys(ENTER)
        self.see("doesn't fit", "another version")
        self.leave()

    def test_menu(self):
        """AOT Cache: an old file, Build Again; Build For A Game."""
        old = self.put("GXXE01-old.ngcaot", version="cd" * 32)
        self.mode("ok")
        self.start()
        self.see("Disc Images")
        self.keys(UP, UP, ENTER)
        self.see("Build For A Game", "not usable: another")
        self.keys(DOWN, DOWN, ENTER)
        self.see("GXXE01-old.ngcaot", "Build Again")
        self.keys(DOWN, DOWN, ENTER)
        self.see("Make this game's AOT file?")
        self.keys(ENTER)
        self.see("Delete this game's old files?")
        # kept
        self.keys(ENTER)
        self.see("Last Build", "  usable", "not usable: another")
        self.assertTrue(exists(old))
        self.keys(UP, UP, UP, ENTER)
        self.see("AOT Cache")
        self.leave()

    def test_menu_pick(self):
        self.mode("ok")
        self.start()
        self.see("Disc Images")
        self.keys(UP, UP, ENTER)
        self.see("Build For A Game", "none in")
        self.keys(DOWN, ENTER)
        self.see("Build AOT Code For", "a game.iso")
        self.keys(ENTER)
        self.see("Make this game's AOT file?")
        self.keys(ENTER)
        self.see("Last Build", "GXXE01 A Game", "usable")
        self.leave()

    def test_page(self):
        """The game's page says what there is, for its own options."""
        self.put("GXXE01-a.ngcaot")
        self.start()
        self.see("Disc Images")
        self.keys(ENTER)
        self.see("AOT File ...", "fits (2026-12-27)")
        # CPU Float: Fast (the game's own), then Safe
        self.keys(*[DOWN] * 6)
        self.keys(ENTER, ENTER)
        self.see("< Safe >", "doesn't match: other options")
        self.leave()


if __name__ == "__main__":
    unittest.main()
