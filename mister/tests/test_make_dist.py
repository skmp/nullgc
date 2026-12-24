"""make-dist.sh's CHANGELOG.md rule: a release needs its own section first.
In a copy of the script's tree; the checks come before anything is built."""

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

    def out(self, text):
        if text is not None:
            (self.root / "mister" / "CHANGELOG.md").write_text(text)
        env = dict(os.environ, HOME=str(self.root),
                   RBF=str(self.root / "c.rbf"), MEM_WC_KO="",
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


if __name__ == "__main__":
    unittest.main()
