#!/usr/bin/env bash
# Cross-build Windows x86_64 portable ZIP, NSIS setup EXE and updater payload for libfurry (Qt6) using llvm-mingw.
# Usage: desktop/packaging/windows/build.sh <build_dir> <out_dir>
# Environment: QT_WIN, QT_HOST, LLVM_MINGW, FFMPEG_BIN_DIR (optional minimal av*/sw* DLLs), LIBFURRY_BUILD_JOBS (default 2).
set -euo pipefail

BUILD_DIR="${1:?build_dir}"
OUT_DIR="${2:?out_dir}"
mkdir -p "$BUILD_DIR" "$OUT_DIR"
BUILD_DIR="$(cd "$BUILD_DIR" && pwd -P)"
OUT_DIR="$(cd "$OUT_DIR" && pwd -P)"
HERE="$(cd "$(dirname "$0")" && pwd -P)"
REPO_ROOT="$(cd "$HERE/../../.." && pwd -P)"
VERSION="$(tr -d '[:space:]' < "$REPO_ROOT/VERSION")"
QT_WIN="${QT_WIN:?set QT_WIN to Qt6 Windows llvm-mingw prefix}"
QT_HOST="${QT_HOST:?set QT_HOST to host Qt6 prefix}"
LLVM_MINGW="${LLVM_MINGW:?set LLVM_MINGW to llvm-mingw root}"
ZLIB_DIR="${ZLIB_DIR:-$(cd "$LLVM_MINGW/.." && pwd -P)/zlib}"
FFMPEG_BIN_DIR="${FFMPEG_BIN_DIR:-}"
JOBS="${LIBFURRY_BUILD_JOBS:-2}"

export PATH="$LLVM_MINGW/bin:$PATH"

cmake -S "$REPO_ROOT/desktop" -B "$BUILD_DIR" -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_TOOLCHAIN_FILE="$HERE/toolchain-llvm-mingw.cmake" \
  -DQT_HOST_PATH="$QT_HOST" \
  -DCMAKE_PREFIX_PATH="$QT_WIN" \
  -DQt6_DIR="$QT_WIN/lib/cmake/Qt6" \
  -DLIBFURRY_ZLIB_DIR="$ZLIB_DIR" \
  -DLIBFURRY_QA=OFF \
  -DLIBFURRY_CORE_TESTS=OFF \
  -DLIBFURRY_BENCHMARKS=OFF
nice -n 19 cmake --build "$BUILD_DIR" --parallel "$JOBS" -- -l "$JOBS"

WORK="$(mktemp -d)"
cleanup() { rm -rf "$WORK"; }
trap cleanup EXIT
trap 'cleanup; exit 130' INT
trap 'cleanup; exit 143' TERM

STAGE="$WORK/libfurry"
mkdir -p "$STAGE/plugins" "$STAGE/licenses"
cp "$BUILD_DIR/app/libfurry.exe" "$STAGE/libfurry.exe"
cp "$BUILD_DIR/app/libfurry-update-helper.exe" "$STAGE/libfurry-update-helper.exe"

for dll in Qt6Core Qt6Gui Qt6Widgets Qt6Network Qt6Multimedia; do
  if [[ -f "$QT_WIN/bin/$dll.dll" ]]; then
    cp "$QT_WIN/bin/$dll.dll" "$STAGE/"
  fi
done
if [[ -n "$FFMPEG_BIN_DIR" ]] && ls "$FFMPEG_BIN_DIR"/avcodec-*.dll >/dev/null 2>&1; then
  cp "$FFMPEG_BIN_DIR"/av*.dll "$FFMPEG_BIN_DIR"/sw*.dll "$STAGE/"
else
  for ff in "$QT_WIN"/bin/av*.dll "$QT_WIN"/bin/sw*.dll; do
    [[ -f "$ff" ]] && cp "$ff" "$STAGE/"
  done
fi
# Ship llvm-mingw's C++ runtime matching the headers the executable was compiled against.
cp "$LLVM_MINGW/x86_64-w64-mingw32/bin/libc++.dll" \
   "$LLVM_MINGW/x86_64-w64-mingw32/bin/libunwind.dll" "$STAGE/"

for dir in platforms styles multimedia tls; do
  if [[ -d "$QT_WIN/plugins/$dir" ]]; then
    cp -R "$QT_WIN/plugins/$dir" "$STAGE/plugins/"
  fi
done
mkdir -p "$STAGE/plugins/imageformats"
for plugin in qgif.dll qjpeg.dll qwebp.dll qico.dll; do
  [[ -f "$QT_WIN/plugins/imageformats/$plugin" ]] && cp "$QT_WIN/plugins/imageformats/$plugin" "$STAGE/plugins/imageformats/"
done
rm -f \
  "$STAGE/plugins/platforms/qdirect2d.dll" \
  "$STAGE/plugins/platforms/qminimal.dll" \
  "$STAGE/plugins/platforms/qoffscreen.dll" \
  "$STAGE/plugins/tls/qopensslbackend.dll" \
  "$STAGE/plugins/tls/qcertonlybackend.dll" \
  "$STAGE/plugins/multimedia/windowsmediaplugin.dll"
printf '[Paths]\nPlugins = plugins\n' > "$STAGE/qt.conf"

# Complete and verify PE import closure (fails if any non-system DLL is missing).
python3 "$HERE/collect_imports.py" "$STAGE" "$LLVM_MINGW/bin/llvm-objdump" \
  "$QT_WIN/bin" "$LLVM_MINGW/x86_64-w64-mingw32/bin"

find "$STAGE" -type f -name "*.exe" -exec "$LLVM_MINGW/bin/llvm-strip" --strip-all {} \;
find "$STAGE" -type f -name "*.dll" -exec "$LLVM_MINGW/bin/llvm-strip" --strip-unneeded {} \;

cp "$REPO_ROOT/LICENSE" "$STAGE/licenses/LICENSE"
cp -R "$REPO_ROOT/third_party" "$STAGE/licenses/third_party"
cp "$REPO_ROOT/desktop/app/resources/AppIcon.ico" "$STAGE/libfurry.ico"

# 1) Signed-updater payload
UPD_OUT="$OUT_DIR/libfurry-${VERSION}-windows-x86_64.update.tar.gz"
GZIP=-9 tar -C "$STAGE" -czf "$UPD_OUT" .

# 2) Portable ZIP
ZIP_OUT="$OUT_DIR/libfurry-${VERSION}-windows-x86_64-portable.zip"
rm -f "$ZIP_OUT"
(cd "$WORK" && zip -9qry "$ZIP_OUT" libfurry)

# 3) NSIS Per-user Setup EXE (LZMA solid)
if command -v makensis >/dev/null 2>&1; then
  EXE_OUT="$OUT_DIR/libfurry-${VERSION}-windows-x86_64-setup.exe"
  makensis -V2 \
    -DVERSION="$VERSION" \
    -DSRCDIR="$REPO_ROOT" \
    -DSTAGE="$STAGE" \
    -DOUTFILE="$EXE_OUT" \
    "$HERE/libfurry.nsi"
fi

ls -lh "$OUT_DIR"
