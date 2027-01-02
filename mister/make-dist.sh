#!/bin/bash
#nullGC's MiSTer release zip (docs/de10/DE10.md 6), after DreamSTer make-dist.sh
#  mister/make-dist.sh [--dry-run] <release>
#env:
#  RBF           the clipper-rtl-lite rbf (default /tmp/ngc-board-$USER/output_files/clipper.rbf ,
#                fpga/board/de10nano/build.sh's output ; this never runs Quartus)
#  CLIPPER_MHZ   the rbf's core clock , build.sh --clk (default 100) -> nullGC/clipper.mhz
#  CLIPPER_STRIPS=on  the rbf is a trial w/ strip and list records that says VERSION 2 (COMMANDS.md 5.4.2) -> nullGC/clipper.strips ,
#                the launcher then passes --clipper-strips on (default auto)
#  MEM_WC_KO     mem_wc.ko (mister/mem_wc/build.sh : against the MiSTer kernel , MIT) , default mister/mem_wc/mem_wc.ko
#                when it's there ; none : guest ram mirrored on the board (DE10.md 3.1)
#  BUILD_DIR     build dir (default a temp dir , removed after)
#  DIST_DIR      where the zip goes (default mister/dist , gitignored)
#  JOBS          build jobs (default 6) , nullGC_headless first , then nullGC_aot
#  GX_REC=ON     w/ the recorder of the gx thread's input (NGC_GX_REC) , a local build to measure with
#  QEMU_ARM      qemu-arm , to ask both binaries for their --aot-version (none : only the versions are compared)
#  LGPL_TEXT     the LGPL 2.1 text (default /usr/share/common-licenses/LGPL-2.1) : nullGC_headless has glibc linked in
#  DIRTY_OK=1    build from a tree w/ local changes (SOURCE.txt says so) ; else only a clean commit
#zip: Scripts/nullGC.sh (NULLGC_VERSION stamped r<release> <commit>) , nullGC/{nullGC_headless,nullGC_aot,clipper.rbf,
#clipper.mhz,clipper.strips,clipper-load,LICENSE,NOTICE,LICENSE.DejaVu,LICENSE.NotoSansJP,COPYING.LIB,SOURCE.txt,
#SHA256SUMS,CHANGELOG.md,nullGC-source.tar.gz[,mem_wc.ko]} ;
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
CLIPPER_MHZ=${CLIPPER_MHZ:-100}
CLIPPER_STRIPS=${CLIPPER_STRIPS:-auto}
LGPL_TEXT=${LGPL_TEXT:-/usr/share/common-licenses/LGPL-2.1}
if [ -z "${MEM_WC_KO+x}" ] && [ -f "$ROOT/mister/mem_wc/mem_wc.ko" ]; then
	MEM_WC_KO=$ROOT/mister/mem_wc/mem_wc.ko
fi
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
[ -f "$RBF" ] || die "RBF $RBF missing (fpga/board/de10nano/build.sh makes it)"
[[ $CLIPPER_MHZ =~ ^[0-9]{1,3}(\.[0-9]+)?$ ]] || die "CLIPPER_MHZ '$CLIPPER_MHZ' is not a clock in MHz"
[ "$CLIPPER_STRIPS" = auto ] || [ "$CLIPPER_STRIPS" = on ] || die "CLIPPER_STRIPS '$CLIPPER_STRIPS' : auto or on"
[ -f "$LGPL_TEXT" ] || die "LGPL_TEXT $LGPL_TEXT missing (the LGPL 2.1 text: glibc is linked in statically)"
[ -z "$MEM_WC_KO" ] || [ -f "$MEM_WC_KO" ] || die "MEM_WC_KO $MEM_WC_KO missing"
#nullGC's (the abi parameter , the build the launcher compares) , for a MiSTer kernel
if [ -n "$MEM_WC_KO" ]; then
	grep -aq "vermagic=[0-9.]*-MiSTer " "$MEM_WC_KO" || die "MEM_WC_KO $MEM_WC_KO : no -MiSTer vermagic"
	grep -aq "parm=abi:" "$MEM_WC_KO" || die "MEM_WC_KO $MEM_WC_KO : not nullGC's mem_wc (mister/mem_wc , no abi parameter)"
	grep -aq "build=[0-9a-f]" "$MEM_WC_KO" || die "MEM_WC_KO $MEM_WC_KO : an older nullGC mem_wc (no build , rebuild it)"
	#this tree's (its Makefile's hash) : another abi would mirror guest ram or poll , w/o a word here
	KO_WANT=$(cat "$ROOT/mister/mem_wc/mem_wc.c" "$ROOT/mister/mem_wc/mem_wc_abi.h" | sha256sum | cut -c1-16)
	grep -aq "build=$KO_WANT" "$MEM_WC_KO" || die "MEM_WC_KO $MEM_WC_KO : built from other sources than mister/mem_wc's (rebuild it , mister/mem_wc/build.sh)"
fi
ARM_TC=
for d in "$HOME/toolchains" /opt; do
	if [ -x "$d/$TC/bin/arm-none-linux-gnueabihf-gcc" ]; then
		ARM_TC=$d/$TC
		break
	fi
done
[ -n "$ARM_TC" ] || die "the MiSTer toolchain $TC is not in ~/toolchains or /opt"
for f in LICENSE NOTICE tools/iplfont/LICENSE.DejaVu tools/iplfont/LICENSE.NotoSansJP; do
	[ -f "$ROOT/$f" ] || die "$ROOT/$f missing"
done
#what is new since the last one : the release's own section first in CHANGELOG.md , w/ something in it
LOG=$ROOT/mister/CHANGELOG.md
[ -f "$LOG" ] || die "$LOG missing"
LOG_TOP=$(sed -n 's/^## //p' "$LOG" | head -1)
[ "$LOG_TOP" = "r$REL" ] || die "$LOG starts with '$LOG_TOP' , not r$REL : write what changed since the last release there"
awk '/^## /{n++ ; next} n == 1 && /[^ \t]/{f = 1} END{exit !f}' "$LOG" || die "$LOG : r$REL's section is empty"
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
echo "  nullGC_headless  armhf , static , $ROOT (cmake/toolchains/armhf-mister.cmake , $ARM_TC)"
echo "  nullGC_aot       the same w/ NGC_AOT=ON : makes aot files"
echo "  clipper-load     make -C fpga/board/de10nano"
echo "  nullGC           $NGC_VER ($NGC_COMMIT)"
echo "  clipper.rbf      $RBF , $CLIPPER_MHZ MHz , --clipper-strips $CLIPPER_STRIPS"
echo "  mem_wc.ko        ${MEM_WC_KO:-(none : guest ram mirrored)}${MEM_WC_KO:+ , $(grep -ao 'vermagic=[^[:cntrl:]]*' "$MEM_WC_KO" | head -1)}"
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

#nullGC_headless : armhf , only that target . static : the 2 GB fastmem window is mapped first , no library is in its way . it runs
#aot files (the launcher's AOT Code) , nullGC_aot makes them
cmake -G Ninja -S "$ROOT" -B "$BUILD_DIR/nullgc" \
	-DCMAKE_TOOLCHAIN_FILE="$ROOT/cmake/toolchains/armhf-mister.cmake" -DNGC_ARM_TOOLCHAIN="$ARM_TC" \
	-DCMAKE_BUILD_TYPE=Release -DCMAKE_EXE_LINKER_FLAGS=-static -DNGC_AOT_RUN=ON -DNGC_GX_REC=${GX_REC:-OFF}
nice cmake --build "$BUILD_DIR/nullgc" --target nullGC_headless -j "$JOBS"
cp "$BUILD_DIR/nullgc/nullGC_headless" "$OUT/"
#nullGC_aot : the same sources w/ the ir's sizes for whole functions , which would slow the jit : a binary of its own
cmake -G Ninja -S "$ROOT" -B "$BUILD_DIR/aot" \
	-DCMAKE_TOOLCHAIN_FILE="$ROOT/cmake/toolchains/armhf-mister.cmake" -DNGC_ARM_TOOLCHAIN="$ARM_TC" \
	-DCMAKE_BUILD_TYPE=Release -DCMAKE_EXE_LINKER_FLAGS=-static -DNGC_AOT=ON
nice cmake --build "$BUILD_DIR/aot" --target nullGC_headless -j "$JOBS"
cp "$BUILD_DIR/aot/nullGC_headless" "$OUT/nullGC_aot"
#what one makes the other has to take : the version , and w/ an emulator the flags of the launcher's defaults
cmp "$BUILD_DIR/nullgc/gen/aot_version.cpp" "$BUILD_DIR/aot/gen/aot_version.cpp" || die "nullGC_headless and nullGC_aot have different --aot-version"
if command -v "${QEMU_ARM:-qemu-arm}" > /dev/null; then
	for b in nullGC_headless nullGC_aot; do
		"${QEMU_ARM:-qemu-arm}" "$OUT/$b" --cpu jit --idle-skip normal --fp fast --smc flush --jit-regions on --cycle-checks reduced --jit-irq-regs drop \
			--gx-sync relaxed --aot-version | grep -E '^(version|flags|format): ' > "$BUILD_DIR/$b.ver" || die "$b --aot-version failed"
	done
	cmp "$BUILD_DIR/nullGC_headless.ver" "$BUILD_DIR/nullGC_aot.ver" || die "nullGC_headless and nullGC_aot want different aot files (--aot-version)"
	sed 's/^/  aot /' "$BUILD_DIR/nullGC_aot.ver"
else
	echo "make-dist: no qemu-arm : only the aot version was compared , not the flags" >&2
fi

#clipper-load (MIT , ours) . glibc dynamic : the MiSTer image's (Main_MiSTer is built w/ this toolchain and links it so)
make -C "$ROOT/fpga/board/de10nano" CROSS="$ARM_TC/bin/arm-none-linux-gnueabihf-" OUT="$OUT/clipper-load" LDSTATIC=

#nullGC_headless , nullGC_aot : no loader . clipper-load : the board's loader , only glibc's libraries needed
RE="$ARM_TC/bin/arm-none-linux-gnueabihf-readelf"
for b in "$OUT/nullGC_headless" "$OUT/nullGC_aot"; do
	if "$RE" -l "$b" | grep -q "interpreter:"; then
		die "$b: not static"
	fi
done
for b in "$OUT/clipper-load"; do
	"$RE" -l "$b" | grep -q "interpreter: /lib/ld-linux-armhf.so.3" || die "$b: not linked against /lib/ld-linux-armhf.so.3"
	BAD=$("$RE" -d "$b" | sed -n 's/.*(NEEDED).*\[\(.*\)\]/\1/p' | grep -vxE 'lib(c|m|pthread|dl|rt)\.so\.[0-9]+|ld-linux-armhf\.so\.3' || true)
	[ -z "$BAD" ] || die "$b needs $BAD (only glibc's libraries are on every MiSTer image)"
done

#what the binaries are built from (the gcc runtime , libstdc++ / libgcc , is linked in under its runtime exception)
GLIBC=$(cd "$ARM_TC/arm-none-linux-gnueabihf/libc/lib" && ls libc-*.so 2> /dev/null | sed -n 's/^libc-\(.*\)\.so$/\1/p' | head -1)
GLIBC=${GLIBC:-"of the toolchain"}
NGC_URL=$(git -C "$ROOT" remote get-url origin 2> /dev/null | sed 's#^git@github.com:#https://github.com/#' || true)
{
	echo "nullGC $NGC_VER, MIT (LICENSE; the IPL font data under NOTICE's licenses: LICENSE.DejaVu, LICENSE.NotoSansJP)."
	echo "Source: ${NGC_URL:-(no remote)}"
	echo "  commit $NGC_COMMIT"
	if [ -n "$NGC_DIRTY" ]; then
		echo "  (the tree had local changes when this was built)"
	fi
	echo "  nullGC-source.tar.gz next to this is that commit's tree, without the test images (submodules):"
	git -C "$ROOT" ls-tree -r HEAD | awk '$2 == "commit"{print "    " $4 " " $3}'
	echo "Built with mister/make-dist.sh: $TC, CMAKE_BUILD_TYPE=Release, stripped."
	echo "clipper-load links glibc dynamically (the MiSTer image's)."
	echo
	echo "nullGC_headless and nullGC_aot link the GNU C Library $GLIBC statically. glibc is under the GNU Lesser"
	echo "General Public License 2.1 (COPYING.LIB). Its source is the toolchain's, the Arm GNU"
	echo "Toolchain 10.2-2020.11 source release (developer.arm.com, GNU Toolchain downloads)."
	echo "To relink against another glibc (LGPL 2.1 section 6): build from nullGC's source above with"
	echo "cmake/toolchains/armhf-mister.cmake (mister/make-dist.sh does it); any glibc for arm-linux-gnueabihf."
} > "$OUT/SOURCE.txt"
#the sources themselves : the commit's files , never the tree's local changes . no version in its name : a newer release's
#replaces it on the card
git -C "$ROOT" archive --format=tar --prefix="nullGC-r$REL-${NGC_COMMIT:0:7}/" "$NGC_COMMIT" | gzip -n -9 > "$OUT/nullGC-source.tar.gz"

"$ARM_TC/bin/arm-none-linux-gnueabihf-strip" "$OUT/nullGC_headless" "$OUT/nullGC_aot" "$OUT/clipper-load"
cp "$RBF" "$OUT/clipper.rbf"
echo "$CLIPPER_MHZ" > "$OUT/clipper.mhz"
#(always there : unzipped over a trial's)
echo "$CLIPPER_STRIPS" > "$OUT/clipper.strips"
if [ -n "$MEM_WC_KO" ]; then
	cp "$MEM_WC_KO" "$OUT/mem_wc.ko"
fi
cp "$LOG" "$OUT/"
cp "$ROOT/LICENSE" "$ROOT/NOTICE" "$ROOT/tools/iplfont/LICENSE.DejaVu" "$ROOT/tools/iplfont/LICENSE.NotoSansJP" "$OUT/"
cp "$LGPL_TEXT" "$OUT/COPYING.LIB"
#the launcher w/ the release in its title
sed 's/^NULLGC_VERSION = "dev"$/NULLGC_VERSION = "'"$NGC_VER"'"/' "$ROOT/mister/Scripts/nullGC.sh" > "$STAGE/Scripts/nullGC.sh"
grep -qx "NULLGC_VERSION = \"$NGC_VER\"" "$STAGE/Scripts/nullGC.sh" || die "the launcher's NULLGC_VERSION line not found"
chmod 755 "$STAGE/Scripts/nullGC.sh" "$OUT/nullGC_headless" "$OUT/nullGC_aot" "$OUT/clipper-load"

(cd "$STAGE" && find Scripts nullGC -type f | sort | xargs sha256sum > "$BUILD_DIR/sums" && mv "$BUILD_DIR/sums" nullGC/SHA256SUMS)
rm -f "$ZIP"
(cd "$STAGE" && zip -r -X "$ZIP" Scripts nullGC)
echo "make-dist: made $ZIP"
