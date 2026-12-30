#!/usr/bin/env python3
#planted bugs in the cp's reset , its memory master's hold , the setup unit's vertex tags and what the cp and the board take a clock
#late (idles , readies , the register port's decode , the raster's crossing) : each one a one-line change of the rtl ,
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
RND = ['cp/cp_sim --rand 60 --seed 1 --stall 30', 'cp/cp_s8 --rand 60 --seed 8 --stall 20']
VI = ['board/vi_sim --iters 2']
BRD = ['board/board_sim --vi 320:240:0:1 --lat 40:80 --seed 3', 'board/board_sim --480p --vi 640:480:0:0 --lat 40:80 --seed 3']
CP = ['cp/cp_sim --directed', 'cp/cp_xr --directed --seed 10' + xr]
bugs = [
 ('a busy slot\'s tag overwritten', 'su/crl_su_vc.sv', "if (miss && !busy) tag[ap]", "if (miss) tag[ap]", SU),
 ('a tag written only while a request waits', 'su/crl_su_vc.sv', "if (miss && !busy) tag[ap]", "if (miss && !busy && rq_v) tag[ap]", SU),
 ('a write burst begun under hold', 'cp/crl_cp_mm.sv', "(idle_c && !hold && wq_vr)", "(idle_c && wq_vr)", MM),
 ('go up in hold\'s first clock', 'cp/crl_cp.sv', "    go   <= !ir && !errs && !hold && !e_v && !sr_w;", "    go   <= !ir && !errs && !hold && !e_v;", CP),
 ('go up in hold', 'cp/crl_cp.sv', "    go_r <= !ir && !errs && !hold && !e_v && !sr_w;", "    go_r <= !ir && !errs && !e_v && !sr_w;", CP),
 ('the state slots not in SOFT_RESET', 'cp/crl_cp.sv', "ir_st <= rst || sr_s == 2'd2;", "ir_st <= rst;", CP),
 ('the slot loader\'s state not reset', 'cp/crl_cp_st.sv', "    if (rst) begin\n      st      <= R_IDLE;\n", "    if (rst) begin\n", CP),
 ('loading not reset', 'cp/crl_cp_st.sv', "      loading <= '0;\n", "", CP),
 ('the refs\' count not reset', 'cp/crl_cp_st.sv', "      rk      <= '0;\n", "", CP),
 ('refs done w/ the last one just taken', 'cp/crl_cp_iss.sv', "gc   <= 2'd3;", "gc   <= 2'd0;", RND),
 ('refs done w/ one just issued', 'cp/crl_cp_iss.sv', "if (pi_r && !pf_v && gc", "if (pi_r && gc", RND),
 ('slots freed w/ one just issued', 'cp/crl_cp_iss.sv', "if (fi_r && !pf_v && gc", "if (fi_r && gc", RND),
 ('a SEGMENT over in its first clock', 'cp/crl_cp.sv', "seg_on && !seg_gw && q_done", "seg_on && q_done", RND),
 ('a SEGMENT over w/ its list still read', 'cp/crl_cp.sv', "q_done && is_idle && rc_idle;", "is_idle && rc_idle;", RND),
 ('an invalidate asked for on', 'cp/crl_cp.sv', "inv_v <= !inv_tk;", "inv_v <= 1'b1;", CP),
 ('the header\'s entry written twice', 'cp/crl_cp_rec.sv', "ds == D_TX && !txl && s_none", "ds == D_TX && s_none", RND),
 ('the header\'s answer before its state is loaded', 'cp/crl_cp_rec.sv', "s_none && !loading[dss];", "s_none;", RND),
 ('a chunk\'s beats not counted', 'cp/crl_cp_list.sv', "(cg ? 4'd4 : 4'd0)", "(cg ? 4'd1 : 4'd0)", RND),
 ('the last entries\' read too long', 'cp/crl_cp_list.sv', "? 3'd4 : 3'(ntiles - ne);", "? 3'd4 : 3'd4;", RND),
 ('a vertex request over the waiting one', 'su/crl_su_vc.sv', "!busy && !rq_v && !fq_full", "!busy && !fq_full", SU),
 ('a register access taken twice', 'cp/crl_cp_reg.sv', "(rg_rd || rg_wr) && !ph && !sl_v", "(rg_rd || rg_wr) && !sl_v", CP),
 ('an access taken w/ APER_DATA\'s on', 'cp/crl_cp_reg.sv', "&& !ph && !sl_v &&", "&& !ph &&", CP),
 ('a base register written while RUN', 'cp/crl_cp_reg.sv', "rg_a == 8'h0D && !run;", "rg_a == 8'h0D;", CP),
 ('a line done taken w/ the toggle', 'board/crl_board_vi.sv', "    dl <= {done_band, done_line};", "    if (d1 != done_t) dl <= {done_band, done_line};", VI),
 ('the raster\'s config a bit off', 'board/crl_board.sv', ".cfg_on(vq[21]), .cfg_dbl(vq[20])", ".cfg_on(vq[21]), .cfg_dbl(vq[21])", BRD),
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
run('nice ninja -C %s -j4 su cp_mm cp_sim cp_xr cp_s8 vi_sim board_sim' % B)
print('cp-plant: %d not seen' % missed)
sys.exit(missed != 0)
