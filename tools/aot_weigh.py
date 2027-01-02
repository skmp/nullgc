#!/usr/bin/env python3
"""what the code nullGC --analyze made would cost , next to the jit's (docs/dynarec/AOT.md , "Measuring") . no emulation
  aot_weigh.py out.nir [other.nir ..]          the .cost files next to them ; the jit and 'before' are the first one's
    --counts pc.250 [--minus pc.210]           how often each guest insn ran (nullGC --pc-counts)
    --crossings file                           what --aot-count wrote of a run : what leaving the aot's code cost in it
    --perf file                                lines '<samples> <thread> <symbol>' of the jit's run , perf map names
    --skip name|address                        an idle loop : its time stays as it is , its counts are left out
    -n 25   functions listed        -f name|address   one function , per kind        --kinds   the split of all by kind
three forms : static (every block once) , weighed (each block as often as it ran) , scaled (the jit's measured time of a
function x cycles of its new code / cycles of the jit's : if all of its time shrinks so , and a range if some of it is stalls)"""
import sys, re, array, bisect, argparse, collections

GHEAD, SW, DEAD, RET, LEAVE = 1, 0x100, 0x10, 1, 8
CALLS = (2, 4)  # EK_CALL , EK_INDCALL
IND, CSC, IDLE = 3, 6, 11
LATE = 14  # f0-f13 may be f32s in the context (aot_late.h) :
LOOK_HIT, C_HIT = 18, 12  # cycles , a look that finds one , one that C wants as f64s . by the insns , not measured
OWN_C = 0.4  # .. of the host's memcpy and memset , a guest insn of the loops they stand for (4 insns a word there) : a guess


# leaving the aot's code , cycles of the host , as aot.h's AOX_* (a pi 4 , measured there w/ 3D_sample5) : by the dispatcher , by AN_GO , a fault
CROSS = (('by the dispatcher', 500), ('on by itself', 60), ('a fault', 11000))


def crossings(path):
    """{(place , kind , how) : times}"""
    n = collections.Counter()
    for l in open(path):
        w = l.split()
        if w and w[0] == 'x':
            n[w[2], w[1], int(w[1] in ('return', 'pointer') and w[5] in ('function', 'place', 'side'))] += int(w[6])
        elif w and w[0] == 'access':
            n[w[1], 'access', 2] += int(l.split(' , ')[1].split()[0])
        else:
            sys.exit('%s : not what --aot-count writes : %s' % (path, l.strip()))
    return n


class Block:
    __slots__ = ('id', 'pc', 'last', 'succ', 'fl', 'cold', 'pipe', 'cc', 'k', 'heads', 'exits', 'w', 'part', 'seg', 'len', 'late', 'inl')


class Fn:
    def __init__(s, pc, v, ni, name):
        s.pc, s.v, s.ni, s.name = pc, v, ni, name if name != '-' else '%08X' % pc
        s.g, s.sites, s.own, s.parts, s.frame, s.rgn, s.failed = [], [], [], {}, {}, [], 0


def load(path, jit):
    if not path.endswith('.cost'):
        path += '.cost'
    fns, f, cur = [], None, None
    with open(path, encoding='latin-1') as fh:
        for l in fh:
            w = l.split()
            t = w[0]
            if t == 'b':
                if cur is None:
                    continue
                b = Block()
                b.id, b.pc, b.last, b.fl = int(w[1]), int(w[2], 16), int(w[3], 16), int(w[6], 16)
                b.succ = [int(x) for x in w[4:6] if x != '-1']
                b.cold, b.pipe, b.cc = int(w[7]), int(w[8]), int(w[9])
                b.k, b.heads, b.exits, b.w, b.seg, b.len, b.late, b.inl = {}, [], [], 0.0, [[0, {}]], [], [], []
                for x in w[10:]:
                    n, y = x.split('=')
                    if n == 'h':
                        b.heads.append(int(y[:8], 16))
                        y, *at = y.split('@')
                        b.len.append(int(y[9:]))
                        # (an inlined function's : the calls it is in , from the inner one)
                        b.inl.append(tuple((int(z[:8], 16), (int(z[9:17], 16), int(z[18:]))) for z in at))
                        if len(b.heads) > 1:
                            b.seg.append([b.heads[-1], {}])
                    elif n == 'l':
                        k = y[1:].split('.')
                        b.late.append((y[0], int(k[0], 16), int(k[1])) if y[0] == 'c' else (y[0],) + tuple(int(z) for z in k if z))
                    elif n == 'x':
                        e, p = y.split(':')
                        b.exits.append((int(e), int(p, 16)))
                    else:
                        i, c = y.split(',')
                        i, c = int(i), int(c) / 2
                        k = b.k.get(n, (0, 0))
                        b.k[n] = (k[0] + i, k[1] + c)
                        b.seg[-1][1][n] = (i, c)
                if b.fl & GHEAD and not b.fl & SW:
                    if b.pc not in b.heads:
                        b.heads.insert(0, b.pc)
                        b.len.insert(0, 1)
                        b.inl.insert(0, ())
                else:
                    b.heads = []
                cur[b.id] = b
            elif t == 'g':
                f.g.append((int(w[1], 16), int(w[2]), int(w[3]), int(w[4]), int(w[5], 16), [int(x) for x in w[6:]]))
            elif t == 's':
                f.sites.append((int(w[1], 16), [(int(x[:8], 16), int(x[9:])) for x in w[3:]]))
            elif t == 'h':
                f.own.append((int(w[1], 16), (int(w[2][:8], 16), int(w[2][9:])), len(w) > 3))
            elif t == 'fn':
                f, cur = Fn(int(w[1], 16), int(w[2]), int(w[3]), w[4]), None
                fns.append(f)
            elif t == 'part':
                cur = f.parts.setdefault(w[1], {}) if w[1] != 'jit' else None
                if len(w) > 2:
                    f.frame[w[1]] = (int(w[2]), int(w[3]) / 2, int(w[4]), int(w[5]) / 2)
            elif t == 'rgn':
                cur = None
                if jit and w[-1] != 'failed':
                    cur = {}
                    f.rgn.append((int(w[1], 16), cur))
                f.failed += w[-1] == 'failed'
    return fns


class Counts:
    """runs of a guest pc , w/ what code two functions share split by how often each is entered"""

    def __init__(s, path, minus):
        s.a = array.array('Q')
        if path:
            s.a.frombytes(open(path, 'rb').read())
        if minus:
            m = array.array('Q')
            m.frombytes(open(minus, 'rb').read())
            for i, x in enumerate(m[:len(s.a)]):
                s.a[i] -= x

    def __call__(s, pc):
        i = (pc & 0x1FFFFFFF) >> 2
        return s.a[i] if i < len(s.a) else 0


class Program:
    def __init__(s, fns, c, skip):
        s.fns, s.c = fns, c
        s.gen = {f.pc: f for f in fns if not f.v}
        s.copies = collections.defaultdict(list)
        s.at = collections.defaultdict(list)  # guest block's pc -> functions
        for f in fns:
            s.copies[f.pc].append(f)
            if not f.v:
                for g in f.g:
                    s.at[g[0]].append(f)
        s.copy = {(f.pc, f.v): f for f in fns}
        s.starts = sorted(s.gen)
        s.skip = {f.pc for f in s.gen.values() if f.name in skip or '%08X' % f.pc in [x.upper() for x in skip]}
        s.edges, s.blk = {}, {}
        for f in s.gen.values():
            s.guest(f)
        s.shares()

    def owner(s, pc):
        i = bisect.bisect(s.starts, pc) - 1
        return s.gen[s.starts[i]] if i >= 0 else None

    def runs(s, f, pc):
        if f.pc in s.skip:
            return 0
        n = s.c(pc)
        o = s.at.get(pc)
        if n and o and len(o) > 1:
            t = sum(s.c(x.pc) for x in o)
            n = n * s.c(f.pc) / t if t else n / len(o)
        return n

    def guest(s, f):
        """how often each way out of each guest block was taken , from the blocks' runs"""
        g, w = f.g, [s.runs(f, x[0]) for x in f.g]
        out, inn = [], [[] for _ in g]
        for i, x in enumerate(g):
            t = list(dict.fromkeys([y for y in x[2:4] if y >= 0] + x[5]))
            out.append(t)
            for y in t:
                inn[y].append(i)
            s.blk[x[0]] = (f, i)
        e = {}
        leaves = [bool(x[4] & (RET | LEAVE)) for x in g]
        for _ in range(8):
            more = False
            for i, t in enumerate(out):
                k = [y for y in t if (i, y) not in e]
                if len(k) == 1 and not leaves[i]:
                    e[i, k[0]] = max(0, w[i] - sum(e[i, y] for y in t if y != k[0]))
                    more = True
            for j, p in enumerate(inn):
                k = [i for i in p if (i, j) not in e]
                if len(k) == 1 and j:
                    e[k[0], j] = min(w[k[0]], max(0, w[j] - sum(e[i, j] for i in p if i != k[0])))
                    more = True
            if not more:
                break
        for i, t in enumerate(out):
            k = [y for y in t if (i, y) not in e]
            left, tot = max(0, w[i] - sum(e.get((i, y), 0) for y in t)), sum(w[y] for y in k)
            for y in k:
                e[i, y] = left * w[y] / tot if tot else 0
        s.edges[f.pc] = [{g[y][0]: e[i, y] for y in t} for i, t in enumerate(out)]

    def ways(s, pc):
        """of the guest block pc is in : target -> runs"""
        f = s.owner(pc)
        for i, x in enumerate(f.g if f else ()):
            if x[0] <= pc < x[0] + 4 * x[1]:
                return s.edges[f.pc][i]
        return {}

    def shares(s):
        """the part of a function's calls each of its copies gets : by the runs of the call sites that name it"""
        s.share = {(f.pc, f.v): 1.0 if not f.v else 0.0 for f in s.fns}
        var = [p for p, c in s.copies.items() if len(c) > 1]
        sites = [(f, pc, t[0]) for f in s.fns for pc, t in f.sites if len(t) == 1 and t[0][0] in set(var)] if var else []
        dead = {(f.pc, f.v): [(g[0], g[0] + 4 * g[1]) for g in f.g if g[4] & DEAD] for f in s.fns}
        for _ in range(12 if var else 0):
            n = collections.Counter()
            for f, pc, t in sites:
                if t[1] and not any(a <= pc < b for a, b in dead[f.pc, f.v]):
                    n[t] += s.runs(s.gen[f.pc], pc) * s.share[f.pc, f.v]
            for p in var:
                e = s.runs(s.gen[p], p)
                t = sum(n[p, f.v] for f in s.copies[p])
                for f in s.copies[p]:
                    if f.v:
                        s.share[p, f.v] = n[p, f.v] / max(e, t) if e else 0.0
                s.share[p, 0] = 1 - sum(s.share[p, f.v] for f in s.copies[p] if f.v)
        s.dead = {k: {a for a, _ in d} for k, d in dead.items()}
        # calls done at the site itself ('h' lines) : the part of a copy's runs that is left
        n, s.inc = collections.Counter(), set()
        for f in s.fns:
            for pc, t, c in f.own:
                s.inc |= {t} if c else set()
                if not any(a <= pc < b for a, b in dead[f.pc, f.v]):
                    n[t] += s.runs(s.gen[f.pc], pc) * s.share[f.pc, f.v]
        s.left = {t: max(0.0, 1 - x / max(1, s.runs(s.gen[t[0]], t[0]) * s.share[t])) for t, x in n.items()}

    def frac(s, f, pc):
        """of a guest block's runs , those in this copy (the ones where nothing gets there don't take part)"""
        c = s.copies[f.pc]
        if len(c) == 1:
            return 1.0
        if pc in s.dead[f.pc, f.v]:
            return 0.0
        t = sum(s.share[f.pc, x.v] for x in c if pc not in s.dead[f.pc, x.v])
        return s.share[f.pc, f.v] / t if t else 0.0

    def reach(s, bs, i, seen=()):
        """guest pcs a way leads to , through blocks w/o guest code"""
        b = bs[i]
        if b.heads:
            return {b.heads[0]}
        r = {p for _, p in b.exits if p}
        for y in b.succ:
            if y not in seen and y != i:
                r |= s.reach(bs, y, seen + (i,))
        return r

    def splits(s, bs):
        """for a block : [(successor , part of its runs)] ; .part once"""
        gb = {}  # a block w/o guest code goes by the branch before it
        for b in bs.values():
            if b.heads:
                gb[b.id] = b.last or b.heads[-1]
        todo = True
        while todo:
            todo = False
            for b in bs.values():
                for y in b.succ:
                    if y not in gb and b.id in gb and y in bs:
                        gb[y] = gb[b.id]
                        todo = True
        for b in bs.values():
            t = [y for y in b.succ if y in bs and y != b.id]
            if b.id in b.succ and len(b.succ) == 1:
                t = []
            if b.id in b.succ and len(b.succ) == 2:
                t = b.succ
            if len(t) < 2:
                b.part = [(y, 1.0) for y in t]
                continue
            wy = s.ways(gb[b.id]) if b.id in gb else {}
            to = [s.reach(bs, y) for y in t]
            # (back from an inlined function : what doesn't go on in it)
            if b.heads and b.inl[-1] and sum(any(p in wy for p in x) for x in to) == 1:
                wy, back = dict(wy), max(0, s.c(gb[b.id]) - sum(wy.values()))
                for x in to:
                    if not any(p in wy for p in x):
                        wy.update({p: back for p in list(x)[:1]})
            r = [sum(wy.get(p, 0) for p in (s.reach(bs, y) if y != b.id else {b.heads[0]} if b.heads else ())) for y in t]
            # (a test for ram that isn't : EK_PRECOND , nobody goes there , whatever pc it says)
            r = [0 if not bs[y].heads and bs[y].exits and all(e == 8 for e, _ in bs[y].exits) else x for y, x in zip(t, r)]
            q = sum(r)
            if q:
                b.part = [(y, x / q) for y, x in zip(t, r)]
            else:
                # (never ran , or a way out in the middle of an insn : it goes on)
                e = [bool(bs[y].fl & 4 or bs[y].exits) for y in t]
                b.part = [(t[0], 0.0 if e[0] and not e[1] else 1.0), (t[1], 0.0 if not e[0] or e[1] else 1.0)]

    def flow(s, bs, order=None):
        """blocks w/o guest code : what comes in"""
        done, st = {}, []
        pred = collections.defaultdict(list)
        for b in bs.values():
            for y, q in b.part:
                pred[y].append((b.id, q))

        def at(i, seen):
            b = bs[i]
            if b.heads or i in done:
                return b.w
            if i in seen:
                return 0.0
            b.w = b.w + sum(at(p, seen | {i}) * q for p, q in pred[i] if q)
            done[i] = 1
            return b.w

        for i in bs:
            at(i, frozenset())

    def inlined(s, f, pc, inl):
        """runs of a guest block in this copy , or in a function that is part of it : as much of them as the call has of its"""
        n, own = 1.0, (f.pc, f.v)
        for i, (at, t) in enumerate(inl):
            up = inl[i + 1][1] if i + 1 < len(inl) else own
            e = s.runs(s.gen[t[0]], t[0]) * s.share[t]
            g = next(x[0] for x in s.gen[up[0]].g if x[0] <= at < x[0] + 4 * x[1])
            n *= s.runs(s.gen[up[0]], g) * s.frac(s.copy[up], g) / e if e else 0.0
        t = inl[0][1] if inl else own
        return n * s.runs(s.gen[t[0]], pc) * s.frac(s.copy[t], pc)

    def weigh(s, f, part):
        bs = f.parts.get(part)
        if not bs:
            return
        g = s.gen[f.pc]
        if not s.runs(g, f.pc) and not any(s.runs(g, x[0]) for x in g.g):
            return
        left = s.left.get((f.pc, f.v), 1.0) if part == 'final' else 1.0
        run = lambda h: s.inlined(f, *h) * left
        for b in bs.values():
            b.w = run((b.heads[0], b.inl[0])) if b.heads else 0.0
        if 0 in bs and not bs[0].heads:
            bs[0].w = s.runs(g, f.pc) * s.share[f.pc, f.v] * left
        s.loops(bs, run)
        s.splits(bs)
        s.flow(bs)

    def loops(s, bs, runs):
        """a loop's copies (a block of the guest is in several) : how often each ran , so that every guest block in them has its runs"""
        at = collections.defaultdict(list)
        for b in bs.values():
            for h in zip(b.heads, b.inl):
                at[h].append(b)
        two = {id(b): b for l in at.values() if len(l) > 1 for b in l}
        if not two:
            return
        x = {k: 1.0 for k in two}
        at = {h: l for h, l in at.items() if all(id(b) in two for b in l)}
        run = {h: runs(h) for h in at}
        for _ in range(200):
            for h, l in at.items():
                t = sum(x[id(b)] for b in l)
                for b in l if t else ():
                    x[id(b)] *= run[h] / t
        for k, b in two.items():
            b.w = x[k]

    def jit(s, rounds=12):
        """a guest block is in several regions , how much of its runs each has : along the ways between them , from a guess on"""
        R, head, first, inner = [], {}, collections.defaultdict(list), collections.defaultdict(list)
        for f in s.gen.values():
            for pc, bs in f.rgn:
                if any(b.heads and s.c(b.heads[0]) for b in bs.values()):
                    R.append((s.owner(pc), pc, bs))
        heads = sorted(s.blk)
        for f, pc, bs in R:
            head.setdefault(pc, bs)
            s.splits(bs)
            for b in bs.values():
                if b.heads:
                    first[b.heads[0]].append(b)
                    # (a block that runs into another's head has its insns too)
                    for i, h in enumerate(b.heads):
                        if i:
                            inner[h].append(b)
                        for x in heads[bisect.bisect(heads, h):]:
                            if x >= h + 4 * b.len[i]:
                                break
                            inner[x].append(b)
        run = {}
        for pc, l in first.items():
            f = s.owner(pc)
            run[pc] = 0 if f and f.pc in s.skip else s.c(pc)
            for b in l:
                b.w = run[pc] / len(l)
        ways = {}
        for _ in range(rounds):
            inn, hin = collections.defaultdict(float), collections.defaultdict(float)
            for f, pc, bs in R:
                for b in bs.values():
                    if not b.heads:
                        b.w = 0.0
            for f, pc, bs in R:
                if 0 in bs and not bs[0].heads and head[pc] is bs:
                    bs[0].w = s.hin.get(pc, 0.0) if _ else 0.0
                s.flow(bs)
                for b in bs.values():
                    if not b.w:
                        continue
                    for y, q in b.part:
                        inn[id(bs[y])] += b.w * q
                    for k, p in b.exits:
                        if k == IDLE:
                            continue
                        if p:
                            hin[p] += b.w
                        if k in CALLS or (k == CSC and b.last):
                            hin[b.last + 4] += b.w
                        elif k == IND:
                            if b.last not in ways:
                                wy = s.ways(b.last)
                                t = sum(wy.values())
                                ways[b.last] = [(x, v / t) for x, v in wy.items()] if t else []
                            for x, v in ways[b.last]:
                                hin[x] += b.w * v
            # where nobody is known to come from : unknown callers , interrupts , returns from code w/o regions
            for pc, l in first.items():
                free = max(0.0, run[pc] - sum(b.w for b in inner.get(pc, ())))
                h = head.get(pc)
                hb = None
                if h is not None:
                    hb = h[0] if h[0].heads else next((h[y] for y in h[0].succ if h[y].heads and h[y].heads[0] == pc), None)
                got = [inn[id(b)] + (hin[pc] if b is hb and h[0].heads else 0.0) for b in l]
                t = sum(got)
                if t < free and hb is not None and hb in l:
                    got[l.index(hb)] += free - t
                    if not h[0].heads:
                        hin[pc] += free - t
                    t = free
                for b, x in zip(l, got):
                    b.w = free * x / t if t else free / len(l)
            s.hin = hin
        s.regions = R
        return R


class Sum:
    def __init__(s):
        s.k = collections.defaultdict(lambda: [0.0, 0.0])
        s.cold = s.pipe = s.cc = 0.0

    def rows(s, k, w):
        for n, (i, c) in k.items():
            x = s.k[n]
            x[0] += i * w
            x[1] += c * w

    def block(s, b, w, k=None):
        s.rows(b.k if k is None else k, w)
        s.cold += b.cold * w
        s.pipe += b.pipe * w
        s.cc += b.cc * w

    def add(s, n, i, c):
        s.k[n][0] += i
        s.k[n][1] += c

    def join(s, o):
        for n, (i, c) in o.k.items():
            s.add(n, i, c)
        s.cold += o.cold
        s.pipe += o.pipe
        s.cc += o.cc

    def n(s, disp=True):
        return sum(x[0] for k, x in s.k.items() if disp or k != 'disp')

    def c(s, disp=True):
        return sum(x[1] for k, x in s.k.items() if disp or k != 'disp')


def late(p, name):
    """copy of a function -> cycles that go into f32s in the context somebody wants as f64s : how likely each is one , from the
    entries and rets around the program until it settles"""
    F = {(f.pc, f.v): f.parts[name] for f in p.fns if f.parts.get(name) and any(b.w for b in f.parts[name].values())}
    if not any(b.late for bs in F.values() for b in bs.values()):
        return {}
    zero = [0.0] * LATE
    ent, ext = {k: zero for k in F}, {k: [0.9] * LATE for k in F}
    pred = {}
    for k, bs in F.items():
        q = pred[k] = collections.defaultdict(list)
        for b in bs.values():
            for y, x in b.part or ():
                if b.w * x:
                    q[y].append((b.id, b.w * x))
    cyc = collections.Counter()
    out = {k: {i: zero for i in bs} for k, bs in F.items()}
    for rnd in range(24):
        last = rnd == 23
        acc, aw = collections.defaultdict(lambda: [0.0] * LATE), collections.Counter()
        for k, bs in F.items():
            ret, rw, o = [0.0] * LATE, 0.0, out[k]
            for i, b in bs.items():
                if not b.w and i:
                    continue
                q = pred[k][i]
                t = sum(x for _, x in q)
                s = list(ent[k]) if not i or not q else [sum(o[a][r] * x for a, x in q) / t for r in range(LATE)]
                for l in b.late:
                    if l[0] == 'k':
                        cyc[k] += LOOK_HIT * b.w * s[l[1]] if last else 0
                        s[l[1]] = 0.0
                    elif l[0] == 'm':
                        for r in range(l[1], min(LATE, l[1] + l[2])):
                            s[r] = float(l[3])
                    elif l[0] == 'c':
                        c = l[1:] if l[1:] in F else (l[1], 0)
                        aw[c] += b.w
                        acc[c] = [x + b.w * y for x, y in zip(acc[c], s)]
                        s = list(ext.get(c, s))
                    elif l[0] == 'z':
                        cyc[k] += C_HIT * b.w * sum(s) if last else 0
                        s = [0.0] * LATE
                    else:
                        rw += b.w
                        ret = [x + b.w * y for x, y in zip(ret, s)]
                o[i] = s
            if rw:
                ext[k] = [x / rw for x in ret]
        for k in F:
            ent[k] = [x / aw[k] for x in acc[k]] if aw[k] else zero
    return cyc


def part(p, name, static):
    """function -> Sum , the copies' in it"""
    r = {}
    for f in p.fns:
        bs = f.parts.get(name)
        if not bs:
            continue
        s = r.setdefault(f.pc, Sum())
        i, ci, o, co = f.frame[name]
        if not static:
            p.weigh(f, name)
        rets = 0
        for b in bs.values():
            w = 1 if static else b.w
            if not w:
                continue
            s.block(b, w)
            rets += b.k.get('ret', (0,))[0] * w
        e = 1 if static else p.runs(p.gen[f.pc], f.pc) * p.share[f.pc, f.v] * (p.left.get((f.pc, f.v), 1.0) if name == 'final' else 1.0)
        s.add('frame', i * e + o * rets, ci * e + co * rets)
    if static or name != 'final':
        return r
    for (pc, v), c in late(p, name).items():
        r[pc].add('check', 0, c)
    # done in C at the call : its time by length (the call's own is in the caller's rows)
    for (pc, v), left in p.left.items():
        g = p.gen[pc]
        if (pc, v) not in p.inc:
            continue
        r.setdefault(pc, Sum()).add('ccall', 0, OWN_C * (1 - left) * sum(p.runs(g, x[0]) * x[1] for x in g.g))
    return r


def jit_sums(p, static):
    r, m = {}, collections.defaultdict(lambda: collections.defaultdict(float))
    if static:
        for f in p.gen.values():
            for pc, bs in f.rgn:
                s = r.setdefault(p.owner(pc).pc, Sum())
                for b in bs.values():
                    s.block(b, 1)
        return r, m
    for f, _, bs in p.jit():
        # (a leaf's blocks in its caller's region are the leaf's)
        for b in bs.values():
            for pc, k in b.seg if b.w else ():
                pc = pc or (b.heads[0] if b.heads else 0)
                o = p.owner(pc) if pc else f
                x = r.setdefault(o.pc, Sum())
                if k is b.seg[0][1]:
                    x.block(b, b.w, k)
                else:
                    x.rows(k, b.w)
                m[f.pc][o.pc] += sum(c for n, (i, c) in k.items() if n != 'disp') * b.w
    return r, m


def total(r):
    t = Sum()
    for x in r.values():
        t.join(x)
    return t


def perf(p, path):
    """the cpu thread : samples by function (a region's , where it starts) , the rest by symbol"""
    rows = []
    for l in open(path, encoding='latin-1'):
        w = l.split(None, 2)
        if len(w) == 3 and w[0].isdigit():
            rows.append((int(w[0]), w[1], w[2].strip()))
    pat = re.compile(r'^[rgb]_([0-9A-F]{8})(_|$)')
    t = collections.Counter()
    for n, i, y in rows:
        if pat.match(y):
            t[i] += n
    if not t:
        sys.exit('no translated code in ' + path)
    cpu = t.most_common(1)[0][0]
    j, o = collections.Counter(), collections.Counter()
    for n, i, y in rows:
        m = pat.match(y)
        if i != cpu:
            continue
        if m and p.owner(int(m.group(1), 16)):
            j[p.owner(int(m.group(1), 16)).pc] += n
        else:
            o[y] += n
    return j, o


def pct(a, b):
    return '%+.1f%%' % (100 * (a / b - 1)) if b else '-'


def main():
    a = argparse.ArgumentParser(usage=__doc__)
    a.add_argument('nir', nargs='+')
    a.add_argument('--counts')
    a.add_argument('--minus')
    a.add_argument('--crossings')
    a.add_argument('--perf')
    a.add_argument('--skip', action='append', default=[])
    a.add_argument('-n', type=int, default=25)
    a.add_argument('-f', action='append', default=[])
    a.add_argument('--kinds', action='store_true')
    a = a.parse_args()
    c = Counts(a.counts, a.minus)
    ps = [Program(load(x, i == 0), c, a.skip) for i, x in enumerate(a.nir)]
    p = ps[0]
    names = ['jit', 'before'] + (['final'] if len(ps) == 1 else ['final%d' % (i + 1) for i in range(len(ps))])
    if len(ps) > 1:
        for i, x in enumerate(a.nir):
            print('final%d : %s' % (i + 1, x))
    row = '%-26s' + '%16s' * len(names)

    def table(head, rows):
        print('\n%s\n' % head + row % (('',) + tuple(names)))
        for l, v, f in rows:
            print(row % ((l,) + tuple(f % x for x in v)))

    st = [jit_sums(p, True)[0], part(p, 'before', True)] + [part(q, 'final', True) for q in ps]
    t = [total(x) for x in st]
    table('static : every block once (the jit : every region there could be , the same insns are in several)', [
        ('insns', [x.n(False) for x in t], '%.0f'), ('off the way', [x.cold for x in t], '%.0f'), ('kb of code', [(x.n(False) + x.cold) / 256 for x in t], '%.0f'), ('cycles', [x.c(False) for x in t], '%.0f')])
    print(row % (('against before', '') + tuple([''] + [pct(x.c(False), t[1].c(False)) for x in t[2:]])))
    bad = sum(f.failed for f in p.gen.values())
    print('functions %d , copies %d , regions %d , not made %d' % (len(p.gen), len(ps[-1].fns) - len(ps[-1].gen), sum(len(f.rgn) for f in p.gen.values()), bad))
    cr = crossings(a.crossings) if a.crossings else {}
    if cr:
        print('\nleaving the aot\'s code , in the run --aot-count was on')
        for i, (h, c) in enumerate(CROSS):
            n = sum(v for k, v in cr.items() if k[2] == i)
            print('%-26s%12d times x %5d = %10.1f million cycles' % (h, n, c, n * c / 1e6))
        for (pc, k, h), n in sorted(cr.items(), key=lambda y: (-y[1] * CROSS[y[0][2]][1], y[0]))[:a.n]:
            f = p.owner(int(pc, 16))
            print('  %s %-10s%-18s%12d  %10.1f million  %s' % (pc, k, CROSS[h][0], n, n * CROSS[h][1] / 1e6, f.name if f else '-'))
    if not a.counts:
        return kinds(a, names, t, 'static insns , cycles')
    jw, own = jit_sums(p, False)
    we = [jw, part(p, 'before', False)] + [part(q, 'final', False) for q in ps]
    t = [total(x) for x in we]
    gi = sum(p.runs(f, g[0]) * g[1] for f in p.gen.values() for g in f.g)
    table('weighed by runs : per guest insn (%.0f million ran)' % (gi / 1e6), [
        ('insns', [x.n(False) / gi for x in t], '%.3f'), ('cycles', [x.c(False) / gi for x in t], '%.3f'), ('+ the dispatch stub', [x.k['disp'][1] / gi for x in t], '%.3f'),
        ('calls of C / 1000', [1000 * x.cc / gi for x in t], '%.2f'), ('dispatches / 1000', [1000 * x.k['disp'][0] / 14 / gi for x in t], '%.2f'), ('pipe bytes / 1000', [1000 * x.pipe / gi for x in t], '%.1f')])
    print(row % (('cycles , against the jit', '') + tuple(pct(x.c(), t[0].c()) for x in t[1:])))
    print(row % (('against before', '', '') + tuple(pct(x.c(), t[1].c()) for x in t[2:])))
    if cr:
        c = sum(n * CROSS[k[2]][1] for k, n in cr.items())
        print('w/ what leaving the code cost%s%.3f cycles , %.2f %% more' % (' ' * 32, (t[-1].c() + c) / gi, 100 * c / t[-1].c()))
    kinds(a, names, t, 'weighed : insns , cycles per 100 guest insns', gi / 100)
    for q in a.f:
        for f in p.gen.values():
            if q in (f.name, '%08X' % f.pc):
                print('\n%s : entered %d times' % (f.name, p.runs(f, f.pc)))
                e = max(1, p.runs(f, f.pc))
                kinds(argparse.Namespace(kinds=True), names, [x.get(f.pc, Sum()) for x in we], 'insns , cycles per call', e)
    key = None
    if a.perf:
        j, o = perf(p, a.perf)
        T = sum(j.values()) + sum(o.values())
        base, new = collections.Counter(), [collections.Counter() for _ in we[1:]]
        gone = {f for q in ps for (f, _) in q.left}  # (no cycles left is a ratio too)
        ratio = lambda x, f: x[f].c(False) / we[0][f].c(False) if f in x and f in we[0] and we[0][f].c(False) and (x[f].c(False) or f in gone) else None
        known = 0
        for f, n in j.items():
            q = own.get(f)
            q = {f: 1.0} if not q or f in p.skip or not sum(q.values()) else q
            z = sum(q.values())
            for g, v in q.items():
                base[g] += n * v / z
                known += n * v / z if g not in p.skip and ratio(we[-1], g) is not None else 0
                for i, x in enumerate(we[1:]):
                    r = ratio(x, g) if g not in p.skip else None
                    new[i][g] += n * v / z * (r if r is not None else 1.0)
        d = sum(n for y, n in o.items() if y.startswith('stub_disp') or y == 'rt_c_disp')
        gp = sum(n for y, n in o.items() if y.startswith('stub_gpb'))
        rest = sum(o.values()) - d - gp
        disp = [d] + [d * x.k['disp'][1] / t[0].k['disp'][1] if t[0].k['disp'][1] else d for x in t[1:]]
        burst = [gp] + [gp * x.pipe / t[0].pipe if t[0].pipe else gp for x in t[1:]]
        code = [sum(base.values())] + [sum(x.values()) for x in new]
        tot = [x + y + z + rest for x, y, z in zip(code, disp, burst)]
        table('scaled by the measured time (%d samples of the cpu thread) : %% of the jit\'s run' % T, [
            ('translated code', [100 * x / T for x in code], '%.2f'), ('dispatch', [100 * x / T for x in disp], '%.2f'), ('pipe bursts', [100 * x / T for x in burst], '%.2f'),
            ('C , not changed', [100 * rest / T] * len(tot), '%.2f'), ('all', [100 * x / T for x in tot], '%.2f')])
        # what a function takes above k x its estimated cycles is stalls (misses) , k from the quickest part of the time
        ram = lambda x: sum(x.k[k][0] for k in ('ramld', 'ramst'))
        fs = sorted((f for f in base if f not in p.skip and ratio(we[-1], f) is not None), key=lambda f: base[f] / we[0][f].c(False))
        rows, half = [], sum(base[f] for f in fs)
        for how in ('stay', 'as ram accesses'):
            for qn in (0.5, 0.25, 0.1):
                q = 0
                for f in fs:
                    q += base[f]
                    if q >= qn * half:
                        k = base[f] / we[0][f].c(False)
                        break
                v = [100.0]
                for i, x in enumerate(we[1:]):
                    d = 0
                    for f in fs:
                        r = ratio(x, f)
                        if r is None:
                            continue
                        run = min(base[f], k * we[0][f].c(False))
                        m = min(1, ram(x[f]) / ram(we[0][f])) if how != 'stay' and ram(we[0][f]) else 1
                        d += run * r + (base[f] - run) * m - base[f] * r
                    v.append(100 * (tot[i + 1] + d) / T)
                rows.append(('%s , k at %d %%' % (how, 100 * qn), v, '%.2f'))
        table('all , if a part of the time is stalls : they stay , or get less as the accesses to ram do', rows)
        print('of the translated code %.1f %% has a ratio , the rest is taken as it was' % (100 * known / max(1, sum(base.values()))))
        # is the estimate any good : measured time / estimated cycles of the jit's code , by function , 1 = as all of them together
        z = sum(we[0][f].c(False) for f in base if f in we[0] and f not in p.skip) / max(1, sum(n for f, n in base.items() if f not in p.skip))
        r = sorted((n * z / we[0][f].c(False), n) for f, n in base.items() if f in we[0] and f not in p.skip and we[0][f].c(False))
        q, at, half = 0, [], sum(n for _, n in r)
        for x, n in r:
            q += n
            while len(at) < 3 and q >= half * (0.1, 0.5, 0.9)[len(at)]:
                at.append(x)
        print('measured / estimated , the jit\'s : 10 %% of the time below %.2f , half %.2f , 90 %% %.2f' % tuple(at))
        key = base
        cols = [base] + new
        print('\nfunctions , % of the cpu thread , then cycles a guest insn\n' + '%-28s' % '' + '%8s' * (2 * len(names)) % tuple(n[:7] for n in names * 2))
    else:
        key = collections.Counter({f: x.c(False) for f, x in we[1].items()})
        T, cols = max(1, sum(key.values())), [{f: x.c(False) for f, x in y.items()} for y in we]
        print('\nfunctions , cycles , % of before\'s , then a guest insn\n' + '%-28s' % '' + '%8s' * (2 * len(names)) % tuple(n[:7] for n in names * 2))
    for f, n in key.most_common(a.n):
        g = p.gen[f]
        q = sum(p.runs(g, x[0]) * x[1] for x in g.g)
        print('%-28s' % g.name[:28] + ''.join('%8.2f' % (100 * x.get(f, 0) / T) for x in cols) + ''.join('%8.2f' % (y[f].c(False) / q if q and f in y else 0) for y in we))


def kinds(a, names, t, head, per=1):
    if not a.kinds:
        return
    print('\n%s\n' % head + '%-10s' % '' + '%18s' * len(names) % tuple(names))
    ks = sorted({k for x in t for k in x.k}, key=lambda k: -max(x.k[k][1] if k in x.k else 0 for x in t))
    for k in ks:
        print('%-10s' % k + ''.join('%9.2f%9.2f' % ((x.k[k][0] / per, x.k[k][1] / per) if k in x.k else (0, 0)) for x in t))


if __name__ == '__main__':
    main()
