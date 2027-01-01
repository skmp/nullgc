"""test_aot_build.py's other side: the launcher's own ui() on a terminal, its
paths from a json file; each screen as text to stdout's fifo, what it returns
to a file."""

import curses
import json
import os
import signal
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from launcher import L  # noqa: E402


class Screen:
    """The curses window; refresh() writes what is on it to a file."""

    def __init__(self, scr, path):
        self._scr, self._path = scr, path

    def __getattr__(self, name):
        return getattr(self._scr, name)

    def refresh(self):
        self._scr.refresh()
        h, w = self._scr.getmaxyx()
        rows = [self._scr.instr(y, 0, w - 1).decode("latin-1").rstrip()
                for y in range(h)]
        with open(self._path + ".new", "w") as f:
            f.write("\n".join(rows))
        os.replace(self._path + ".new", self._path)


def main():
    with open(sys.argv[1]) as f:
        cfg = json.load(f)
    for name, value in cfg["paths"].items():
        setattr(L, name, value)
    L.aot_busy = lambda: cfg.get("busy")
    if "space" in cfg:
        L.free_space = lambda d: cfg["space"]
    signal.signal(signal.SIGTERM, L.on_signal)
    try:
        res = curses.wrapper(lambda s: L.ui(Screen(s, cfg["screen"])))
        out = {"picked": res[1] if res else None}
    except SystemExit as e:
        L.stop_child()
        out = {"exit": e.code}
    with open(cfg["out"], "w") as f:
        json.dump(out, f)


main()
