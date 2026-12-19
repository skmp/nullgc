#!/bin/bash
#the whole-core fit (docs/fpga/RTL.md 9.3) : crl_fit (fit.py : the wave 1 modules side by side , every port a port
#of the top) through synth.sh , the files each module's results/<key>.txt lists
#  fit.sh [--stub] [synth.sh options : --pnr , --save , -o dir]
#--stub : the dsp modules (multstyle dsp) replaced by their timing stand-ins (fpga/rtl/<unit>/syn/ : the products as
#xors , same registers) . nextpnr-mistral has no dsp bels , so w/o it the start products and the divides are placed as
#logic (tsp_att alone : 17k comb cells) , which the device won't have in quartus (18 dsp blocks)
#crl_fit.sv is made again from the modules' dut.json (synth.sh -o <dir>/<key> of each) when a port changes :
#  fit.py fpga/synth/fit/crl_fit.sv isp_raster=<dir>/isp_raster/dut.json ...
#the full device wants more than synth.sh's 6 GB cap (NGC_SYNTH_MEM , kB) for nextpnr : fit.sh asks 12 GB
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../.." && pwd)
keys="isp_raster isp_hsr tsp_att tex_addr tex_l1 tex_filt tev pe"
cd "$root"
files=$(for k in $keys; do sed -n 's/^files: //p' fpga/synth/results/$k.txt; done | tr ' ' '\n' | awk 'NF && !s[$0]++')
key=fit
if [ "$1" = --stub ]; then
	shift
	key=fit_stub
	files=$(for f in $files; do s=$(dirname "$f")/syn/$(basename "$f"); [ -f "$s" ] && echo "$s" || echo "$f"; done)
fi
NGC_SYNTH_MEM=${NGC_SYNTH_MEM:-12000000} exec fpga/synth/synth.sh "$@" $key crl_fit $files fpga/synth/fit/crl_fit.sv
