#!/bin/bash
#mem_wc.ko for the MiSTer kernel (docs/de10/DE10.md 3.1) : the kernel's branch shallow cloned , MiSTer_defconfig ,
#modules_prepare w/ LOCALVERSION=-MiSTer (the vermagic the board's kernel has) , the module built out of the source
#tree , its vermagic printed
#  mister/mem_wc/build.sh [out.ko]
#env:
#  KSRC        the kernel tree (default ~/.cache/nullgc/Linux-Kernel_<branch>) , cloned if absent
#  KBRANCH     the kernel's branch (default MiSTer-v6.18)
#  TOOLCHAIN   default /opt/gcc-arm-10.2-2020.11-x86_64-arm-none-linux-gnueabihf (the kernel's own)
#  HOSTTOOLS   a dir w/ flex / bison (bin/ , share/bison) when the host has none
#  JOBS        default 6
#  FULL=1      build the kernel first (Module.symvers : modpost checks every symbol)
set -euo pipefail

HERE=$(cd "$(dirname "$0")" && pwd)
KBRANCH=${KBRANCH:-MiSTer-v6.18}
KSRC=${KSRC:-${XDG_CACHE_HOME:-$HOME/.cache}/nullgc/Linux-Kernel_$KBRANCH}
TOOLCHAIN=${TOOLCHAIN:-/opt/gcc-arm-10.2-2020.11-x86_64-arm-none-linux-gnueabihf}
JOBS=${JOBS:-6}
OUT=${1:-$HERE/mem_wc.ko}
if [ -n "${HOSTTOOLS:-}" ]; then
	export PATH="$HOSTTOOLS/bin:$PATH" BISON_PKGDATADIR="$HOSTTOOLS/share/bison"
fi
for t in flex bison bc; do
	command -v $t > /dev/null || { echo "build.sh: no $t (HOSTTOOLS=<dir> w/ bin/$t)" >&2; exit 1; }
done
[ -x "$TOOLCHAIN/bin/arm-none-linux-gnueabihf-gcc" ] || { echo "build.sh: no toolchain at $TOOLCHAIN" >&2; exit 1; }
if [ ! -f "$KSRC/Makefile" ]; then
	git clone --depth 1 -b "$KBRANCH" https://github.com/MiSTer-devel/Linux-Kernel_MiSTer "$KSRC"
fi
export ARCH=arm CROSS_COMPILE="$TOOLCHAIN/bin/arm-none-linux-gnueabihf-" LOCALVERSION=-MiSTer
if [ ! -f "$KSRC/scripts/module.lds" ] || [ ! -f "$KSRC/.config" ]; then
	make -C "$KSRC" MiSTer_defconfig
	make -C "$KSRC" -j"$JOBS" modules_prepare
fi
#a copy : kbuild writes its objects next to the source
B=$(mktemp -d)
trap 'rm -rf "$B"' EXIT
cp "$HERE/mem_wc.c" "$HERE/mem_wc_abi.h" "$HERE/Makefile" "$B/"
#w/o a kernel build (Module.symvers) modpost can't resolve the exports : warnings (no MODVERSIONS on MiSTer , the
#loader checks the names) ; FULL=1 builds the kernel first , every symbol checked
if [ "${FULL:-0}" = 1 ] && [ ! -f "$KSRC/Module.symvers" ]; then
	make -C "$KSRC" -j"$JOBS"
fi
W=
[ -f "$KSRC/Module.symvers" ] || W=KBUILD_MODPOST_WARN=1
make -C "$B" KDIR="$KSRC" ARCH=arm CROSS_COMPILE="$CROSS_COMPILE" $W
cp "$B/mem_wc.ko" "$OUT"
echo "build.sh: $OUT , $(modinfo -F vermagic "$OUT" 2> /dev/null || strings "$OUT" | grep '^vermagic=')"
