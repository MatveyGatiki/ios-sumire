#!/bin/bash
# Build the XNU base for sumire (Xperia Z5) on a macOS host.
#
# Needs: Xcode Command Line Tools (xcode-select --install), git, make.
# Usage:
#   ./build-on-macos.sh              # build the SUMIRE variant (patch applied)
#   ./build-on-macos.sh base         # build the unmodified MSM8994 base instead
#
# Output: workbase/BUILD/obj/*/kernel.*  and build-<variant>.log
set -u

VARIANT="${1:-sumire}"
REPO_ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WORK="${WORK:-$HOME/xnu-work}"

echo "== host =="
sw_vers
clang --version | head -2
xcode-select -p || echo "!! Xcode CLT missing: run xcode-select --install"

mkdir -p "$WORK"
cd "$WORK" || exit 1

if [ ! -d xnu/.git ]; then
	echo "== cloning the base =="
	git clone --depth 1 --branch msm8994 https://github.com/Veerhooda/xnu.git xnu || exit 1
fi
cd xnu || exit 1

if [ "$VARIANT" = "sumire" ]; then
	echo "== applying the sumire delta =="
	patch -p1 --forward < "$REPO_ROOT/device/patches/0001-makedefs-sumire.patch" || \
		echo "!! patch already applied or failed - continue and see the log"
	cp "$REPO_ROOT/device/MASTER.arm64.sumire" config/
	cp "$REPO_ROOT/device/board/sumire_board.h" iokit/Kernel/arm/
	MACHINE=SUMIRE
else
	MACHINE=MSM8994
fi

LOG="$WORK/build-$VARIANT.log"
echo "== make (MACHINE_CONFIGS=$MACHINE) -> $LOG =="
make SDKROOT=macosx ARCH_CONFIGS=ARM64 KERNEL_CONFIGS=DEVELOPMENT \
     MACHINE_CONFIGS="$MACHINE" 2>&1 | tee "$LOG" | tail -40

echo
echo "== result =="
ls -la BUILD/obj/*/kernel.* 2>/dev/null || echo "no kernel produced - see $LOG"
