#!/usr/bin/env python3
#planted bugs of the units w/o a script of their own (isp_raster , tsp_att , tev ; docs/fpga/RTL.md 7.3) : each one a
#small change of the rtl , then the unit's bench ; prints a table : the bench's failures , or the assertion that stopped
#it . the rtl is restored after each bug .
#  fpga/sim/plant.py build_dir [bug index ...]
import os, re, shutil, subprocess, sys

H = os.path.dirname(os.path.abspath(__file__))
R = os.path.join(H, '..', 'rtl') + '/'
B = os.path.abspath(sys.argv[1])
RAS = 'isp_raster', 'isp_raster/isp_raster --iters 30000 --stall 30'
ATT = 'tsp_att', 'tsp_att/tsp_att --iters 400 --seed 5 --stall 90'
AT4 = 'tsp_att_d4n2', 'tsp_att/tsp_att_d4n2 --iters 400 --seed 5 --stall 30'
TEV = 'tev_tb', 'tev/tev_tb --iters 40000'
bugs = [
 (RAS, '3 dx as 2 dx', 'isp_raster/crl_isp_raster.sv', "s1d3[k] <= {kdx[k][19:0], 1'b0} + kdx[k][20:0];", "s1d3[k] <= {kdx[k][19:0], 1'b0};"),
 (RAS, '3 dx not held by a stall', 'isp_raster/crl_isp_raster.sv', "    if (rst) s1v <= 1'b0;\n", "    if (rst) s1v <= 1'b0;\n    for (int k = 0; k < 3; k++) s1d3[k] <= {kdx[k][19:0], 1'b0} + kdx[k][20:0];\n"),
 (RAS, 'the first block never the last', 'isp_raster/crl_isp_raster.sv', "r_re[te[A+7]] <= kw.bb[19:17] == kw.bb[14:12];", "r_re[te[A+7]] <= 1'b0;"),
 (RAS, 'the first row never the last', 'isp_raster/crl_isp_raster.sv', "r_rl[te[A+7]] <= kw.bb[9:6] == kw.bb[4:1];", "r_rl[te[A+7]] <= 1'b0;"),
 (RAS, 'the flags of the walked record', 'isp_raster/crl_isp_raster.sv', "re <= r_re[ip];", "re <= r_re[rp];"),
 (ATT, 'a victim w/o the pending count', 'tsp_att/crl_tsp_att.sv', "refc[rr] == 6'd0 && refd[rr] == 4'd0 && ", "refc[rr] == 6'd0 && "),
 (ATT, 'a store read not counted off', 'tsp_att/crl_tsp_att.sv', " - 4'(ut_v && ut_ctx == CW'(c));", ";"),
 (AT4, "q's tag from the task before (DIV 4)", 'tsp_att/crl_tsp_att_tc.sv', "rx = 2 / NF == 0 ?", "rx = 1'b0 ?"),
 (TEV, 'a context entered w/o the texels', 'tev/crl_tev.sv', "c_rem[cs]  <= adm ? h_n - 5'd1 : 5'd0;", "c_rem[cs]  <= h_n - 5'd1;"),
 (TEV, "the compare's a == b w/o bit 0", 'tev/crl_tev_alu.sv', "t5_eq[k] <= a[k] == b[k];", "t5_eq[k] <= a[k][7:1] == b[k][7:1];"),
 (TEV, "the compare w/o the sub's sign", 'tev/crl_tev_alu.sv', "t5_ng[k] <= neg;", "t5_ng[k] <= 1'b0;"),
]
sel = [int(x) for x in sys.argv[2:]] if len(sys.argv) > 2 else range(len(bugs))


def run(cmd):
	r = subprocess.run(cmd, shell=True, capture_output=True, text=True)
	return r.stdout + r.stderr


def build(t):
	return run(f'nice cmake --build {B} -j 4 --target {t} 2>&1 | grep -E " error|%Error"')


print('| unit | bug | bench |')
print('|------|-----|------:|')
for i in sel:
	(t, cmd), name, f, a, b = bugs[i]
	p = R + f
	src = open(p).read()
	assert src.count(a) == 1, (name, src.count(a))
	shutil.copy(p, p + '.orig')
	try:
		open(p, 'w').write(src.replace(a, b))
		o = build(t)
		if o.strip():
			print(name, 'BUILD', o[:300])
			continue
		o = run(f'{B}/fpga/sim/{cmd}')
		m, e = re.search(r'(\d+) failures', o), re.search(r'(crl_\w+: [^\n]*)', '\n'.join(l for l in o.split('\n') if 'Error' in l or 'Assertion' in l))
		print('| %s | %s | %s |' % (t, name, m.group(1) if m and not e else ('assert: ' + e.group(1)) if e else '?'), flush=True)
	finally:
		shutil.move(p + '.orig', p)
		os.utime(p)
for t in sorted({bugs[i][0][0] for i in sel}):
	build(t)
