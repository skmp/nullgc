#!/usr/bin/env python3
"""where the host pointers of nullGC --analyze's final code come from , and what it could save at most to pass them instead of the
guest's addresses (docs/dynarec/AOT.md , "Pointers as arguments") . cycles per 100 guest insns , as aot_weigh.py's
  aot_ptrs.py out.nir [--counts pc.250 [--minus pc.210]] [--skip name|address] [-n 10]
out.nir.cost has to be next to it . w/o --counts every block counts once , per 100 guest insns of the program"""
import re, argparse, collections
import aot_weigh as W

ROW = re.compile(r'^  %(\d+)(?::\w+)? = (\w+)(.*)$')
COPY = ('h_copy', 'h_fill', 'h_spill')
LONE = re.compile(r'a32_(fld|fst|fmld|fmst)')  # an access that makes its own
MEM = re.compile(r'a32_(fld|fst|fmld|fmst|hld|hst)')
MAKE = 2  # insns of a pointer , a cycle each


class Row:
    __slots__ = ('op', 'ops', 'b', 'slot', 'cyc', 'maps', 'to')

    def __init__(s, op, rest, b):
        body, _, note = rest.partition(' ; ')
        m = re.search(r' (?:sm|vm)=\[(.*?)\]', body)
        s.maps = {x.split(':')[0] for x in m[1].split()} if m else ()
        body = re.sub(r' (sm|vm)=\[.*?\]|<.*?>', '', body)
        t = re.search(r'aux=0x(\w+)', rest)
        v = re.search(r'<.*? var=(\d+)>', rest)
        s.to = (int(t[1], 16), int(v[1]) if v else 0) if op == 'a32_call' else None
        s.op, s.b, s.ops = op, b, [int(x) for x in re.findall(r'%(\d+)', body)]
        s.slot = (body.split() or [''])[0].rstrip(',')
        c = re.search(r'a9 \w+ n=\S+ c=([\d.]+)', note)
        s.cyc = float(c[1]) if c else 0.0

    def addr(s, n):
        """operand n is where it goes"""
        return s.op == 'a32_hptr' or (n == 0 and MEM.match(s.op) is not None)

    def lone(s):
        return (1 if s.op in ('a32_fld32', 'a32_fst32') else 2) if LONE.match(s.op) else 0

    def step(s):
        return s.op == 'a32_add' and len(s.ops) == 1


def load(path):
    """(pc , variant) -> rows of its final code by number , and who has callers nobody knows"""
    r, open_, key, rows, b = {}, set(), None, None, 0
    for l in open(path, encoding='latin-1'):
        if l.startswith('fn @'):
            key, rows = (int(l[4:12], 16), int(re.search(r'variant=(\d+)', l)[1])), None
            if not key[1] and re.search(r'address_taken|found=(ptr|entry)', l):
                open_.add(key)
        elif l == 'final\n':
            rows = r[key] = {}
        elif l == 'endfn\n':
            rows = None
        elif rows is not None:
            m = ROW.match(l)
            if m:
                rows[int(m[1])] = Row(m[2], m[3], b)
            elif re.match(r'b\d+ @', l):
                b = int(l[1:l.index(' ')])
    return r, open_


def roots(rows):
    """number -> what it is , less a constant : ('arg' , slot) , ('res' | 'ctx' , slot) , ('const' , 0) , ('ram' | 'alu' | 'phi' , number)"""
    memo, called = {}, set()
    for i, x in rows.items():
        if x.op.startswith('a32_call'):
            called.add(x.b)
        elif x.op == 'h_cvget':
            memo[i] = ('res' if x.b in called else 'arg', x.slot)

    def at(i, seen):
        if i in memo or i in seen or i not in rows:
            return memo.get(i)
        x = rows[i]
        r = ('ram' if 'ld' in x.op else 'alu', i)
        if (x.op in COPY or x.step()) and x.ops:
            r = at(x.ops[0], seen | {i})
        elif x.op == 'h_const':
            r = ('const', 0)
        elif x.op == 'h_ldctx':
            r = ('ctx', x.slot)
        elif x.op == 'h_phi':
            q = {at(o, seen | {i}) for o in x.ops} - {None}
            r = q.pop() if len(q) == 1 else ('phi', i)
        if not seen:
            memo[i] = r
        return r

    return {i: at(i, frozenset()) or ('phi', i) for i in rows}


def main():
    a = argparse.ArgumentParser(usage=__doc__)
    a.add_argument('nir')
    a.add_argument('--counts')
    a.add_argument('--minus')
    a.add_argument('--skip', action='append', default=[])
    a.add_argument('-n', type=int, default=0)
    a = a.parse_args()
    p = W.Program(W.load(a.nir, False), W.Counts(a.counts, a.minus), a.skip)
    if a.counts:
        W.part(p, 'final', False)
    gi = sum((p.runs(f, g[0]) if a.counts else 1) * g[1] for f in p.gen.values() for g in f.g) / 100
    fns = {(f.pc, f.v): f for f in p.fns}
    code, unknown = load(a.nir)
    code = {k: v for k, v in code.items() if k in fns}

    from_ = collections.Counter()
    save = collections.Counter()  # (function , argument) : cycles of its pointers
    value = collections.defaultdict(set)  # rows that want the address itself
    mapped = set()
    has = {}  # function -> root : how often it makes a pointer of it
    sites = collections.defaultdict(list)  # (callee , slot) : (caller , root , runs)
    sp = collections.Counter()
    for key, rows in code.items():
        bs = fns[key].parts.get('final') or {}
        rt = roots(rows)
        run = {i: (bs[x.b].w if a.counts else 1.0) if x.b in bs else 0.0 for i, x in rows.items()}
        mine = has[key] = collections.Counter()
        is1 = lambda i: rt.get(i, (0, 0))[1] == 'r1'
        use = collections.defaultdict(list)
        put = {}
        for i, x in rows.items():
            for n, o in enumerate(x.ops):
                use[o].append((i, n))
                r = rt.get(o)
                if r and x.addr(n):
                    mine[r] += run[i]
                if not r or r[0] != 'arg' or x.op in COPY + ('h_phi', 'h_cvput') or x.step():
                    continue
                if x.addr(n):
                    save[key, r[1]] += run[i] * (MAKE if x.op == 'a32_hptr' else x.lone())
                else:
                    value[key, r[1]].add(x.op)
            mapped |= {(key, s) for s in x.maps}
            if x.op == 'a32_hptr':
                from_[rt[x.ops[0]][0] if x.ops else 'const'] += run[i] * x.cyc
            if x.op == 'h_cvput' and x.ops:
                put[x.slot] = rt.get(x.ops[0])
            elif x.op.startswith('a32_call') or x.op == 'a32_tail':
                for s, r in put.items() if x.to else ():
                    sites[x.to, s].append((key, r, run[i]))
                put = {}

        def ends(i, seen):
            """who takes the sum : r1 itself , somebody who wants the address , accesses"""
            e = set()
            for j, n in use[i]:
                x = rows[j]
                if j not in seen and (x.op in COPY + ('h_phi',) or x.step()):
                    e |= ends(j, seen | {j})
                elif x.op in ('h_stctx', 'h_cvput') and x.slot == 'r1':
                    e.add('r1')
                elif not x.addr(n) and j not in seen:
                    e.add('value')
            return e

        # r1 : what it costs now
        for i, x in rows.items():
            w, q = run[i], x.ops[0] if x.ops else None
            if x.op in ('h_stctx', 'h_ldctx') and x.slot == 'r1':
                sp['its word in the context'] += w * x.cyc
            elif is1(i) and x.op in COPY:
                sp['moves , spills'] += w * x.cyc
            elif x.step() and is1(q):
                e = ends(i, {i})
                sp['sums : r1 itself' if 'r1' in e else 'sums : an address somebody wants' if 'value' in e else 'sums : for accesses only'] += w * x.cyc
            elif q in rt and is1(q) and x.addr(0):
                sp['pointers , lone accesses'] += w * (x.cyc if x.op == 'a32_hptr' else x.lone())
            elif len(x.ops) > 1 and is1(x.ops[1]) and MEM.match(x.op):
                sp['stored (the back chain)'] += w * x.cyc
    for k in list(save):
        if k[0] in unknown:
            value[k].add('callers nobody knows')

    line = lambda t, v: print('%-68s%8.3f' % (t, v / gi))
    print('host pointers in the final code , by what they are made of')
    for k, t in (('arg', 'an argument in a register'), ('ctx', 'a guest register out of the context'), ('res', 'a result'), ('const', 'a constant'), ('ram', 'loaded'), ('alu', 'made here (an index)'), ('phi', 'of several')):
        line('  ' + t, from_[k])
    line('  all', sum(from_.values()))

    arg = {k: v for k, v in save.items() if k[1] != 'r1' and v}
    ok = {k: v for k, v in arg.items() if not value[k]}
    # an argument is passed so when its pointers cost more than its callers would pay that have none : until nothing changes
    pay, on = {}, set(ok)
    while True:
        for k in on:
            pay[k] = 0.0
            for f, r, w in sites[k]:
                there = r and (r[0] == 'const' or (r[0] == 'arg' and (f, r[1]) in on) or has[f][r] >= w / 2)
                pay[k] += 0 if there else MAKE * w
        off = {k for k in on if ok[k] <= pay[k]}
        if not off:
            break
        on -= off

    def seg(k, seen=frozenset()):
        """all its callers pass the stack , a constant or such an argument"""
        return k in seen or (bool(sites[k]) and all(r and (r[0] == 'const' or r[1] == 'r1' or (r[0] == 'arg' and seg((f, r[1]), seen | {k}))) for f, r, _ in sites[k]))

    net = lambda l: sum(ok[k] - pay[k] for k in l)
    print('\narguments (not r1) : what their pointers cost')
    line('  all of them , w/ accesses that make their own', sum(arg.values()))
    line('  .. in functions that only use them as addresses or pass them on', sum(ok.values()))
    line('  .. less what callers w/o a pointer pay : the most there is', net(on))
    line('  .. and the segment is known , or no map wants the guest\'s', net(k for k in on if seg(k) or k not in mapped))
    line('  .. the segment is known', net(k for k in on if seg(k)))
    for k in sorted(on, key=lambda k: pay[k] - ok[k])[:a.n]:
        print('    %-28s.%d %-4s%8.3f' % (fns[k[0]].name[:28], k[0][1], k[1], (ok[k] - pay[k]) / gi))
    print('\nr1 : what it costs')
    for k, v in sp.most_common():
        line('  ' + k, v)


if __name__ == '__main__':
    main()
