#!/usr/bin/env python3
"""nullGC --analyze end to end on our own dols : two runs give the same bytes , the form of docs/dynarec/AOT.md , --aot-only
gives the same function alone , a config file is read , tools/aot_diff.py says what changed . one it can't compile stops it
  aot_run.py nullGC_headless aot_diff.py x.dol .."""
import sys, os, re, struct, subprocess, tempfile

HEAD = ['callers', 'calls', 'in', 'out', 'live_out', 'saves', 'def', 'keeps', 'frame', 'mem', 'known', 'assumed', 'resume', 'conv', 'regs', 'calls', 'code', 'stats', 'rows']
PASSES = ['consts', 'variants', 'lean', 'branches', 'sums', 'saves', 'join', 'cse', 'dse', 'gp_runs', 'hptr', 'idiom', 'pipe', 'share', 'pairs', 'again', 'hptrs', 'hle', 'inline', 'alloc', 'sink', 'bits', 'copies', 'known', 'fold', 'carry', 'near', 'early', 'unit', 'high', 'peep', 'frame', 'charge', 'unswitch', 'order', 'conv', 'hsaves', 'fconv', 'fctiw', 'ftemp', 'root', 'indexed', 'ahead', 'strides', 'cmpk', 'note', 'fuse', 'kept', 'varargs', 'halves', 'lanes']
SOME = ['inlined', 'table', 'variant', 'check', 'a32', 'native', 'entries', 'nonote']  # not in every one


def check(ok, what):
    if not ok:
        print('failed : ' + what)
        sys.exit(1)


def run(exe, dol, out, *more):
    r = subprocess.run([exe, '--analyze', out, dol] + list(more), stdout=subprocess.PIPE, stderr=subprocess.STDOUT, universal_newlines=True, errors='replace')
    if r.returncode:
        return r.returncode, r.stdout, '', ''
    with open(out, encoding='latin-1') as f, open(out + '.sum', encoding='latin-1') as g:
        return 0, r.stdout, f.read(), g.read()


def functions(t):
    return re.findall(r'^fn @.*?^endfn\n', t, re.S | re.M)


def form(f, whole, d):
    head = re.split(r'^before\n', f, flags=re.M)[0]
    if '\n  skipped ' in head:
        return 0
    w = [l.split()[0] for l in head.split('\n')[1:] if l.startswith('  ')]
    check([x for x in w if x not in SOME] == HEAD, '%s : header %s' % (d, w))
    if whole:
        parts = re.findall(r'^(before|after|final)\nrgn @([0-9A-F]{8}) (.*)$', f, re.M)
        check([p[0] for p in parts] == ['before', 'after', 'final'], d + ' : parts')
        check(all(p[1] == f[4:12] for p in parts) and 'host=a32' in parts[2][2], d + ' : regions')
        final = f[f.index('\nfinal\n'):]
        check(' hr=' in final or ' h_' in final, d + ' : registers')
        # each row's kind , insns , cycles : what the header says in all
        n = {}
        for k, i, c in re.findall(r' ; a9 (\w+) n=(\d+)(?:\+\d+)? c=([\d.]+)', final):
            n[k] = n.get(k, 0) + int(i)
        want = {k: int(i) for k, i in re.findall(r'(\w+) \d+ -> (\d+)  ', re.search(r'^  rows .*$', head, re.M).group(0)) if k not in ('cold', 'disp') and int(i)}
        check(n == want, '%s : rows %s , header %s' % (d, n, want))
    return 1


# 8000 branches are more blocks than the ir has : refused , nothing is written
def refused(exe, t):
    d, o = os.path.join(t, 'r.dol'), os.path.join(t, 'r.nir')
    code = struct.pack('>I', 0x41820004) * 8000 + struct.pack('>I', 0x4E800020)
    h = [0] * 64
    h[0], h[18], h[36], h[56] = 0x100, 0x80003100, len(code), 0x80003100
    with open(d, 'wb') as f:
        f.write(struct.pack('>64I', *h) + code)
    r = subprocess.run([exe, '--analyze', o, d], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, universal_newlines=True)
    say = r'^aot:   refused +80003100\.0  insns 8001 : before: form: '
    check(r.returncode == 3 and re.search(say, r.stdout, re.M) and 'aot: stopped : 1 refused' in r.stdout, 'a refusal : exit code %d\n%s' % (r.returncode, r.stdout))
    check(not os.path.exists(o) and not os.path.exists(o + '.cost'), 'a refusal : code is written')
    with open(o + '.sum') as f:
        s = f.read()
    check('\n  refused  before: form: ' in s and '\n  refused     80003100.0  insns 8001 : before: form: ' in s, 'a refusal : not in the .sum')


def main():
    exe, diff, dols = sys.argv[1], sys.argv[2], sys.argv[3:]
    weigh = os.path.join(os.path.dirname(diff), 'aot_weigh.py')
    with tempfile.TemporaryDirectory() as t:
        refused(exe, t)
        a, b = os.path.join(t, 'a.nir'), os.path.join(t, 'b.nir')
        for d in dols:
            n = os.path.basename(d)
            rc, say, x, s = run(exe, d, a)
            check(rc == 0, '%s : exit code %d\n%s' % (n, rc, say))
            _, _, y, z = run(exe, d, b, '--aot-nojit')
            s_ = re.sub(r'^  jit +regions.*\n', '', s, flags=re.M)
            check(s_ != s and os.path.getsize(b + '.cost') < os.path.getsize(a + '.cost'), n + ' : --aot-nojit')
            check(x == y and s_ == z, n + ' : two runs differ')
            fs, hs = functions(x), functions(s)
            check(fs and len(fs) == len(hs), n + ' : functions')
            check(sum(form(f, True, n) for f in fs) == sum(form(f, False, n) for f in hs) > 0, n + ' : ir')
            for f, h in zip(fs, hs):
                check(re.split(r'^before\n', f, flags=re.M)[0].replace('endfn\n', '') == h.replace('endfn\n', ''), n + ' : the .sum has another header')
            p = s[s.index('\nprogram\n'):]
            # variants are more code , no saving : the program is the functions' before , theirs and the variants' after
            num = lambda k: [int(q) for q in re.findall(r'\d+', re.search(r'^  %s +a32 .*? bytes (\S+(?: -> \d+)?)' % k, p, re.M).group(1))]
            va = [int(q) for f in hs if re.match(r'.* variant=[1-9]', f) for q in re.findall(r'^  a32 .*? bytes \d+ -> (\d+)', f, re.M)]
            check(len(num('variants')) == 1 and num('variants')[0] == sum(va), n + ' : what the variants add')
            check(num('both') == [num('generic')[0], num('generic')[1] + num('variants')[0]], n + ' : the code in all')
            check(p.endswith('endprogram\n') and all(k in p for k in ('  functions ', '  indirect ', '  accesses ', '  generic  a32 ', '  skipped ', '  assumed ')), n + ' : the program')
            r = subprocess.run([sys.executable, '-B', diff, a + '.sum', b + '.sum'], stdout=subprocess.PIPE, universal_newlines=True)
            check(r.returncode == 0 and r.stdout.endswith('the same\n'), n + ' : aot_diff , the same\n' + r.stdout)
            # one alone , the last w/ ir
            f = [f for f in fs if '\nbefore\n' in f][-1]
            pc = f[4:12]
            _, _, y, _ = run(exe, d, b, '--aot-only', pc)
            check(functions(y) == [g for g in fs if g[4:12] == pc], n + ' : --aot-only')
            c = os.path.join(t, 'c.cfg')
            with open(c, 'w') as g:
                g.write('noassume lr_paired\nfn %s name some_name\n' % pc)
            _, _, y, z = run(exe, d, b, '--aot-nojit', '--aot-config', c)
            check('@%s name=some_name ' % pc in y and 'lr_paired' not in z, n + ' : --aot-config')
            r = subprocess.run([sys.executable, '-B', diff, a + '.sum', b + '.sum'], stdout=subprocess.PIPE, universal_newlines=True)
            check(r.returncode == 1 and 'assumed lr_paired' in r.stdout, n + ' : aot_diff , other')
            with open(c, 'w') as g:
                g.write('fn %s nonote\n' % pc)
            rc, x, _, z = run(exe, d, b, '--aot-nojit', '--aot-config', c)
            say = 'nonote      %s : the line does nothing , no loop there would take notes\n' % pc
            check(rc == 0 and 'aot:   ' + say in x and '\n  ' + say in z, n + ' : a nonote line for nothing')
            with open(c, 'w') as g:
                g.write('assume no_such\n')
            check(run(exe, d, b, '--aot-config', c)[0] == 2, n + ' : a bad config is taken')
            check(run(exe, d, b, '--aot-only', '4')[0] == 2, n + ' : --aot-only of nothing is taken')
            for q in (['sibling_private'], ['as_observed', 'sibling_private']) if d == dols[0] else ():
                with open(c, 'w') as g:
                    g.write(''.join('assume %s\n' % x for x in q))
                check(run(exe, d, b, '--aot-nojit', '--aot-config', c)[0] == 0, n + ' : assume ' + ' '.join(q))
            # each pass left out
            for q in PASSES if d == dols[0] else []:
                with open(c, 'w') as g:
                    g.write('nopass %s\n' % q)
                rc, _, y, z = run(exe, d, b, '--aot-config', c)
                check(rc == 0 and '\n  nopass      %s\n' % q in z and re.search(r'^  skipped +(\d+)$', z, re.M).group(1) == re.search(r'^  skipped +(\d+)$', s, re.M).group(1), n + ' : nopass ' + q)
            print('%s : %u functions' % (n, len(fs)))
            # how often the insns run , what the code would take
            if len(fs) > 1000:
                continue
            r = subprocess.run([exe, '--cpu', 'interp', '--gx-backend', 'null', '--max-cycles', '30000000', '--pc-counts', os.path.join(t, 'pc'), d], stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
            pc = os.path.join(t, 'pc.end')
            check(os.path.exists(pc) and os.path.getsize(pc) > 0x3100 // 4 * 8, n + ' : --pc-counts')
            r = subprocess.run([sys.executable, '-B', weigh, a, '--counts', pc, '--kinds'], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, universal_newlines=True)
            w = re.search(r'^cycles +(\S+) +(\S+) +(\S+)$', r.stdout[r.stdout.find('weighed'):], re.M)
            check(r.returncode == 0 and w and all(0.5 < float(x) < 60 for x in w.groups()), n + ' : aot_weigh\n' + r.stdout[-2000:])
            print('%s : %s cycles a guest insn by the jit , before , final' % (n, ' '.join(w.groups())))
            # where the pointers come from : all of them are the weigher's , each bound is within the one before
            k = float(re.search(r'^hptr .* (\S+)$', r.stdout[r.stdout.find('weighed : '):], re.M).group(1))
            r = subprocess.run([sys.executable, '-B', os.path.join(os.path.dirname(diff), 'aot_ptrs.py'), a, '--counts', pc], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, universal_newlines=True)
            q = [float(x) for x in re.findall(r'^  .* (\d+\.\d+)$', r.stdout, re.M)]
            check(r.returncode == 0 and len(q) >= 13 and abs(sum(q[:7]) - q[7]) < .01 and abs(q[7] - k) < .01 and q[8:13] == sorted(q[8:13], reverse=True) and q[12] >= 0, n + ' : aot_ptrs , %g by aot_weigh\n' % k + r.stdout)
    return 0


if __name__ == '__main__':
    sys.exit(main())
