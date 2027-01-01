#!/usr/bin/env python3
"""dols on ARM by the interpreter , the jit and their aot file , every field's --frame-crc : the jit w/ --fp exact has the
interpreter's , the aot file (--fp fast , its default) has the jit's w/ --fp fast (not always the interpreter's : fast isn't
the hw's bits) . --gx-wait : relaxed gx sync's code , but nothing that depends on how fast the host is . the file's code is
checked in memory too (--aot-check)
  aot_run2.py [--with 'options'] builder nullGC_headless [emulator ..] -- x.dol fields [x.dol fields ..]
--with : for the builder , the jit and the aot run (other code than the default's : --gx-sync strict)
tests/aot_cfg/x.cfg , if there is one : the config the file is made w/
builder : makes the files (a pc's nullGC_headless of the same sources , or the same one)"""
import sys, os, re, subprocess, tempfile

WITH = []
if sys.argv[1] == '--with':
    WITH = sys.argv[2].split()
    del sys.argv[1:3]
k = sys.argv.index('--')
BLD, EXE, EMU = sys.argv[1], sys.argv[2], sys.argv[3:k]
DOLS = list(zip(sys.argv[k + 1::2], sys.argv[k + 2::2]))
RUN = ['--gx-sync', 'relaxed', '--gx-wait', '--gx-sw-threads', '1', '--rtc', '0', '--halt-on-invalid', '--xf-exact', '--frame-crc']


def call(a):
    r = subprocess.run(a, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, universal_newlines=True, errors='replace')
    return r.returncode, r.stdout


bad = 0
for dol, n in DOLS:
    name = os.path.basename(dol)
    cfg = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'aot_cfg', name[:-4] + '.cfg')
    with tempfile.TemporaryDirectory(prefix='ngc_aot_run2_') as d:
        rc, out = call(([] if BLD != EXE else EMU) + [BLD, '--aot-build', d] + WITH + (['--aot-config', cfg] if os.path.exists(cfg) else []) + [dol])
        if rc:
            print('%s : no file , exit %d\n%s' % (name, rc, out[-3000:]))
            bad += 1
            continue
        fast = ['--cpu', 'jit', '--fp', 'fast']
        for how, a in (('interp', ['--cpu', 'interp']), ('jit exact', ['--cpu', 'jit', '--fp', 'exact']), ('jit fast', fast),
                       ('aot', fast + ['--aot', 'on', '--aot-cache', d, '--aot-check'])):
            rc, out = call(EMU + [EXE] + a + RUN + (WITH if a[1] == 'jit' else []) + ['--frames', n, dol])
            crc = re.findall(r'^vi: field \d+ crc \w+', out, re.M)
            if how in ('interp', 'jit fast'):
                ref = crc
            ok = not rc and len(crc) == int(n) and crc == ref and 'not implemented' not in out
            part = re.search(r'guest cycles in the aot \d+ \(([\d.]+) %\)', out)
            if how == 'aot':
                ok = ok and part and float(part.group(1)) > 0 and 'checked in memory' in out
            first = next((x for x, y in zip(crc, ref) if x != y), '')
            print('%s %s : %s , %d fields , exit %d %s%s' % (name, how, 'ok' if ok else 'BAD', len(crc), rc, first, ' , %s %% in the aot' % part.group(1) if part else ''))
            if not ok:
                print(out[-3000:])
                bad += 1
sys.exit(1 if bad else 0)
