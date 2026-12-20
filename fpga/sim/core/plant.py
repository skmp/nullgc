#!/usr/bin/env python3
#the planted bugs of crl_core (docs/fpga/RTL.md 7.5) : each one a one-line change of the rtl , then core_sim on the
#vectors the ctests recorded (core_unit , core_cube_tex , core_fbo , core_3D_Light1 , core_240p_menu : run the core
#ctests first) until one fails ; prints the table of RTL.md 14 . the rtl is restored after each bug .
#  fpga/sim/core/plant.py build_dir [bug index ...]
import os, re, shutil, subprocess, sys

R = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'rtl') + '/'
B = os.path.abspath(sys.argv[1])
P = B + '/fpga/sim/core/'
bugs = [
 ('pe.zb not inverted', 'core/crl_core.sv', ".zb(!zb)", ".zb(zb)"),
 ('no drain tile (the last tile stored w/o its SWAP)', 'cp/crl_cp_seq.sv', "st   <= lastt ? Q_DSW : Q_T;", "st   <= lastt ? Q_DST : Q_T;"),
 ('a SWAP before the tile\'s load', 'cp/crl_cp_seq.sv', "          if (te_tbf) begin\n            ld_cnt", "          if (1'b1) begin\n            ld_cnt"),
 ('a ref before its state load', 'cp/crl_cp_iss.sv', "ic != wr_cnt && !loading[h[23:22]] &&", "ic != wr_cnt &&"),
 ('t_tv w/o lin (tap 0 only)', 'core/crl_core.sv', "(tp_c.lin || j == 0)", "(j == 0)"),
 ('t_tv w/o lin (every tap)', 'core/crl_core.sv', "(tp_c.lin || j == 0)", "1'b1"),
 ('t_pl k and lin swapped', 'core/crl_core.sv', "tp_c.k, tp_c.lin, tp_c.ok", "tp_c.lin, tp_c.k, tp_c.ok"),
 ('the inv mux stuck on the cp', 'core/crl_core.sv', "assign inv_v    = yi_v || ci_v;", "assign inv_v    = ci_v;"),
 ('the drain tile\'s SWAP w/o the STORE\'s tbf', 'cp/crl_cp_seq.sv', "(st == Q_DSW && ofree)", "st == Q_DSW"),
]
vec = ['unit', 'cube_tex', 'fbo', '3D_Light1', '240p_menu']
sel = [int(x) for x in sys.argv[2:]] if len(sys.argv) > 2 else range(len(bugs))


def run(cmd):
	r = subprocess.run(cmd, shell=True, capture_output=True, text=True)
	return r.stdout + r.stderr


print('| bug | ' + ' | '.join(vec) + ' |')
print('|-----|' + '---:|' * len(vec))
for i in sel:
	name, f, a, b = bugs[i]
	p = R + f
	src = open(p).read()
	assert src.count(a) == 1, (name, src.count(a))
	shutil.copy(p, p + '.orig')
	try:
		open(p, 'w').write(src.replace(a, b))
		#a clean verilation (a threaded model's partial rebuild can link stale objects)
		shutil.rmtree(P + 'CMakeFiles/core_sim.dir/Vcrl_core.dir', ignore_errors=True)
		o = run(f'nice make -j6 -C {B} core_sim 2>&1 | grep -E " error|%Error"')
		if o.strip():
			print(name, 'BUILD', o[:300])
			continue
		res = []
		for v in vec:
			o = run(f'{P}core_sim {P}core_{v}.ngv -q --max-clk 30000000')
			m = re.search(r'checks , (\d+) mismatches', o)
			n = m.group(1) if m else 'crash : ' + o.strip().split('\n')[-1][:80]
			if 'stopped' in o:
				n += ' (hang)'
			res.append(n)
			if n != '0':
				break
		res += ['-'] * (len(vec) - len(res))
		print('| %s | %s |' % (name, ' | '.join(res)), flush=True)
	finally:
		shutil.move(p + '.orig', p)
		os.utime(p)
shutil.rmtree(P + 'CMakeFiles/core_sim.dir/Vcrl_core.dir', ignore_errors=True)
run(f'nice make -j6 -C {B} core_sim')
