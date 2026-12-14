# Working on libfurry

## Build and check

- Repository layout: `desktop/` (native C++20 / Qt6 Widgets app: `desktop/core/`, `desktop/app/`, `desktop/tests/`, `desktop/packaging/`), `android/` (native Kotlin / Jetpack Compose app), `landing/` (static site without a build step), `scripts/` (release/check helpers).
- Desktop: configure and build with CMake 3.21+, Ninja and Qt6 (Core, Network, Widgets, Test; optional Multimedia):
  - Core + tests: `cmake -S desktop/core -B build/core -G Ninja -DLIBFURRY_CORE_TESTS=ON && cmake --build build/core --parallel 2 && build/core/libfurry_core_tests`
  - Full app (with QA driver for offscreen tests): `cmake -S desktop -B build/app -G Ninja -DLIBFURRY_QA=ON -DLIBFURRY_CORE_TESTS=ON && cmake --build build/app --parallel 2`
  - Offscreen GUI suite: `QT_QPA_PLATFORM=offscreen python3 desktop/tests/test_gui_offscreen.py build/app/app/libfurry`
- Package macOS builds with `desktop/packaging/macos/build.sh arm64 <build_dir> <out_dir>` (or `x86_64`); ordinary packaging must not discover signing certificates.
- Android: build and test with Gradle (`cd android && ./gradlew testDebugUnitTest assembleRelease`).
- Never overload shared build hosts: cap parallel jobs (`--parallel 2 -- -l 2`, `nice -n 19`).
- Tests must use mocked local HTTP servers and temporary profile directories, without a real account, host Keychain or the user's downloads/profile.
- Use two spaces, LF and existing module conventions.

## Security and behavior

- API redirects stay on the allowed HTTPS origin (`https://e621.net`); account mutations (`POST`/`PATCH`/`DELETE`) never redirect. Validate every media redirect (`https://(static\d*\.)?(e621|e926).net/data/*`) before connecting, max 5 hops.
- Preserve the serial API scheduler and 1100 ms rate interval (including after 429/503 retries), bounded bodies/queues/caches, cancellation and visible saturation errors. Never bypass admission limits with an alternate request path.
- Store credentials in macOS Keychain (with one-time read-only migration from legacy Electron `credentials.bin` `v10` blobs) or 0600 isolated test files. Validate account intent (`credentialGeneration` / `accountRevision` / `authGeneration`) immediately before committing; late work must not restore credentials or apply another account's reactions.
- Preserve search geometry, post IDs, scroll anchors and content-addressed snapshot identity across eviction, account changes, filtering and layout changes. Never substitute a changed API page for a missing original snapshot.
- Preserve saved-session snapshots until a replacement session is committed. Keep corrupt `settings.json`/`session.json`/`downloads.json` originals as `.damaged-*`; block writes if preserving the original fails. Flush pending settings, session and downloads on both window close and `aboutToQuit`.
- Downloads use temporary `.part` files, streaming size/MD5 validation (`Accept-Encoding: identity`) and atomic finalization (hard-link with cross-filesystem fallback). Report download and account-action outcomes separately; account changes and cancellation stop stale authenticated actions.
- Preserve current app/profile identifiers (`local.e322.mac`, `~/Library/Application Support/e322`) so existing accounts, settings and sessions remain usable.
- First launch uses `order:hot` and all ratings; keep the explicit Safe filter. Preserve existing controls and independent grid/viewer state.
- Keep landing visuals consistent with the application. Preserve `third_party/`, included license resources and artwork source attribution.

## Repository and releases

- Keep current development instructions in this file; do not add a documentation archive or a `docs/` directory.
- Keep README files concise and user-facing. Preserve licenses, third-party notices and asset attribution.
- Use synthetic fixtures. Never commit credentials, account data, private profiles, databases, local diagnostics, dependencies or build products.
- Keep one commit per version on `main`, named `vX.Y.Z`, with the matching version tag. Do not invent versions for repository maintenance.
- Published history, tags and assets may be replaced only with explicit owner authorization. Report source checks, builds, publication and deployed behavior separately.
- Keep deployment mirrors on the same reviewed source commit. A Git push does not authorize deployment or installation.
