#!/bin/sh
# async_cmp.sh python headless async.exe fields dol out [args of the async one ..] : a run w/ --fpga-irq async (nullGC_fencesim ,
# nullGC_clipsim) shows the pictures of a strict one (crc_seq.py) , it was async , the core didn't stop , interrupts came
py=$1 ref=$2 exe=$3 nf=$4 dol=$5 out=$6
shift 6
"$ref" --gx-inline --rtc 0 --frame-crc --frames $nf "$dol" > "$out.s.log" 2>&1 || echo "async_cmp: differ , the strict run's exit"
NGC_FIELD_CRC=1 "$exe" --rtc 0 --frames $nf --gx-backend clipper --clipper-io sim --clipper-mem window --gx-sync relaxed --fpga-irq async \
	--speed-log 4 "$@" "$dol" > "$out.a.log" 2>&1 || echo "async_cmp: differ , the async run's exit"
grep -E '^async :|^gx: fpga :|: stopped$|^gx: clipper : (the core|SOFT_RESET)' "$out.a.log" | tail -4
grep -qE ': stopped$|^gx: clipper : (the core|SOFT_RESET)' "$out.a.log" && echo "async_cmp: differ , the core stopped"
grep -q "its interrupt didn't come" "$out.a.log" && echo "async_cmp: differ , an interrupt got lost"
grep -qE '^gx: fpga : [1-9][0-9]* interrupts' "$out.a.log" || echo "async_cmp: differ , no interrupts"
"$py" -I "$(dirname "$0")/crc_seq.py" "$out.s.log" "$out.a.log"
