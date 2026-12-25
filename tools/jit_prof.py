#!/usr/bin/env python3
"""NGC_JIT_PROF dumps + perf samples : where the translated code's cycles go (src/gc/jit/jit_prof.h)
  NGC_JIT_PROF=x.a perf record -k mono -e cycles:u -c 200003 -o x.pd nullGC_headless ..   (timed)
  NGC_JIT_PROF=x.b NGC_JIT_PROF_CNT=1 nullGC_headless ..                                  (counted)
  perf script -i x.pd -F tid,time,ip,sym --ns > x.s
  jit_prof.py x [-n blocks] [-b pc]     reads x.a x.b x.s"""
import sys, struct, bisect, collections, argparse
STUBS = [(0, 'toc'), (0x10, 'enter'), (0x30, 'link'), (0x60, 'disp'), (0x80, 'dispf'), (0xC0, 'cont'), (0xE0, 'time'),
         (0x130, 'stale'), (0x150, 'fmslow'), (0x1C0, 'evall'), (0x230, 'gpmiss'), (0x2A0, 'gpburst')]
class Blk: pass
def load(p):
    d = open(p, 'rb').read(); o = 0; ops = []; bl = []; cnt = ()
    while o + 8 <= len(d):
        k = d[o:o+4]; n, = struct.unpack_from('<I', d, o+4); o += 8
        if k == b'OPS ': ops = [x.decode() for x in d[o:o+n].split(b'\0')[:-1]]
        elif k == b'CNT ': cnt = struct.unpack_from('<%dI' % (n//4), d, o)
        elif k == b'BLK ':
            h = struct.unpack_from('<12I', d, o); b = Blk(); q = o + 48
            b.t = h[0] | h[1] << 32; b.pc, b.mtag, b.rgn, b.at, b.pre, b.nw, b.ng, b.nb, b.c0 = h[2:11]
            g = struct.unpack_from('<%dI' % (2*b.ng), d, q); q += 8*b.ng
            b.g = list(zip(g[::2], g[1::2])); b.w = struct.unpack_from('<%dI' % b.nw, d, q); q += 4*b.nw
            t = struct.unpack_from('<' + 'HHBBH'*b.nw, d, q)
            b.tag = [t[i:i+5] for i in range(0, 5*b.nw, 5)]; b.cy = [0]*b.nw; bl.append(b)
        o += n
    return ops, bl, cnt
def cat(op, x, cold, pc_op):
    if cold: return 'cold tails'
    if op == 'h_ldctx': return 'ctx load' if x < 512 else 'frame load'
    if op == 'h_stctx': return 'ctx store' if x < 512 else 'frame store'
    if op in ('h_fill', 'h_spill'): return 'spill/fill'
    if op in ('h_gblk', 'h_gchg'): return 'cycle count/check'
    if op.startswith('h_exit'): return 'exits'
    if op in ('h_interp', 'a32_evcall', 'a32_evcallv'): return 'calls to C'
    if op in ('h_copy', 'h_pinrd', 'h_pinwr'): return 'reg copies'
    if op == 'h_const': return 'constants'
    if op == 'a32_hptr': return 'address masking'
    if op.startswith('a32_fld') or op.startswith('a32_fst') or op in ('a32_fmld', 'a32_fmst', 'a32_fmld2', 'a32_fmst2'): return 'ram access (mask + access)'
    if op.startswith('a32_hld') or op.startswith('a32_hst'): return 'ram access (1 insn)'
    if op.startswith('a32_gp') or op.startswith('a32_gst'): return 'gather pipe'
    if op in ('h_br', 'a32_bcc'): return 'branches'
    if op in ('a32_cmp', 'a32_cmn', 'a32_tst') or 'cr' in op[4:6] or op == 'a32_fcc': return 'compares / cr'
    if op in ('a32_ffcvs', 'a32_ffcvd', 'a32_fsbits', 'a32_fsldq', 'a32_fppk', 'a32_fpst', 'a32_ffcvp'): return 'fp format moves'
    if op[:5] in ('a32_f',): return 'fp math'
    return 'int alu'
def main():
    ap = argparse.ArgumentParser(); ap.add_argument('x'); ap.add_argument('-n', type=int, default=40); ap.add_argument('-b'); a = ap.parse_args()
    ops, A, _ = load(a.x + '.a'); _, B, cnt = load(a.x + '.b')
    #blocks by address , the newest first
    byat = sorted(A, key=lambda b: (b.at, b.t)); ats = [b.at for b in byat]; base = (min(ats) & ~0xFFF) - 0x1000
    top = max(b.at + 4*b.nw for b in A); mx = max(4*b.nw for b in A)
    th = collections.Counter(); sy = collections.Counter(); st = collections.Counter(); N = 0; tl = collections.Counter()
    for l in open(a.x + '.s', errors='replace'):
        f = l.split(None, 3)
        if len(f) < 3: continue
        tid = int(f[0]); s, ns = f[1].rstrip(':').split('.'); t = int(s)*10**9 + int(ns); ip = int(f[2], 16); sym = f[3].strip() if len(f) > 3 else '?'
        N += 1; th[tid] += 1
        if ip < base or ip >= top: sy[tid, sym.split('(')[0]] += 1; continue
        if ip < base + 0x1000:
            st[STUBS[bisect.bisect_right([x[0] for x in STUBS], ip - base) - 1][1]] += 1; sy[tid, '#stubs'] += 1; continue
        i = bisect.bisect_right(ats, ip) - 1; best = None
        while i >= 0 and byat[i].at > ip - mx:
            b = byat[i]
            if ip < b.at + 4*b.nw and b.t <= t and (best is None or b.t > best.t): best = b
            i -= 1
        sy[tid, '#jit code'] += 1
        if best: best.cy[(ip - best.at) >> 2] += 1
        else: st['lost'] += 1
    print('samples', N, ' lost', st['lost'])
    for tid, n in th.most_common(5):
        print('\nthread %d : %.1f%% of all cycles' % (tid, 100*n/N))
        for (t, s), k in sorted(((x, y) for x, y in sy.items() if x[0] == tid), key=lambda z: -z[1])[:26]: print('  %6.2f%%  %s' % (100*k/n, s))
    C = sum(sum(b.cy) for b in A); ct = max((n, t) for (t, s), n in sy.items() if s == '#jit code')[1]; TT = th[ct]
    print('\nstubs , %% of the cpu thread : ', ', '.join('%s %.2f' % (k, 100*v/TT) for k, v in st.most_common()))
    #the counted run's executions
    ex = collections.defaultdict(lambda: [0, 0, 0]); wn = collections.Counter(); wc = collections.Counter(); runs = {}
    for b in B:
        c = [cnt[b.c0 + i] if b.c0 + i < len(cnt) else 0 for i in range(b.nb)]; h = gi = 0; last = None
        for i, (op, g, bk, cold, x) in enumerate(b.tag):
            if op >= 0xFFFE or cold: continue
            if i < b.pre // 4: continue
            h += c[bk]; o = ops[op]; wn[cat(o, x, 0, 0)] += c[bk]
            if o in ('h_gblk', 'h_gchg') and (bk, g) != last: gi += c[bk]*x; last = (bk, g)
        e = ex[b.pc, b.rgn]; e[0] += c[0] if b.nb else 0; e[1] += gi; e[2] += h
    for b in A:
        for (op, g, bk, cold, x), n in zip(b.tag, b.cy):
            if n: wc['tails / entry' if op == 0xFFFF else cat(ops[op], x, cold, 0)] += n
    G = sum(e[1] for e in ex.values()); H = sum(e[2] for e in ex.values()); per = 200003
    print('\njit code : %.2f G guest insns , %.2f G host insns (%.2f a guest insn) , %.2f G cycles (%.2f a guest insn , cpi %.2f)' % (G/1e9, H/1e9, H/G, C*per/1e9, C*per/G, C*per/H))
    print('\n%-28s %8s %8s %6s' % ('kind', '% cycles', '% insns', 'cpi'))
    for k, n in wc.most_common(): print('%-28s %7.2f%% %7.2f%% %6.2f' % (k, 100*n/C, 100*wn[k]/H, n*per/wn[k] if wn[k] else 0))
    R = collections.defaultdict(lambda: [0, 0, 0, 0])
    for b in A:
        r = R[b.pc, b.rgn]; r[0] += sum(b.cy); r[1] = max(r[1], b.ng); r[2] = max(r[2], b.nb); r[3] += 1
    print('\nby tier : ' + ' , '.join('%s %.1f%%' % (n, 100*sum(r[0] for k, r in R.items() if k[1] == t)/C) for t, n in ((0, 'blocks'), (1, 'regions'))))
    print('\n %3s %-10s %4s %4s %6s %6s %10s %8s %7s %7s %5s' % ('#', 'pc', 'ng', 'nb', '%jit', 'cum', 'entries', 'G guest', 'host/g', 'cyc/g', 'cpi'))
    cum = 0
    for i, (k, r) in enumerate(sorted(R.items(), key=lambda z: -z[1][0])[:a.n]):
        e = ex.get(k, [0, 0, 0]); cum += r[0]
        print(' %3d %s%08X %4d %4d %5.2f%% %5.1f%% %10d %8.3f %7.2f %7.2f %5.2f' % (i, 'r' if k[1] else 'b', k[0], r[1], r[2], 100*r[0]/C, 100*cum/C, e[0], e[1]/1e9, e[2]/max(e[1], 1), r[0]*per/max(e[1], 1), r[0]*per/max(e[2], 1)))
if __name__ == '__main__': main()
