#!/usr/bin/env python3
#the planted bugs of crl_copy (docs/fpga/RTL.md 6.11 / 7.3) : each one a one-line change of the rtl , then copy_fuzz
#(60 random copies) and copy_fuzz --directed , GUEST_FWD 1 ; prints the table of RTL.md 6.11 . the rtl is restored after
#each bug .
#  fpga/sim/copy/plant.py build_dir [bug index ...]
import os, re, shutil, subprocess, sys

R = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'rtl', 'copy') + '/'
B = os.path.abspath(sys.argv[1])
P = B + '/fpga/sim/copy/'
bugs = [
 ('ring parity', 'crl_copy_walk.sv', "s0_it.ra    = {par, i[3:0], m[2:0] - 3'd1};", "s0_it.ra    = {1'b0, i[3:0], m[2:0] - 3'd1};"),
 ('chroma left not carried across a strip', 'crl_copy_walk.sv', "s0_it.first = m == 4'd1 && g == 6'd0;", "s0_it.first = m == 4'd1;"),
 ('filter sum w/o the 255 clamp', 'crl_copy_walk.sv', "f_n[l][8 * c +: 8] = s[14] ? 8'hff : s[13:6];", "f_n[l][8 * c +: 8] = s[13:6];"),
 ('filter sum cut to 14 bits', 'crl_copy_walk.sv', "s = 15'(lo2[l][c]) + {hi2[l][c][10:0], 4'd0};", "s = 15'(lo2[l][c]) + {1'b0, hi2[l][c][9:0], 4'd0};"),
 ('CMASK inverted', 'crl_copy_fetch.sv', "ts_rd[0] ? ts_rd[25:2] : 24'd0", "ts_rd[0] ? ~ts_rd[25:2] : 24'd0"),
 ('18-bit line position', 'crl_copy_xfb.sv', "pos <= 19'(pos + 19'(cfg.s));", "pos <= 19'(18'(pos + 19'(cfg.s)));"),
 ('overlap predicate g > S', 'crl_copy_xfb.sv', "{4'd0, g} >= cfg.stride[14:5]", "{4'd0, g} > cfg.stride[14:5]"),
 ('clear pair parity', 'crl_copy_clr.sv', "par <= 1'((n + kk - 13'sd1) & 13'sd1);", "par <= 1'((n + kk) & 13'sd1);"),
 ('box filter >> 1', 'crl_copy_tex.sv', "if (a_h4[0]) bp[0][8 * c +: 8] <= 8'((s0[c] + sum) >> 2);", "if (a_h4[0]) bp[0][8 * c +: 8] <= 8'((s0[c] + sum) >> 1);"),
 ('box filter overlap w/o staging', 'crl_copy.sv', "cn.stg    = !w_cp[14] && w_cp[9] && 15'({w_str, 5'd0}) < rowb;", "cn.stg    = 1'b0;"),
 ('invalidate range a line short', 'crl_copy.sv', "inv_hi   <= {4'd0, ra} + 32'(rowb);", "inv_hi   <= {4'd0, ra} + 32'(rowb) - 32'd32;"),
]
sel = [int(x) for x in sys.argv[2:]] if len(sys.argv) > 2 else range(len(bugs))


def run(cmd):
	r = subprocess.run(cmd, shell=True, capture_output=True, text=True)
	return r.stdout + r.stderr


def num(o):
	m = re.search(r': (\d+) failures', o)
	return m.group(1) if m else '?'


print('| bug | copy_fuzz (60) | directed (449) |')
print('|-----|---------------:|--------------:|')
for i in sel:
	name, f, a, b = bugs[i]
	p = R + f
	src = open(p).read()
	assert src.count(a) >= 1, (name, src.count(a))
	shutil.copy(p, p + '.orig')
	try:
		open(p, 'w').write(src.replace(a, b))
		o = run(f'nice make -C {B} copy_fuzz 2>&1 | grep -E " error"')
		if o.strip():
			print(name, 'BUILD', o[:300])
			continue
		fz = run(f'timeout 1200 {P}copy_fuzz --iters 60 --seed 3')
		dr = run(f'timeout 1200 {P}copy_fuzz --directed --seed 4')
		print('| %s | %s | %s |' % (name, num(fz), num(dr)))
		sys.stdout.flush()
	finally:
		shutil.move(p + '.orig', p)
		os.utime(p)#newer than the build : make rebuilds the restored rtl
run(f'nice make -C {B} copy_fuzz')
