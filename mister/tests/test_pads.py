import configparser
import os
from pathlib import Path
import re
import unittest

from launcher import L, Sandbox, read

PAD = "0003:045e:028e:0110"

# DE10.md 5's example, the gamepad defaults, as the launcher writes it
GOLDEN_GAMEPAD = """\
[input0]
DeviceId = 0003:045e:028e:0110
Port = 0
Deadzone = 12
DpadUp = abs:17:-1
DpadDown = abs:17:1
DpadLeft = abs:16:-1
DpadRight = abs:16:1
ButtonA = key:304
ButtonB = key:305
ButtonX = key:307
ButtonY = key:308
ButtonZ = key:311
ButtonStart = key:315
ButtonL =
ButtonR =
TriggerL = abs:2:1
TriggerR = abs:5:1
StickX = abs:0:1
StickY = abs:1:-1
CStickX = abs:3:1
CStickY = abs:4:-1
ButtonExit = key:316
ButtonScreenshot =
"""

DE10_MD = Path(__file__).resolve().parents[2] / "docs" / "de10" / "DE10.md"


def dev(dev_id, kind="gamepad", path="/dev/input/event0"):
    return L.Device(path, "pad", dev_id, kind)


class MappingCodecTests(unittest.TestCase):
    def test_round_trip(self):
        for text in ("key:304", "keys:33:35", "keys:-1:35", "keys:33:-1",
                     "abs:17:-1", "abs:0:1", "abs:2:1:0:255",
                     "abs:1:-1:-32768:32767"):
            self.assertEqual(L.encode_mapping(L.decode_mapping(text)), text)

    def test_bad_values(self):
        for text in ("", "key", "key:x", "abs:1", "abs:1:1:5", "rel:0:1",
                     "keys:1", "button:3"):
            self.assertIsNone(L.decode_mapping(text), text)

    def test_bogus_range_dropped_and_dir_normalised(self):
        self.assertEqual(L.decode_mapping("abs:3:-5:10:10"),
                         {"kind": "abs", "code": 3, "dir": -1})
        self.assertEqual(L.decode_mapping(" abs:3:7 "),
                         {"kind": "abs", "code": 3, "dir": 1})

    def test_text(self):
        self.assertEqual(L.mapping_text(L.decode_mapping("key:304")),
                         "BTN_SOUTH(A)")
        self.assertEqual(L.mapping_text(L.decode_mapping("abs:1:-1")),
                         "ABS_Y -")
        self.assertEqual(L.mapping_text(L.decode_mapping("keys:-1:35")),
                         "- / KEY_H")
        self.assertEqual(L.mapping_text(None), "-")


class PadsCfgTests(Sandbox):
    def test_gamepad_defaults_golden(self):
        pads = L.PadMap()
        pads.materialize([dev(PAD)])
        self.assertEqual(L.pads_cfg_text(pads.entries()), GOLDEN_GAMEPAD)

    @unittest.skipUnless(DE10_MD.is_file(), "docs/de10/DE10.md not here")
    def test_golden_is_de10_md_example(self):
        block = re.search(r"\n      \[input0\]\n(.*?)\n\n", read(DE10_MD),
                          re.S).group(0)
        lines = [re.sub(r"\s*;.*$", "", l.strip()).strip()
                 for l in block.strip().splitlines()]
        self.assertEqual("\n".join(lines) + "\n", GOLDEN_GAMEPAD)

    def test_ports_deadzones_and_removed_devices(self):
        pads = L.PadMap()
        pads.config["a"] = {"ButtonA": L.decode_mapping("key:30")}
        pads.config["gone"] = {}
        pads.config["b"] = {"StickX": L.decode_mapping("keys:33:35")}
        pads.ports["b"] = 2
        pads.deadzones["b"] = 20
        text = L.pads_cfg_text(pads.entries())
        cfg = configparser.ConfigParser(interpolation=None, delimiters=("=",))
        cfg.optionxform = str
        cfg.read_string(text)
        self.assertEqual(cfg.sections(), ["input0", "input1"])
        self.assertEqual(cfg.get("input1", "DeviceId"), "b")
        self.assertEqual(cfg.get("input1", "Port"), "2")
        self.assertEqual(cfg.get("input1", "Deadzone"), "20")
        self.assertEqual(cfg.get("input1", "StickX"), "keys:33:35")
        self.assertEqual(cfg.get("input1", "ButtonA"), "")
        self.assertEqual(L.pads_cfg_text([]), "")

    def test_pads_count(self):
        e = [("a", 0, 12, {}), ("b", 2, 12, {})]
        self.assertEqual(L.pads_count("auto", e), 3)
        self.assertEqual(L.pads_count("auto", []), 1)
        self.assertEqual(L.pads_count("2", e), 2)
        self.assertEqual(L.pads_count("bogus", [("a", 1, 12, {})]), 2)

    def test_store_round_trip(self):
        store = L.open_store()
        g = L.global_view(store)
        L.PADS.config[PAD] = L.default_mappings("gamepad")
        L.PADS.config[PAD]["ButtonL"] = L.decode_mapping("key:310")
        L.PADS.ports[PAD] = 1
        L.PADS.deadzones[PAD] = 8
        L.PADS.config["cleared"] = {}
        self.assertTrue(L.save_input_config(g, []))
        L.PADS.clear()
        L.load_input_config(L.global_view(L.open_store()))
        self.assertEqual(L.PADS.port(PAD), 1)
        self.assertEqual(L.PADS.deadzone(PAD), 8)
        self.assertEqual(L.encode_mapping(L.PADS.config[PAD]["ButtonL"]),
                         "key:310")
        self.assertEqual(L.PADS.config["cleared"], {})
        self.assertEqual(L.PADS.effective(dev("cleared")), {})

    def test_screenshot_target(self):
        """Beside Exit Emulator, off unless mapped; a store from before it
        loads as it was."""
        self.assertEqual(L.TARGET_KEYS[-2:], ["ButtonExit",
                                              "ButtonScreenshot"])
        for kind in ("gamepad", "keyboard"):
            self.assertNotIn("ButtonScreenshot", L.default_mappings(kind))
        old = "\n".join(l for l in GOLDEN_GAMEPAD.splitlines()
                        if not l.startswith("ButtonScreenshot")
                        and not l.endswith("="))
        cfg = configparser.ConfigParser(interpolation=None, delimiters=("=",))
        cfg.optionxform = str
        cfg.read_string(old)
        pads = L.PadMap()
        L.load_input_config(cfg, pads)
        self.assertEqual(L.pads_cfg_text(pads.entries()), GOLDEN_GAMEPAD)
        pads.config[PAD]["ButtonScreenshot"] = L.decode_mapping("key:314")
        L.store_input_config(cfg, pads)
        pads = L.PadMap()
        L.load_input_config(cfg, pads)
        self.assertEqual(L.pads_cfg_text(pads.entries()),
                         GOLDEN_GAMEPAD.replace("ButtonScreenshot =",
                                                "ButtonScreenshot = key:314"))

    def test_bad_port_and_deadzone_fall_back(self):
        g = L.global_view(L.open_store())
        g.add_section("input0")
        g.set("input0", "DeviceId", "x")
        g.set("input0", "Port", "7")
        g.set("input0", "Deadzone", "zz")
        L.load_input_config(g)
        self.assertEqual(L.PADS.port("x"), 0)
        self.assertEqual(L.PADS.deadzone("x"), L.DEFAULT_DEADZONE)

    def test_defaults_per_kind(self):
        self.assertEqual(L.PADS.effective(dev("m", "mouse")), {})
        kb = L.PADS.effective(dev("k", "keyboard"))
        self.assertEqual(kb["StickY"]["kind"], "keypair")
        self.assertIn("ButtonExit", kb)
        # materialize leaves configured devices alone
        L.PADS.config["g"] = {"ButtonA": L.decode_mapping("key:1")}
        L.PADS.materialize([dev("g"), dev("k", "keyboard")])
        self.assertEqual(list(L.PADS.config["g"]), ["ButtonA"])
        self.assertIn("k", L.PADS.config)

    def test_device_kind(self):
        bits = bytearray(96)

        def setbit(b):
            bits[b // 8] |= 1 << (b % 8)
        setbit(0x130)
        self.assertEqual(L.device_kind(True, False, bytes(bits)), "gamepad")
        self.assertEqual(L.device_kind(False, True, b""), "mouse")
        kb = bytearray(96)
        kb[30 // 8] |= 1 << (30 % 8)
        self.assertEqual(L.device_kind(False, False, bytes(kb)), "keyboard")
        self.assertEqual(L.device_kind(False, False, b""), "other")


class DeviceIdTests(unittest.TestCase):
    def test_duplicates_get_their_event_node(self):
        ids = L.dedup_device_ids([
            ("/dev/input/event2", "0003:045e:028e:0110"),
            ("/dev/input/event3", "0003:054c:09cc:8111:aa:bb"),
            ("/dev/input/event5", "0003:045e:028e:0110"),
            ("/dev/input/event11", "0003:045e:028e:0110"),
        ])
        self.assertEqual(ids, [
            "0003:045e:028e:0110",
            "0003:054c:09cc:8111:aa:bb",
            "0003:045e:028e:0110#event5",
            "0003:045e:028e:0110#event11",
        ])

    def test_event_order(self):
        paths = ["/dev/input/event10", "/dev/input/event2",
                 "/dev/input/event1"]
        self.assertEqual(sorted(paths, key=L.event_index),
                         ["/dev/input/event1", "/dev/input/event2",
                          "/dev/input/event10"])

    def test_id_format(self):
        # EVIOCGID as "%04x:%04x:%04x:%04x", then ":" + uniq
        self.assertEqual("%04x:%04x:%04x:%04x" % (3, 0x45e, 0x28e, 0x110),
                         PAD)

    def test_no_devices(self):
        self.assertEqual(L.dedup_device_ids([]), [])


class CaptureTests(unittest.TestCase):
    def fake(self, *answers):
        asked = []
        it = iter(answers)

        def capture(prompt):
            asked.append(prompt)
            return next(it)
        return capture, asked

    def test_axis_keeps_its_sign(self):
        cap, asked = self.fake({"kind": "abs", "code": 1, "dir": -1,
                                "min": -32768, "max": 32767})
        m = L.axis_capture("StickY", cap)
        self.assertEqual(asked, ["Move Up"])
        self.assertEqual(L.encode_mapping(m), "abs:1:-1:-32768:32767")

    def test_key_pair_positive_first(self):
        cap, asked = self.fake(L.decode_mapping("key:35"),
                               L.decode_mapping("key:33"))
        self.assertEqual(L.encode_mapping(L.axis_capture("StickX", cap)),
                         "keys:33:35")
        self.assertEqual(asked, ["Move Right", "Move Left"])

    def test_key_pair_without_negative(self):
        cap, _ = self.fake(L.decode_mapping("key:20"), None)
        self.assertEqual(L.encode_mapping(L.axis_capture("CStickY", cap)),
                         "keys:-1:20")

    def test_timeout(self):
        cap, _ = self.fake(None)
        self.assertIsNone(L.axis_capture("StickX", cap))

    def detector(self):
        d = dev(PAD)
        d.abs_codes = ()
        det = L.InputDetector(-1, d)
        det.abs_info = {2: (0, 0, 255)}
        det.abs_base = {2: 0}
        return det

    def test_axis_before_the_key_of_the_same_pull(self):
        # the key first, the axis past its noise a little later
        det = self.detector()
        self.assertIsNone(det.feed([(L.EV_KEY, 0x138, 1),
                                    (L.EV_ABS, 2, 10)], 1.0))
        self.assertIsNone(det.feed([], 1.1))
        m = det.feed([(L.EV_ABS, 2, 90)], 1.2)
        self.assertEqual(L.encode_mapping(m), "abs:2:1:0:255")
        # both in one read
        m = self.detector().feed([(L.EV_KEY, 0x138, 1),
                                  (L.EV_ABS, 2, 200)], 1.0)
        self.assertEqual(m["kind"], "abs")

    def test_key_alone(self):
        det = self.detector()
        self.assertIsNone(det.feed([], 1.0))
        self.assertIsNone(det.feed([(L.EV_KEY, 0x130, 1)], 1.0))
        # released, another one: the first counts
        self.assertIsNone(det.feed([(L.EV_KEY, 0x130, 0),
                                    (L.EV_KEY, 0x131, 1)], 1.2))
        m = det.feed([], 1.0 + L.CAPTURE_AXIS_WAIT)
        self.assertEqual(L.encode_mapping(m), "key:304")


class PadStateTests(unittest.TestCase):
    def state(self, mappings):
        d = dev(PAD)
        return L.PadState(d, -1, mappings)

    def test_hat_buttons_and_axes(self):
        st = self.state(L.default_mappings("gamepad"))
        st.absrange.update({17: (-1, 1), 1: (-32768, 32767), 2: (0, 255)})
        st.feed(L.EV_ABS, 17, -1)
        self.assertIn("DpadUp", st.buttons)
        st.feed(L.EV_ABS, 17, 0)
        self.assertNotIn("DpadUp", st.buttons)
        st.feed(L.EV_KEY, 0x130, 1)
        self.assertIn("ButtonA", st.buttons)
        st.feed(L.EV_ABS, 1, -32768)  # stick pushed up
        self.assertEqual(st.analog["StickY"], 127)
        st.feed(L.EV_ABS, 2, 255)
        self.assertEqual(st.trig["TriggerL"], 255)

    def test_key_pair(self):
        st = self.state({"StickX": L.decode_mapping("keys:33:35")})
        st.feed(L.EV_KEY, 35, 1)
        self.assertEqual(st.analog["StickX"], 127)
        st.feed(L.EV_KEY, 33, 1)
        self.assertEqual(st.analog["StickX"], 0)
        st.feed(L.EV_KEY, 35, 0)
        self.assertEqual(st.analog["StickX"], -127)


class NavFallbackTests(unittest.TestCase):
    def nav(self, kind, mappings):
        d = L.Device("/dev/input/event0", "pad", PAD, kind)
        st = L.nav_state(d, -1, mappings)
        st.absrange.update({16: (-1, 1), 17: (-1, 1)})
        return st

    def test_dpad_buttons_and_first_button(self):
        # BTN_DPAD_* instead of a hat; the default map's BTN_SOUTH stays A
        st = self.nav("gamepad", L.default_mappings("gamepad"))
        st.feed(L.EV_KEY, 0x221, 1)
        self.assertIn("DpadDown", st.buttons)
        st.feed(L.EV_KEY, 0x221, 0)
        self.assertNotIn("DpadDown", st.buttons)
        st.feed(L.EV_KEY, 0x130, 1)
        self.assertIn("ButtonA", st.buttons)

    def test_directinput_pad(self):
        # BTN_TRIGGER .. and a hat, nothing of the default map but the hat
        st = self.nav("gamepad", L.default_mappings("gamepad"))
        st.feed(L.EV_KEY, 0x120, 1)
        self.assertIn("ButtonA", st.buttons)
        st.feed(L.EV_KEY, 0x120, 0)
        st.feed(L.EV_KEY, 0x121, 1)
        self.assertIn("ButtonA", st.buttons)

    def test_hat_when_the_map_has_none(self):
        st = self.nav("gamepad", {"ButtonA": L._key(0x131)})
        st.feed(L.EV_ABS, 16, 1)
        self.assertIn("DpadRight", st.buttons)

    def test_codes_the_map_uses_are_left_alone(self):
        m = {"ButtonB": L._key(0x120), "DpadUp": L._key(0x220),
             "StickX": L._abs(16, 1)}
        keys, axes = L.nav_fallbacks(m)
        self.assertNotIn(0x120, [c for c, _ in keys])
        self.assertNotIn(0x220, [c for c, _ in keys])
        self.assertIn(0x121, [c for c, _ in keys])
        self.assertEqual([t for t, _ in axes], ["DpadUp", "DpadDown"])
        st = self.nav("gamepad", m)
        st.feed(L.EV_KEY, 0x120, 1)
        self.assertNotIn("ButtonA", st.buttons)

    def test_not_on_other_kinds(self):
        st = self.nav("keyboard", L.default_mappings("keyboard"))
        st.feed(L.EV_KEY, 0x220, 1)
        st.feed(L.EV_KEY, 0x120, 1)
        self.assertEqual(st.buttons, set())


if __name__ == "__main__":
    unittest.main()
