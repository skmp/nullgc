"""Loads Scripts/nullGC.sh as a module (after DreamSTer tests/: its runpy
pattern, but a module object, so the tests can patch what main() calls) and
a sandbox that points every path constant into a temp dir."""

import importlib.machinery
import importlib.util
import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest import mock

sys.dont_write_bytecode = True

SCRIPT = Path(__file__).resolve().parents[1] / "Scripts" / "nullGC.sh"
NAME = "nullgc_launcher"


def load():
    mod = sys.modules.get(NAME)
    if mod is None:
        loader = importlib.machinery.SourceFileLoader(NAME, str(SCRIPT))
        spec = importlib.util.spec_from_loader(NAME, loader)
        mod = importlib.util.module_from_spec(spec)
        sys.modules[NAME] = mod
        loader.exec_module(mod)
    return mod


L = load()

PAYLOAD = ("nullGC_headless", "clipper.rbf", "clipper-load")

# a MiSTer like memory map: linux below 0x20000000, the cores' range free
IOMEM_MISTER = """\
00000000-1fffffff : System RAM
  00008000-00afffff : Kernel code
  00c00000-00d1ac0f : Kernel data
ff200000-ff3fffff : ff200000.bridge
ffc02000-ffc0201f : serial
"""


class Sandbox(unittest.TestCase):
    """Every path of the launcher in a temp dir; the module's state reset."""

    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.root = Path(self._tmp.name)
        r = self.root
        self.fat = r / "media" / "fat"
        paths = {
            "SYSTEM_DIR": str(self.fat / "games" / "GameCube"),
            "USB_GAME_DIR_GLOB": str(r / "media" / "usb*" / "games" /
                                     "GameCube"),
            "UPTIME_PATH": str(r / "proc" / "uptime"),
            "STORE_PATH": str(self.fat / "config" / "nullGC.CFG"),
            "SAVES_DIR": str(self.fat / "saves" / "nullGC"),
            "SHOT_DIR": str(self.fat / "screenshots" / "GameCube"),
            "TMP_DIR": str(r / "tmp" / "nullGC"),
            "CORENAME_PATH": str(r / "tmp" / "CORENAME"),
            "NULLGC_DIR": str(self.fat / "nullGC"),
            "MISTER_BIN": str(self.fat / "MiSTer"),
            "MENU_RBF": str(self.fat / "menu.rbf"),
            "INPUT_GLOB": str(r / "dev" / "input" / "event*"),
            "IOMEM_PATH": str(r / "proc" / "iomem"),
            "CPUFREQ_DIR": str(r / "cpufreq"),
            "CPUFREQ_BOOST": str(r / "cpufreq" / "boost"),
            "MEM_WC_SYS": str(r / "sys" / "module" / "mem_wc"),
        }
        self.paths = paths
        p = mock.patch.multiple(L, **paths)
        p.start()
        self.addCleanup(p.stop)
        (r / "tmp").mkdir()
        (r / "proc").mkdir()
        L.PADS.clear()
        L.MISTER.update(pid=None, exe=None)
        L.CHILD[0] = None
        self.addCleanup(L.PADS.clear)

    def tearDown(self):
        self._tmp.cleanup()

    def payload(self, mhz="75\n", iomem=IOMEM_MISTER, skip=()):
        """The release under the fake /media/fat, the fake /proc/iomem."""
        d = self.fat / "nullGC"
        d.mkdir(parents=True, exist_ok=True)
        for name in PAYLOAD:
            if name not in skip:
                (d / name).write_text("x")
        if "clipper.mhz" not in skip:
            (d / "clipper.mhz").write_text(mhz)
        for f in ("menu.rbf", "MiSTer"):
            if f not in skip:
                (self.fat / f).write_text("x")
        if iomem is not None:
            (self.root / "proc" / "iomem").write_text(iomem)


def read(path):
    with open(str(path)) as f:
        return f.read()


def exists(path):
    return os.path.exists(str(path))
