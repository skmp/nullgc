#!/usr/bin/env python3
#the planted bugs of crl_fog (docs/fpga/RTL.md 7.3) : each one a one-line change of the rtl , then fog_tb --iters 400000
#(the failures it counts) ; prints the table of RTL.md 6.10 . the rtl is restored after each bug .
#  fpga/sim/fog/plant.py build_dir [bug index ...]
import os, re, shutil, subprocess, sys

R = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'rtl', 'fog') + '/'
B = os.path.abspath(sys.argv[1])
bugs = [
 ('the sticky bit dropped', 'crl_fog.sv', "assign y11  = (s10_dg ? 15'd0 : al11) | 15'(st11);", "assign y11  = s10_dg ? 15'd0 : al11;"),
 ('a R\'s exponent not held at 255', 'crl_fog.sv', "s7_e  <= $signed(e7) > 255 ? 10'd255 : e7;", "s7_e  <= e7;"),
 ('x | 1 as x', 'crl_fog.sv', "s2_dx  <= {3'd0, s1_x, 1'b1} + {s1_oc[11], s1_oc};", "s2_dx  <= {3'd0, s1_x, 1'b0} + {s1_oc[11], s1_oc};"),
 ('the rom slope\'s sign', 'crl_fog.sv', "s5_x  <= 13'(({rb5, 3'd0} - {8'd0, ra5} - {8'd0, rc5}) >> 7);", "s5_x  <= 13'(({rb5, 3'd0} + {8'd0, ra5} + {8'd0, rc5}) >> 7);"),
 ('types 6 / 7 as 4 / 5', 'crl_fog.sv', "s13_ty <= s12_ty;", "s13_ty <= s12_ty[2] ? {2'b10, s12_ty[0]} : s12_ty;"),
 ('e 0 w/ m 2048 kept', 'crl_fog.sv', "s9_m  <= (e9[9] || e9 == 10'd0) && m9 == 12'd2048 ? 12'd0 : m9;", "s9_m  <= m9;"),
 ('the round w/o the carry', 'crl_fog.sv', "s12_s  <= s11_s + 16'(cy12 && s11_s[2:0] == 3'd7);", "s12_s  <= s11_s + 16'(s11_s[2:0] == 3'd7);"),
 ('no 2047 when the difference wraps', 'crl_fog.sv', "s12_w  <= !z12 && (w12 || s11_hi);", "s12_w  <= !z12 && s11_hi;"),
 ('ortho m kept at e <= 0', 'crl_fog.sv', "s7_m  <= s6_or && ($signed(e7) <= 0) ? 12'd0 : s6_p[23] ? s6_p[23:12] : s6_p[22:11];", "s7_m  <= s6_p[23] ? s6_p[23:12] : s6_p[22:11];"),
 ('k 0 as 1 (no - 12)', 'crl_fog.sv', "s8_e  <= !s7_rg ? s7_e : s7_kz ? s7_e - 10'd12 : s7_e + {6'd0, s7_kn} - 10'd9;", "s8_e  <= !s7_rg ? s7_e : s7_kz ? s7_e - 10'd9 : s7_e + {6'd0, s7_kn} - 10'd9;"),
 ('the lerp w/o its + 16', 'crl_fog.sv', "assign kk6 = s5_kp + 18'd16;", "assign kk6 = s5_kp;"),
 ('k[2j + 2] from word j + 1', 'crl_fog.sv', "assign hi4 = m_khi[{s3_sl, i4[3:1] - 3'(!i4[0])}];", "assign hi4 = m_khi[{s3_sl, i4[3:1]}];"),
 ('c read from slot 0', 'crl_fog.sv', "assign ce10 = m_c[s9_sl][18:11];", "assign ce10 = m_c[2'd0][18:11];"),
 ('bsh 24-31 as bsh & 15', 'crl_fog.sv', "s1_zs <= s0_z >> r_sh[s0_sl];", "s1_zs <= s0_z >> r_sh[s0_sl][3:0];"),
 ('F + (F >> 7) w/o the >> 7', 'crl_fog.sv', "assign f17 = {1'b0, o17} + {8'd0, o17[7]};", "assign f17 = {1'b0, o17};"),
 ('no 0 on a carry out of exponent 255', 'crl_fog.sv', "assign z12  = s11_hz || (cy12 && s11_hf) || s11_s == 16'd0 || s11_hs;", "assign z12  = s11_hz || s11_s == 16'd0 || s11_hs;"),
 ('the wrap to 2047 only at he under 11', 'crl_fog.sv', "assign w12  = s11_ln && s11_ls && s11_he < 8'd14 &&", "assign w12  = s11_ln && s11_ls && s11_he < 8'd11 &&"),
 ('idle w/o the output register', 'crl_fog.sv', "assign idle = !in_v && nq == '0;", "assign idle = nq == '0;"),
 ('i_rdy a word late (the fifo overruns)', 'crl_fog.sv', "i_rdy <= nq + (QLG+1)'(acc) - (QLG+1)'(pop) <= (QLG+1)'(D - 2);", "i_rdy <= nq + (QLG+1)'(acc) - (QLG+1)'(pop) <= (QLG+1)'(D);"),
 ('the rom w/o its output register', 'crl_fog_rcp.sv', "rd <= rq;", "rd <= mem[ra];"),
 ('k0 of the quad after', 'crl_fog.sv', "s4_k0 <= s4r_k0;", "s4_k0 <= k04;"),
 ('the aligned smaller of the quad after', 'crl_fog.sv', "- {1'b0, s10a_y} :", "- {1'b0, y11} :"),
 ('the factor\'s valid a stage early', 'crl_fog.sv', "assign fv = sv[LAT-2];", "assign fv = sv[LAT-3];"),
]
sel = [int(x) for x in sys.argv[2:]] if len(sys.argv) > 2 else range(len(bugs))


def run(cmd):
	r = subprocess.run(cmd, shell=True, capture_output=True, text=True)
	return r.stdout + r.stderr


for i in sel:
	name, f, a, b = bugs[i]
	p = R + f
	shutil.copy(p, p + '.plant')
	try:
		s = open(p).read()
		assert s.count(a) == 1, name
		open(p, 'w').write(s.replace(a, b))
		o = run('cd %s && nice cmake --build . --target fog_tb -j 4 2>&1 | grep -E "error|Error" ; fpga/sim/fog/fog_tb --iters 400000' % B)
		m = re.search(r'crl_fog: .* : (\d+) failures', o)
		e = re.search(r'%Error: .*?(crl_fog: .*)', o)#a simulation assertion of the rtl stops the bench
		print('%2d | %s | %s' % (i, name, m.group(1) if m else 'stops: ' + e.group(1) if e else 'no summary: ' + o.strip().split('\n')[-1]), flush=True)
	finally:
		shutil.move(p + '.plant', p)
		os.utime(p)#newer than the planted build's
run('cd %s && nice cmake --build . --target fog_tb -j 4' % B)
