#!/bin/bash
#jit_hot.sh list <game> [seconds] [nullGC options ..] : perf record , then the hottest translated blocks
#jit_hot.sh asm <guest pc> : the last list's block at it , host code w/ each instruction's share of its cycles
#EMU=./nullGC_headless  OUT=/tmp/jit_hot  N=30 (blocks listed)  OPTS=".." (instead of the defaults below)  OBJDUMP=..
#needs perf , python3 , binutils for arm
HERE=$(cd "$(dirname "$0")" && pwd)
O=${OUT:-/tmp/jit_hot}
case "$1" in
list)
	[ -f "$2" ] || { echo "no game '$2'" >&2; exit 2; }
	game=$2; secs=${3:-30}; shift 2; [ $# -gt 0 ] && shift
	case "${game,,}" in *.dol | *.elf) g=("$game") ;; *) g=(--disc "$game") ;; esac
	rm -f "$O".a "$O".s "$O".pd
	#(timeout in perf : perf waits till nullGC has written its files)
	NGC_JIT_PERFMAP=1 NGC_JIT_PROF=$O.a perf record -k mono -e cycles:u -F 2000 -o "$O.pd" \
		timeout -s INT "$secs" "${EMU:-./nullGC_headless}" ${OPTS:---cpu jit --unthrottled --gx-backend null --rtc 0} "$@" "${g[@]}" > "$O.log" 2>&1
	[ -s "$O.a" ] && [ -s "$O.pd" ] || { tail "$O.log" >&2; exit 1; }
	perf script -i "$O.pd" -F tid,time,ip --ns > "$O.s" 2> /dev/null
	exec python3 "$HERE/jit_hot.py" "$O" -n "${N:-30}"
	;;
asm)
	[ -n "$2" ] || { echo "which guest pc ?" >&2; exit 2; }
	exec python3 "$HERE/jit_hot.py" "$O" -b "$2" ${OBJDUMP:+--objdump "$OBJDUMP"}
	;;
*)
	sed -n '2,5s/^#//p' "$0"
	exit 2
	;;
esac
