#!/bin/bash
#the de10-nano bitstream of clipper-rtl-lite (docs/fpga/BOARD.md 9) : the rtl as it is (crl_core's files as
#fpga/sim/core/CMakeLists.txt lists them , crl_board's , crl_de10's) , the project (clipper.qsf / .sdc /
#.qpf) in the build dir , quartus_sh --flow compile , the rbf (quartus_cpf , compressed : the de10-nano's msel) ,
#then each corner's worst slack per clock (setup , hold , recovery , removal) , the clocks' fmax and the
#unconstrained paths
#  build.sh [--clk "100.0 MHz"] [--oc "140.0 MHz"] [--seed n] [--strips n] [--report] [--check] [-o dir]
#--clk : the base core clock (crl_de10's CLK_FREQ , altera_pll's form , the one the sdc signs off) . --oc : the
#overclock , the pll's second output (CLK_OC , never timing closed ; default the base * 1.4 , rounded to what one vco
#makes w/ the base : 50 MHz * m / n in 600-1300 MHz , both outputs vco / c) . --seed : the fitter's seed (1) . --strips : crl_core's STRIPS (0 ; w/ 2 the core says VERSION 3) . --report : the
#timing summary of the compile already in the dir , again . --check : quartus only reads the rtl and elaborates it (under a
#minute , no bitstream) . -o : the build dir (else $NGC_BOARD_OUT , else
#/tmp/ngc-board-$USER) . QUARTUS_SH as fpga/synth/quartus.sh . results : <dir>/result.txt , timing.txt ,
#output_files/clipper.sof / .rbf
set -e
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../.." && pwd)
clk="100.0 MHz"
seed=1
strips=0
report=0
check=0
oc=
out=
while [ $# -gt 0 ]; do
	case "$1" in
	--clk) clk=$2; shift 2 ;;
	--oc) oc=$2; shift 2 ;;
	--seed) seed=$2; shift 2 ;;
	--strips) strips=$2; shift 2 ;;
	--report) report=1; shift ;;
	--check) check=1; shift ;;
	-o) out=$2; shift 2 ;;
	*) sed -n '2,13p' "$0" >&2; exit 2 ;;
	esac
done
#the pll : a vco that makes the base exactly (50 * m / n , n <= 10 for a pfd >= 5 MHz , c <= 512) and the counter
#nearest the overclock asked (or base * 1.4) ; the two in kHz for CLK_KHZ0 / 1
pll=$(awk -v b="${clk% MHz}" -v o="${oc% MHz}" 'BEGIN {
	if (o == "") o = b * 1.4
	be = -1
	for (n = 1; n <= 10; n++) for (m = 1; m <= 260; m++) {
		v = 50 * m / n
		if (v < 600 || v > 1300) continue
		c0 = v / b
		if (c0 > 512 || c0 - int(c0 + 0.5) > 1e-9 || int(c0 + 0.5) - c0 > 1e-9) continue
		for (c1 = 1; c1 <= 512; c1++) {
			e = v / c1 - o
			e = e < 0 ? -e : e
			if (be < 0 || e < be - 1e-9) { be = e; bv = v; bc0 = int(c0 + 0.5); bc1 = c1; bm = m; bn = n }
		}
	}
	if (be < 0) { print "none"; exit }
	printf "%.6f MHz|%d|%d|vco %.3f MHz (50 * %d / %d) , c %d / %d\n", bv / bc1, int(b * 1000 + 0.5), int(bv / bc1 * 1000 + 0.5), bv, bm, bn, bc0, bc1
}')
[ "$pll" != none ] || { echo "build.sh: no vco makes $clk exactly" >&2; exit 2; }
IFS='|' read -r oc khz0 khz1 vco <<< "$pll"
echo "build.sh: base $clk , overclock $oc ($vco)" 
cd "$root"
files=$(sed -n '/^set(core_rtl/,/)$/p' fpga/sim/core/CMakeLists.txt | sed 's/^set(core_rtl//; s/)$//' | tr -s ' \t' '\n' |
	awk 'NF { print "fpga/rtl/" $0 }')
files="$files $(for f in aud yuv lbuf vi vif lw cstub; do echo fpga/rtl/board/crl_board_$f.sv; done)"
files="$files fpga/rtl/board/crl_board.sv fpga/rtl/board/crl_board_rsync.sv fpga/rtl/board/crl_de10_term.sv
	fpga/rtl/board/crl_de10_csw.sv"
#the audio dsp (docs/fpga/DSP.md) : its files as its bench lists them , w/o the ones the core has
for f in $(sed -n '/^set(dsp_rtl/,/)$/p' fpga/sim/dsp/CMakeLists.txt | sed 's/^set(dsp_rtl//; s/)$//'); do
	case " $(echo $files) " in *" fpga/rtl/$f "*) ;; *) files="$files fpga/rtl/$f" ;; esac
done
files="$files fpga/rtl/board/crl_de10_dsp.sv fpga/rtl/board/crl_de10_adv.sv fpga/rtl/board/crl_de10.sv"
qsh=${QUARTUS_SH:-$(command -v quartus_sh || ls -d "$HOME"/altera_lite/*/quartus/bin/quartus_sh "$HOME"/intelFPGA_lite/*/quartus/bin/quartus_sh 2> /dev/null | tail -1)}
[ -x "$qsh" ] || { echo "build.sh: no quartus_sh (QUARTUS_SH)" >&2; exit 2; }
qbin=$(dirname "$qsh")
[ -n "$out" ] || out=${NGC_BOARD_OUT:-/tmp/ngc-board-$USER}
mkdir -p "$out"
out=$(cd "$out" && pwd)
abs=$(for f in $files; do echo "$root/$f"; done)
cd "$out"
[ $report = 1 ] || {
	rm -rf db incremental_db output_files
	cp "$here/clipper.qpf" "$here/clipper.sdc" .
	{
		cat "$here/clipper.qsf"
		echo
		for f in $abs; do echo "set_global_assignment -name SYSTEMVERILOG_FILE \"$f\""; done
		echo "set_global_assignment -name VERILOG_MACRO \"SYNTHESIS=1\""
		echo "set_parameter -name CLK_FREQ \"$clk\""
		echo "set_parameter -name CLK_OC \"$oc\""
		echo "set_parameter -name KHZ0 $khz0"
		echo "set_parameter -name KHZ1 $khz1"
		[ $strips = 0 ] || echo "set_parameter -name STRIPS $strips"
		echo "set_global_assignment -name SEED $seed"
	} > clipper.qsf
	#a name used before its declaration in a port list is a 1 bit wire of its own to quartus , only a warning
	implicit() { ! grep -E 'Warning \(10236\)' $1 >&2 || { echo "build.sh: implicit nets" >&2; exit 1; }; }
	if [ $check = 1 ]; then
		nice -n 10 "$qbin/quartus_map" --analysis_and_elaboration clipper > check.log 2>&1 ||
			{ grep -E '^ *Error' check.log >&2; echo "build.sh: quartus doesn't take the rtl ($out/check.log)" >&2; exit 1; }
		implicit check.log
		echo "build.sh: quartus takes the rtl"
		exit 0
	fi
	nice -n 10 "$qsh" --flow compile clipper > compile.log 2>&1 ||
		{ tail -30 compile.log >&2; echo "build.sh: the compile failed ($out/compile.log)" >&2; exit 1; }
	implicit compile.log
	#the compressed rbf (the de10-nano's msel , 01010 : fpp x32 w/ compression)
	nice -n 10 "$qbin/quartus_cpf" -c -o bitstream_compression=on output_files/clipper.sof output_files/clipper.rbf \
		> cpf.log 2>&1 || { tail -10 cpf.log >&2; echo "build.sh: quartus_cpf failed" >&2; exit 1; }
}
#each corner : the worst slack of each clock and check , the fmax , the unconstrained paths
#the overclock's informational pass : the sdc w/ the base and the overclock swapped
sed -e '/^set clk /s/general\\\[0\\\]/general\\[1\\]/' -e '/^set clk_oc /s/general\\\[1\\\]/general\\[0\\]/' \
	clipper.sdc > clipper_oc.sdc
cat > t.tcl << 'EOF'
project_open clipper
create_timing_netlist
read_sdc
update_timing_netlist
set f [open timing.txt w]
foreach oc [get_available_operating_conditions] {
	set_operating_conditions $oc
	update_timing_netlist
	puts $f "corner $oc"
	foreach k {setup hold recovery removal} {
		foreach r [get_clock_domain_info -$k] {
			puts $f "  $k [lindex $r 0] slack [lindex $r 1] tns [lindex $r 2]"
		}
	}
	foreach r [get_clock_fmax_info] {
		puts $f "  fmax [lindex $r 0] [lindex $r 1] MHz (restricted [lindex $r 2])"
	}
}
close $f
set_operating_conditions [lindex [get_available_operating_conditions] 0]
update_timing_netlist
report_ucp -file ucp.txt
set b [get_clocks {u_pll|general\[0\]*divclk}]
set o [get_clocks {u_pll|general\[1\]*divclk}]
report_timing -setup -npaths 20 -detail summary -from_clock $b -to_clock $b -file paths_clk.txt
report_timing -setup -npaths 20 -detail summary -to_clock $b -file paths_to_clk.txt
report_timing -setup -npaths 10 -detail summary -to_clock [get_clocks {u_pll_hdmi|general\[0\]*divclk}] -file paths_to_hdmi.txt
report_timing -setup -npaths 10 -detail summary -to_clock [get_clocks {u_pll_hdmi|general\[1\]*divclk}] -file paths_to_hdmi_480.txt
set p [get_clocks {u_pll_dsp|*divclk}]
report_timing -setup -npaths 20 -detail summary -from_clock $p -to_clock $p -file paths_dsp.txt
report_timing -setup -npaths 10 -detail summary -from_clock $b -to_clock $p -file paths_to_dsp.txt
report_timing -setup -npaths 10 -detail summary -from_clock $p -to_clock $b -file paths_from_dsp.txt
report_timing -hold -npaths 10 -detail summary -from_clock $p -to_clock $p -file paths_dsp_hold.txt
report_timing -hold -npaths 10 -detail summary -from_clock $b -to_clock $b -file paths_clk_hold.txt
#the minimum pulse width / period checks of every clock , the overclock's too (a hard block's highest clock : the
#f2sdram port , the bridge , the m10ks) , the slow corner
#for information only : the overclock signed off in the base's place (clipper_oc.sdc : the two swapped , the base
#false) , all four corners ; never part of the sign off
reset_design
read_sdc clipper_oc.sdc
update_timing_netlist
set o [get_clocks {u_pll|general\[1\]*divclk}]
set f [open timing.txt a]
foreach oc [get_available_operating_conditions] {
	set_operating_conditions $oc
	update_timing_netlist
	set r [report_timing -setup -npaths 10 -from_clock $o -to_clock $o -file paths_oc_$oc.txt -detail summary]
	set h [report_timing -hold -npaths 1 -from_clock $o -to_clock $o]
	puts $f "oc_info $oc setup [lindex $r 1] hold [lindex $h 1]"
}
close $f
project_close
EOF
nice -n 10 "$qbin/quartus_sta" -t t.tcl > t.log 2>&1 || { tail -20 t.log >&2; echo "build.sh: quartus_sta failed" >&2; exit 1; }
fs=output_files/clipper.fit.summary
v() { sed -n "s/^$1 : //p" $fs | head -1; }
worst() { awk -v k="$1" '$1 == k { if (w == "" || $4 + 0 < w + 0) w = $4 } END { print w }' timing.txt; }
{
	echo "clk: $clk , seed $seed"
	echo "overclock: $oc ($vco ; CLK_KHZ0 $khz0 , CLK_KHZ1 $khz1 ; not signed off)"
	echo "tools: Quartus $(sed -n 's/^Quartus Prime Version : //p' $fs | head -1)"
	echo "alm: $(v 'Logic utilization (in ALMs)')"
	echo "registers: $(v 'Total registers')"
	echo "m10k: $(v 'Total RAM Blocks')"
	echo "dsp: $(v 'Total DSP Blocks')"
	echo "pins: $(v 'Total pins')"
	echo "plls: $(v 'Total PLLs')"
	echo "worst slack, all corners (ns): setup $(worst setup) , hold $(worst hold) ," \
		"recovery $(worst recovery) , removal $(worst removal)"
	echo "fmax (slowest corner per clock):"
	awk '$1 == "fmax" { if (!($2 in m) || $3 + 0 < m[$2] + 0) m[$2] = $3 } END { for (c in m) printf "  %s %s MHz\n", c, m[c] }' timing.txt
	echo "critical warnings: $(grep -c '^Critical Warning' compile.log || true) , latches: $(grep -c 'combinational loops as latches' compile.log || true)"
	echo "overclock in the base's place (information , not signed off): $(awk '$1 == "oc_info" { printf "%s setup %s hold %s ; ", $2, $4, $6 }' timing.txt)"
	echo "rbf: $(ls -l output_files/clipper.rbf 2> /dev/null | awk '{ print $5 }') bytes"
	echo "compile: $(awk -F';' '/^; Total  / { gsub(/ /, "", $3); print $3 }' output_files/clipper.flow.rpt | head -1)"
} > result.txt
cat result.txt
