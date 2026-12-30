#!/usr/bin/env python3
#the planted bugs of crl_pe4 (docs/fpga/RTL.md 7.3) : each one a one-line change of the rtl , then pe_fuzz (400 rounds)
#and pe_sim --fuzz 500 , and the vectors pe_sim_<name>.ngv found in the build (ctest records them) ; prints the table of
#fpga/rtl/pe/README.md . the rtl is restored after each bug .
#  fpga/sim/pe/plant.py build_dir [bug index ...]
import os, re, shutil, subprocess, sys

R = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'rtl', 'pe') + '/'
B = os.path.abspath(sys.argv[1])
P = B + '/fpga/sim/pe/'
bugs = [
 ('no hazard wait on S', 'crl_pe4.sv', "a_hz <= a_adv ? f_v && (hz_fa || hz_fb || hz_fx || hz_fc || hz_fs) : a_v ? hz_ab || hz_ax || hz_ac || hz_as\n            : f_v && (hz_fb || hz_fx || hz_fc || hz_fs);", "a_hz <= a_adv ? f_v && (hz_fa || hz_fb || hz_fx || hz_fc) : a_v ? hz_ab || hz_ax || hz_ac : f_v && (hz_fb || hz_fx || hz_fc);"),
 ('no hazard wait on X', 'crl_pe4.sv', "assign hz_fx = x_v && x_k == f_k && |(x_pm & f_m);", "assign hz_fx = 1'b0;"),
 ('no hazard wait on X for the quad in A', 'crl_pe4.sv', "assign hz_ax = x_v && x_k == a_k && |(x_pm & a_m);", "assign hz_ax = 1'b0;"),
 ('no hazard wait on B', 'crl_pe4.sv', "assign hz_fa = a_k == f_k && |(a_m & f_m);", "assign hz_fa = 1'b0;"),
 ('fog rounding without bit 7', 'crl_pe4.sv', " + 8'(a_fp[k][c][0])", ""),
 ('fog factor 256 as 0', 'crl_pe4.sv', "(f_f[8] ? 17'($signed(f_df[k][c])) << 8 : 17'd0)", "17'd0"),
 ('dither matrix entry', 'crl_pe4.sv', "BAYER = {2'd1, 2'd3, 2'd2, 2'd0}", "BAYER = {2'd1, 2'd2, 2'd3, 2'd0}"),
 ('late z without the z16 mask', 'crl_pe4.sv', "i_fmt == 3'd2 ? 8'd0 : in_z[24 * j +: 8]", "in_z[24 * j +: 8]"),
 ('write mask ignored', 'crl_pe4.sv', '(d_dw[k] & ~d_st.wm) | (nv & d_st.wm)', 'nv'),
 ('dst alpha bit 7', 'crl_pe4.sv', 's_o[k][31:24] = s_st.dav;', "s_o[k][31:24] = s_st.dav ^ 8'h80;"),
 ('logic op 6 as or', 'crl_pe4_pkg.sv', "4'd6:  return s ^ d;", "4'd6:  return s | d;"),
 ('late z ignored', 'crl_pe4.sv', 'b_zp[k]  = ztest(b_st.zf, b_z[k], b_dz[k]);', "b_zp[k]  = 1'b1;"),
 ('blend saturation off', 'crl_pe4.sv', "acc[16] ? 8'hFF : acc[15:8]", "acc[15:8]"),
 ('blend factor + v >> 7 missing', 'crl_pe4_pkg.sv', "f = {1'b0, v} + {8'd0, v[7]};", "f = {1'b0, v};"),
 ('clear stops one word short', 'crl_pe4.sv', "if (ccnt == 8'hFF) begin", "if (ccnt == 8'hFE) begin"),
 ('colour dirty only w/ wmask', 'crl_pe4.sv', 'if (|d_we) begin', "if (|d_we && |d_st.wm) begin"),
 ('load beat rotation', 'crl_pe4_buf.sv', "tb_wd[32 * (k ^ (32'(ty) << 1)) +: 24]", "tb_wd[32 * k +: 24]"),
 ('z lane bank', 'crl_pe4.sv', "zk       = {1'(k >> 1) ^ b_k[0], b_k[0], 1'(k & 1)};", "zk       = {1'(k >> 1), b_k[0], 1'(k & 1)};"),
 ('state slot of the quad', 'crl_pe4.sv', "assign i_bm  = m_bm[in_slot];", "assign i_bm  = m_bm[0];"),
 ('565 encode drops blue bit 3', 'crl_pe4_pkg.sv', "3'd2: return {8'd0, o[7:3], o[15:10], o[23:19]};", "3'd2: return {8'd0, o[7:3], o[15:10], o[23:20], 1'b0};"),
 ('pez retired a clock early (B)', 'crl_pe4.sv', "if (x_rt) pez_rn <= pez_rn + 1'b1;", "if (b_v && b_lp) pez_rn <= pez_rn + 1'b1;"),
 ('pez retired as taken (the old pez_busy)', 'crl_pe4.sv', "if (x_rt) pez_rn <= pez_rn + 1'b1;", "if (take && in_pez && in_lp) pez_rn <= pez_rn + 1'b1;"),
 ('pez retired w/o lp', 'crl_pe4.sv', "x_rt  <= b_v && b_lp;", "x_rt  <= b_v && b_pez;"),
 ('blend factor 1 as 0', 'crl_pe4_pkg.sv', "{f[8] || fs == 3'd1, f[7:0]}", "f"),
 ('the colour word decoded w/ the next quad\'s format', 'crl_pe4.sv', "x_d[k] <= dec(b_st.fmt, b_dw[k]);", "x_d[k] <= dec(a_st.fmt, b_dw[k]);"),
 ('SWAP w/ a quad in F', 'crl_pe4.sv', "assign empty  = !f_v && mt;", "assign empty  = mt;"),
 ('SWAP w/ a quad in D', 'crl_pe4.sv', "mt <= rst || !(f_v || a_v || b_v || x_v || c_v || s_v);", "mt <= rst || !(f_v || a_v || b_v || x_v || c_v);"),
 ('SWAP w/ a quad waiting in A', 'crl_pe4.sv', "mt <= rst || !(f_v || a_v || b_v || x_v || c_v || s_v);", "mt <= rst || !(f_v || b_v || x_v || c_v || s_v);"),
]
sel = [int(x) for x in sys.argv[2:]] if len(sys.argv) > 2 else range(len(bugs))
vecs = [t for t in ['unit', 'cube_tex', 'fbo', '3D_Light1', '240p_menu'] if os.path.exists(P + 'pe_sim_%s.ngv' % t)]


def run(cmd):
	r = subprocess.run(cmd, shell=True, capture_output=True, text=True)
	return r.stdout + r.stderr


def num(o, w):
	m = re.search(r': (\d+) ' + w, o)
	return m.group(1) if m else ('assert' if 'Assertion failed' in o else '?')


print('| bug | pe_fuzz | sim fuzz | vectors |')
print('|-----|--------:|---------:|---------|')
for i in sel:
	name, f, a, b = bugs[i]
	p = R + f
	src = open(p).read()
	assert src.count(a) == 1, (name, src.count(a))
	shutil.copy(p, p + '.orig')
	try:
		open(p, 'w').write(src.replace(a, b))
		o = run(f'nice cmake --build {B} -j 4 --target pe_fuzz pe_sim 2>&1 | grep -E " error"')
		if o.strip():
			print(name, 'BUILD', o[:300])
			continue
		fz = run(f'{P}pe_fuzz --iters 400')
		sf = run(f'{P}pe_sim --fuzz 500')
		vec = ['%s %s' % (t, num(run(f'{P}pe_sim -q {P}pe_sim_{t}.ngv'), 'mismatches')) for t in vecs]
		print('| %s | %s | %s | %s |' % (name, num(fz, 'failures'), num(sf, 'failures'), ', '.join(vec)), flush=True)
	finally:
		shutil.move(p + '.orig', p)
		os.utime(p)
run(f'nice cmake --build {B} -j 4 --target pe_fuzz pe_sim')
