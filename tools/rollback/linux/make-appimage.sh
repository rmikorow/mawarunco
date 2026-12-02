#!/usr/bin/env bash
# Builds the Linux AppImage of Mawarunco (PCSX2 rollback fork), like upstream's linux_build_qt.yml.
#
#   tools/rollback/linux/make-appimage.sh [<windows repo>]
#
# Runs in Ubuntu 22.04 (WSL or a real machine; 22.04 keeps the AppImage working on older distributions) from a
# clone of the fork. Needs the packages and dependencies of linux_build_qt.yml (clang-17, lld-17, ninja, the
# libraries, ~/deps from build-dependencies-qt.sh) and cargo (rustup) for 3rdparty/ggrs-capi.
#
# The AppImage gets the same defaults as the Windows package, from the Windows repo (default: the WSL path of
# F:\Projekte\pcsx2-fork): the sanitized settings of the last Windows package (dist/.staging/Mawarunco/inis,
# made by make-netplay-package.ps1) and the game patches (bin/resources/patches.zip). They go to
# resources/rollback in the AppImage; the program copies them to ~/.config/Mawarunco on the first start.
#
# Output: dist/Mawarunco-v<version>-x86_64.AppImage in this clone.
set -euo pipefail

SRC=$(realpath "$(dirname "${BASH_SOURCE[0]}")/../../..")
WIN=${1:-/mnt/f/Projekte/pcsx2-fork}
DEPS=${DEPS:-$HOME/deps}
BUILD="$SRC/build-linux"
WORK="$SRC/dist/appimage-work"
export PATH="$HOME/.cargo/bin:$PATH"

VERSION=$(git -C "$SRC" describe --tags --match 'v[0-9]*' HEAD | sed 's/^v//')
NAME="Mawarunco-v$VERSION-x86_64"
SEED_INI="$WIN/dist/.staging/Mawarunco/inis/PCSX2.ini"
PATCHES="$WIN/bin/resources/patches.zip"
for f in "$SEED_INI" "$PATCHES"; do
	if [ ! -f "$f" ]; then
		echo "Missing $f (run make-netplay-package.ps1 on Windows first)." >&2
		exit 1
	fi
done

echo "== Configure ($VERSION)"
cmake -S "$SRC" -B "$BUILD" -G Ninja \
	-DCMAKE_BUILD_TYPE=Release \
	-DCMAKE_INTERPROCEDURAL_OPTIMIZATION=ON \
	-DCMAKE_PREFIX_PATH="$DEPS" \
	-DCMAKE_C_COMPILER=clang-17 \
	-DCMAKE_CXX_COMPILER=clang++-17 \
	-DCMAKE_EXE_LINKER_FLAGS_INIT="-fuse-ld=lld" \
	-DCMAKE_MODULE_LINKER_FLAGS_INIT="-fuse-ld=lld" \
	-DCMAKE_C_COMPILER_LAUNCHER=ccache \
	-DCMAKE_CXX_COMPILER_LAUNCHER=ccache \
	-DENABLE_SETCAP=OFF \
	-DDISABLE_ADVANCE_SIMD=TRUE \
	-DUSE_LINKED_FFMPEG=ON \
	-DCMAKE_DISABLE_PRECOMPILE_HEADERS=ON > /dev/null

echo "== Build"
ninja -C "$BUILD"

echo "== Defaults (settings, challenges, game patches)"
SEED="$BUILD/bin/resources/rollback"
rm -rf "$SEED"
mkdir -p "$SEED/inis" "$SEED/challenges"
cp "$SEED_INI" "$SEED/inis/PCSX2.ini"
cp "$SRC/tools/rollback/package/challenges/"*.yaml "$SEED/challenges/"
cp "$PATCHES" "$BUILD/bin/resources/patches.zip"

echo "== AppImage"
mkdir -p "$WORK"
cd "$WORK"
# linuxdeploy and appimagetool are AppImages themselves; WSL has no FUSE.
export APPIMAGE_EXTRACT_AND_RUN=1
"$SRC/.github/workflows/scripts/linux/appimage-qt.sh" "$SRC" "$BUILD" "$DEPS" "$NAME"
mkdir -p "$SRC/dist"
mv -f "$NAME.AppImage" "$SRC/dist/"
sha256sum "$SRC/dist/$NAME.AppImage" | sed "s#  .*/#  #" > "$SRC/dist/$NAME.AppImage.sha256.txt"
echo "AppImage: $SRC/dist/$NAME.AppImage"
cat "$SRC/dist/$NAME.AppImage.sha256.txt"
