#!/usr/bin/env python3
"""nbench (or a program that prints as it does) on ARM by the jit and by its aot file : each test's time by the host's clock , what the
guest prints has to be the same to the last digit (its clock is the guest's cycles)
  aot_bench.py [options] nullGC_headless [emulator ..] -- nbench-gc.dol [nbenchf-gc.dol ..]
  --build X   makes the files : a pc's nullGC_headless of the same sources (default : the one that runs)
  --files D   they are there , in D
  --rounds N  jit and aot by turns , the middle one counts (1)
  --cycles N  only so many of the guest's cycles , for an emulator (its times say nothing)
  --most X    exit 1 if a program takes more than X of the jit's time
a program ends w/ a line @END , its tests w/ @T n seconds , in front of it the test's name and what it got"""
import sys, os, re, subprocess, tempfile, time, statistics

a = sys.argv[1:]
opt = {'--build': None, '--files': None, '--rounds': '1', '--cycles': None, '--most': None}
while a and a[0] in opt:
    opt[a[0]] = a[1]
    a = a[2:]
if '--' not in a or a.index('--') == 0 or a[-1] == '--':
    sys.exit(__doc__)
k = a.index('--')
EXE, EMU, DOLS = a[0], a[1:k], a[k + 1:]
RUN = ['--cpu', 'jit', '--fp', 'fast', '--smc', 'flush', '--gx-backend', 'null'] + (['--max-cycles', opt['--cycles']] if opt['--cycles'] else [])


# a run -> what the guest printed , {test : seconds} , all of it , was it right
def run(args):
    p = subprocess.Popen(EMU + [EXE] + RUN + args, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, bufsize=0)
    out, said, t, name, last, first, b, end = [], [], {}, None, None, time.monotonic(), b'', False
    while not end:
        d = os.read(p.stdout.fileno(), 65536)
        now = time.monotonic()
        if not d:
            break
        *ls, b = (b + d).split(b'\n')
        for s in (x.decode('latin-1') for x in ls):
            out.append(s)
            m = re.match(r'([A-Z][A-Z /.]+?) *: +([\d.e+]+)  :', s)
            if m or s.startswith('@'):
                said.append(s)
            if m:
                name = m.group(1)
            if s.startswith('@T'):
                if last and name:
                    t[name] = now - last
                last = now
            end = end or s.startswith('@END')
    all = time.monotonic() - first
    if end:
        p.kill()
    p.stdout.close()
    rc = p.wait()
    ok = end or (opt['--cycles'] and not rc and said)
    if not ok:
        print('\n'.join(out[-40:]) + '\nexit %d' % rc)
    return said, t, all, ok


bad = 0
for dol in DOLS:
    n = os.path.basename(dol)
    with tempfile.TemporaryDirectory(prefix='ngc_aot_bench_') as d:
        if not opt['--files']:
            r = subprocess.run((EMU if not opt['--build'] else []) + [opt['--build'] or EXE, '--aot-build', d, dol], stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, universal_newlines=True, errors='replace')
            if r.returncode:
                print('%s : no file , exit %d\n%s' % (n, r.returncode, r.stdout[-3000:]))
                bad += 1
                continue
        how = {'jit': [], 'aot': ['--aot', 'on', '--aot-cache', opt['--files'] or d]}
        got = {h: [] for h in how}
        for i in range(int(opt['--rounds'])):
            for h in how:
                got[h].append(run(how[h] + [dol]))
        if not all(x[3] for h in how for x in got[h]):
            print('%s : a run failed' % n)
            bad += 1
            continue
        ref = got['jit'][0][0]
        for h in how:
            for x in got[h]:
                if x[0] != ref:
                    print('%s %s : BAD , the guest says %s' % (n, h, next((y for y, z in zip(x[0], ref) if y != z), 'more or less')))
                    bad += 1
        mid = lambda h, f: statistics.median(f(x) for x in got[h])
        print('%-20s %9s %9s' % (n, 'jit s', 'aot s'))
        for q in got['jit'][0][1]:
            j, t = mid('jit', lambda x: x[1][q]), mid('aot', lambda x: x[1].get(q, 0))
            print('  %-18s %9.2f %9.2f  x%.2f' % (q, j, t, j / t if t else 0))
        j, t = mid('jit', lambda x: x[2]), mid('aot', lambda x: x[2])
        print('  %-18s %9.2f %9.2f  x%.2f' % ('all', j, t, j / t))
        if opt['--most'] and t > float(opt['--most']) * j:
            print('%s : slower than %s of the jit' % (n, opt['--most']))
            bad += 1
sys.exit(1 if bad else 0)
