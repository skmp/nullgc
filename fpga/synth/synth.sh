#!/bin/bash
#synth one rtl top for the de10-nano's 5CSEBA6U23I7 (docs/fpga/RTL.md 8) :
#  fpga/synth/synth.sh [options] key top file.sv ...
#    -P name=value   a top parameter (repeat)
#    --pnr           also place and route it w/ nextpnr-mistral in a register harness (harness.py) : routability ,
#                    an approximate fmax
#    --seeds n       place and route w/ the placer seeds NGC_PNR_SEED .. +n-1 (default 1-n) , the fmax the median of those that route (its spread is large , RTL.md 9.1)
#    --save          write fpga/synth/results/<key>.txt (else only the scratch dir)
#    --hier          per module counts (no flatten , each module's alm estimate ; no levels , no pnr)
#    -o dir          scratch dir (default $NGC_SYNTH_OUT/<key> , else /tmp/ngc-synth-$USER/<key>)
#  sv2v (SV2V , PATH) turns the sv into verilog 2005 for yosys . yosys synth_intel_alm -family cyclonev -noiopad
#  -noclkbuf . products go to dsp blocks only in modules marked (* multstyle = "dsp" *) (the divide , the plane
#  starts) ; every other product is turned into logic (booth) , the owner's rule (8 bit-ish lerps in alms) . memories
#  marked (* ramstyle = "M10K" *) go to M10K whatever their depth (m10k.txt : yosys' own rule wants 5 % of a block
#  used , so a shallow wide store goes to MLAB , half an alm a 32x1 cell , where the device has M10K to spare) . the
#  result : ALM estimate , FF , M10K , MLAB , DSP blocks , lut levels (depth.py) and , w/ --pnr , nextpnr's fmax (an
#  approximate timing model , RTL.md 9) . results/<key>.txt is what the ledger (ledger.py -> docs/fpga/AREA.md) sums .
#  nextpnr's placer seed is NGC_PNR_SEED (default 1 : the results) ; its routed fmax moves w/ the seed .
#  every job runs w/ nice , a memory cap (NGC_SYNTH_MEM kB of address space , default 6 GB) and at most 2 at a time
#  on this host (flock on NGC_SYNTH_LOCK.0 / .1) , since several agents share it . NGC_PNR_SEED : nextpnr's seed
#  (default 1 ; its fmax moves w/ placement) . NGC_PNR_TIMEOUT : minutes a seed may take (default none ; past it the
#  pnr line says so) . a crl_fit top (fit/fit.sh) also gets each unit's worst lut levels in the merged netlist
set -e
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
params=()
pnr=0
seeds=1
save=0
hier=0
out=
while [ $# -gt 0 ]; do
	case "$1" in
	-P) params+=("$2"); shift 2 ;;
	--pnr) pnr=1; shift ;;
	--seeds) seeds=$2; shift 2 ;;
	--save) save=1; shift ;;
	--hier) hier=1; shift ;;
	-o) out=$2; shift 2 ;;
	-*) echo "synth.sh: unknown option $1" >&2; exit 2 ;;
	*) break ;;
	esac
done
if [ $# -lt 3 ]; then
	sed -n '2,9p' "$0" >&2
	exit 2
fi
key=$1
top=$2
shift 2
srcs=()
for f in "$@"; do srcs+=("$(cd "$(dirname "$f")" && pwd)/$(basename "$f")"); done
[ -n "$out" ] || out=${NGC_SYNTH_OUT:-/tmp/ngc-synth-$USER}/$key
mkdir -p "$out"
out=$(cd "$out" && pwd)
#the tools : SV2V , NEXTPNR_MISTRAL , else PATH , else next to the tree (a worktree in the build dir , or its sibling)
find_tool() {
	command -v "$1" 2> /dev/null && return
	for d in "$root/.." "$root/../nullgc-build"; do
		[ -x "$d/$2" ] && { echo "$d/$2"; return; }
	done
	true
}
sv2v=${SV2V:-$(find_tool sv2v sv2v/sv2v-Linux/sv2v)}
pnrbin=${NEXTPNR_MISTRAL:-$(find_tool nextpnr-mistral tools/nextpnr/build/nextpnr-mistral)}
mem=${NGC_SYNTH_MEM:-6000000}
lock=${NGC_SYNTH_LOCK:-/tmp/ngc-synth.lock}

#2 slots
while :; do
	got=
	for s in 0 1; do
		exec 9>>"$lock.$s"
		if flock -n 9; then got=$s; break; fi
		exec 9>&-
	done
	[ -n "$got" ] && break
	sleep 5
done
#the cap on yosys and nextpnr (sv2v's haskell runtime reserves more address space than it uses : not capped)
run() { (ulimit -v "$mem" && exec nice -n 10 "$@"); }

cd "$out"
if [ -n "$sv2v" ]; then
	nice -n 10 "$sv2v" -DSYNTHESIS "${srcs[@]}" > dut.v
	rd="read_verilog -DSYNTHESIS dut.v"
else
	rd="read_verilog -sv -DSYNTHESIS ${srcs[*]}"
fi
cp=
for p in "${params[@]}"; do cp="$cp chparam -set ${p%%=*} ${p#*=} $top;"; done
nf=
[ $hier = 1 ] && nf=-noflatten
cat > s.ys <<EOF
$rd
$cp
synth_intel_alm -family cyclonev -noiopad -noclkbuf $nf -top $top -run begin:coarse
proc
opt_expr
opt_clean
wreduce
booth A:multstyle=dsp %n
synth_intel_alm -family cyclonev -noiopad -noclkbuf $nf -top $top -run coarse:map_bram
memory_bram -rules $here/m10k.txt a:ramstyle=M10K
techmap -map +/intel_alm/common/bram_m10k_map.v
synth_intel_alm -family cyclonev -noiopad -noclkbuf $nf -top $top -run map_bram:
tee -q -o stat.txt stat
tee -q -o stat.json stat -json
write_json dut.json
EOF
run yosys -q -l yosys.log s.ys > /dev/null
if [ $hier = 1 ]; then
	python3 "$here/hier.py" stat.json | tee hier.txt
	exit 0
fi
lv=$(run python3 "$here/depth.py" dut.json "$top")
lvu=
[ "$top" != crl_fit ] || lvu=$(run python3 "$here/depth.py" --per dut.json "$top")
read -r a6 a5 a4 a3 a2 an aa ff m10k mlab m9 m18 m27 < <(python3 - "$top" <<'EOF'
import json, sys
d = json.load(open('stat.json'))['design']['num_cells_by_type']
g = lambda k: d.get('MISTRAL_' + k, 0)
k = 'ALUT6 ALUT5 ALUT4 ALUT3 ALUT2 NOT ALUT_ARITH FF M10K MLAB MUL9X9 MUL18X18 MUL27X27'
print(*[g(x) for x in k.split()])
EOF
)
#alm estimate (RTL.md 9) : a 6-lut an alm , two smaller luts an alm , two carry bits an alm , an mlab cell (32x1) half ,
#ff packed w/ the luts
alm=$(( a6 + (a5 + a4 + a3 + a2 + an + 1) / 2 + (aa + 1) / 2 + (mlab + 1) / 2 ))
#the mlabs as whole LABs (mlab.py : 10 alms a LAB , 20 cells w/ the same addresses and write enable a LAB) : what a
#fit takes for them , next to the estimate's half an alm a cell
labs=$(run python3 "$here/mlab.py" dut.json "$top")
alml=$(( alm - (mlab + 1) / 2 + 10 * labs ))
#at least ff / 2 : registers w/o a lut of their own (valid bits , masks , per slot state) still take alms
[ $alm -ge $(( (ff + 1) / 2 )) ] || alm=$(( (ff + 1) / 2 ))
[ $alml -ge $(( (ff + 1) / 2 )) ] || alml=$(( (ff + 1) / 2 ))
dsp=$(( m27 + (m18 + 1) / 2 + (m9 + 2) / 3 ))

fmax=
pnrs="not run"
if [ $pnr = 1 ]; then
	if [ -z "$pnrbin" ]; then
		pnrs="nextpnr-mistral not found"
	else
		#the parameters on the harness' instance (a chparam'd top is renamed , h.v could not name it)
		python3 "$here/harness.py" dut.json "$top" h.v "${params[@]}" > h.txt
		cat > h.ys <<EOF
$rd
read_verilog h.v
synth_intel_alm -family cyclonev -nodsp -top crl_h -run begin:coarse
proc
flatten
opt_expr
opt_clean
wreduce
booth
synth_intel_alm -family cyclonev -nodsp -top crl_h -run coarse:map_bram
memory_bram -rules $here/m10k.txt a:ramstyle=M10K
techmap -map +/intel_alm/common/bram_m10k_map.v
synth_intel_alm -family cyclonev -nodsp -top crl_h -run map_bram:
write_json h.json
EOF
		run yosys -q -l h.log h.ys > /dev/null
		#de10-nano pins : FPGA_CLK1_50 , SW[0] , SW[1] , LED[0]
		{
			echo 'set_location_assignment PIN_V11 -to clk'
			echo 'set_location_assignment PIN_Y24 -to si'
			echo 'set_location_assignment PIN_W24 -to ld'
			echo 'set_location_assignment PIN_W15 -to so'
		} > h.qsf
		#the first seed (NGC_PNR_SEED , default 1) in pnr.log / pnr.json , the others in pnr_s<n>.* . an ERROR (no
		#placement) or a timeout ends the run ; a crash (router2 asserts on some seeds) is run once more , then that
		#seed counts as "crash" and the median is of the seeds that routed (the pnr line lists every seed)
		ok=1
		fs=
		fl=
		nr=0
		s0=${NGC_PNR_SEED:-1}
		to=()
		[ -z "$NGC_PNR_TIMEOUT" ] || to=(timeout "${NGC_PNR_TIMEOUT}m")
		for sd in $(seq "$s0" $((s0 + seeds - 1))); do
			sf=
			[ "$sd" = "$s0" ] || sf=_s$sd
			for try in 1 2; do
				rc=0
				run "${to[@]}" "$pnrbin" --device 5CSEBA6U23I7 --json h.json --qsf h.qsf --freq 100 --threads 2 --seed "$sd" \
					--timing-allow-fail --report pnr$sf.json > pnr$sf.log 2>&1 || rc=$?
				[ $rc != 0 ] && [ $rc != 124 ] && ! grep -q ERROR pnr$sf.log || break
				[ $try = 2 ] || mv pnr$sf.log pnr$sf.crash.log
			done
			if [ $rc = 0 ]; then
				fs="$fs pnr$sf.json"
				fl="$fl $(python3 -c 'import json,sys; a=[v["achieved"] for v in json.load(open(sys.argv[1]))["fmax"].values()]; print("%.1f" % (min(a) if a else 0.0))' pnr$sf.json)"
				nr=$((nr + 1))
			elif [ $rc = 124 ] || grep -q ERROR pnr$sf.log; then
				ok=0
				pnrs="failed : $(grep -m1 ERROR pnr$sf.log || echo "no result in $NGC_PNR_TIMEOUT min (seed $sd , timeout)")"
				read -r hi ho < h.txt
				#the device's use as nextpnr reports it before placing
				pu=$(sed -n 's/^Info:[[:space:]]*MISTRAL_COMB:[[:space:]]*\([0-9]*\)\/[[:space:]]*\([0-9]*\)[[:space:]]*\([0-9]*\)%.*/\1 \/ \2 comb (\3 %)/p' pnr$sf.log | head -n 1)
				pnrs="$pnrs , harness $hi in + $ho out bits${pu:+ , $pu}"
				break
			else
				fl="$fl crash"
			fi
		done
		[ $ok = 0 ] || [ $nr != 0 ] || { ok=0; pnrs="failed : every seed crashed twice (pnr*.log)"; }
		if [ $ok = 1 ]; then
			#fmax : the median of the routed seeds' (each the slowest clock's ; an even count : the mean of the middle two)
			read -r fmax comb pff < <(python3 - $fs <<'EOF'
import json, sys
f = []
for p in sys.argv[1:]:
	a = [v['achieved'] for v in json.load(open(p))['fmax'].values()]
	f.append(min(a) if a else 0.0)
u = json.load(open(sys.argv[1]))['utilization']
s = sorted(f)
n = len(s)
print('%.1f' % ((s[(n - 1) // 2] + s[n // 2]) / 2), u['MISTRAL_COMB']['used'], u['MISTRAL_FF']['used'])
EOF
)
			read -r hi ho < h.txt
			pnrs="routed , harness $hi in + $ho out bits , dsps as logic : $comb comb (half alms) , $pff ff"
			[ "$seeds" = 1 ] || pnrs="$pnrs , seeds $s0-$((s0 + seeds - 1)) :$fl MHz"
		fi
	fi
fi

res=$out/result.txt
{
	echo "key: $key"
	echo "top: $top${params[*]:+ (${params[*]})}"
	echo "files: $(for f in "${srcs[@]}"; do realpath --relative-to="$root" "$f"; done | tr '\n' ' ')"
	echo "tools: $(yosys -V | cut -d' ' -f1-2) , $([ -n "$sv2v" ] && "$sv2v" --version || echo no sv2v)"
	echo "alm: $alm"
	echo "ff: $ff"
	echo "m10k: $m10k"
	echo "mlab: $mlab cells , $labs LABs (alm w/ whole LABs : $alml)"
	echo "dsp: $dsp"
	echo "luts: alut6 $a6 , alut5 $a5 , alut4 $a4 , alut3 $a3 , alut2 $a2 , not $an , arith $aa"
	echo "mul: 9x9 $m9 , 18x18 $m18 , 27x27 $m27"
	echo "levels: $lv"
	[ -z "$lvu" ] || echo "levels by unit: $lvu"
	echo "fmax: $fmax${fmax:+ MHz (nextpnr-mistral , approximate model$([ "$seeds" = 1 ] || echo " , the median of $nr routed seeds of $seeds"))}"
	echo "pnr: $pnrs"
} > "$res"
cat "$res"
if [ $save = 1 ]; then
	mkdir -p "$here/results"
	cp "$res" "$here/results/$key.txt"
fi
