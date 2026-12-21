#!/bin/bash
#apploader.S -> apploader.bin (big endian words , loaded at 0x81200000) ; needs a clang w/ the powerpc target
#  tools/mkgcm/build-apploader.sh [out]   (default: next to this script)
set -euo pipefail
D=$(cd "$(dirname "$0")" && pwd)
OUT=${1:-$D/apploader.bin}
CLANG=${CLANG:-clang}
OBJCOPY=${OBJCOPY:-$(command -v llvm-objcopy || ls /usr/bin/llvm-objcopy-* 2> /dev/null | head -1)}
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
"$CLANG" --target=powerpc-unknown-eabi -c "$D/apploader.S" -o "$T/a.o"
#no relocations : it runs where it is loaded
if "${OBJDUMP:-$(dirname "$OBJCOPY")/llvm-objdump${OBJCOPY##*llvm-objcopy}}" -r "$T/a.o" | grep -q R_PPC; then
	echo "apploader.S has relocations" >&2
	exit 1
fi
"$OBJCOPY" -O binary -j .text "$T/a.o" "$OUT"
