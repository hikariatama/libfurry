<img src="https://github.com/user-attachments/assets/b937aa26-7726-48a5-a8e0-017015e2af4c" width="200" alt="libfurry" />

![vibecoded](https://img.shields.io/badge/vibecoded-545454)
[![open-source](https://img.shields.io/badge/open--source-545454)](LICENSE)
[![release](https://img.shields.io/badge/release-tag--v1.0.1-377f86)](https://github.com/hikariatama/libfurry/releases/tag/v1.0.1)
[![CI](https://github.com/hikariatama/libfurry/actions/workflows/ci.yml/badge.svg)](https://github.com/hikariatama/libfurry/actions/workflows/ci.yml)
[![AGPL-3.0](https://img.shields.io/badge/license-AGPL--3.0-545454)](LICENSE)

> A fast native e621 gallery for macOS, Linux, Windows (`desktop/`, Qt6) and Android (`android/`, Kotlin + Jetpack Compose). Tag search, virtualized grid and media viewer.

<img src="https://github.com/user-attachments/assets/fcc0c134-069f-4e23-b356-7acb1504123c" width="100%" alt="libfurry screenshot" />

## Download

<table>
  <thead><tr><th>Platform</th><th>Download</th></tr></thead>
  <tbody>
    <tr><td>macOS · Apple Silicon</td><td><a href="https://github.com/hikariatama/libfurry/releases/download/v1.0.1/libfurry-1.0.1-macos-arm64.dmg"><img alt="DMG Apple Silicon" src="https://img.shields.io/badge/DMG-Apple%20Silicon-377f86" /></a> <a href="https://github.com/hikariatama/libfurry/releases/download/v1.0.1/libfurry-1.0.1-macos-arm64.zip"><img alt="ZIP Apple Silicon" src="https://img.shields.io/badge/ZIP-Apple%20Silicon-545454" /></a></td></tr>
    <tr><td>macOS · Intel</td><td><a href="https://github.com/hikariatama/libfurry/releases/download/v1.0.1/libfurry-1.0.1-macos-x86_64.dmg"><img alt="DMG Intel" src="https://img.shields.io/badge/DMG-Intel-377f86" /></a> <a href="https://github.com/hikariatama/libfurry/releases/download/v1.0.1/libfurry-1.0.1-macos-x86_64.zip"><img alt="ZIP Intel" src="https://img.shields.io/badge/ZIP-Intel-545454" /></a></td></tr>
    <tr><td>Linux · x86_64</td><td><a href="https://github.com/hikariatama/libfurry/releases/download/v1.0.1/libfurry-1.0.1-linux-x86_64.AppImage"><img alt="AppImage" src="https://img.shields.io/badge/AppImage-x86__64-377f86" /></a> <a href="https://github.com/hikariatama/libfurry/releases/download/v1.0.1/libfurry_1.0.1_amd64.deb"><img alt="DEB amd64" src="https://img.shields.io/badge/DEB-amd64-545454" /></a> <a href="https://github.com/hikariatama/libfurry/releases/download/v1.0.1/libfurry-1.0.1-linux-x86_64.tar.gz"><img alt="tar.gz" src="https://img.shields.io/badge/tar.gz-x86__64-545454" /></a></td></tr>
    <tr><td>Windows · x86_64</td><td><a href="https://github.com/hikariatama/libfurry/releases/download/v1.0.1/libfurry-1.0.1-windows-x86_64-setup.exe"><img alt="Setup EXE" src="https://img.shields.io/badge/Setup-EXE-377f86" /></a> <a href="https://github.com/hikariatama/libfurry/releases/download/v1.0.1/libfurry-1.0.1-windows-x86_64-portable.zip"><img alt="Portable ZIP" src="https://img.shields.io/badge/Portable-ZIP-545454" /></a></td></tr>
    <tr><td>Android</td><td><a href="https://github.com/hikariatama/libfurry/releases/download/v1.0.1/libfurry-1.0.1-android.apk"><img alt="Android APK" src="https://img.shields.io/badge/APK-Android-377f86" /></a></td></tr>
  </tbody>
</table>

Every push to `main` builds macOS, Linux, Windows and Android packages and updates the draft release of `VERSION`; published versions and their tags are immutable, so further releases require a new version. Before publication, maintainers can download drafts from [Releases](https://github.com/hikariatama/libfurry/releases). Checksums are in `SHA256SUMS`.

## Development

### Desktop (`desktop/`)

Requires a C++20 compiler, CMake 3.21+, Ninja and Qt 6 (Core, Network, Widgets, Test; optional Multimedia).

```sh
cmake -S desktop -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DLIBFURRY_QA=ON -DLIBFURRY_CORE_TESTS=ON
cmake --build build --parallel 2
./build/app/libfurry
```

```sh
./build/core/libfurry_core_tests
QT_QPA_PLATFORM=offscreen python3 desktop/tests/test_gui_offscreen.py ./build/app/libfurry
```

```sh
desktop/packaging/macos/build.sh arm64 build/mac out/mac
QT_ROOT=/path/to/qt-linux LINUX_DEPS=/path/to/linux-deps desktop/packaging/linux/build.sh build/linux out/linux
QT_HOST=/path/to/qt-linux QT_WIN=/path/to/qt-windows LLVM_MINGW=/path/to/llvm-mingw desktop/packaging/windows/build.sh build/win out/win
```

### Android (`android/`)

Requires JDK 17+ and Android SDK (API 35).

```sh
cd android
./gradlew testDebugUnitTest assembleRelease
```

## Landing deployment

The root `Dockerfile` serves `landing/` through Nginx and verifies `desktop/core` tests in its test stage. See [landing/README.md](landing/README.md).

The first launch opens `order:hot` with all ratings. Select **Safe** or add `rating:safe` to your query to filter results.

[Development and checks](AGENTS.md) · [Third-party licenses](third_party/)
