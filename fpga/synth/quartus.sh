#!/bin/bash
#a quartus fit (docs/fpga/RTL.md 9.4) of the whole core , or board + core : the deciding numbers for area and clock
#that yosys / nextpnr-mistral only estimate . sv2v -> dut.v , a project on the 5CSEBA6U23I7 , every port but clk a
#virtual pin , clk 10 ns , quartus_sh --flow compile ; the fit summary , the slow models' setup slack (fmax =
#1000 / (10 - slack)) and the alms the virtual pins take (the real top has none of them : the board's ports are
#pins and the hps' atoms)
#  quartus.sh [--board | --su | --dsp | --top module] [--seed n] [--save] [--report] [-o dir]
#--board : crl_board (SYNTH_1CLK 1 , CORE_STUB 0) around the core , key quartus_board ; else crl_core , key
#quartus_core . --su : the setup unit alone (docs/fpga/SETUP.md , not in the core) w/ registers at its ports ,
#key quartus_su . --dsp : the audio dsp alone (docs/fpga/DSP.md) , the same way , key quartus_dsp , every corner's
#slack , setup and hold , 90 MHz . --seed : the fitter's (default 1) . --save : fpga/synth/results/<key>.txt . QUARTUS_SH : quartus_sh (else PATH , else ~/altera_lite/*/
#quartus/bin , ~/intelFPGA_lite/*/quartus/bin) . one of synth.sh's 2 slots (flock NGC_SYNTH_LOCK) , nice .
#--top : one unit of the core alone (key quartus_<module>) . --report : the result of the compile already in the dir ,
#again . also : each unit's alms (the fit's entity table) and the units of the 100 worst setup paths' ends
#(quartus_sta)
set -e
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
board=0
su=0
dsp=0
seed=1
mod=
save=0
report=0
out=
while [ $# -gt 0 ]; do
	case "$1" in
	--board) board=1; shift ;;
	--su) su=1; shift ;;
	--dsp) dsp=1; shift ;;
	--seed) seed=$2; shift 2 ;;
	--top) mod=$2; shift 2 ;;
	--save) save=1; shift ;;
	--report) report=1; shift ;;
	-o) out=$2; shift 2 ;;
	*) sed -n '2,15p' "$0" >&2; exit 2 ;;
	esac
done
cd "$root"
files=$(sed -n '/^set(core_rtl/,/)$/p' fpga/sim/core/CMakeLists.txt | sed 's/^set(core_rtl//; s/)$//' | tr -s ' \t' '\n' |
	awk 'NF { print "fpga/rtl/" $0 }')
key=quartus_core
top=crl_core
[ -n "$mod" ] && { key=quartus_$mod; top=$mod; }
if [ $board = 1 ]; then
	key=quartus_board
	top=crl_board
	files="$files $(for f in aud yuv lbuf vi vif lw cstub; do echo fpga/rtl/board/crl_board_$f.sv; done) fpga/rtl/board/crl_board.sv"
fi
if [ $su = 1 ]; then
	key=quartus_su
	top=crl_su_fit
	files="$(sed -n '/^set(su_rtl/,/)$/p' fpga/sim/su/CMakeLists.txt | sed 's/^set(su_rtl//; s/)$//' | tr -s ' \t' '\n' |
		awk 'NF { print "fpga/rtl/" $0 }') fpga/synth/fit/crl_su_fit.sv"
fi
if [ $dsp = 1 ]; then
	key=quartus_dsp
	top=crl_dsp_fit
	files="$(sed -n '/^set(dsp_rtl/,/)$/p' fpga/sim/dsp/CMakeLists.txt | sed 's/^set(dsp_rtl//; s/)$//' | tr -s ' \t' '\n' |
		awk 'NF { print "fpga/rtl/" $0 }') fpga/synth/fit/crl_dsp_fit.sv"
fi
qsh=${QUARTUS_SH:-$(command -v quartus_sh || ls -d "$HOME"/altera_lite/*/quartus/bin/quartus_sh "$HOME"/intelFPGA_lite/*/quartus/bin/quartus_sh 2> /dev/null | tail -1)}
[ -x "$qsh" ] || { echo "quartus.sh: no quartus_sh (QUARTUS_SH)" >&2; exit 2; }
sv2v=${SV2V:-$(command -v sv2v || ls "$root"/../sv2v/sv2v-Linux/sv2v "$root"/../nullgc-build/sv2v/sv2v-Linux/sv2v 2> /dev/null | head -1)}
[ -x "$sv2v" ] || { echo "quartus.sh: no sv2v (SV2V)" >&2; exit 2; }
[ -n "$out" ] || out=${NGC_SYNTH_OUT:-/tmp/ngc-synth-$USER}/$key
mkdir -p "$out"
out=$(cd "$out" && pwd)
abs=$(for f in $files; do echo "$root/$f"; done)
lock=${NGC_SYNTH_LOCK:-/tmp/ngc-synth.lock}
while [ $report = 0 ]; do
	got=
	for s in 0 1; do
		exec 9>>"$lock.$s"
		if flock -n 9; then got=$s; break; fi
		exec 9>&-
	done
	[ -n "$got" ] && break
	sleep 5
done
cd "$out"
[ $report = 1 ] || {
rm -rf db incremental_db q.*
nice -n 10 "$sv2v" -DSYNTHESIS $abs > dut.v
{
	echo "set_global_assignment -name FAMILY \"Cyclone V\""
	echo "set_global_assignment -name DEVICE 5CSEBA6U23I7"
	echo "set_global_assignment -name TOP_LEVEL_ENTITY $top"
	echo "set_global_assignment -name VERILOG_FILE dut.v"
	echo "set_global_assignment -name SDC_FILE q.sdc"
	echo "set_global_assignment -name NUM_PARALLEL_PROCESSORS $((4 - su - dsp))"
	echo "set_global_assignment -name SEED $seed"
	echo "set_global_assignment -name MLAB_ADD_TIMING_CONSTRAINTS_FOR_MIXED_PORT_FEED_THROUGH_MODE_SETTING_DONT_CARE ON"
	echo "set_instance_assignment -name VIRTUAL_PIN ON -to *"
	echo "set_instance_assignment -name VIRTUAL_PIN OFF -to clk"
	[ $dsp = 1 ] && echo "set_instance_assignment -name VIRTUAL_PIN OFF -to h_clk"
	[ $dsp = 1 ] && echo "set_global_assignment -name OPTIMIZATION_TECHNIQUE ${NGC_DSP_OPT:-AREA}"
	if [ $board = 1 ]; then
		echo "set_parameter -name SYNTH_1CLK 1"
		echo "set_parameter -name CORE_STUB 0"
	fi
} > q.qsf
period=10
[ $dsp = 1 ] && period=11.111
echo "create_clock -period $period [get_ports clk]" > q.sdc
#the cpu side's clock : the crossing's registers have a clock to settle
[ $dsp = 1 ] && cat >> q.sdc << 'EOF'
create_clock -name h_clk -period 10 [get_ports h_clk]
set_max_delay -from [get_clocks h_clk] -to [get_clocks clk] 10
set_max_delay -from [get_clocks clk] -to [get_clocks h_clk] 10
set_min_delay -from [get_clocks h_clk] -to [get_clocks clk] -10
set_min_delay -from [get_clocks clk] -to [get_clocks h_clk] -10
EOF
nice -n 10 "$qsh" --flow compile q > q.log 2>&1 || { tail -20 q.log >&2; echo "quartus.sh: the compile failed ($out/q.log)" >&2; exit 1; }
}
#each unit's worst setup slack (the paths that end in it ; quartus_sta's default model) and the 100 worst paths
us=$(awk -F';' '/; Fitter Resource Utilization by Entity/ { s = 1 } s && /^;    \|[a-z_0-9]+:[a-z_0-9.]+\| *;/ {
	split($2, n, ":"); sub(/\|.*/, "", n[2]); print n[2] }' q.fit.rpt | sort -u | tr '\n' ' ')
{
	echo "project_open q"
	echo "create_timing_netlist"
	echo "read_sdc"
	echo "update_timing_netlist"
	echo "report_timing -setup -npaths 100 -detail summary -file paths.txt"
	echo "set f [open slack.txt w]"
	echo "foreach u {$us} {"
	echo "  set r [report_timing -setup -npaths 1 -to [get_registers \"*:\${u}|*\"]]"
	echo "  puts \$f \"\$u [lindex \$r 1]\""
	echo "}"
	echo "close \$f"
	echo "project_close"
} > p.tcl
nice -n 10 "$(dirname "$qsh")/quartus_sta" -t p.tcl > p.log 2>&1 || true
fs=q.fit.summary
v() { sed -n "s/^$1 : //p" $fs | head -1; }
alm=$(v 'Logic utilization (in ALMs)')
vp=$(sed -n 's/^ *\* ALMs containing virtual pins : //p' $fs | head -1)
slack=$(awk '/^Type *: Slow .* Setup/ { s = 1; next } s && /^Slack/ { print $3; s = 0 }' q.sta.summary | sort -g | head -1)
period=$(sed -n 's/^create_clock -period \([0-9.]*\) .*/\1/p' q.sdc)
fmax=$(awk -v s="$slack" -v p="$period" 'BEGIN { printf "%.1f", 1000 / (p - s) }')
{
	echo "key: $key"
	echo "top: $top$([ $board = 1 ] && echo ' (SYNTH_1CLK=1 CORE_STUB=0)')"
	echo "files: $files" | tr '\n' ' '
	echo
	echo "tools: Quartus $(sed -n 's/^Quartus Prime Version : //p' $fs | head -1) , $("$sv2v" --version)"
	[ $su = 1 ] || [ $dsp = 1 ] && echo "seed: $seed"
	echo "alm: $alm${vp:+ (virtual pins in $vp)}"
	echo "registers: $(v 'Total registers')"
	echo "m10k: $(v 'Total RAM Blocks')"
	echo "dsp: $(v 'Total DSP Blocks')"
	echo "virtual pins: $(v 'Total virtual pins')"
	echo "setup slack ($period ns , worst slow model): $slack ns"
	echo "fmax: $fmax MHz"
	[ $dsp = 1 ] && echo "slack by corner (ns): $(awk '/^Type/ { sub(/^Type *: /, ""); sub(/ .clk.*/, ""); sub(/ Model/, ""); t = $0; next }
		/^Slack/ && t ~ /Setup|Hold/ { printf "%s%s %s", n++ ? " , " : "", t, $3 }' q.sta.summary)"
	echo "compile: $(awk -F';' '/^; Total  / { gsub(/ /, "", $3); print $3 }' q.flow.rpt | head -1)"
	echo "worst slack by unit (ns): $(awk '{ printf "%s %s , ", $1, $2 }' slack.txt | sed 's/ , $//')"
	echo "worst 100 paths end in: $(awk -F';' '/^; -?[0-9.]+ *;/ { t = $4; gsub(/ /, "", t); split(t, u, "|"); sub(/:.*/, "", u[1]);
		n[u[1]]++ } END { for (k in n) printf "%s %d , ", k, n[k] }' paths.txt | sed 's/ , $//')"
	#each unit's alms (the fit's entity table : the top's children ; the top's own : the glue and the virtual pins)
	echo "alm by unit: $(awk -F';' '/; Fitter Resource Utilization by Entity/ { s = 1 }
		s && /^;    \|[a-z_0-9]+:[a-z_0-9.]+\| *;/ { split($2, n, ":"); sub(/^ *\|/, "", n[1]); split($3, a, " ");
			printf "%s %s , ", n[1], a[1] }
		s && /^; \|'$top' / { split($3, a, " "); o = a[2] } END { printf "own %s", o }' q.fit.rpt)"
} > result.txt
cat result.txt
[ $save = 1 ] && cp result.txt "$root/fpga/synth/results/$key.txt"
true
