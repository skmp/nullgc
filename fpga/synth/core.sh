#!/bin/bash
#the whole core (docs/fpga/RTL.md 6.16) through synth.sh : crl_core , the files of fpga/sim/core/CMakeLists.txt's
#core_rtl ; --board : crl_board around it (CORE_STUB 0 , SYNTH_1CLK 1 : board + core , key board_core)
#  core.sh [--board] [synth.sh options : --pnr , --save , --hier , -o dir]
#the whole core wants more than synth.sh's 6 GB cap (NGC_SYNTH_MEM , kB ; yosys runs out at 6) : core.sh asks 12 GB
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
cd "$root"
files=$(sed -n '/^set(core_rtl/,/)$/p' fpga/sim/core/CMakeLists.txt | sed 's/^set(core_rtl//; s/)$//' | tr -s ' \t' '\n' |
	awk 'NF { print "fpga/rtl/" $0 }')
key=core
top=crl_core
extra=
if [ "$1" = --board ]; then
	shift
	key=board_core
	top=crl_board
	extra="fpga/rtl/board/crl_board_aud.sv fpga/rtl/board/crl_board_yuv.sv fpga/rtl/board/crl_board_lbuf.sv
		fpga/rtl/board/crl_board_vi.sv fpga/rtl/board/crl_board_vif.sv fpga/rtl/board/crl_board_lw.sv
		fpga/rtl/board/crl_board_cstub.sv fpga/rtl/board/crl_board.sv"
	set -- -P CORE_STUB=0 -P SYNTH_1CLK=1 "$@"
fi
NGC_SYNTH_MEM=${NGC_SYNTH_MEM:-12000000} exec fpga/synth/synth.sh "$@" $key $top $files $extra
