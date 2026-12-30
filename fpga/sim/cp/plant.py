#!/usr/bin/env python3
#planted bugs in the cp's reset , its memory master's hold and the setup unit's vertex tags : each one a one-line change of the rtl ,
#then the benches that should see it (the numbers : their failures ; assert : one of the rtl's own checks ;
#hang : it stops) . the rtl is
#restored after each bug .
#  fpga/sim/cp/plant.py build_dir [bug index ...] (a ninja build)
import os, re, shutil, subprocess, sys

R = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'rtl') + '/'
B = os.path.abspath(sys.argv[1])
xr = ' +verilator+rand+reset+2 +verilator+seed+9'
SU = ['su/su --iters 20000 --stall 30', 'su/su --iters 20000 --stall 80 --seed 3']
MM = ['cp/cp_mm --iters 5000 --seed 1 --stall 25' + xr]
CP = ['cp/cp_sim --directed', 'cp/cp_xr --directed --seed 10' + xr]
bugs = [
 ('a busy slot\'s tag overwritten', 'su/crl_su_vc.sv', "if (miss && !busy) tag[ap]", "if (miss) tag[ap]", SU),
 ('a tag never written on a waiting request', 'su/crl_su_vc.sv', "if (miss && !busy) tag[ap]", "if (miss && !busy && !rq_v) tag[ap]", SU),
 ('a write burst begun under hold', 'cp/crl_cp_mm.sv', "(idle_c && !hold && wq_vr)", "(idle_c && wq_vr)", MM),
 ('go up in hold\'s first clock', 'cp/crl_cp.sv', "    go   <= !ir && !errs && !hold && !e_v && !sr_w;", "    go   <= !ir && !errs && !hold && !e_v;", CP),
 ('go up in hold', 'cp/crl_cp.sv', "    go_r <= !ir && !errs && !hold && !e_v && !sr_w;", "    go_r <= !ir && !errs && !e_v && !sr_w;", CP),
 ('the state slots not in SOFT_RESET', 'cp/crl_cp.sv', "ir_st <= rst || sr_s == 2'd2;", "ir_st <= rst;", CP),
 ('the slot loader\'s state not reset', 'cp/crl_cp_st.sv', "    if (rst) begin\n      st      <= R_IDLE;\n", "    if (rst) begin\n", CP),
 ('loading not reset', 'cp/crl_cp_st.sv', "      loading <= '0;\n", "", CP),
 ('the refs\' count not reset', 'cp/crl_cp_st.sv', "      rk      <= '0;\n", "", CP),
]
sel = [int(x) for x in sys.argv[2:]] if len(sys.argv) > 2 else range(len(bugs))


def run(cmd):
	r = subprocess.run(cmd, shell=True, capture_output=True, text=True, timeout=900)
	return r.stdout + r.stderr


missed = 0
for i in sel:
	name, f, a, b, checks = bugs[i]
	p = R + f
	shutil.copy(p, p + '.plant')
	try:
		s = open(p).read()
		assert s.count(a) == 1, name
		open(p, 'w').write(s.replace(a, b))
		o = run('nice ninja -C %s -j4 %s' % (B, ' '.join(sorted({c.split()[0].split('/')[1] for c in checks}))))
		if 'FAILED' in o:
			print('%2d | %s | BUILD %s' % (i, name, o[-300:]))
			missed += 1
			continue
		res = []
		for c in checks:
			o = run('%s/fpga/sim/%s' % (B, c))
			m = re.search(r': (\d+) failures', o)
			res.append('assert' if '%Error' in o else m.group(1) if m else 'hang' if 'never' in o else '?')
		missed += all(x in ('0', '?') for x in res)
		print('%2d | %s | %s' % (i, name, ' | '.join(res)), flush=True)
	finally:
		shutil.move(p + '.plant', p)
		os.utime(p)#newer than the planted build's
run('nice ninja -C %s -j4 su cp_mm cp_sim cp_xr' % B)
print('cp-plant: %d not seen' % missed)
sys.exit(missed != 0)
