import configparser
import os
import unittest

from launcher import L, Sandbox


def make_cfg(content_paths=""):
    cfg = configparser.ConfigParser(interpolation=None)
    cfg.optionxform = str
    cfg.add_section("nullgc")
    cfg.set("nullgc", "ContentPath", content_paths)
    return cfg


class GameDirectoryTests(Sandbox):
    def setUp(self):
        Sandbox.setUp(self)
        self.system_dir = self.fat / "games" / "GameCube"
        self.system_dir.mkdir(parents=True)

    def usb(self, device):
        d = self.root / "media" / device / "games" / "GameCube"
        d.mkdir(parents=True)
        return d

    def touch(self, path):
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(b"")

    def test_configured_dirs_take_precedence(self):
        one = self.root / "custom" / "one"
        two = self.root / "custom" / "two"
        one.mkdir(parents=True)
        two.mkdir(parents=True)
        self.usb("usb0")
        cfg = make_cfg("%s; relative ;%s;%s;/nonexistent" % (one, two, one))
        self.assertEqual(L.resolve_game_dirs(cfg), [str(one), str(two)])

    def test_first_usb_dir_before_the_sd(self):
        self.usb("usb1")
        first = self.usb("usb0")
        self.assertEqual(L.resolve_game_dirs(make_cfg()), [str(first)])

    def test_sd_when_nothing_else(self):
        self.assertEqual(L.resolve_game_dirs(make_cfg()),
                         [str(self.system_dir)])

    def test_extensions_case_insensitive_gcm_only(self):
        for name in ("a.iso", "B.ISO", "c.gcm", "d.GcM", "e.nkit.iso",
                     "f.NKIT.GCM", "g.rvz", "h.ciso", "i.gcz", "j.wbfs",
                     "k.iso.txt", ".hidden.iso"):
            self.touch(self.system_dir / name)
        games = L.scan_games([str(self.system_dir)])
        self.assertEqual([g[0] for g in games],
                         ["a.iso", "B.ISO", "c.gcm", "d.GcM", "e.nkit.iso",
                          "f.NKIT.GCM"])
        self.assertTrue(all(os.path.isabs(g[1]) for g in games))

    def test_subdirs_and_pruning(self):
        self.touch(self.system_dir / "Zelda (USA)" / "game.iso")
        self.touch(self.system_dir / "#recycle" / "old.iso")
        self.touch(self.system_dir / "$RECYCLE.BIN" / "x.iso")
        self.touch(self.system_dir / ".Trash-1000" / "y.iso")
        self.touch(self.system_dir / ".hidden" / "z.iso")
        self.touch(self.system_dir / "lost+found" / "w.iso")
        self.touch(self.system_dir / "a" / "b" / "deep.gcm")
        games = L.scan_games([str(self.system_dir)])
        self.assertEqual([g[0] for g in games],
                         [os.path.join("a", "b", "deep.gcm"),
                          os.path.join("Zelda (USA)", "game.iso")])

    def test_symlinked_duplicates_listed_once(self):
        self.touch(self.system_dir / "one.iso")
        os.symlink(str(self.system_dir / "one.iso"),
                   str(self.system_dir / "two.iso"))
        self.assertEqual(len(L.scan_games([str(self.system_dir)])), 1)

    def test_usb_and_sd_scanned_together(self):
        usb = self.usb("usb0")
        self.touch(usb / "u.iso")
        self.touch(self.system_dir / "s.gcm")
        games = L.scan_games([str(usb), str(self.system_dir)])
        self.assertEqual(sorted(g[0] for g in games), ["s.gcm", "u.iso"])

    def test_wait_only_for_an_empty_sd_default(self):
        cfg = make_cfg()
        sd = [str(self.system_dir)]
        self.assertTrue(L.should_wait_for_external(cfg, sd, []))
        self.assertFalse(L.should_wait_for_external(cfg, sd, [("a", "b")]))
        self.assertFalse(L.should_wait_for_external(cfg, ["/x"], []))

    def test_startup_wait_from_uptime(self):
        up = self.root / "proc" / "uptime"
        up.write_text("12.5 40.0\n")
        self.assertAlmostEqual(L.startup_storage_wait_seconds(), 17.5)
        up.write_text("99.0 1.0\n")
        self.assertEqual(L.startup_storage_wait_seconds(), 0.0)
        up.unlink()
        self.assertEqual(L.startup_storage_wait_seconds(), 0.0)

    def test_wait_for_usb_appearing(self):
        clock = [0.0]
        calls = []

        def sleep(t):
            calls.append(t)
            clock[0] += t
            if len(calls) == 3:
                self.usb("usb2")

        found = L.wait_for_external_game_dir(
            10.0, clock_func=lambda: clock[0], sleep_func=sleep)
        self.assertTrue(found.endswith(os.path.join("usb2", "games",
                                                    "GameCube")))
        self.assertIsNone(L.wait_for_external_game_dir(0))


if __name__ == "__main__":
    unittest.main()
