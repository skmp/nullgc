"""make-dist.sh's CHANGELOG.md rule: a release needs its own section first; its
mem_wc.ko rule: built from the tree's sources. In a copy of the script's tree; the checks come before anything is built."""

import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
RULE = "CHANGELOG.md"


class ChangelogRule(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self._tmp.cleanup)
        self.root = Path(self._tmp.name)
        (self.root / "mister").mkdir()
        shutil.copy(str(ROOT / "mister" / "make-dist.sh"),
                    str(self.root / "mister"))
        for f in ("LICENSE", "NOTICE", "tools/iplfont/LICENSE.DejaVu",
                  "tools/iplfont/LICENSE.NotoSansJP", "c.rbf"):
            p = self.root / f
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_text("x")
        # a toolchain that is there
        tc = self.root / "toolchains" / \
            "gcc-arm-10.2-2020.11-x86_64-arm-none-linux-gnueabihf" / "bin"
        tc.mkdir(parents=True)
        gcc = tc / "arm-none-linux-gnueabihf-gcc"
        gcc.write_text("#!/bin/sh\n")
        gcc.chmod(0o755)

    def out(self, text, ko=""):
        if text is not None:
            (self.root / "mister" / "CHANGELOG.md").write_text(text)
        env = dict(os.environ, HOME=str(self.root),
                   RBF=str(self.root / "c.rbf"), MEM_WC_KO=str(ko),
                   GIT_CEILING_DIRECTORIES=str(self.root.parent))
        p = subprocess.run(["bash", str(self.root / "mister" /
                                        "make-dist.sh"),
                            "--dry-run", "9-pre2"], env=env,
                           stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT)
        # never a git checkout here: past the rule that is what stops it
        self.assertNotEqual(p.returncode, 0)
        return p.stdout.decode()

    def test_refused(self):
        for text in (None, "", "# Changes\n\n## r9-pre1\n\n- a\n",
                     "## r9-pre1\n\n- a\n\n## r9-pre2\n\n- b\n",
                     "# Changes\n\n## r9-pre2\n\n## r9-pre1\n\n- a\n"):
            self.assertIn(RULE, self.out(text), repr(text))

    def test_taken(self):
        out = self.out("# Changes\n\n## r9-pre2\n\n- b\n\n## r9-pre1\n\n- a\n")
        self.assertNotIn(RULE, out)
        self.assertIn("not a git checkout", out)

    def test_mem_wc_of_this_tree(self):
        d = self.root / "mister" / "mem_wc"
        d.mkdir()
        (d / "mem_wc.c").write_text("c")
        (d / "mem_wc_abi.h").write_text("h")
        want = hashlib.sha256(b"ch").hexdigest()[:16]
        ko = self.root / "m.ko"
        log = "## r9-pre2\n\n- b\n"
        for build, taken in ((want, True), ("0" * 16, False)):
            ko.write_bytes(b"vermagic=6.18.38-MiSTer SMP \0parm=abi:x\0"
                           b"build=" + build.encode() + b"\0")
            out = self.out(log, ko)
            self.assertEqual("built from other sources" in out, not taken)
            self.assertEqual("not a git checkout" in out, taken)


if __name__ == "__main__":
    unittest.main()
