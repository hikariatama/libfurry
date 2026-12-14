#!/usr/bin/env bash
# Build minimal LGPL-2.1-or-later shared FFmpeg 7.1.5 + static dav1d 1.5.5 libraries for QtMultimedia.
# Usage: desktop/packaging/ci/build_ffmpeg.sh <macos-arm64|macos-x86_64|linux-x86_64|windows-x86_64> <src_dir> <out_dir> [zlib_src]
set -euo pipefail

TARGET="${1:?target (macos-arm64|macos-x86_64|linux-x86_64|windows-x86_64)}"
SRC_DIR="$(cd "${2:?src dir with ffmpeg/ and dav1d/}" && pwd -P)"
OUT_DIR="${3:?output prefix dir}"
ZLIB_SRC="${4:-}"

HERE="$(cd "$(dirname "$0")" && pwd -P)"
mkdir -p "$OUT_DIR"
OUT_DIR="$(cd "$OUT_DIR" && pwd -P)"

# Rebuild only if script, lockfile pins, or target changed.
STAMP_HASH="$(python3 -c '
import hashlib, sys
h = hashlib.sha256()
h.update(sys.argv[1].encode())
for p in sys.argv[2:]:
    with open(p, "rb") as f:
        h.update(f.read())
print(h.hexdigest()[:16])
' "$TARGET" "$0" "$HERE/deps.lock.json")"

MARKER_LIB="$OUT_DIR/lib/libavcodec.61.dylib"
case "$TARGET" in
  linux-*)   MARKER_LIB="$OUT_DIR/lib/libavcodec.so.61" ;;
  windows-*) MARKER_LIB="$OUT_DIR/bin/avcodec-61.dll" ;;
esac

if [[ -f "$OUT_DIR/.built" && "$(cat "$OUT_DIR/.built")" == "$STAMP_HASH" && -f "$MARKER_LIB" ]]; then
  echo "build_ffmpeg: using cached $TARGET ($STAMP_HASH) in $OUT_DIR"
  exit 0
fi

JOBS="${LIBFURRY_BUILD_JOBS:-2}"
WORK="$(mktemp -d "${TMPDIR:-/tmp}/libfurry-ffmpeg-XXXXXX")"
cleanup() { rm -rf "$WORK"; }
trap cleanup EXIT
trap 'cleanup; exit 130' INT
trap 'cleanup; exit 143' TERM

mkdir -p "$WORK/bin" "$WORK/ffbuild/_deps/include" "$WORK/ffbuild/_deps/lib/pkgconfig"

PREFIX_MAP="-ffile-prefix-map=$SRC_DIR=/libfurry-ffmpeg-src -ffile-prefix-map=$WORK=/libfurry-ffmpeg-build"
if [[ -n "$ZLIB_SRC" ]]; then
  ZLIB_SRC="$(cd "$ZLIB_SRC" && pwd -P)"
  PREFIX_MAP="$PREFIX_MAP -ffile-prefix-map=$ZLIB_SRC=/libfurry-zlib-src"
fi

HAVE_NASM=false
command -v nasm >/dev/null 2>&1 && HAVE_NASM=true

DAV1D_MESON_EXTRA=()
FF_PLATFORM_FLAGS=()

case "$TARGET" in
  macos-arm64|macos-x86_64)
    ARCH="${TARGET#macos-}"
    MINVER=13.0
    # Rewrite -lavcodec/-lavutil to -Wl,-reexport-* when linking macOS dylibs so QtMultimedia's
    # two-level namespace bindings to libavformat/libavcodec resolve cleanly.
    cat > "$WORK/bin/lf-cc" <<WRAP
#!/bin/bash
is_dylib=0
is_compile=0
for a in "\$@"; do
  case "\$a" in
    -dynamiclib) is_dylib=1 ;;
    -c) is_compile=1 ;;
  esac
done
args=(-arch $ARCH -mmacosx-version-min=$MINVER $PREFIX_MAP)
if (( is_dylib )); then
  for a in "\$@"; do
    case "\$a" in
      -lavcodec|-lavutil) args+=("-Wl,-reexport\$a") ;;
      *) args+=("\$a") ;;
    esac
  done
else
  args+=("\$@")
fi
(( is_compile )) && args+=(-Oz)
exec clang "\${args[@]}"
WRAP
    cat > "$WORK/bin/lf-cxx" <<WRAP
#!/bin/sh
exec clang++ -arch $ARCH -mmacosx-version-min=$MINVER $PREFIX_MAP "\$@"
WRAP
    chmod +x "$WORK/bin/lf-cc" "$WORK/bin/lf-cxx"
    export PATH="$WORK/bin:$PATH"

    if [[ "$ARCH" == "arm64" ]] || [[ "$HAVE_NASM" == "true" ]]; then
      DAV1D_ASM=true
    else
      DAV1D_ASM=false
      FF_PLATFORM_FLAGS+=(--disable-x86asm)
    fi

    cat > "$WORK/dav1d-cross.ini" <<INI
[binaries]
c = 'lf-cc'
ar = 'ar'
strip = 'strip'

[built-in options]
c_args = ['-Oz']
c_link_args = ['-arch', '$ARCH', '-mmacosx-version-min=$MINVER']

[host_machine]
system = 'darwin'
cpu_family = '$([[ "$ARCH" == "arm64" ]] && echo aarch64 || echo x86_64)'
cpu = '$ARCH'
endian = 'little'
INI
    DAV1D_MESON_EXTRA=(--cross-file "$WORK/dav1d-cross.ini" "-Denable_asm=$DAV1D_ASM")

    FF_PLATFORM_FLAGS+=(
      --enable-cross-compile --arch="$ARCH" --target-os=darwin
      --cc=lf-cc --cxx=lf-cxx --ar=ar --ranlib=ranlib --strip=strip
      --enable-zlib --enable-videotoolbox --enable-audiotoolbox
      --enable-hwaccel=h264_videotoolbox,hevc_videotoolbox,vp9_videotoolbox,av1_videotoolbox
      "--extra-cflags=-Oz -ffunction-sections -fdata-sections"
      "--extra-ldflags=-Wl,-dead_strip"
    )
    ;;

  linux-x86_64)
    cat > "$WORK/bin/lf-cc" <<WRAP
#!/bin/sh
exec gcc $PREFIX_MAP "\$@"
WRAP
    cat > "$WORK/bin/lf-cxx" <<WRAP
#!/bin/sh
exec g++ $PREFIX_MAP "\$@"
WRAP
    chmod +x "$WORK/bin/lf-cc" "$WORK/bin/lf-cxx"
    export PATH="$WORK/bin:$PATH"

    if [[ "$HAVE_NASM" == "true" ]]; then
      DAV1D_ASM=true
    else
      DAV1D_ASM=false
      FF_PLATFORM_FLAGS+=(--disable-x86asm)
    fi

    DAV1D_MESON_EXTRA=("-Denable_asm=$DAV1D_ASM")
    export CC=lf-cc CXX=lf-cxx

    FF_PLATFORM_FLAGS+=(
      --arch=x86_64 --target-os=linux
      --cc=lf-cc --cxx=lf-cxx
      --enable-zlib
      "--extra-cflags=-Os -ffunction-sections -fdata-sections"
      "--extra-ldflags=-Wl,--gc-sections -Wl,--as-needed"
    )
    ;;

  windows-x86_64)
    if [[ -n "${LLVM_MINGW:-}" ]]; then
      export PATH="$LLVM_MINGW/bin:$PATH"
    fi
    cat > "$WORK/bin/lf-cc" <<WRAP
#!/bin/sh
exec x86_64-w64-mingw32-clang $PREFIX_MAP "\$@"
WRAP
    cat > "$WORK/bin/lf-cxx" <<WRAP
#!/bin/sh
exec x86_64-w64-mingw32-clang++ $PREFIX_MAP "\$@"
WRAP
    chmod +x "$WORK/bin/lf-cc" "$WORK/bin/lf-cxx"
    export PATH="$WORK/bin:$PATH"

    if [[ "$HAVE_NASM" == "true" ]]; then
      DAV1D_ASM=true
    else
      DAV1D_ASM=false
      FF_PLATFORM_FLAGS+=(--disable-x86asm)
    fi

    cat > "$WORK/dav1d-cross.ini" <<INI
[binaries]
c = 'lf-cc'
ar = 'x86_64-w64-mingw32-ar'
strip = 'x86_64-w64-mingw32-strip'
windres = 'x86_64-w64-mingw32-windres'

[built-in options]
c_args = ['-Oz']

[host_machine]
system = 'windows'
cpu_family = 'x86_64'
cpu = 'x86_64'
endian = 'little'
INI
    DAV1D_MESON_EXTRA=(--cross-file "$WORK/dav1d-cross.ini" "-Denable_asm=$DAV1D_ASM")

    # Build static zlib for Windows (llvm-mingw has no system zlib).
    [[ -n "$ZLIB_SRC" && -d "$ZLIB_SRC" ]] || { echo "windows-x86_64 requires ZLIB_SRC" >&2; exit 2; }
    mkdir -p "$WORK/zlib-build"
    for f in adler32 compress crc32 deflate gzclose gzlib gzread gzwrite infback inffast inflate inftrees trees uncompr zutil; do
      lf-cc -Os -ffunction-sections -fdata-sections -c "$ZLIB_SRC/$f.c" -o "$WORK/zlib-build/$f.o"
    done
    x86_64-w64-mingw32-ar rcs "$WORK/ffbuild/_deps/lib/libz.a" "$WORK/zlib-build"/*.o
    cp "$ZLIB_SRC/zlib.h" "$ZLIB_SRC/zconf.h" "$WORK/ffbuild/_deps/include/"

    FF_PLATFORM_FLAGS+=(
      --enable-cross-compile --arch=x86_64 --target-os=mingw32
      --cross-prefix=x86_64-w64-mingw32-
      --cc=lf-cc --cxx=lf-cxx
      --ar=x86_64-w64-mingw32-ar --ranlib=x86_64-w64-mingw32-ranlib --strip=x86_64-w64-mingw32-strip
      --windres=x86_64-w64-mingw32-windres
      --enable-w32threads --disable-pthreads
      --enable-zlib --enable-d3d11va --enable-dxva2
      --enable-hwaccel=h264_d3d11va,h264_d3d11va2,hevc_d3d11va,hevc_d3d11va2,vp9_d3d11va,vp9_d3d11va2,av1_d3d11va,av1_d3d11va2,h264_dxva2,hevc_dxva2,vp9_dxva2,av1_dxva2
      "--extra-cflags=-Oz -ffunction-sections -fdata-sections -I_deps/include"
      "--extra-ldflags=-Wl,--gc-sections -L_deps/lib"
    )
    ;;

  *)
    echo "Unknown target: $TARGET" >&2
    exit 2
    ;;
esac

# 1. Build static libdav1d (BSD-2-Clause) for AV1 video decoding.
meson setup "$WORK/dav1d-build" "$SRC_DIR/dav1d" \
  --buildtype=minsize \
  --default-library=static \
  --prefix=/opt/libfurry-dav1d \
  --libdir=lib \
  -Denable_tools=false \
  -Denable_tests=false \
  -Denable_examples=false \
  -Denable_docs=false \
  -Dfuzzing_engine=none \
  -Dlogging=false \
  -Dtestdata_tests=false \
  "${DAV1D_MESON_EXTRA[@]}"

nice -n 19 ninja -C "$WORK/dav1d-build" -j "$JOBS" -l "$JOBS"
DESTDIR="$WORK/dav1d-stage" ninja -C "$WORK/dav1d-build" install
cp -R "$WORK/dav1d-stage/opt/libfurry-dav1d/include/"* "$WORK/ffbuild/_deps/include/"
cp "$WORK/dav1d-stage/opt/libfurry-dav1d/lib/libdav1d.a" "$WORK/ffbuild/_deps/lib/"
DAV1D_VER="$(sed -n 's/^Version: *//p' "$WORK/dav1d-stage/opt/libfurry-dav1d/lib/pkgconfig/dav1d.pc" | head -n1)"
cat > "$WORK/ffbuild/_deps/lib/pkgconfig/dav1d.pc" <<PC
prefix=\${pcfiledir}/../..
libdir=\${prefix}/lib
includedir=\${prefix}/include

Name: libdav1d
Description: AV1 decoding library
Version: ${DAV1D_VER:-1.5.5}
Libs: -L\${libdir} -ldav1d
Libs.private: $([[ "$TARGET" == windows-* ]] && echo "" || echo "-lpthread")
Cflags: -I\${includedir}
PC

# 2. Build minimal shared FFmpeg 7.1.5 (LGPL-2.1-or-later) for e621 playback via QtMultimedia.
PKG_CONFIG_BIN="$(command -v pkg-config || command -v pkgconf)"

DECODERS=(
  vp8 vp9 h264 hevc av1 libdav1d
  mpeg4 mjpeg gif webp png
  opus vorbis aac aac_latm mp3 mp3float flac alac ac3
  pcm_s16le pcm_s16be pcm_s24le pcm_s32le pcm_u8 pcm_f32le pcm_f32be
)
DEMUXERS=(
  matroska mov ogg gif mp3 aac wav flac m4v h264 hevc
)
PARSERS=(
  vp8 vp9 h264 hevc av1 mpeg4video mjpeg
  opus vorbis aac aac_latm mpegaudio flac ac3 gif webp png
)
BSFS=(
  vp9_superframe_split h264_mp4toannexb hevc_mp4toannexb
  aac_adtstoasc extract_extradata
  av1_frame_split av1_frame_merge av1_metadata null
)
PROTOCOLS=(file pipe http tcp)

join_csv() { local IFS=,; echo "$*"; }

cd "$WORK/ffbuild"
PKG_CONFIG_LIBDIR="$WORK/ffbuild/_deps/lib/pkgconfig" \
PKG_CONFIG_PATH="" \
"$SRC_DIR/ffmpeg/configure" \
  --prefix=/opt/libfurry-ffmpeg \
  --pkg-config="$PKG_CONFIG_BIN" \
  --pkg-config-flags="--static" \
  --disable-everything \
  --disable-programs \
  --disable-doc \
  --disable-debug \
  --disable-avdevice \
  --disable-avfilter \
  --disable-postproc \
  --enable-network \
  --disable-autodetect \
  --disable-iconv \
  --disable-bzlib \
  --disable-lzma \
  --enable-shared \
  --disable-static \
  --enable-small \
  --enable-pic \
  --enable-libdav1d \
  "--enable-decoder=$(join_csv "${DECODERS[@]}")" \
  "--enable-demuxer=$(join_csv "${DEMUXERS[@]}")" \
  "--enable-parser=$(join_csv "${PARSERS[@]}")" \
  "--enable-bsf=$(join_csv "${BSFS[@]}")" \
  "--enable-protocol=$(join_csv "${PROTOCOLS[@]}")" \
  "${FF_PLATFORM_FLAGS[@]}"

nice -n 19 make -j "$JOBS" -l "$JOBS"
make install DESTDIR="$WORK/ffstage"

# 3. Stage clean SONAME files and rewrite macOS install names / Linux rpaths.
rm -rf "$OUT_DIR/bin" "$OUT_DIR/lib"
STAGE_ROOT="$WORK/ffstage/opt/libfurry-ffmpeg"

case "$TARGET" in
  macos-*)
    mkdir -p "$OUT_DIR/lib"
    for lib in "$STAGE_ROOT"/lib/lib*.[0-9]*.dylib; do
      [[ -L "$lib" ]] && continue
      base="$(basename "$lib")"
      soname="$(echo "$base" | sed -E 's/^(lib[^.]+\.[0-9]+)\..*\.dylib$/\1.dylib/')"
      cp "$lib" "$OUT_DIR/lib/$soname"
      chmod 755 "$OUT_DIR/lib/$soname"
    done
    for lib in "$OUT_DIR"/lib/*.dylib; do
      soname="$(basename "$lib")"
      install_name_tool -id "@rpath/$soname" "$lib"
      while IFS= read -r dep; do
        [[ -z "$dep" ]] && continue
        dep_base="$(basename "$dep")"
        dep_so="$(echo "$dep_base" | sed -E 's/^(lib[^.]+\.[0-9]+)(\.[0-9]+)*\.dylib$/\1.dylib/')"
        install_name_tool -change "$dep" "@loader_path/$dep_so" "$lib"
      done < <(otool -L "$lib" | awk '/\/opt\/libfurry-ffmpeg\/lib\//{print $1}')
      strip -x "$lib"
    done
    ;;

  linux-x86_64)
    mkdir -p "$OUT_DIR/lib"
    for lib in "$STAGE_ROOT"/lib/lib*.so.[0-9]*; do
      [[ -L "$lib" ]] && continue
      soname="$(readelf -d "$lib" | sed -n 's/.*(SONAME).*\[\(.*\)\]/\1/p')"
      [[ -n "$soname" ]] || soname="$(basename "$lib")"
      cp "$lib" "$OUT_DIR/lib/$soname"
      chmod 755 "$OUT_DIR/lib/$soname"
      patchelf --set-rpath '$ORIGIN' "$OUT_DIR/lib/$soname"
      strip --strip-unneeded "$OUT_DIR/lib/$soname"
    done
    ;;

  windows-x86_64)
    mkdir -p "$OUT_DIR/bin"
    cp "$STAGE_ROOT"/bin/av*-[0-9]*.dll "$STAGE_ROOT"/bin/sw*-[0-9]*.dll "$OUT_DIR/bin/"
    x86_64-w64-mingw32-strip --strip-unneeded "$OUT_DIR"/bin/*.dll
    ;;
esac

printf '%s\n' "$STAMP_HASH" > "$OUT_DIR/.built"
ls -lh "$OUT_DIR/bin" "$OUT_DIR/lib" 2>/dev/null || true
