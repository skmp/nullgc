#!/usr/bin/env python3
#the planted bugs of crl_copy (docs/fpga/RTL.md 6.11 / 7.3) : each one a one-line change of the rtl , then copy_fuzz
#(60 random copies) , copy_fuzz --directed and 60 random ones cut by a reset first in a small guest ram w/ a short ddr3
#latency , GUEST_FWD 1 ; prints the table of RTL.md 6.11 . the rtl is restored after
#each bug . a bug the rtl's assertions see too : their count behind the failures (they don't stop the run) .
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
 ('overlap predicate g > S', 'crl_copy_xfb.sv', "gs  <= {4'd0, ls_g} >= cfg.stride[14:5]", "gs  <= {4'd0, ls_g} > cfg.stride[14:5]"),
 ('clear pair parity', 'crl_copy_clr.sv', "pn <= n[0] ^ cb;", "pn <= n[0] ^ !cb;"),
 ('box filter >> 1', 'crl_copy_tex.sv', "if (a_h4[0]) bp[0][8 * c +: 8] <= 8'((s0[c] + sum) >> 2);", "if (a_h4[0]) bp[0][8 * c +: 8] <= 8'((s0[c] + sum) >> 1);"),
 ('box filter overlap w/o staging', 'crl_copy.sv', "cn.stg    = !w_cp[14] && w_cp[9] && 15'({w_str, 5'd0}) < rowb;", "cn.stg    = 1'b0;"),
 ('invalidate range a line short', 'crl_copy.sv', "inv_hi   <= {4'd0, ra} + 32'(rowb_r);", "inv_hi   <= {4'd0, ra} + 32'(rowb_r) - 32'd32;"),
 ('cy_done w/o wr_idle', 'crl_copy.sv', "if (wr_idle && lr_empty && m_idle)", "if (lr_empty && m_idle)"),
 ('staging copy-back w/o the write wait', 'crl_copy_tex.sv', "if (cbi || wq_idle)", "if (1'b1)"),
 ('clear z test greater as less', 'crl_copy_pkg.sv', "3'd4: return z > o;", "3'd4: return z < o;"),
 ('clear whole rows to yf >= by1', 'crl_copy_clr.sv', "yf > by1", "yf >= by1"),
 ('rule (a) w/o the end of ram', 'crl_copy_xfb.sv', "gs && pnx && okn;", "gs && pnx;"),
 ('rule (a) w/o the field step', 'crl_copy_xfb.sv', "(cfg.fm != 2'd0 ? {11'd0, cfg.s, 1'b0} : {12'd0, cfg.s})", "{12'd0, cfg.s}"),
 ('stale line : a strip\'s last pairs', 'crl_copy_walk.sv', "g16 + 11'(4 * k + 5) < cfg.cw", "g16 + 11'(4 * k + 9) < cfg.cw"),
 ('stale line : pair 1 of an 8 pair tile', 'crl_copy_walk.sv', "(k != 0 || cfg.n != 4'd8", "(k != 3 || cfg.n != 4'd8"),
 ('stale line a row early', 'crl_copy_walk.sv', "ln_n <= i + 11'd1 == cfg.hsz;", "ln_n <= i + 11'd2 == cfg.hsz;"),
 ('lerp w/o its rounding', 'crl_copy_xfb.sv', " + 8'(p_r[k]);", ";"),
 ('row end : the compare taken before its sum', 'crl_copy.sv', "rk_v <= re_v;", "rk_v <= 1'b1;"),
 ('row end : the last copy\'s compare kept', 'crl_copy.sv', "          rk_v    <= 1'b0;\n", ""),
 ('row end : no block row count', 'crl_copy.sv', "if (nr != cfg.nby && rk_r)", "if (rk_r)"),
 ('load record\'s head only taken on its pop', 'crl_copy_fetch.sv', "if (!lr_v || lr_pop) lr_d <= lh_d;", "if (lr_pop) lr_d <= lh_d;"),
 ('load record\'s head over the last copy', 'crl_copy_fetch.sv', "else if (!lr_v || lr_pop) lr_v <= lh_v;", "else if (!lr_v || lr_pop) lr_v <= lh_v || lr_pop;"),
 ('copy-back\'s line a word late', 'crl_copy_tex.sv', "g_a     <= a_la;", "g_a     <= line_r;"),
 ('copy-back\'s word not held w/ the pipe', 'crl_copy_tex.sv', "ca_v <= st == T_CBD && fq_v;", "ca_v <= st == T_CBD;"),
 ('line test : the end of ram a line late', 'crl_copy_xfb.sv', "$signed({1'b0, lan}) <= $signed(limn)", "$signed({1'b0, lan}) <= $signed(lim)"),
 ('line test : the last line a line late', 'crl_copy_xfb.sv', "$signed({2'b00, pos}) > $signed(hlimn)", "$signed({2'b00, pos}) > $signed({2'b00, h8})"),
 ('clear : 2 rows from an odd y w/ the clamp', 'crl_copy_clr.sv', "hsz == 10'd1 && cb ? -13'sd1 : 13'sd1", "13'sd1"),
 ('clear : the last row of 16 from an odd y', 'crl_copy_clr.sv', "(s16 && !cb ? 13'sd1 : -13'sd1)", "-13'sd1"),
 ('setup : the last word not waited for', 'crl_copy.sv', "P_WD: ps <= P_WH;", "P_WD: ps <= P_NB;"),
 ('setup : the blocks not waited for', 'crl_copy.sv', "P_WH: ps <= P_NB;", "P_WH: ps <= P_SET;"),
 ('setup : a word\'s place a clock late', 'crl_copy.sv', "case (cd_i)", "case (wi)"),
 ('reset : the beats to come still counted', 'crl_copy.sv', "      out  <= '0;\n", ""),
 ('reset : the words taken still counted', 'crl_copy.sv', "      ps      <= P_IDLE;\n      wi      <= '0;\n", "      ps      <= P_IDLE;\n"),
 ('reset : the line writer\'s groups kept', 'crl_copy.sv', "if (rst) lr_cnt <= '0;\n    else if (lr_take)", "if (lr_take)"),
 ('row end : ram always 24 mb', 'crl_copy.sv', "rk_r <= re_r <= {1'b0, guest_size};", "rk_r <= re_r <= 33'h1800000;"),
 ('line test : ram always 24 mb', 'crl_copy_xfb.sv', "{1'b0, guest_size[27:0]} - {17'd0, cfg.gw, 1'b0}", "29'h1800000 - {17'd0, cfg.gw, 1'b0}"),
]
ND = 845
E = '+verilator+error+limit+1000000000'
sel = [int(x) for x in sys.argv[2:]] if len(sys.argv) > 2 else range(len(bugs))


def run(cmd):
	r = subprocess.run(cmd, shell=True, capture_output=True, text=True)
	return r.stdout + r.stderr


def num(o):
	m = re.search(r': (\d+) failures', o)
	a = len(re.findall(r'%Error', o))
	return (m.group(1) if m else '?') + (f' ({a} a)' if a else '') + (' (hang)' if 'copies hung' in o else '')


print('| bug | copy_fuzz (60) | directed (%d) | reset , 64 kb (60) |' % ND)
print('|-----|---------------:|--------------:|-------------------:|')
for i in sel:
	name, f, a, b = bugs[i]
	p = R + f
	src = open(p).read()
	assert src.count(a) >= 1, (name, src.count(a))
	shutil.copy(p, p + '.orig')
	try:
		open(p, 'w').write(src.replace(a, b))
		o = run(f'nice cmake --build {B} --target copy_fuzz -j 4 2>&1 | grep -E " error"')
		if o.strip():
			print(name, 'BUILD', o[:300])
			continue
		fz = run(f'timeout 1200 {P}copy_fuzz --iters 60 --seed 3 {E}')
		dr = run(f'timeout 1200 {P}copy_fuzz --directed --seed 4 {E}')
		rs = run(f'timeout 1200 {P}copy_fuzz --iters 60 --seed 6 --reset 100 --ram 65536 --lat 1:3 {E}')
		print('| %s | %s | %s | %s |' % (name, num(fz), num(dr), num(rs)))
		sys.stdout.flush()
	finally:
		shutil.move(p + '.orig', p)
		os.utime(p)#newer than the build : make rebuilds the restored rtl
run(f'nice cmake --build {B} --target copy_fuzz -j 4')
