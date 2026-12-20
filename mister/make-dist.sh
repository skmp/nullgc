#!/bin/bash
#nullGC's MiSTer release zip (docs/de10/DE10.md 6), after DreamSTer make-dist.sh
#  mister/make-dist.sh [--dry-run] <release>
#env:
#  RBF           the clipper-rtl-lite rbf (default /tmp/ngc-board-$USER/output_files/clipper.rbf ,
#                fpga/board/de10nano/build.sh's output ; this never runs Quartus)
#  CLIPPER_MHZ   the rbf's core clock , build.sh --clk (default 75) -> nullGC/clipper.mhz
#  MEM_WC_KO     optional mem_wc.ko (built against the MiSTer kernel , mister-utils/mem_wc , MIT)
#  LGPL_TEXT     the LGPL 2.1 text (default /usr/share/common-licenses/LGPL-2.1) : glibc is linked in statically
#  BUILD_DIR     build dir (default a temp dir , removed after)
#  DIST_DIR      where the zip goes (default mister/dist , gitignored)
#  JOBS          build jobs (default 6)
#  DIRTY_OK=1    build from a tree w/ local changes (SOURCE.txt says so) ; else only a clean commit
#zip: Scripts/nullGC.sh (NULLGC_VERSION stamped r<release> <commit>) , nullGC/{nullGC_headless,clipper.rbf,
#clipper.mhz,clipper-load,LICENSE,NOTICE,LICENSE.DejaVu,LICENSE.NotoSansJP,COPYING.LIB,SOURCE.txt[,mem_wc.ko]} ;
#unzipped at /media/fat . clipper-load loads both rbfs (clipper.rbf , menu.rbf on the way back) : no GPL loader
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
DRY=0
if [ "${1:-}" = "--dry-run" ]; then
	DRY=1
	shift
fi
if [ $# -ne 1 ] || [ -z "$1" ]; then
	echo "usage: $0 [--dry-run] <release>" >&2
	exit 2
fi
REL=$1
RBF=${RBF:-/tmp/ngc-board-${USER:-$(id -un)}/output_files/clipper.rbf}
CLIPPER_MHZ=${CLIPPER_MHZ:-75}
MEM_WC_KO=${MEM_WC_KO:-}
LGPL_TEXT=${LGPL_TEXT:-/usr/share/common-licenses/LGPL-2.1}
DIST_DIR=${DIST_DIR:-$ROOT/mister/dist}
JOBS=${JOBS:-6}
TC=gcc-arm-10.2-2020.11-x86_64-arm-none-linux-gnueabihf

die() {
	echo "make-dist: $*" >&2
	exit 1
}

#inputs , all checked before anything is built
[[ $REL =~ ^[A-Za-z0-9._-]+$ ]] || die "release '$REL': letters , digits , . _ - only"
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
[ -f "$LGPL_TEXT" ] || die "LGPL_TEXT $LGPL_TEXT missing (the LGPL 2.1 text: glibc is linked in statically)"
for f in LICENSE NOTICE tools/iplfont/LICENSE.DejaVu tools/iplfont/LICENSE.NotoSansJP; do
	[ -f "$ROOT/$f" ] || die "$ROOT/$f missing"
done
#what the zip is built from : a commit , clean unless DIRTY_OK=1
NGC_COMMIT=$(git -C "$ROOT" rev-parse HEAD 2> /dev/null) || die "$ROOT is not a git checkout (SOURCE.txt names the commit)"
NGC_DIRTY=$(git -C "$ROOT" status --porcelain --untracked-files=no)
if [ -n "$NGC_DIRTY" ] && [ "${DIRTY_OK:-0}" != 1 ]; then
	die "$ROOT has local changes (commit them , or DIRTY_OK=1: SOURCE.txt then says so)"
fi
NGC_VER="r$REL ${NGC_COMMIT:0:7}${NGC_DIRTY:+-dirty}"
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
echo "  nullGC           $NGC_VER ($NGC_COMMIT)"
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

#what the binaries are built from and what's linked in (LGPL 2.1 section 6 : glibc is static ; the gcc runtime ,
#libstdc++ / libgcc , is under its runtime exception)
NGC_URL=$(git -C "$ROOT" remote get-url origin 2> /dev/null | sed 's#^git@github.com:#https://github.com/#' || true)
GLIBC=$(cd "$ARM_TC/arm-none-linux-gnueabihf/libc/lib" && ls libc-*.so 2> /dev/null | sed -n 's/^libc-\(.*\)\.so$/\1/p' | head -1)
GLIBC=${GLIBC:-"of the toolchain"}
{
	echo "nullGC $NGC_VER, MIT (LICENSE; the IPL font data under NOTICE's licenses: LICENSE.DejaVu, LICENSE.NotoSansJP)."
	echo "Source: ${NGC_URL:-(no remote)}"
	echo "  commit $NGC_COMMIT"
	if [ -n "$NGC_DIRTY" ]; then
		echo "  (the tree had local changes when this was built)"
	fi
	echo "Built with mister/make-dist.sh: $TC, CMAKE_BUILD_TYPE=Release, -static, stripped."
	echo
	echo "nullGC_headless and clipper-load link the GNU C Library $GLIBC statically. glibc is"
	echo "under the GNU Lesser General Public License 2.1 (COPYING.LIB). Its source is the toolchain's,"
	echo "the Arm GNU Toolchain 10.2-2020.11 source release (developer.arm.com, GNU Toolchain downloads)."
	echo "To relink against another glibc (LGPL 2.1 section 6): build from nullGC's source above with"
	echo "cmake/toolchains/armhf-mister.cmake (mister/make-dist.sh does it); any glibc for arm-linux-gnueabihf."
	echo "On request through the repository above the maintainer provides these sources for three years."
} > "$OUT/SOURCE.txt"

"$ARM_TC/bin/arm-none-linux-gnueabihf-strip" "$OUT/nullGC_headless" "$OUT/clipper-load"
cp "$RBF" "$OUT/clipper.rbf"
echo "$CLIPPER_MHZ" > "$OUT/clipper.mhz"
if [ -n "$MEM_WC_KO" ]; then
	cp "$MEM_WC_KO" "$OUT/mem_wc.ko"
fi
cp "$ROOT/LICENSE" "$ROOT/NOTICE" "$ROOT/tools/iplfont/LICENSE.DejaVu" "$ROOT/tools/iplfont/LICENSE.NotoSansJP" "$OUT/"
cp "$LGPL_TEXT" "$OUT/COPYING.LIB"
#the launcher w/ the release in its title
sed 's/^NULLGC_VERSION = "dev"$/NULLGC_VERSION = "'"$NGC_VER"'"/' "$ROOT/mister/Scripts/nullGC.sh" > "$STAGE/Scripts/nullGC.sh"
grep -qx "NULLGC_VERSION = \"$NGC_VER\"" "$STAGE/Scripts/nullGC.sh" || die "the launcher's NULLGC_VERSION line not found"
chmod 755 "$STAGE/Scripts/nullGC.sh" "$OUT/nullGC_headless" "$OUT/clipper-load"

rm -f "$ZIP"
(cd "$STAGE" && zip -r -X "$ZIP" Scripts nullGC)
echo "make-dist: made $ZIP"
