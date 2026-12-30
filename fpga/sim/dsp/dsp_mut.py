#!/usr/bin/env python3
"""Planted bugs : does the bench see them ? Each is put into fpga/rtl/dsp , the bench built and the checks run till one
fails , the file put back . Not a ctest (a build each) .
usage : dsp_mut.py build-dir [first [last]]"""
import subprocess , sys , os
root = os.path.abspath(os.path.join(os.path.dirname(__file__), "../../.."))
rtl = root + "/fpga/rtl/dsp/"
S = [["dsp_tb", "--single", "%d/8" % i, "--iters", "15"] for i in range(8)]
R = [["dsp_tb", "--random", "--iters", "8000", "--seed", "9"], ["dsp_tb", "--random", "--iters", "8000", "--seed", "8", "--lat", "80"]]
P = [["dsp_tb", "--programs"]]
C = [["dsp_cdc_tb", "--iters", "30"]]
# file , what , w/ what , the checks in the order they are tried
muts = [
	("crl_dsp_alu.sv", "pr[31:20] != 12'hFFF", "1'b1", S + R),
	("crl_dsp_alu.sv", "s[18] && !tie", "s[18]", S + R),
	("crl_dsp_alu.sv", "w_p && w_fo", "1'b0", S + R),
	("crl_dsp_alu.sv", "am && r.mb != MB_M2", "am", S + R),
	("crl_dsp_alu.sv", "if (w_f && wo) srq[7] <= 1'b1;", "if (w_f) srq[7] <= wo;", S + R),
	("crl_dsp_sh.sv", "k[3] && k[2:0] != 3'd0", "k[3]", S + R),
	("crl_dsp_sh.sv", "ar && vn[39]", "vn[39]", S + R),
	("crl_dsp_alu.sv", "assign vs  = r.x[0];", "assign vs  = 1'b0;", S + R),
	("crl_dsp_alu.sv", "vm ? w & {16{lm[vs]}} : ac", "1'b0 ? w : ac", R),
	("crl_dsp_step.sv", "(tc & hot) != 0", "1'b1", S + R),
	("crl_dsp_step.sv", "up ? b[15:8] == 8'hFF : a[15:8]", "a[15:8]", S + R),
	("crl_dsp_agu.sv", "{g_d[15:8] == 8'hFF, g_d}", "{1'b0, g_d}", S + R),
	("crl_dsp_agu.sv", "g_we && !g_dr[4] && g_dr[3:0] == a.sr[3:0] ? g_d : rf", "rf", R),
	("crl_dsp_mem.sv", "one   <= ea0[15:10] == ea3[15:10];", "one   <= 1'b0;", S + R),
	("crl_dsp_mem.sv", "e_dram && l0[11:0] == e_sta[11:0] ? F_WQ", "1'b0 ? F_WQ", R),
	("crl_dsp_seq.sv", "|| (e_v && (e.fw || e.lzw)) || w_v;", "|| (e_v && (e.fw || e.lzw));", R),
	("crl_dsp_seq.sv", "!(fresh && !pd.two)", "1'b1", R + S),
	("crl_dsp_seq.sv", "ck && rep == 0 && xe != 0", "ck && xe != 0", R),
	("crl_dsp_seq.sv", "xw     <= 2'd2;", "xw     <= 2'd1;", R),
	("crl_dsp_seq.sv", "{1'b1, push[2], 2'b11}", "4'b1011", R),
	("crl_dsp_stk.sv", "if (!n[L]) n <= n + 1'b1;", "n <= n + 1'b1;", R),
	("crl_dsp_acc.sv", "sum[35:26] == {10{sum[35]}}", "1'b1", S + R),
	("crl_dsp_acc.sv", "g[10] || src == 2'd0", "g[10]", S + R),
	("crl_dsp_acc.sv", "s <= src == 2'd0 && ca[3:0] == 4'hF ? S_HEAD : cv ? S_F : S_C0;", "s <= cv ? S_F : S_C0;", R),
	("crl_dsp_acc.sv", "cv <= 1'b0;\n    if (rst)", "cv <= cv;\n    if (rst)", R),
	("crl_dsp.sv", "(a_ior || a_iow) && r_v && r_ior", "1'b0", R),
	("crl_dsp.sv", "(a_v && a_dma)", "1'b0", P),
	("crl_dsp.sv", "(a_ior && (acc_end || w_ioq))", "1'b0", R),
	("crl_dsp_dma.sv", "&& !ov}}, {4", "}}, {4", P),
	("crl_dsp_dma.sv", "{8'h0, x[2]} : ", "9'd0 : ", P),
	("crl_dsp_dma.sv", "& {32{!ovq}}", "", P),
	("crl_dsp_dma.sv", "rs <= s == M_REQ && rdy;", "rs <= 1'b0;", P),
	("crl_dsp_dma.sv", "rs <= s == M_REQ && rdy;", "rs <= s == M_RD && rv && last;", P),
	("crl_dsp_dma.sv", "wr && rdy ? k1 : k;", "k;", P),
	("crl_dsp_port.sv", "(mem_wait || (d_wr && !d_last))", "1'b0", P + R),
	("crl_dsp_port.sv", "if (fl) fc <= !fc;", "if (fl && od && oc) fc <= !fc;", P + R),
	("crl_dsp_port.sv", "assign d_rv   = rvq", "assign d_rv   = mem_rv", P),
	("crl_dsp_port.sv", "assign c_rv   = rvq", "assign c_rv   = mem_rv", P + R),
	("crl_dsp_port.sv", "assign fl     = rvq", "assign fl     = mem_rv", P + R),
	("crl_dsp_port.sv", "rq  <= mem_q;", "if (mem_rv && !rvq) rq <= mem_q;", P + R),
	("crl_dsp_top.sv", ".i_rv(n_rv)", ".i_rv(mem_rv)", C),
	("crl_dsp_top.sv", ".i_rd(n_rd)", ".i_rd(mem_rd && !mem_wait)", C),
	("crl_dsp_cache.sv", "tw == 2'b00 && ", "", P + R),
	("crl_dsp_cache.sv", "(s == F_IVC && h[gv_i]) || ", "", C + R),
	("crl_dsp_cache.sv", "((s == F_OUT || last) && way", "(last && way", P + R),
	("crl_dsp_io.sv", "bs == B_WAIT || bs == B_CLR}", "1'b0}", P),
	("crl_dsp_io.sv", "bc == 8'hFF && !m_busy", "bc == 8'hFF", P),
	("crl_dsp_io.sv", "if (a_idle) bs <= B_CLR;", "bs <= B_CLR;", P),
	("crl_dsp_cdc.sv", "go && (!iv || iv_rdy)", "go", C),
	("crl_dsp_cdc.sv", "if (h_v && !bz && !h_ack)", "if (h_v && !h_ack)", C),
	("crl_dsp_cdc.sv", "assign go    = d3 != ak;", "assign go    = ds[2] != d3;", C),
	("crl_dsp_cdc.sv", "assign a     = ar[2:0];", "assign a     = aq[2:0];", C),
	("crl_dsp_cdc.sv", "assign d     = dr;", "assign d     = dq;", C),
]
b = sys.argv[1]
first = int(sys.argv[2]) if len(sys.argv) > 2 else 0
last = int(sys.argv[3]) if len(sys.argv) > 3 else len(muts) - 1
missed = 0
for i, (f, a, w, checks) in enumerate(muts):
	if i < first or i > last:
		continue
	src = open(rtl + f).read()
	if src.count(a) < 1:
		sys.exit("%d : not in %s : %s" % (i, f, a))
	why = None
	try:
		open(rtl + f, "w").write(src.replace(a, w, 1))
		for t in sorted({c[0] for c in checks}):
			r = subprocess.run(["ninja", "-C", b, "-j3", t], capture_output=True, text=True)
			if r.returncode:
				why = "doesn't build"
				print(r.stdout[-1500:])
		for c in checks:
			if why:
				break
			try:
				if subprocess.run([b + "/fpga/sim/dsp/" + c[0]] + c[1:], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=120).returncode:
					why = " ".join(c)
			except subprocess.TimeoutExpired:
				why = " ".join(c) + " (hangs)"
	finally:
		open(rtl + f, "w").write(src)
	missed += why is None
	print("%2d %-18s %-60s : %s" % (i, f, a.split("\n")[0][:60], why or "NOT SEEN"), flush=True)
print("dsp-mut: %d not seen" % missed)
