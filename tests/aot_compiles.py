#!/usr/bin/env python3
"""nullGC --analyze has to compile all of each program : exit code 0 , nothing refused (docs/dynarec/AOT.md)
  aot_compiles.py [--each] nullGC_headless program ..
a program is a dol or a disc image . --each : again w/ each pass left out
ctest has the ones in the repository (cli_aot_compiles) , others by cmake's NGC_AOT_PROGRAMS or by hand"""
import sys, os, re, subprocess, tempfile, time
from concurrent.futures import ThreadPoolExecutor
from aot_run import PASSES


def one(exe, prog, t, n, no):
    out = os.path.join(t, '%d.nir' % n)
    a = [exe, '--analyze', out, '--aot-nojit'] + ([prog] if prog.lower().endswith('.dol') else ['--disc', prog])
    if no:
        with open(out + '.cfg', 'w') as f:
            f.write('nopass %s\n' % no)
        a += ['--aot-config', out + '.cfg']
    t0 = time.time()
    r = subprocess.run(a, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, universal_newlines=True, errors='replace')
    k = re.search(r'^aot:   both +functions (\d+)', r.stdout, re.M)
    lim = re.search(r'^aot:   skipped +(\d+)$', r.stdout, re.M)
    ref = [l[7:] for l in r.stdout.split('\n') if l.startswith('aot:   refused ')]
    ok = r.returncode == 0 and k and lim and not ref and os.path.exists(out)
    for e in ('', '.sum', '.cost', '.cfg'):
        if os.path.exists(out + e):
            os.remove(out + e)
    say = '%s%s : ' % (os.path.basename(prog), ' , nopass ' + no if no else '')
    if ok:
        return True, say + '%s functions , %s known limits , %.0f s' % (k.group(1), lim.group(1), time.time() - t0)
    return False, say + 'exit code %d\n%s' % (r.returncode, '\n'.join(ref[:40]) or r.stdout[-1500:])


def main():
    each = '--each' in sys.argv
    a = [x for x in sys.argv[1:] if x != '--each']
    if len(a) < 2:
        print(__doc__)
        return 2
    bad = 0
    with tempfile.TemporaryDirectory() as t, ThreadPoolExecutor(int(os.environ.get('NGC_AOT_JOBS', 2))) as x:
        todo = [(p, no) for p in a[1:] for no in ([None] + PASSES if each else [None])]
        for ok, say in x.map(lambda j: one(a[0], j[1][0], t, j[0], j[1][1]), enumerate(todo)):
            print(say, flush=True)
            bad += not ok
    print('%d of %d not compiled' % (bad, len(todo)))
    return bad != 0


if __name__ == '__main__':
    sys.exit(main())
