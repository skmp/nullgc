#!/usr/bin/env python3
"""the MiSTer's build of an aot file is the pc's , byte for byte but for the time in it (docs/dynarec/AOT-FILE.md 8.1)
  aot_same.py pc's_nullGC_headless ARM's_nullGC_headless [emulator ..] -- x.dol [option ..]
tests/aot_cfg/x.cfg , if there is one : the config"""
import sys, os, re, subprocess, tempfile

k = sys.argv.index('--')
DOL, OPT = sys.argv[k + 1], sys.argv[k + 2:]
cfg = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'aot_cfg', os.path.basename(DOL)[:-4] + '.cfg')
got = []
for exe in (sys.argv[1:2], sys.argv[3:k] + sys.argv[2:3]):
    with tempfile.TemporaryDirectory(prefix='ngc_aot_same_') as d:
        r = subprocess.run(exe + ['--aot-build', d] + (['--aot-config', cfg] if os.path.exists(cfg) else []) + OPT + [DOL],
                           stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, universal_newlines=True, errors='replace')
        if r.returncode:
            print('%s : exit %d\n%s' % (exe, r.returncode, r.stdout[-3000:]))
            sys.exit(1)
        n = os.listdir(d)[0]
        with open(os.path.join(d, n), 'rb') as f:
            got.append((n, re.sub(rb'\nbuilt: [^\n]*', b'', f.read(), count=1)))
if got[0] != got[1]:
    b = [i for i, (x, y) in enumerate(zip(got[0][1], got[1][1])) if x != y]
    print('not the same : %s %d bytes , %s %d bytes , %d differ , the first at %s' % (got[0][0], len(got[0][1]), got[1][0], len(got[1][1]), len(b), b[:1]))
    sys.exit(1)
print('aot_same : %s , %d bytes' % (got[0][0], len(got[0][1])))
