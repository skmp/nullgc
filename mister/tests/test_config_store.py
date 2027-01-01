import configparser
import re
import unittest
from unittest import mock

from launcher import L, Sandbox, exists, read

GAME = "/media/fat/games/GameCube/Foo (USA) [!]/foo.iso"
OTHER = "/media/usb0/games/GameCube/Bar/bar.gcm"


class ConfigStoreTests(Sandbox):
    def open(self):
        return L.open_store()

    def reopen(self):
        store = L.ConfigStore()
        self.assertTrue(store.read())
        return store

    def test_new_store_starts_from_the_template(self):
        self.open()
        self.assertTrue(exists(L.STORE_PATH))
        flat = self.reopen().global_flat()
        self.assertEqual(flat["nullgc.Version"], L.CFG_VERSION)
        self.assertEqual(flat["nullgc.Cpu"], "jit")
        self.assertEqual(flat["nullgc.GxThread"], "threaded")
        self.assertEqual(flat["nullgc.Pads"], "auto")
        self.assertEqual(flat["nullgc.Overclock"], "off")
        self.assertEqual(flat["nullgc.GuestRam"], "window")

    def test_unreadable_store_starts_over(self):
        import os
        os.makedirs(os.path.dirname(L.STORE_PATH))
        with open(L.STORE_PATH, "w") as f:
            f.write("not [an ini\n= x\n")
        store = self.open()
        self.assertEqual(store.global_flat()["nullgc.Cpu"], "jit")

    def test_failed_save_leaves_no_tmp(self):
        import os
        from unittest import mock
        store = self.open()
        with mock.patch("os.replace", side_effect=OSError("ro")):
            self.assertFalse(store.save())
        self.assertFalse(exists(L.STORE_PATH + ".tmp"))
        self.assertEqual(sorted(os.listdir(os.path.dirname(L.STORE_PATH))),
                         ["nullGC.CFG"])

    def test_global_option_round_trip(self):
        store = self.open()
        cfg = L.global_view(store)
        L.set_option_value(cfg, L.CPU_OPT, "irint")
        self.assertTrue(L.save_cfg(cfg))
        cfg = L.global_view(self.reopen())
        self.assertEqual(L.CPU_OPT.current(cfg), "irint")
        self.assertEqual(L.option_value(cfg, L.CPU_OPT), "irint")

    def test_game_view_uses_global_until_overridden(self):
        store = self.open()
        g = L.global_view(store)
        L.set_option_value(g, L.GX_OPT, "inline")
        L.save_cfg(g)
        v = L.game_view(store, GAME)
        self.assertIs(L.option_value(v, L.GX_OPT), L.USE_GLOBAL)
        self.assertEqual(L.option_display(v, L.GX_OPT), "Use Global (Inline)")
        self.assertEqual(L.GX_OPT.current(v), "inline")
        # the first step after Use Global is the first choice
        nxt = L.next_option_value(v, L.GX_OPT, 1)
        self.assertEqual(nxt, "threaded")
        L.set_option_value(v, L.GX_OPT, nxt)
        L.save_cfg(v)
        store = self.reopen()
        self.assertEqual(store.game_flat(GAME), {"nullgc.GxThread": "threaded"})
        self.assertEqual(store.global_flat()["nullgc.GxThread"], "inline")
        self.assertEqual(L.GX_OPT.current(L.game_view(store, OTHER)), "inline")

    def test_a_path_with_brackets(self):
        # Python 3.9's section pattern (the MiSTer's) ends at the first "]"
        old = re.compile(r"\[(?P<header>[^]]+)\]")
        with mock.patch.object(configparser.RawConfigParser, "SECTCRE", old):
            store = L.open_store()
            games = ["/g/X [!].iso", "/g/X [!] (Disc 2).iso", "/g/X [!",
                     "/g/[a] b]", "/g/plain.iso"]
            values = ["safe", "exact", "safe", "exact", "safe"]
            for game, value in zip(games, values):
                v = L.game_view(store, game)
                L.set_option_value(v, L.FP_OPT, value)
                self.assertTrue(L.save_cfg(v))
            store = L.open_store()
            self.assertEqual(sorted(store.games()), sorted(games))
            for game, value in zip(games, values):
                self.assertEqual(L.FP_OPT.current(L.game_view(store, game)),
                                 value)

    def test_back_to_use_global_drops_the_section(self):
        store = self.open()
        v = L.game_view(store, GAME)
        L.set_option_value(v, L.PADS_OPT, "2")
        L.save_cfg(v)
        self.assertIn(GAME, self.reopen().games())
        L.set_option_value(v, L.PADS_OPT, L.USE_GLOBAL)
        L.save_cfg(v)
        self.assertNotIn(GAME, self.reopen().games())
        self.assertNotIn("[" + GAME + "]", read(L.STORE_PATH))

    def test_cycling_wraps_through_use_global(self):
        store = self.open()
        v = L.game_view(store, GAME)
        seen = []
        for _ in range(4):
            nxt = L.next_option_value(v, L.OVERCLOCK_OPT, 1)
            seen.append(nxt)
            L.set_option_value(v, L.OVERCLOCK_OPT, nxt)
        self.assertEqual(seen, ["off", "on", L.USE_GLOBAL, "off"])

    def test_per_game_input_mapping_replaces_global_sections(self):
        store = self.open()
        g = L.global_view(store)
        g.add_section("input0")
        g.set("input0", "DeviceId", "0003:045e:028e:0110")
        g.set("input0", "Port", "0")
        g.set("input0", "ButtonA", "key:304")
        L.save_cfg(g)
        v = L.game_view(store, GAME)
        self.assertFalse(L.input_mapping_per_game(v))
        L.set_input_mapping_per_game(v, True)
        self.assertTrue(L.input_mapping_per_game(v))
        v.set("input0", "ButtonA", "key:305")
        L.save_cfg(v)
        store = self.reopen()
        self.assertEqual(store.game_flat(GAME)["input0.ButtonA"], "key:305")
        self.assertEqual(store.global_flat()["input0.ButtonA"], "key:304")
        # the game's mapping replaces the global ones as a whole
        g2 = L.global_view(store)
        g2.add_section("input1")
        g2.set("input1", "DeviceId", "other")
        L.save_cfg(g2)
        v = L.game_view(self.reopen(), GAME)
        self.assertFalse(v.has_section("input1"))
        L.set_input_mapping_per_game(v, False)
        self.assertTrue(v.has_section("input1"))
        self.assertEqual(v.get("input0", "ButtonA"), "key:304")

    def test_clear_game_overrides(self):
        store = self.open()
        v = L.game_view(store, GAME)
        L.set_option_value(v, L.CPU_OPT, "irint")
        L.save_cfg(v)
        L.clear_game_overrides(v)
        self.assertEqual(self.reopen().game_flat(GAME), {})
        self.assertIs(L.option_value(v, L.CPU_OPT), L.USE_GLOBAL)

    def test_version_reset(self):
        store = self.open()
        g = L.global_view(store)
        g.set("nullgc", "Version", "r0")
        g.set("nullgc", "Stale", "1")
        L.save_cfg(g)
        v = L.game_view(store, GAME)
        L.set_option_value(v, L.CPU_OPT, "irint")
        L.save_cfg(v)
        cfg, ok = L.reset_all_configuration(self.reopen())
        self.assertTrue(ok)
        store = self.reopen()
        self.assertEqual(store.global_flat()["nullgc.Version"], L.CFG_VERSION)
        self.assertNotIn("nullgc.Stale", store.global_flat())
        self.assertEqual(store.games(), [])

    def test_restore_defaults(self):
        store = self.open()
        g = L.global_view(store)
        for opt, val in ((L.CPU_OPT, "irint"), (L.GX_OPT, "inline"),
                         (L.PADS_OPT, "4"), (L.OVERCLOCK_OPT, "on"),
                         (L.GRAM_OPT, "mirror"),
                         (L.CLIPPER_CLOCK_OPT, "oc"), (L.STATS_OPT, "on"),
                         (L.SCAN_OPT, "fields"), (L.WEAVE_OPT, "off")):
            L.set_option_value(g, opt, val)
        g.add_section("input0")
        g.set("input0", "DeviceId", "x")
        L.save_cfg(g)
        L.restore_defaults(g)
        flat = self.reopen().global_flat()
        self.assertEqual(flat["nullgc.Cpu"], "jit")
        self.assertEqual(flat["nullgc.Overclock"], "off")
        self.assertEqual(flat["nullgc.GuestRam"], "window")
        self.assertEqual(flat["nullgc.ClipperClock"], "base")
        self.assertEqual(flat["nullgc.Stats"], "off")
        self.assertEqual(flat["nullgc.Scanlines"], "off")
        self.assertEqual(flat["nullgc.Deinterlace"], "auto")
        self.assertFalse(any(k.startswith("input") for k in flat))

    def test_clipper_clock_and_stats_per_game(self):
        store = self.open()
        self.assertEqual(store.global_flat()["nullgc.ClipperClock"], "base")
        v = L.game_view(store, GAME)
        self.assertEqual(L.option_display(v, L.CLIPPER_CLOCK_OPT),
                         "Use Global (Normal)")
        L.set_option_value(v, L.CLIPPER_CLOCK_OPT, "oc")
        L.set_option_value(v, L.STATS_OPT, "on")
        L.save_cfg(v)
        v = L.game_view(self.reopen(), GAME)
        self.assertEqual(L.CLIPPER_CLOCK_OPT.current(v), "oc")
        self.assertEqual(L.option_display(v, L.STATS_OPT), "On")
        g = L.global_view(self.reopen())
        self.assertEqual(L.CLIPPER_CLOCK_OPT.current(g), "base")
        self.assertEqual(L.STATS_OPT.current(g), "off")

    def drive(self, view, keys):
        """configure_screen w/ keys, each (option, key) on that option's row,
        then Back; {label: (value, enabled)} as drawn at each key."""
        shown = []

        def list_screen(scr, subtitle, rows, render, sel=0, footer=""):
            seen = {}

            def draw_row(scr, y, text, value, selected, enabled=True):
                seen[text.strip()] = (value, enabled)
            with mock.patch.object(L, "draw_row", draw_row):
                for i, r in enumerate(rows):
                    if r[0] != "header":
                        render(r, i, False)
            shown.append(seen)
            if not keys:
                return 10, 0, rows.index(("back",))
            opt, ch = keys.pop(0)
            return ch, 0, rows.index(("opt", opt))
        with mock.patch.object(L, "list_screen", list_screen):
            L.configure_screen(None, view, "x")
        return shown

    def test_480p_row_greyed_with_scanlines(self):
        right = L.curses.KEY_RIGHT
        store = self.open()
        g = L.global_view(store)
        s = self.drive(g, [(L.SCAN_OPT, right), (L.WEAVE_OPT, right),
                           (L.SCAN_OPT, right), (L.WEAVE_OPT, right)])
        self.assertEqual([x["480i to 480p"] for x in s],
                         [("< On >", True), ("< On >", False),
                          ("< On >", False), ("< On >", True),
                          ("< Off >", True)])
        self.assertEqual([x["Scanlines"][0] for x in s],
                         ["< Off >", "< Alternating Fields >",
                          "< Alternating Fields >", "< Off >", "< Off >"])
        flat = self.reopen().global_flat()
        self.assertEqual(flat["nullgc.Scanlines"], "off")
        self.assertEqual(flat["nullgc.Deinterlace"], "off")

    def test_480p_row_follows_the_global_scanlines(self):
        g = L.global_view(self.open())
        L.set_option_value(g, L.SCAN_OPT, "fields")
        L.save_cfg(g)
        v = L.game_view(self.reopen(), GAME)
        self.assertFalse(L.WEAVE_OPT.enabled(v))
        L.set_option_value(v, L.SCAN_OPT, "off")
        self.assertTrue(L.WEAVE_OPT.enabled(v))

    def test_store_without_the_scan_options(self):
        g = L.global_view(self.open())
        for key in ("Scanlines", "Deinterlace"):
            g.remove_option("nullgc", key)
        self.assertEqual(L.SCAN_OPT.current(g), "off")
        self.assertEqual(L.WEAVE_OPT.current(g), "auto")

    def test_hdmi_mode_row(self):
        right = L.curses.KEY_RIGHT
        g = L.global_view(self.open())
        s = self.drive(g, [(L.HDMI_OPT, right), (L.HDMI_OPT, right),
                           (L.HDMI_OPT, right), (L.GXB_OPT, right)])
        self.assertEqual([x["HDMI Mode"] for x in s],
                         [("< 1080p >", True), ("< 480p >", True),
                          ("< 576p >", True), ("< Match Guest >", True),
                          ("< Match Guest >", False)])
        self.assertEqual(self.reopen().global_flat()["nullgc.HdmiMode"],
                         "guest")

    def test_15k_rows(self):
        """Interlaced Games w/ Match Guest (15 kHz) only and only after the
        question, 15 kHz Sync in the three modes, Scanlines and 480i to 480p
        in the others."""
        left, right = L.curses.KEY_LEFT, L.curses.KEY_RIGHT
        g = L.global_view(self.open())
        asked = []
        answers = [False, True]

        def confirm(scr, lines, *a):
            asked.append(lines)
            return answers.pop(0)
        with mock.patch.object(L, "confirm_screen", confirm):
            s = self.drive(g, [
                (L.ILACE_OPT, right), (L.HDMI_OPT, left),
                (L.ILACE_OPT, right), (L.ILACE_OPT, right),
                (L.SYNC_OPT, right), (L.SCAN_OPT, right), (L.WEAVE_OPT, right),
                (L.HDMI_OPT, left), (L.HDMI_OPT, left), (L.HDMI_OPT, left),
                (L.HDMI_OPT, right), (L.HDMI_OPT, right), (L.HDMI_OPT, right),
                (L.ILACE_OPT, left)])
        self.assertEqual(asked, [L.ILACE_WARNING, L.ILACE_WARNING])
        n, c = "< Native 480i / 576i >", "< Convert to 480p / 576p >"
        self.assertEqual([x["Interlaced Games"] for x in s],
                         [(n, False), (n, False), (n, True), (n, True),
                          (c, True), (c, True), (c, True), (c, True),
                          (c, False), (c, False), (c, False), (c, False),
                          (c, False), (c, True), (n, True)])
        on = [False] * 2 + [True] * 8 + [False] + [True] * 4
        self.assertEqual([x["15 kHz Sync"][1] for x in s], on)
        self.assertEqual([x["Scanlines"] for x in s],
                         [("< Off >", not x) for x in on])
        self.assertEqual([x["480i to 480p"] for x in s],
                         [("< On >", not x) for x in on])
        flat = self.reopen().global_flat()
        self.assertEqual((flat["nullgc.HdmiMode"], flat["nullgc.Interlaced"],
                          flat["nullgc.Sync15k"]),
                         ("guest15", "native", "composite"))

    def test_store_without_the_15k_options(self):
        g = L.global_view(self.open())
        for key in ("Interlaced", "Sync15k"):
            g.remove_option("nullgc", key)
        self.assertEqual(L.ILACE_OPT.current(g), "native")
        self.assertEqual(L.SYNC_OPT.current(g), "separate")

    def test_store_without_the_hdmi_mode(self):
        g = L.global_view(self.open())
        g.remove_option("nullgc", "HdmiMode")
        self.assertEqual(L.HDMI_OPT.current(g), "1080p")

    def test_bad_value_reads_as_default(self):
        store = self.open()
        g = L.global_view(store)
        g.set("nullgc", "Cpu", "dynarec")
        self.assertEqual(L.CPU_OPT.current(g), "jit")


if __name__ == "__main__":
    unittest.main()
