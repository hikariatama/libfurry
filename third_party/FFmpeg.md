# FFmpeg and dav1d

Prebuilt desktop packages of `libfurry` ship minimal shared FFmpeg 7.1.5 libraries (`libavcodec`, `libavformat`, `libavutil`, `libswscale`, `libswresample`) built for Qt Multimedia video playback, statically linked against `libdav1d` 1.5.5 for AV1 decoding.

- **FFmpeg 7.1.5**: LGPL-2.1-or-later (`--enable-shared`, dynamically linked and replaceable; no GPL components enabled). Source: <https://ffmpeg.org/releases/ffmpeg-7.1.5.tar.xz>
- **dav1d 1.5.5**: BSD-2-Clause. Source: <https://downloads.videolan.org/pub/videolan/dav1d/1.5.5/dav1d-1.5.5.tar.xz>
