#!/usr/bin/env python3
"""jit_hot.sh's : the hottest translated blocks from an NGC_JIT_PROF dump (x.a , src/gc/jit/jit_prof.h) and perf samples (x.s).
a block is looked up by address and time : the tcb is used again after a flush , perf's own map doesn't know"""
import argparse, bisect, collections, os, struct, subprocess, tempfile
from jit_prof import load
ap = argparse.ArgumentParser()
ap.add_argument('x')
ap.add_argument('-n', type=int, default=30)
ap.add_argument('-b', help='guest pc : its host code')
ap.add_argument('--objdump', default='arm-linux-gnueabihf-objdump')
a = ap.parse_args()
ops, blocks, _ = load(a.x + '.a')
blocks.sort(key=lambda b: (b.at, b.t))
ats = [b.at for b in blocks]
mx = max(4*b.nw for b in blocks)
total = hit = 0
for l in open(a.x + '.s', errors='replace'):
    f = l.split()
    if len(f) < 3: continue
    s, ns = f[1].rstrip(':').split('.')
    t = int(s)*10**9 + int(ns); ip = int(f[2], 16); total += 1
    best = None
    i = bisect.bisect_right(ats, ip) - 1
    while i >= 0 and blocks[i].at > ip - mx:
        b = blocks[i]
        if ip < b.at + 4*b.nw and b.t <= t and (best is None or b.t > best.t): best = b
        i -= 1
    if best:
        best.cy[(ip - best.at) >> 2] += 1; hit += 1
if not hit: raise SystemExit('no samples in translated code')
if a.b:
    pc = int(a.b, 16)
    m = [b for b in blocks if b.pc == pc and sum(b.cy)]
    if not m: raise SystemExit('%08X : no samples in a block there (a block starts at the pc listed)' % pc)
    b = max(m, key=lambda b: sum(b.cy)); n = sum(b.cy)
    print('%s %08X : %d guest , %d host instructions , %.2f%% of the translated code\'s cycles%s' % (
        'region' if b.rgn else 'block', b.pc, b.ng, b.nw, 100*n/hit, ' (the hottest of %d translations)' % len(m) if len(m) > 1 else ''))
    with tempfile.NamedTemporaryFile(suffix='.bin', delete=False) as f: f.write(struct.pack('<%dI' % b.nw, *b.w))
    try:
        d = subprocess.run([a.objdump, '-D', '-b', 'binary', '-marm', '-Mreg-names-std', '--adjust-vma=0x%x' % b.at, f.name],
                           capture_output=True, text=True, check=True).stdout
    finally: os.unlink(f.name)
    for l in d.splitlines():
        p = l.split('\t', 2)
        if len(p) < 3: continue
        i = (int(p[0].strip().rstrip(':'), 16) - b.at) >> 2; op, g, _, cold, _ = b.tag[i]
        print('%6s  %8x  %-36s ; %s%s' % ('%.2f%%' % (100*b.cy[i]/n) if b.cy[i] else '', b.at + 4*i, p[2].split(';')[0].replace('\t', ' ').strip(),
              ops[op] if op < len(ops) else '-', ' cold' if cold else ''))
else:
    r = collections.defaultdict(lambda: [0, 0, 0, 0])
    for b in blocks:
        e = r[b.pc, b.rgn]; e[0] += sum(b.cy); e[1] = max(e[1], b.ng); e[2] = max(e[2], b.nw); e[3] += 1
    print('%d samples , %.1f%% in translated blocks (the rest : gx thread , C , stubs)' % (total, 100*hit/total))
    print('%7s %7s  %-6s %-8s %6s %6s %5s' % ('of jit', 'cum', '', 'pc', 'guest', 'host', 'times'))
    cum = 0
    for (pc, rgn), e in sorted(r.items(), key=lambda z: -z[1][0])[:a.n]:
        if not e[0]: break
        cum += e[0]
        print('%6.2f%% %6.1f%%  %-6s %08X %6d %6d %5d' % (100*e[0]/hit, 100*cum/hit, 'region' if rgn else 'block', pc, e[1], e[2], e[3]))
