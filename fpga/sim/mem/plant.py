#!/usr/bin/env python3
#the planted bugs of crl_mem (docs/fpga/RTL.md 7.3) : each one a one-line change of the rtl , then mem_fuzz (3 seeds)
#, mem_fuzz --deep and mem_fuzz --rate ; prints the table of RTL.md 6.13 . the rtl is restored after each bug .
#  fpga/sim/mem/plant.py build_dir [bug index ...]
import os, re, shutil, subprocess, sys

R = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'rtl', 'mem') + '/'
B = os.path.abspath(sys.argv[1])
P = B + '/fpga/sim/mem/'
bugs = [
 ('the route FIFO\'s master swapped as it fills', 'crl_mem_arb.sv', ".d({gi, n1(m_n[gi])})", ".d({rq == ($clog2(RQ) + 1)'(RQ - 1) ? gi ^ MW'(1) : gi, n1(m_n[gi])})"),
 ('a write burst\'s grant released a beat early', 'crl_mem_arb.sv', "!(take && left == 5'd1)", "!(take && left == 5'd2)"),
 ('the merge\'s CMASK inverted', 'crl_mem_te.sv', "(d[24 * j +: 24] & ~(pl ? mz : mc)) | ((pl ? vz : vc) & (pl ? mz : mc))", "(d[24 * j +: 24] & (pl ? mz : mc)) | ((pl ? vz : vc) & ~(pl ? mz : mc))"),
 ('tile 320 moved as 32 rows', 'crl_mem_te.sv', "bot <= te_t >= 9'd320;", "bot <= te_t >= 9'd321;"),
 ('a STORE ignoring tb_zw', 'crl_mem_te.sv', "z   = te_z && (te_op != 2'd1 || tb_zw);", "z   = te_z;"),
 ('wr_idle w/o the open burst', 'crl_mem_arb.sv', "assign wr_idle = !av_wr && !lock;", "assign wr_idle = !av_wr;"),
 ('te_done before the port took the last beat', 'crl_mem_te.sv', "wc == '0 && !o_mw;", "wc == '0;"),
 ('the vi never granted', 'crl_mem_arb.sv', "if (q[0]) r[0] = 1'b1;", "if (1'b0) r[0] = 1'b1;"),
 ('the master taken this clock granted w/o room', 'crl_mem_arb.sv', "rrp(ok & ~(gr & {NM{!room}}), ", "rrp(ok, "),
 ('nv_idle w/ bursts outstanding', 'crl_mem_arb.sv', "assign nv_idle = nq == '0 && m_rv[NM-1:1] == '0;", "assign nv_idle = m_rv[NM-1:1] == '0;"),
 ('idle w/ an op running', 'crl_mem.sv', "assign idle = nv_idle && wr_idle && te_rdy;", "assign idle = nv_idle && wr_idle;"),
 ('the gate w/o the burst it is inside', 'crl_mem_arb.sv', "assign gm     = {NM{gate}} & GM & ~lmo;", "assign gm     = {NM{gate}} & GM;"),
 ('the gate only on the next grant', 'crl_mem_arb.sv', "assign rqv    = ((m_wr & WRM) | (m_rd & ~m_wr)) & ~gm;", "assign rqv    = (m_wr & WRM) | (m_rd & ~m_wr);"),
 ('a read beat merged a clock before its valid', 'crl_mem_te.sv', ": rdq[24 * j +: 24];", ": m_rd_d[32 * j +: 24];"),
 ('a burst started w/ 31 words', 'crl_mem_te.sv', "if (mg_ff && !pop) wc32 <= wc[SW:5] != '0 || &wc[4:0];", "if (mg_ff && !pop) wc32 <= wc[SW:5] != '0 || &wc[4:1];"),
 ('32 words still there after one went', 'crl_mem_te.sv', "wc32 <= wc[SW:5] != '0 && wc != (SW + 1)'(32);", "wc32 <= wc[SW:5] != '0;"),
 ('a write burst at the read side\'s row', 'crl_mem_te.sv', "wgo ? wb : sb[7:5], 9'd0", "sb[7:5], 9'd0"),
 ('beat w/o the write beats', 'crl_mem_arb.sv', "beat <= av_rv || (av_wr && !av_wait);", "beat <= av_rv;"),
]
sel = [int(x) for x in sys.argv[2:]] if len(sys.argv) > 2 else range(len(bugs))


def run(cmd):
	r = subprocess.run(cmd, shell=True, capture_output=True, text=True)
	return r.stdout + r.stderr


def num(o, w):
	m = re.search(r': (\d+) ' + w, o)
	return m.group(1) if m else ('assert' if 'Assertion failed' in o or 'Error' in o else '?')


print('| bug | mem_fuzz s1 | s2 | s3 | deep | mem_rate |')
print('|-----|---:|---:|---:|---:|---:|')
for i in sel:
	name, f, a, b = bugs[i]
	p = R + f
	src = open(p).read()
	assert src.count(a) == 1, (name, src.count(a))
	shutil.copy(p, p + '.orig')
	try:
		open(p, 'w').write(src.replace(a, b))
		o = run(f'nice cmake --build {B} --target mem_fuzz -j 4 2>&1 | grep -E " error"')
		if o.strip():
			print(name, 'BUILD', o[:300])
			continue
		fz = [num(run(f'{P}mem_fuzz --iters 400 --seed {s} --stall {st}'), 'failures') for s, st in ((1, 0), (2, 20), (3, 50))]
		fz.append(num(run(f'{P}mem_fuzz --deep --iters 400 --seed 1'), 'failures'))
		rt = num(run(f'{P}mem_fuzz --rate'), 'failures')
		print('| %s | %s | %s |' % (name, ' | '.join(fz), rt), flush=True)
	finally:
		shutil.move(p + '.orig', p)
		os.utime(p)
run(f'nice cmake --build {B} --target mem_fuzz -j 4')
