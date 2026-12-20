"""MiSTer has Python 3.9: the launcher and its tests must parse as 3.9."""

import ast
import os
from pathlib import Path
import stat
import unittest

from launcher import SCRIPT

NEWER = ("removeprefix", "removesuffix", "zip(strict", "tomllib",
         "ExceptionGroup", "except*")


def sources():
    yield SCRIPT
    for p in sorted(Path(__file__).resolve().parent.glob("*.py")):
        yield p


class Py39Tests(unittest.TestCase):
    def test_parses_as_39(self):
        for p in sources():
            ast.parse(p.read_text(), str(p), feature_version=(3, 9))

    def test_no_newer_calls(self):
        for p in sources():
            text = p.read_text()
            for word in NEWER:
                if p.name == "test_py39.py":
                    continue
                self.assertNotIn(word, text, "%s: %s" % (p.name, word))

    def test_script_is_executable_python(self):
        self.assertTrue(SCRIPT.read_text().startswith("#!/usr/bin/env "
                                                      "python3\n"))
        self.assertTrue(os.stat(str(SCRIPT)).st_mode & stat.S_IXUSR)


if __name__ == "__main__":
    unittest.main()
