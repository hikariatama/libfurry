#!/usr/bin/env bash
# Build macOS .app bundle, Retina DMG, ZIP and signed-updater payload for libfurry (Qt6).
# Usage: desktop/packaging/macos/build.sh <arm64|x86_64> <build_dir> <out_dir>
# Optional environment: QT_ROOT, FFMPEG_LIB_DIR (minimal shared libav*/libsw*), DMGBUILD_PYTHON, LIBFURRY_BUILD_JOBS.
set -euo pipefail

ARCH="${1:?arch (arm64 or x86_64)}"
case "$ARCH" in
  arm64|x86_64) ;;
  *) echo "Unsupported arch: $ARCH (expected arm64 or x86_64)" >&2; exit 2 ;;
esac
BUILD_DIR="${2:?build_dir}"
OUT_DIR="${3:?out_dir}"
mkdir -p "$BUILD_DIR" "$OUT_DIR"
BUILD_DIR="$(cd "$BUILD_DIR" && pwd -P)"
OUT_DIR="$(cd "$OUT_DIR" && pwd -P)"
HERE="$(cd "$(dirname "$0")" && pwd -P)"
REPO_ROOT="$(cd "$HERE/../../.." && pwd -P)"
VERSION="$(tr -d '[:space:]' < "$REPO_ROOT/VERSION")"
QT_ROOT="${QT_ROOT:-}"
FFMPEG_LIB_DIR="${FFMPEG_LIB_DIR:-}"
JOBS="${LIBFURRY_BUILD_JOBS:-2}"

CMAKE_ARGS=(
  -S "$REPO_ROOT/desktop"
  -B "$BUILD_DIR"
  -G Ninja
  -DCMAKE_BUILD_TYPE=Release
  -DCMAKE_OSX_ARCHITECTURES="$ARCH"
  -DCMAKE_OSX_DEPLOYMENT_TARGET=13.0
  -DLIBFURRY_QA=OFF
  -DLIBFURRY_CORE_TESTS=OFF
  -DLIBFURRY_BENCHMARKS=OFF
)
if [[ -n "$QT_ROOT" ]]; then
  CMAKE_ARGS+=(-DCMAKE_PREFIX_PATH="$QT_ROOT")
fi

cmake "${CMAKE_ARGS[@]}"
nice -n 19 cmake --build "$BUILD_DIR" --parallel "$JOBS" -- -l "$JOBS"

BUILT_BUNDLE="$BUILD_DIR/app/libfurry.app"
test -d "$BUILT_BUNDLE"
test -x "$BUILT_BUNDLE/Contents/MacOS/libfurry-update-helper"

STAGE="$(mktemp -d)"
ZIP_TMP=""
DMG_TMP=""
UPD_TMP=""
cleanup() { rm -rf "$STAGE" ${ZIP_TMP:+"$ZIP_TMP"} ${DMG_TMP:+"$DMG_TMP"} ${UPD_TMP:+"$UPD_TMP"}; }
trap cleanup EXIT
trap 'cleanup; exit 130' INT
trap 'cleanup; exit 143' TERM

APP_BUNDLE="$STAGE/libfurry.app"
ditto "$BUILT_BUNDLE" "$APP_BUNDLE"

# Copy LICENSE and third_party notices cleanly into staged bundle Resources
rm -rf "$APP_BUNDLE/Contents/Resources/licenses"
mkdir -p "$APP_BUNDLE/Contents/Resources/licenses"
cp -X "$REPO_ROOT/LICENSE" "$APP_BUNDLE/Contents/Resources/licenses/LICENSE"
cp -RX "$REPO_ROOT/third_party" "$APP_BUNDLE/Contents/Resources/licenses/third_party"

# Resolve macdeployqt without signing identity discovery; fail if unavailable
MACDEPLOYQT=""
if [[ -n "$QT_ROOT" && -x "$QT_ROOT/bin/macdeployqt" ]]; then
  MACDEPLOYQT="$QT_ROOT/bin/macdeployqt"
elif [[ -f "$BUILD_DIR/CMakeCache.txt" ]]; then
  CACHE_QT="$(grep -E '^Qt6_DIR:PATH=' "$BUILD_DIR/CMakeCache.txt" | head -n1 | cut -d= -f2- || true)"
  if [[ -n "$CACHE_QT" && -x "$CACHE_QT/../../../bin/macdeployqt" ]]; then
    MACDEPLOYQT="$(cd "$CACHE_QT/../../../bin" && pwd -P)/macdeployqt"
  fi
fi
if [[ -z "$MACDEPLOYQT" ]] && command -v macdeployqt >/dev/null 2>&1; then
  MACDEPLOYQT="$(command -v macdeployqt)"
fi
if [[ -z "$MACDEPLOYQT" ]]; then
  echo "Error: macdeployqt not found (set QT_ROOT or add Qt6 bin to PATH)" >&2
  exit 1
fi

"$MACDEPLOYQT" "$APP_BUNDLE" -no-strip -verbose=0

# Bundle only the image format plugins e621 uses (gif, jpeg, webp, ico).
QT_PLUGINS_DIR="$(cd "$(dirname "$MACDEPLOYQT")/.." && pwd -P)/plugins"
if [[ -d "$QT_PLUGINS_DIR/imageformats" ]]; then
  mkdir -p "$APP_BUNDLE/Contents/PlugIns/imageformats"
  for plugin in libqgif.dylib libqjpeg.dylib libqwebp.dylib libqico.dylib; do
    if [[ -f "$QT_PLUGINS_DIR/imageformats/$plugin" ]]; then
      cp -f "$QT_PLUGINS_DIR/imageformats/$plugin" "$APP_BUNDLE/Contents/PlugIns/imageformats/"
    fi
  done
  "$MACDEPLOYQT" "$APP_BUNDLE" -no-strip -verbose=0
fi

# Replace QtMultimedia's full FFmpeg dylibs with our minimal build when provided.
if [[ -n "$FFMPEG_LIB_DIR" ]] && ls "$FFMPEG_LIB_DIR"/libavcodec*.dylib >/dev/null 2>&1; then
  rm -f "$APP_BUNDLE/Contents/Frameworks"/libav*.dylib "$APP_BUNDLE/Contents/Frameworks"/libsw*.dylib
  cp "$FFMPEG_LIB_DIR"/lib*.dylib "$APP_BUNDLE/Contents/Frameworks/"
  chmod 755 "$APP_BUNDLE/Contents/Frameworks"/lib*.dylib
fi

# Remove plugins and frameworks macdeployqt copies that libfurry never loads.
for unused in \
  PlugIns/quick PlugIns/qmltooling PlugIns/sqldrivers PlugIns/networkinformation PlugIns/iconengines \
  PlugIns/tls/libqopensslbackend.dylib PlugIns/tls/libqcertonlybackend.dylib \
  PlugIns/multimedia/libdarwinmediaplugin.dylib \
  PlugIns/imageformats/libqpdf.dylib PlugIns/imageformats/libqicns.dylib \
  PlugIns/imageformats/libqmacheif.dylib PlugIns/imageformats/libqmacjp2.dylib \
  PlugIns/imageformats/libqtga.dylib PlugIns/imageformats/libqwbmp.dylib \
  PlugIns/imageformats/libqtiff.dylib PlugIns/imageformats/libqsvg.dylib \
  Frameworks/QtPdf.framework Frameworks/QtQuick.framework Frameworks/QtQml.framework \
  Frameworks/QtQmlModels.framework Frameworks/QtQmlMeta.framework \
  Frameworks/QtQmlWorkerScript.framework Frameworks/QtSql.framework Frameworks/QtSvg.framework; do
  rm -rf "$APP_BUNDLE/Contents/$unused"
done

# Strip build-host LC_RPATH entries across the main binary and bundled Mach-O binaries
BIN="$APP_BUNDLE/Contents/MacOS/libfurry"
extract_rpaths() {
  otool -l "$1" | awk '/cmd LC_RPATH/{f=1;next} f && /^[[:space:]]*path /{sub(/^[[:space:]]*path /,""); sub(/ \(offset [0-9]+\)$/,""); print; f=0}' | sort -u
}
strip_host_rpaths() {
  local target="$1"
  while IFS= read -r rpath; do
    [[ -z "$rpath" ]] && continue
    if [[ "$rpath" != @executable_path* && "$rpath" != @loader_path* ]]; then
      install_name_tool -delete_rpath "$rpath" "$target"
    fi
  done < <(extract_rpaths "$target")
}
strip_host_rpaths "$BIN"
while IFS= read -r -d '' macho; do
  if [[ "$(file -b "$macho")" == *Mach-O* ]]; then
    strip_host_rpaths "$macho"
  fi
done < <(find "$APP_BUNDLE/Contents/Frameworks" "$APP_BUNDLE/Contents/PlugIns" -type f -print0 2>/dev/null)

# Thin universal Qt frameworks/plugins to the requested architecture.
while IFS= read -r -d '' macho; do
  if lipo -info "$macho" 2>/dev/null | grep -q 'Architectures in the fat file'; then
    lipo -thin "$ARCH" "$macho" -output "${macho}.thin"
    mv -f "${macho}.thin" "$macho"
  fi
done < <(find "$APP_BUNDLE/Contents/Frameworks" "$APP_BUNDLE/Contents/PlugIns" -type f -print0 2>/dev/null)

# Strip local/debug symbols from executables, plugins, and frameworks before signing.
find "$APP_BUNDLE/Contents/MacOS" -type f -exec strip -x {} \;
find "$APP_BUNDLE/Contents/PlugIns" -type f -name '*.dylib' -exec strip -x {} \; 2>/dev/null || true
find "$APP_BUNDLE/Contents/Frameworks" -type f \( -name '*.dylib' -o -perm -111 \) -exec strip -x {} \; 2>/dev/null || true

# Verify no absolute host rpaths remain and @executable_path/../Frameworks is present on the main binary
BIN_RPATHS="$(extract_rpaths "$BIN")"
if grep -q '^/' <<< "$BIN_RPATHS"; then
  echo "Error: absolute host LC_RPATH remained in $BIN" >&2
  exit 1
fi
if ! grep -qx '@executable_path/../Frameworks' <<< "$BIN_RPATHS"; then
  echo "Error: @executable_path/../Frameworks missing from $BIN" >&2
  exit 1
fi

test -d "$APP_BUNDLE/Contents/Frameworks/QtCore.framework"
test -f "$APP_BUNDLE/Contents/PlugIns/platforms/libqcocoa.dylib"
test ! -d "$APP_BUNDLE/Contents/Frameworks/QtSvg.framework"

# Strip extended attributes before ad-hoc signing with literal "-" (zero signing certificate discovery)
xattr -cr "$APP_BUNDLE"
codesign --force --deep --sign - --timestamp=none "$APP_BUNDLE"
codesign --verify --deep --strict "$APP_BUNDLE"

if [[ "$(uname -m)" == "$ARCH" ]]; then
  test "$("$APP_BUNDLE/Contents/MacOS/libfurry-update-helper" --version)" = "$VERSION"
  test "$("$APP_BUNDLE/Contents/MacOS/libfurry" --version)" = "$VERSION"
fi

ZIP_OUT="$OUT_DIR/libfurry-${VERSION}-macos-${ARCH}.zip"
DMG_OUT="$OUT_DIR/libfurry-${VERSION}-macos-${ARCH}.dmg"
UPD_OUT="$OUT_DIR/libfurry-${VERSION}-macos-${ARCH}.update.tar.gz"
ZIP_TMP="$(mktemp "$OUT_DIR/.libfurry-zip.XXXXXX")"; rm -f "$ZIP_TMP"; ZIP_TMP="${ZIP_TMP}.zip"
DMG_TMP="$(mktemp "$OUT_DIR/.libfurry-dmg.XXXXXX")"; rm -f "$DMG_TMP"; DMG_TMP="${DMG_TMP}.dmg"
UPD_TMP="$(mktemp "$OUT_DIR/.libfurry-upd.XXXXXX")"; rm -f "$UPD_TMP"; UPD_TMP="${UPD_TMP}.tar.gz"

# 1) Signed-updater payload (contents of libfurry.app)
GZIP=-9 tar -C "$APP_BUNDLE" -czf "$UPD_TMP" .
mv -f "$UPD_TMP" "$UPD_OUT"
UPD_TMP=""

# 2) Portable ZIP (preserving framework symlinks with -y)
(cd "$STAGE" && zip -9qry "$ZIP_TMP" libfurry.app)
mv -f "$ZIP_TMP" "$ZIP_OUT"
ZIP_TMP=""

# 3) Retina DMG with fixed Finder icon positions and zero chrome via dmgbuild (ULMO LZMA)
python3 "$HERE/make_banner.py" "$HERE/dmg-background.png" "$STAGE/dmg-banner"

DMGBUILD_PY="${DMGBUILD_PYTHON:-}"
if [[ -z "$DMGBUILD_PY" ]]; then
  if python3 -c "import dmgbuild" >/dev/null 2>&1; then
    DMGBUILD_PY="$(command -v python3)"
  else
    VENV_DIR="${LIBFURRY_DMGBUILD_VENV:-${TMPDIR:-/tmp}/libfurry-dmgbuild-venv}"
    if [[ ! -x "$VENV_DIR/bin/python" ]] || ! "$VENV_DIR/bin/python" -c "import dmgbuild" >/dev/null 2>&1; then
      python3 -m venv "$VENV_DIR"
      "$VENV_DIR/bin/python" -m pip install -q --disable-pip-version-check --only-binary :all: \
        -r "$REPO_ROOT/desktop/packaging/ci/requirements-macos.txt"
    fi
    DMGBUILD_PY="$VENV_DIR/bin/python"
  fi
fi

"$DMGBUILD_PY" "$HERE/make_dmg.py" "$APP_BUNDLE" "$STAGE/dmg-banner.tiff" "$DMG_TMP" "libfurry"
mv -f "$DMG_TMP" "$DMG_OUT"
DMG_TMP=""

echo "Built: $DMG_OUT, $ZIP_OUT, $UPD_OUT"
