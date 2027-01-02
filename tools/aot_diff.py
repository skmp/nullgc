#!/usr/bin/env python3
"""two .sum files of nullGC --analyze : what an idea did (docs/dynarec/AOT.md)
  aot_diff.py old.sum new.sum [-n 20] [-b cost] [-a]
the program's numbers that changed , then the functions (addr.variant) that changed most by one number of their stats / a32
lines , the 'after' side of it . -b : cost bytes insns nodes 'ctx ld' 'row pipe' .. (cost : the estimate a set of registers is chosen by , runs a
call) , -a : the program's equal numbers too . exit code : 0 the same , 1 not"""
import sys, re, argparse

NUM = re.compile(r'-?\d+(?:\.\d+)?')
PAIR = re.compile(r'([a-z0-9][a-z0-9 ]*?) (\d+) -> (\d+)')


def load(path):
    fns, prog, cur, inp = {}, [], None, False
    with open(path, encoding='latin-1') as f:
        for l in f:
            l = l.rstrip('\n')
            if l.startswith('fn @'):
                w = dict(x.split('=', 1) for x in l.split() if '=' in x)
                cur = {'head': l, 'st': {}, 'lines': [], 'name': w.get('name', '-'), 'insns': int(w.get('insns', 0)), 'key': ''}
                key = [l[4:12], w.get('variant', '0')]
            elif l == 'endfn' and cur is not None:
                # a variant by its values , its number may be another one
                fns[(key[0], cur['key'])] = cur
                cur['id'] = '.'.join(key) if key[1] != '0' else key[0]
                cur = None
            elif cur is not None:
                cur['lines'].append(l)
                if l.startswith('  variant'):
                    cur['key'] = l[9:].split(' : ')[0].strip()
                elif l.startswith(('  stats', '  a32', '  rows')):
                    for n, a, b in PAIR.findall(l[10:]):
                        # (both lines have ctx ld .. : the a32 one's by a32 in front)
                        cur['st'][('a32 ' if l.startswith('  a32') else 'row ' if l.startswith('  rows') else '') + n.strip()] = (int(a), int(b))
                elif l.startswith('  skipped'):
                    cur['skip'] = l[10:].strip()
            elif l == 'program':
                inp = True
            elif l == 'endprogram':
                inp = False
            # (--aot-nojit : the jit's part isn't always there)
            elif inp and not l.startswith('  jit '):
                prog.append(l.strip())
    return fns, prog


def val(f, by):
    for k in ('a32 ' + by, by):
        if k in f['st']:
            return f['st'][k][1]
    return None


def program(a, b, every):
    # a line is its words , the numbers are what changes . the same words twice : in order
    def tab(p):
        t = {}
        for l in p:
            k = NUM.sub('#', re.sub(r'0x[0-9A-Fa-f]+', lambda m: str(int(m.group(0), 16)), l)) if not l.startswith(('skipped', 'assume ')) else l
            n = 0
            while (k, n) in t:
                n += 1
            t[(k, n)] = l
        return t
    x, y = tab(a), tab(b)
    same = True
    for k in list(x) + [k for k in y if k not in x]:
        if k in x and k in y and x[k] == y[k]:
            if every:
                print('  ' + y[k])
            continue
        same = False
        if k not in x or k not in y:
            print(('- ' if k in x else '+ ') + (x.get(k) or y[k]))
            continue
        # word by word : 12 , 12 => 15 (+3)
        u, v = NUM.findall(x[k]), NUM.findall(y[k])
        i = iter(zip(u, v))

        def one(m):
            p, q = next(i, (m.group(0), m.group(0)))
            if p == q:
                return q
            d = float(q) - float(p)
            return '%s=>%s(%s%s)' % (p, q, '%+g' % d, ' %+.1f%%' % (100 * d / float(p)) if float(p) else '')
        print('* ' + NUM.sub(one, y[k]) if len(u) == len(v) else '- %s\n+ %s' % (x[k], y[k]))
    return same


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('old')
    ap.add_argument('new')
    ap.add_argument('-n', type=int, default=20)
    ap.add_argument('-b', default='cost')
    ap.add_argument('-a', action='store_true')
    o = ap.parse_args()
    (fa, pa), (fb, pb) = load(o.old), load(o.new)
    if not fa or not fb:
        sys.exit('no functions in ' + (o.old if not fa else o.new))
    names = sorted({k[4:] if k.startswith('a32 ') else k for f in list(fa.values()) + list(fb.values()) for k in f['st']})
    if o.b not in names:
        sys.exit('no such number : %s , there are : %s' % (o.b, ' , '.join(names)))
    print('program')
    same = program(pa, pb, o.a)
    d, text, tot = [], 0, [0, 0]
    for k in sorted(set(fa) & set(fb)):
        x, y = fa[k], fb[k]
        text += x['lines'] != y['lines'] or x['head'] != y['head']
        if ('skip' in x) != ('skip' in y):
            print('%s %s : %s' % (y['id'], 'is skipped now' if 'skip' in y else "isn't skipped any more", y.get('skip') or x.get('skip')))
        u, v = val(x, o.b), val(y, o.b)
        if u is None or v is None:
            continue
        tot[0] += u
        tot[1] += v
        if u != v:
            d.append((v - u, k, u, v))
    for t, one, two in (('only in the old', fa, fb), ('only in the new', fb, fa)):
        g = sorted(k for k in one if k not in two)
        if g:
            print('%s : %u functions , variants : %s%s' % (t, len(g), ' '.join(one[k]['id'] for k in g[:o.n]), ' ..' if len(g) > o.n else ''))
    print('functions : %u in both , %u of them w/ another header , %u w/ another %s : %u => %u' % (len(set(fa) & set(fb)), text, len(d), o.b, tot[0], tot[1]))
    for t, g in (('less', sorted(x for x in d if x[0] < 0)), ('more', sorted((x for x in d if x[0] > 0), key=lambda x: (-x[0], x[1])))):
        if g:
            print('%s %s : %u , %+d in all' % (t, o.b, len(g), sum(x[0] for x in g)))
        for c, k, u, v in g[:o.n]:
            f = fb[k]
            print('  %-11s %7u => %-7u %+7d %+6.1f%%  insns %u%s%s' % (f['id'], u, v, c, 100.0 * c / u if u else 0, f['insns'], '' if f['name'] == '-' else '  ' + f['name'], '  [' + k[1] + ']' if k[1] else ''))
    same = same and not text and set(fa) == set(fb)
    if same:
        print('the same')
    return 0 if same else 1


if __name__ == '__main__':
    sys.exit(main())
