#!/usr/bin/env bash
# Build Linux x86_64 tar.gz, AppImage, Debian .deb and signed-updater payload for libfurry (Qt6).
# Usage: desktop/packaging/linux/build.sh <build_dir> <out_dir>
# Environment: QT_ROOT, LINUX_DEPS (optional: appimagetool + runtime-x86_64), FFMPEG_LIB_DIR (optional minimal libav*), LIBFURRY_BUILD_JOBS (default 2).
set -euo pipefail

BUILD_DIR="${1:?build_dir}"
OUT_DIR="${2:?out_dir}"
mkdir -p "$BUILD_DIR" "$OUT_DIR"
BUILD_DIR="$(cd "$BUILD_DIR" && pwd -P)"
OUT_DIR="$(cd "$OUT_DIR" && pwd -P)"
HERE="$(cd "$(dirname "$0")" && pwd -P)"
REPO_ROOT="$(cd "$HERE/../../.." && pwd -P)"
VERSION="$(tr -d '[:space:]' < "$REPO_ROOT/VERSION")"
QT_ROOT="${QT_ROOT:?set QT_ROOT to Qt6 Linux gcc_64 prefix}"
LINUX_DEPS="${LINUX_DEPS:-}"
FFMPEG_LIB_DIR="${FFMPEG_LIB_DIR:-}"
JOBS="${LIBFURRY_BUILD_JOBS:-2}"

cmake -S "$REPO_ROOT/desktop" -B "$BUILD_DIR" -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_PREFIX_PATH="$QT_ROOT" \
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
mkdir -p "$STAGE/lib" "$STAGE/plugins" "$STAGE/licenses"
cp "$BUILD_DIR/app/libfurry" "$STAGE/libfurry"
cp "$BUILD_DIR/app/libfurry-update-helper" "$STAGE/libfurry-update-helper"

# Pre-stage minimal shared FFmpeg libraries when provided so collect() skips Qt's full libav*.
if [[ -n "$FFMPEG_LIB_DIR" ]] && ls "$FFMPEG_LIB_DIR"/libavcodec.so* >/dev/null 2>&1; then
  cp -L "$FFMPEG_LIB_DIR"/lib*.so* "$STAGE/lib/"
fi

# Copy only the X11/Wayland, TLS, image and FFmpeg multimedia plugins libfurry actually uses
# (excludes QML/Quick compositor plugins and unused image/SVG decoders).
for plugin in \
  platforms/libqxcb.so \
  platforms/libqwayland.so \
  styles \
  platformthemes/libqxdgdesktopportal.so \
  xcbglintegrations/libqxcb-glx-integration.so \
  wayland-shell-integration/libxdg-shell.so \
  wayland-decoration-client/libbradient.so \
  wayland-graphics-integration-client/libqt-plugin-wayland-egl.so \
  tls/libqopensslbackend.so \
  imageformats/libqgif.so \
  imageformats/libqjpeg.so \
  imageformats/libqwebp.so \
  imageformats/libqico.so \
  multimedia/libffmpegmediaplugin.so; do
  [ -e "$QT_ROOT/plugins/$plugin" ] || continue
  mkdir -p "$STAGE/plugins/$(dirname "$plugin")"
  cp -R "$QT_ROOT/plugins/$plugin" "$STAGE/plugins/$(dirname "$plugin")/"
done

collect() {
  local queue=("$@")
  while [ ${#queue[@]} -gt 0 ]; do
    local item=${queue[0]}
    queue=("${queue[@]:1}")
    while read -r name _ path _; do
      [ -n "${path:-}" ] && [ -e "$path" ] || continue
      case "$path" in
        "$QT_ROOT"/lib/*|*/libavcodec.so*|*/libavformat.so*|*/libavutil.so*|*/libswresample.so*|*/libswscale.so*|*/libwayland-client.so*|*/libwayland-cursor.so*|*/libwayland-egl.so*|*/libxcb-cursor.so*|*/libxcb-icccm.so*|*/libxcb-image.so*|*/libxcb-keysyms.so*|*/libxcb-render-util.so*|*/libxcb-xinerama.so*|*/libxkbcommon-x11.so*|*/libxcb-util.so*)
          if [ ! -e "$STAGE/lib/$name" ]; then
            cp -L "$path" "$STAGE/lib/$name"
            queue+=("$STAGE/lib/$name")
          fi
          ;;
      esac
    done < <(LD_LIBRARY_PATH="$STAGE/lib:$QT_ROOT/lib" ldd "$item" 2>/dev/null | grep '=>' || true)
  done
}

mapfile -d '' plugins < <(find "$STAGE/plugins" -type f -name '*.so' -print0)
collect "$STAGE/libfurry" "${plugins[@]}"

# Guard against unused SVG bloat slipping back into Linux packages
# (note: Qt 6.11.3 Linux's libffmpegmediaplugin.so links libQt6Quick/libQt6Qml itself).
for forbidden in libQt6Svg.so.6; do
  if [ -e "$STAGE/lib/$forbidden" ]; then
    echo "Error: unexpected unused library staged: $forbidden" >&2
    exit 1
  fi
done

find "$STAGE/lib" -type f -name '*.so*' -exec patchelf --set-rpath '$ORIGIN' {} \;
find "$STAGE/plugins" -type f -name '*.so' -exec patchelf --set-rpath '$ORIGIN/../../lib' {} \;
patchelf --set-rpath '$ORIGIN/lib' "$STAGE/libfurry"
printf '[Paths]\nPlugins = plugins\n' > "$STAGE/qt.conf"

cp "$REPO_ROOT/LICENSE" "$STAGE/licenses/LICENSE"
cp -R "$REPO_ROOT/third_party" "$STAGE/licenses/third_party"
strip --strip-all -R .comment -R .note "$STAGE/libfurry" "$STAGE/libfurry-update-helper" || true
find "$STAGE/lib" "$STAGE/plugins" -type f -name '*.so*' -exec strip --strip-unneeded {} \; 2>/dev/null || true
install -Dm644 "$REPO_ROOT/desktop/app/resources/window-icon.png" "$STAGE/libfurry.png"

cat > "$STAGE/local.e322.mac.desktop" <<'DESK'
[Desktop Entry]
Type=Application
Name=libfurry
Comment=Native Qt6 e621 gallery and media viewer
Exec=libfurry %F
Icon=libfurry
Categories=Graphics;Viewer;
StartupWMClass=libfurry
DESK

# Verify ELF closure and resolve Debian dependencies.
SYSTEM_DEPS="$(python3 "$REPO_ROOT/desktop/packaging/linux/system_dependencies.py" "$STAGE")"
echo "Resolved Debian dependencies: $SYSTEM_DEPS"

# Smoke check staged binaries
test "$("$STAGE/libfurry" --version)" = "$VERSION"
test "$("$STAGE/libfurry-update-helper" --version)" = "$VERSION"

# 1) Tarball and signed-updater payload
TAR_OUT="$OUT_DIR/libfurry-${VERSION}-linux-x86_64.tar.gz"
UPD_OUT="$OUT_DIR/libfurry-${VERSION}-linux-x86_64.update.tar.gz"
GZIP=-9 tar -C "$WORK" -czf "$TAR_OUT" libfurry
GZIP=-9 tar -C "$STAGE" -czf "$UPD_OUT" .

# 2) AppImage
if [[ -n "$LINUX_DEPS" && -x "$LINUX_DEPS/appimagetool" && -f "$LINUX_DEPS/runtime-x86_64" ]]; then
  APPDIR="$WORK/AppDir"
  mkdir -p "$APPDIR/usr"
  cp -R "$STAGE" "$APPDIR/usr/libfurry"
  cp "$STAGE/local.e322.mac.desktop" "$APPDIR/"
  cp "$STAGE/libfurry.png" "$APPDIR/libfurry.png"
  ln -sf libfurry.png "$APPDIR/.DirIcon"
  cat > "$APPDIR/AppRun" <<'RUN'
#!/bin/sh
HERE="$(dirname "$(readlink -f "$0")")"
exec "$HERE/usr/libfurry/libfurry" "$@"
RUN
  chmod 755 "$APPDIR/AppRun"
  APPIMAGE_OUT="$OUT_DIR/libfurry-${VERSION}-linux-x86_64.AppImage"
  ARCH=x86_64 APPIMAGE_EXTRACT_AND_RUN=1 "$LINUX_DEPS/appimagetool" \
    --runtime-file "$LINUX_DEPS/runtime-x86_64" "$APPDIR" "$APPIMAGE_OUT"
  chmod 755 "$APPIMAGE_OUT"
fi

# 3) Debian package (.deb) with xz compression
DEB="$WORK/deb"
mkdir -p "$DEB/DEBIAN" "$DEB/opt" "$DEB/usr/bin" "$DEB/usr/share/applications" "$DEB/usr/share/icons/hicolor/256x256/apps"
cp -R "$STAGE" "$DEB/opt/libfurry"
ln -s /opt/libfurry/libfurry "$DEB/usr/bin/libfurry"
cp "$STAGE/local.e322.mac.desktop" "$DEB/usr/share/applications/"
cp "$STAGE/libfurry.png" "$DEB/usr/share/icons/hicolor/256x256/apps/libfurry.png"
cat > "$DEB/DEBIAN/control" <<CONTROL
Package: libfurry
Version: $VERSION
Section: graphics
Priority: optional
Architecture: amd64
Maintainer: libfurry <hikariatama@users.noreply.github.com>
Depends: $SYSTEM_DEPS
Description: Native Qt6 e621 gallery and media viewer
 Fast native Qt6 desktop client for e621 with tag search, virtualized grid and media viewer.
CONTROL
DEB_OUT="$OUT_DIR/libfurry_${VERSION}_amd64.deb"
dpkg-deb -Zxz --root-owner-group --build "$DEB" "$DEB_OUT" >/dev/null

ls -lh "$OUT_DIR"
