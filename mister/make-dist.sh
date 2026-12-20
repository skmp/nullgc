#!/bin/bash
#nullGC's MiSTer release zip (docs/de10/DE10.md 6), after DreamSTer make-dist.sh
#  MISTER_UTILS=<mister-utils checkout> mister/make-dist.sh [--dry-run] <release>
#env:
#  MISTER_UTILS  a mister-utils checkout (required) : load_fpga_bitstream is built from it, out of its tree , and
#                shipped as an external GPLv3 binary w/ its LICENSE and SOURCE.txt (none of its code is in nullGC)
#  RBF           the clipper-rtl-lite rbf (default /tmp/ngc-board-$USER/output_files/clipper.rbf ,
#                fpga/board/de10nano/build.sh's output ; this never runs Quartus)
#  CLIPPER_MHZ   the rbf's core clock , build.sh --clk (default 75) -> nullGC/clipper.mhz
#  MEM_WC_KO     optional mem_wc.ko (built against the MiSTer kernel , mister-utils/mem_wc)
#  BUILD_DIR     build dir (default a temp dir , removed after)
#  DIST_DIR      where the zip goes (default mister/dist , gitignored)
#  JOBS          build jobs (default 6)
#  LFB_UNPUBLISHED_OK=1  build even when the mister-utils commit is on no remote branch (SOURCE.txt names it)
#zip: Scripts/nullGC.sh , nullGC/{nullGC_headless,clipper.rbf,clipper.mhz,clipper-load,load_fpga_bitstream,
#LICENSE.load_fpga_bitstream,SOURCE.txt,LICENSE,NOTICE[,mem_wc.ko]} ; unzipped at /media/fat
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
DRY=0
if [ "${1:-}" = "--dry-run" ]; then
	DRY=1
	shift
fi
if [ $# -ne 1 ] || [ -z "$1" ]; then
	echo "usage: MISTER_UTILS=<checkout> $0 [--dry-run] <release>" >&2
	exit 2
fi
REL=$1
RBF=${RBF:-/tmp/ngc-board-${USER:-$(id -un)}/output_files/clipper.rbf}
CLIPPER_MHZ=${CLIPPER_MHZ:-75}
MEM_WC_KO=${MEM_WC_KO:-}
DIST_DIR=${DIST_DIR:-$ROOT/mister/dist}
JOBS=${JOBS:-6}
TC=gcc-arm-10.2-2020.11-x86_64-arm-none-linux-gnueabihf

die() {
	echo "make-dist: $*" >&2
	exit 1
}

#inputs , all checked before anything is built
[[ $REL =~ ^[A-Za-z0-9._-]+$ ]] || die "release '$REL': letters , digits , . _ - only"
[ -n "${MISTER_UTILS:-}" ] || die "MISTER_UTILS is not set (a mister-utils checkout: load_fpga_bitstream is built from it)"
LFB=$MISTER_UTILS/load_fpga_bitstream
[ -f "$LFB/CMakeLists.txt" ] && [ -f "$LFB/toolchain.cmake" ] || die "$LFB: no load_fpga_bitstream sources there"
[ -f "$LFB/LICENSE" ] || die "$LFB/LICENSE missing (it ships next to the binary)"
git -C "$MISTER_UTILS" rev-parse HEAD > /dev/null 2>&1 || die "$MISTER_UTILS is not a git checkout (SOURCE.txt needs its commit)"
[ -f "$RBF" ] || die "RBF $RBF missing (fpga/board/de10nano/build.sh makes it)"
[[ $CLIPPER_MHZ =~ ^[0-9]{1,3}(\.[0-9]+)?$ ]] || die "CLIPPER_MHZ '$CLIPPER_MHZ' is not a clock in MHz"
[ -z "$MEM_WC_KO" ] || [ -f "$MEM_WC_KO" ] || die "MEM_WC_KO $MEM_WC_KO missing"
ARM_TC=
for d in "$HOME/toolchains" /opt; do
	if [ -x "$d/$TC/bin/arm-none-linux-gnueabihf-gcc" ]; then
		ARM_TC=$d/$TC
		break
	fi
done
[ -n "$ARM_TC" ] || die "the MiSTer toolchain $TC is not in ~/toolchains or /opt"
#its toolchain.cmake hardcodes /opt/$TC : when the toolchain is elsewhere ours (same compiler) builds it
LFB_TC=$LFB/toolchain.cmake
LFB_TC_ARGS=()
LFB_TC_NOTE="its CMakeLists.txt and toolchain.cmake"
if [ ! -x "/opt/$TC/bin/arm-none-linux-gnueabihf-gcc" ]; then
	LFB_TC=$ROOT/cmake/toolchains/armhf-mister.cmake
	LFB_TC_ARGS=(-DNGC_ARM_TOOLCHAIN="$ARM_TC")
	LFB_TC_NOTE="its CMakeLists.txt, $TC (not at /opt , so nullGC's cmake/toolchains/armhf-mister.cmake instead of its toolchain.cmake)"
fi
#the source offer names a commit: it has to be on the remote
LFB_COMMIT=$(git -C "$MISTER_UTILS" rev-parse HEAD)
if [ -z "$(git -C "$MISTER_UTILS" branch -r --contains "$LFB_COMMIT" 2> /dev/null)" ] && [ "${LFB_UNPUBLISHED_OK:-0}" != 1 ]; then
	die "$MISTER_UTILS: $LFB_COMMIT is on no remote branch (SOURCE.txt would name a commit nobody can fetch ; push it , or LFB_UNPUBLISHED_OK=1)"
fi
for t in cmake ninja make zip git; do
	command -v $t > /dev/null || die "$t not found"
done
case "$DIST_DIR" in
"$ROOT" | "$ROOT"/mister | "$ROOT"/mister/Scripts | "$ROOT"/mister/tests) die "DIST_DIR $DIST_DIR is a source dir" ;;
esac
ZIP=$DIST_DIR/nullGC-r$REL.zip

echo "make-dist: release r$REL -> $ZIP"
echo "  nullGC_headless  armhf static , $ROOT (cmake/toolchains/armhf-mister.cmake , $ARM_TC)"
echo "  clipper-load     make -C fpga/board/de10nano"
echo "  load_fpga_bitstream  $MISTER_UTILS ($(git -C "$MISTER_UTILS" rev-parse --short HEAD)) , $LFB_TC"
echo "  clipper.rbf      $RBF , $CLIPPER_MHZ MHz"
echo "  mem_wc.ko        ${MEM_WC_KO:-(none)}"
if [ $DRY = 1 ]; then
	echo "make-dist: dry run , inputs ok"
	exit 0
fi

OWN_BUILD=0
if [ -z "${BUILD_DIR:-}" ]; then
	BUILD_DIR=$(mktemp -d)
	OWN_BUILD=1
fi
cleanup() {
	if [ $OWN_BUILD = 1 ]; then
		rm -rf "$BUILD_DIR"
	fi
}
trap cleanup EXIT
mkdir -p "$BUILD_DIR" "$DIST_DIR"
DIST_DIR=$(cd "$DIST_DIR" && pwd)
ZIP=$DIST_DIR/nullGC-r$REL.zip
STAGE=$BUILD_DIR/stage
rm -rf "$STAGE"
mkdir -p "$STAGE/Scripts" "$STAGE/nullGC"
OUT=$STAGE/nullGC

#nullGC_headless : armhf , static (the MiSTer image's glibc does not matter) , only that target
cmake -G Ninja -S "$ROOT" -B "$BUILD_DIR/nullgc" \
	-DCMAKE_TOOLCHAIN_FILE="$ROOT/cmake/toolchains/armhf-mister.cmake" -DNGC_ARM_TOOLCHAIN="$ARM_TC" \
	-DCMAKE_BUILD_TYPE=Release -DCMAKE_EXE_LINKER_FLAGS=-static
nice cmake --build "$BUILD_DIR/nullgc" --target nullGC_headless -j "$JOBS"
cp "$BUILD_DIR/nullgc/nullGC_headless" "$OUT/"

#clipper-load (MIT , ours)
make -C "$ROOT/fpga/board/de10nano" CROSS="$ARM_TC/bin/arm-none-linux-gnueabihf-" OUT="$OUT/clipper-load"

#load_fpga_bitstream (GPLv3 , mister-utils) : built out of its tree , unmodified , linked static
cmake -S "$LFB" -B "$BUILD_DIR/load_fpga_bitstream" -DCMAKE_TOOLCHAIN_FILE="$LFB_TC" "${LFB_TC_ARGS[@]}" \
	-DCMAKE_BUILD_TYPE=Release -DCMAKE_EXE_LINKER_FLAGS=-static
nice cmake --build "$BUILD_DIR/load_fpga_bitstream" -j "$JOBS"
cp "$BUILD_DIR/load_fpga_bitstream/load_fpga_bitstream" "$OUT/"
cp "$LFB/LICENSE" "$OUT/LICENSE.load_fpga_bitstream"
{
	echo "load_fpga_bitstream is not part of nullGC: it is mister-utils' (GPLv3, derived from Main_MiSTer),"
	echo "shipped unmodified next to nullGC and run as a separate program. Its license: LICENSE.load_fpga_bitstream."
	echo "The corresponding source:"
	echo "  repository: $(git -C "$MISTER_UTILS" remote get-url origin 2> /dev/null || echo "(no remote)")"
	echo "  commit:     $LFB_COMMIT"
	echo "  directory:  load_fpga_bitstream/"
	if [ -n "$(git -C "$MISTER_UTILS" status --porcelain -- load_fpga_bitstream)" ]; then
		echo "  (the checkout had local changes in load_fpga_bitstream/ when this was built)"
	fi
	echo "  built with: $LFB_TC_NOTE, CMAKE_BUILD_TYPE=Release, -static, stripped"
} > "$OUT/SOURCE.txt"

"$ARM_TC/bin/arm-none-linux-gnueabihf-strip" "$OUT/nullGC_headless" "$OUT/clipper-load" "$OUT/load_fpga_bitstream"
cp "$RBF" "$OUT/clipper.rbf"
echo "$CLIPPER_MHZ" > "$OUT/clipper.mhz"
if [ -n "$MEM_WC_KO" ]; then
	cp "$MEM_WC_KO" "$OUT/mem_wc.ko"
fi
cp "$ROOT/LICENSE" "$ROOT/NOTICE" "$OUT/"
cp "$ROOT/mister/Scripts/nullGC.sh" "$STAGE/Scripts/"
chmod 755 "$STAGE/Scripts/nullGC.sh" "$OUT/nullGC_headless" "$OUT/clipper-load" "$OUT/load_fpga_bitstream"

rm -f "$ZIP"
(cd "$STAGE" && zip -r -X "$ZIP" Scripts nullGC)
echo "make-dist: made $ZIP"
