#!/usr/bin/env python3
"""vertex kernels out of an aot file on ARM , w/ --aot off and on (docs/dynarec/AOT-FILE.md 1.5) : the config's types are there before the
first draw , none of the cpu's code runs w/ off ; without a file that fits they are made while it runs and printed as the config's lines ;
a damaged one stops
  aot_vert.py builder nullGC_headless [emulator ..] -- x.dol fields
tests/aot_cfg/x.cfg has its vertex lines"""
import sys, os, re, shutil, subprocess, tempfile

k = sys.argv.index('--')
BLD, EXE, EMU = sys.argv[1], sys.argv[2], sys.argv[3:k]
DOL, N = sys.argv[k + 1:k + 3]
CFG = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'aot_cfg', os.path.basename(DOL)[:-4] + '.cfg')
with open(CFG) as f:
    LINES = [l.strip() for l in f if l.startswith('vertex ')]


def call(a):
    r = subprocess.run(a, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, universal_newlines=True, errors='replace')
    return r.returncode, r.stdout


def check(ok, what, out=''):
    print('%s : %s' % (what, 'ok' if ok else 'BAD'))
    if not ok:
        print(out[-4000:])
        sys.exit(1)


with tempfile.TemporaryDirectory(prefix='ngc_aot_vert_') as d:
    cache = os.path.join(d, 'aotcache')
    os.mkdir(cache)
    dol = os.path.join(d, os.path.basename(DOL))
    shutil.copy(DOL, dol)

    def run(*o):
        rc, t = call(EMU + [EXE, '--cpu', 'jit', '--fp', 'fast', '--gx-sync', 'relaxed', '--gx-wait', '--gx-backend', 'clipper', '--clipper-io', 'tape:/dev/null', '--gx-prims', 'strips', '--rtc', '0', '--frames', N] + list(o) + [dol])
        m = re.search(r'gx: vertex kernels : \d+ types , (\d+) of the file \((\d+) drawn\) , (\d+) made .* (\d+) through them \((\d+) through the file\'s\)', t)
        return rc, t, tuple(int(x) for x in m.groups()) if m else (0,) * 5, [l for l in t.split('\n') if l.startswith('vertex ')]
    rc, t, n, l = run()
    check(rc == 0 and n[0] == 0 and 'aot: off : no file for dol w/ vertex kernels fits' in t and sorted(l) == sorted(LINES), 'no file , the types as lines', t)
    rc, t = call(([] if BLD != EXE else EMU) + [BLD, '--aot-build', cache, '--aot-config', CFG, dol])
    check(rc == 0, 'the file', t)
    p = os.path.join(cache, os.listdir(cache)[0])
    rc, t, n, l = run()
    check(rc == 0 and n[0] == len(LINES) == n[1] and n[2] == 0 and n[3] == n[4] > 0 and not l and "the cpu's code in the file isn't used" in t and 'guest cycles in the aot' not in t and p in t, 'off , its kernels', t)
    rc, t, n, l = run('--aot', 'on')
    check(rc == 0 and n[0] == len(LINES) and n[2] == 0 and n[4] > 0 and not l and 'guest cycles in the aot' in t, 'on , both', t)
    rc, t, n, l = run('--aot-kernels', 'off')
    check(rc == 0 and n[0] == 0 and len(l) == len(LINES) and 'aot:' not in t, '--aot-kernels off', t)
    rc, t, n, l = run('--gx-kernels', 'off')
    check(rc == 0 and n == (0,) * 5 and 'aot:' not in t, '--gx-kernels off', t)
    # another config beside it : a line , no stop
    conf = os.path.join(d, 'aotconfig')
    os.mkdir(conf)
    cfg = os.path.join(conf, os.path.basename(p)[:20] + '.cfg')
    with open(cfg, 'w') as f:
        f.write('junk\n')
    rc, t, n, l = run()
    check(rc == 0 and n[0] == 0 and 'another config' in t and len(l) == len(LINES), 'another config', t)
    os.remove(cfg)
    with open(p, 'rb') as f:
        b = f.read()
    o = b.rindex(b'XKRN')
    with open(p, 'wb') as f:
        f.write(b[:o + 300] + bytes([b[o + 300] ^ 1]) + b[o + 301:])
    for m in ('off', 'on'):
        rc, t, n, l = run('--aot', m)
        check(rc == 3 and 'damaged : section VERT' in t and 'cpu init' not in t, 'damaged , --aot ' + m, t)
