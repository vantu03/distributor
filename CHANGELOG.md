# Changelog

## 1.0.8

- **Pre-download Preflight Check (`distributor_preflight` / `controller.runPreflight()`):**
  - Verifies free user-accessible disk space on both staging and target volumes (subtracting any already-resumed `.partial` bytes), direct write permissions via atomic probe files (`O_CREAT|O_EXCL|O_NOFOLLOW` / `CREATE_NEW`), read-only mounts (`ST_RDONLY` / `FILE_READ_ONLY_VOLUME`), OS elevation capability (`osascript` on macOS `/Applications`, `pkexec` on Linux `/opt`), architecture compatibility, and `update.lock` status before downloading.
  - Exposes structured `PreflightResult` (`requiredBytes`, `availableBytes`, `shortfallBytes`, `stagingWritable`, `installWritable`, `requiresElevation`, `readOnlyFilesystem`, `updateInProgress`, `issues`, `message`) and automatically runs fail-fast inside `download()` / `downloadUpdate()` before opening any HTTP connection.
- **Structured Update Events (`distributor_event` / `controller.events`):**
  - Added 22 typed lifecycle & diagnostic events (`check_*`, `preflight_*`, `download_started`, `download_retry` with attempt & HTTP status, `download_paused`, `download_resumed`, `download_completed`, `download_failed`, `download_cancelled`, `verify_*`, `delta_fallback`, `stage_*`, `apply_*`, `healthy_marked`, `rollback_triggered`, `root_rotated`) via thread-safe FIFO `distributor_pop_event()`, push callback `distributor_set_event_callback()`, C++ SDK `Updater::on_event` / `drain_events()`, and Dart/Flutter `events` stream + `toAnalyticsMap()`.
- **Custom URL Schemes / Deep Linking (`app.url_schemes` / `--url-scheme`):**
  - Added RFC 3986 scheme validation + reserved-scheme denylist across CLI, `.distpkg` manifests, and native OS packagers: ownership-safe per-user Windows `HKCU\Software\Classes\<scheme>` protocol handlers, macOS `Info.plist` `CFBundleURLTypes` (validated with `plutil -lint`), and Linux `.desktop` `MimeType=x-scheme-handler/<scheme>;` + `update-desktop-database` (`-setup`, `.deb`, `.rpm`, `AppImage`).
  - Surfaced registered schemes at runtime via `distributor_install_info.url_schemes` and `controller.urlSchemes`.
- **Custom Install Directory (`install.allow_custom_dir` / `default_dir` / `--install-dir`):**
  - Interactive desktop `-setup` installers support user-chosen installation directories via native OS folder pickers (Windows `IFileOpenDialog`, Linux `zenity`/`kdialog`, macOS `osascript`) and CLI `--install-dir`, with path-safety, forbidden system-path (including macOS `/private/*` symlinks), disk-space, and strict user-data-isolation validation, plus automatic discovery of existing custom installs on upgrade, repair, and uninstall.
- **Cooperative Download Pause & Resume (`distributor_operation_pause` / `resume` / `is_paused`):**
  - Pausing an active download flushes `.partial` to disk, closes the HTTP/TCP socket cleanly (zero idle connection timeouts, 0% CPU), freezes active `elapsed` duration, zeroes `bytesPerSecond`, clears ETA, and emits `DownloadStage.paused` (`UpdatePhase.paused`) + `download_paused`.
  - Resuming emits `download_resumed` and continues via HTTP `Range: bytes=<offset>-` (`206 Partial Content`, with clean reset to byte `0` when servers ignore Range and reply `200 OK`) while keeping wire speed isolated from `resumedBytes`. Cancelling or destroying while paused wakes immediately with zero deadlock and preserves `.partial`.
- **Backwards-compatible C ABI v1 expansion (`45 → 57` exported symbols):** Zero breaking changes to existing ABI v1 callers; published `v1.0.8` SDK & CLI archives across all 6 desktop targets (`linux-x64`, `linux-arm64`, `macos-arm64`, `macos-x64`, `windows-x64`, `windows-arm64`) and `distributor_flutter 1.0.8` on pub.dev.

## 1.0.7

- **Single-source-of-truth Core progress & update lifecycle (`C++ Core → C ABI → C++ SDK → Dart/Flutter SDK`):**
  - Added monotonic `ProgressTracker` (`src/core/ProgressTracker.hpp`) emitting ~100 ms throttled progress updates while always flushing start, stage transitions, `Content-Length` discovery, HTTP Range-ignore resets, stage completion, and final `completed` immediately (`-99.90%` synthetic callbacks, `-89%` to `-95%` real HTTP callbacks, `9–42 ns/chunk`, `0.1%–2.9%` wire-speed error across Linux, macOS, and Windows).
  - Exposed rich Core-computed telemetry: `receivedBytes`, `totalBytes` (`0` when unknown), `resumedBytes` (strictly excluded from smoothed wire speed), `bytesPerSecond`, `elapsed`, `remainingSeconds` (ETA when enough wire data exists), `stage` (`downloading`, `verifying`, `applyingDelta`, `fallingBackToFull`, `extracting`, `completed`), and `usingDelta` (flips `true → false` automatically on delta fallback). `completed` is emitted strictly after verification, delta patch/extraction, and atomic state commit succeed.
  - Fixed `Content-Length` & `Content-Range` header discovery on WinHTTP (`src/platform/windows/HttpWin.cpp`) and switched `libcurl` resume (`src/foundation/Http.cpp`) to an explicit `Range: bytes=<offset>-` header so servers ignoring `Range` (`200 OK`) reset cleanly from byte 0 consistently across Linux, macOS, and Windows.
  - Extended C ABI v1 backwards-compatibly (45 exported symbols, zero ABI break): `DISTRIBUTOR_PROGRESS_STAGE_*`, `distributor_progress_info`, `distributor_progress_info_init`, `distributor_download_ex`, `distributor_download_async_ex`, and thread-safe bounded FIFO `distributor_operation_pop_progress` (eliminating cross-thread pointer UAF in Dart `NativeCallable.listener`).
  - Added `ProgressStage`, `DownloadProgress`, and `Updater::download_ex` to `include/distributor/distributor.hpp`, and `DownloadStage` + rich `DownloadProgress` to `package:distributor` and `package:distributor_flutter` (zero Dart timers, zero Dart-side speed/ETA recomputation).
- **Updated `distributor_flutter` pub.dev metadata, Cupertino custom-UI example, and `.webp` previews:**
  - Updated `pubspec.yaml` description to highlight self-managed custom UI control, added Cupertino custom-UI example (`integrations/flutter/example/lib/main.dart`), and added 3 Cupertino `.webp` previews (`doc/assets/preview_*.webp`).
- **Published public `v1.0.7` SDK & CLI archives:** All 6 desktop targets (`linux-x64`, `linux-arm64`, `macos-arm64`, `macos-x64`, `windows-x64`, `windows-arm64`) on GitHub Releases and `distributor_flutter 1.0.7` on pub.dev.

## 1.0.6

- **Built-in Dart CLI for Flutter & Dart users (`dart run distributor_flutter:distributor`):**
  - Added `bin/distributor.dart` and `executables: distributor` to both `integrations/flutter` (`distributor_flutter`) and `bindings/dart` (`distributor`), eliminating the need for Flutter developers to manually download a separate `distributor` CLI binary.
  - Extended `scripts/pack_prebuilt_sdk.py` to produce deterministic, SHA-256-verified `distributor-cli-<version>-<target>.{tar.gz,zip}` bundles (containing `distributor`, `distributor-launcher`, `distributor-updater`, `distributor-cli-shim`) alongside `distributor-sdk-*`, generating `DISTRIBUTOR_CLI.json` and compiled-in `cli_manifest.g.dart` (for both JIT `dart run` and AOT `dart install`).
  - Downloads and verifies the host CLI toolchain lazily on first CLI invocation into the per-user cache (`~/.cache/distributor_flutter/cli`, `~/Library/Caches/distributor_flutter/cli`, `%LOCALAPPDATA%\distributor_flutter\cli`), while keeping shipped Flutter app bundles lean (`hook/build.dart` bundles only `libdistributor`).
- **Published public `v1.0.6` SDK & CLI archives:** All 6 desktop targets (`linux-x64`, `linux-arm64`, `macos-arm64`, `macos-x64`, `windows-x64`, `windows-arm64`) on GitHub Releases and `distributor_flutter 1.0.6` on pub.dev.

## 1.0.5

- **macOS App Sandbox detection & clean check-only fallback:**
  - `UpdateClient::open()`, `info()`, `evaluate_remote_release()`, and `apply()` now detect macOS App Sandbox (`APP_SANDBOX_CONTAINER_ID` and `/Library/Containers/` container paths) and automatically report `self_update_supported = false` / `in_app_install_supported = false` (`check_only`) instead of attempting `posix_spawn()` on container-copied helpers (which macOS denies with `QTN_FLAG_SANDBOX` / `Operation not permitted`).
  - For non-sandboxed macOS `.app` direct-download bundles, `UpdateClient::apply()` clears any inherited `com.apple.quarantine` extended attribute on the copied `cache/distributor-updater` helper prior to `posix_spawn()`.
- **Published public `v1.0.5` SDKs:** All 6 desktop SDK archives (`linux-x64`, `linux-arm64`, `macos-arm64`, `macos-x64`, `windows-x64`, `windows-arm64`) on GitHub Releases and `distributor_flutter 1.0.5` on pub.dev.

## 1.0.4

- **Direct in-app self-update for macOS `.app` bundles & all Linux install formats:**
  - macOS `.app` bundles installed from `.dmg`, `.pkg`, or `.zip` (in `/Applications`, `~/Applications`, or writable paths) auto-detect as self-updatable, patch directly via signed `.distdelta` (with `.distpkg` fallback), stage in `~/Library/Application Support/Distributor/Bundles/<app_id>`, swap atomically via `renamex_np(RENAME_SWAP)` with 1-step rollback backup and macOS admin authorization fallback, clear quarantine, and relaunch via `open`. Read-only `/Volumes/` and Gatekeeper `AppTranslocation` mounts safely fall back to `check_only`.
  - Linux portable `.tar.zst` directories and Distributor-built `.deb`/`.rpm` `/opt/<app_id>` installs auto-detect embedded `distributor-updater`, apply signed `.distdelta`/`.distpkg` atomically with rollback (invoking `pkexec` strictly for privileged swap while always relaunching as the normal user), and keep package metadata in sync.
  - `distributor package` automatically embeds `distributor-updater` and `distributor-root.json` into macOS `.app/Contents/Helpers/` (preserving signatures & entitlements) and Linux packages.
- **Native installer, updater & uninstaller UX:**
  - Added pure C++26 macOS `.DS_Store` generator (`DsStore.cpp`) producing a compact `540×320` toolbar/sidebar-free HFS+ DMG Finder window (`<App>.app` on left → `Applications` on right) with `kHasCustomIcon` applied via `setxattr` on the mounted volume root.
  - Added native Windows `TaskDialogIndirect` and Linux `zenity`/`kdialog` progress, already-installed (Repair / Open Folder / Cancel), uninstall confirmation, and error dialogs, plus Windows Desktop shortcut creation and clean self-uninstall recovery.
- **Published public `v1.0.4` SDKs:** All 6 desktop SDK archives (`linux-x64`, `linux-arm64`, `macos-arm64`, `macos-x64`, `windows-x64`, `windows-arm64`) on GitHub Releases and `distributor_flutter 1.0.4` on pub.dev.

## 1.0.3

- Default release filenames use sanitized `app.name` (with `package.artifact_name` / `--artifact-name` override) instead of reverse-DNS `app.id`.
- macOS `.dmg` drag-and-drop `Applications` symlink + `.VolumeIcon.icns`, non-relocatable `productbuild` `.pkg`, `ditto` `.zip`, App Store Connect `.p8` notarization auth, and `spctl --assess`.
- Windows `*-setup.exe` and `launcher.exe` GUI subsystem, `asInvoker` / Win10-11 / PerMonitorV2 manifest, DLL sideload hardening, and automatic `VERSIONINFO` + `.ico` / entry `.exe` icon patching.
- Linux `.deb`/`.rpm` freedesktop `hicolor` icon installation.

## 1.0.2

- Incremental binary delta (`.distdelta`) support for app-owned custom backend APIs (`delta_url`, `delta_sha256`, `delta_size`, `delta_from_version`, `using_delta`) with automatic full `.distpkg` fallback.
- Cross-compilation support and prebuilt Native Assets SDK hooks covering all 6 desktop targets (`linux-x64`, `linux-arm64`, `macos-arm64`, `macos-x64`, `windows-x64`, `windows-arm64`).

## 1.0.1

- Added optional CLI bundling & PATH shim (`distributor-cli-shim`, `--cli-entry`, `--cli-name`) and surfaced `cli_name`/`cli_bin_dir` via C ABI and Flutter SDK.

## 1.0.0

- First multi-platform release (`libdistributor` ABI v1, 41 exported symbols) natively verified on Linux x64, Windows x64, and macOS ARM64.
- Added typed app-owned API evaluation (`distributor_evaluate_update`, `distributor_check_with_options`), explicit `auto_update = false` default, check-only support for mobile/web/non-installer platforms, isolated `distributor_get_user_paths()`, and published `distributor_flutter` on pub.dev.

## 0.1.0 (Initial Independent Greenfield Release)

### Native Core (C++26) & Security
- Implemented `Distributor::Foundation`, `Distributor::Package`,
  `Distributor::Core`, and `Distributor::Packagers` in strict C++26 with
  strict vcpkg Manifest Mode (`baseline 0e54c56a`).
- Implemented Ed25519 + SHA-256 signing over DSSE envelopes, TUF-inspired root
  key rotation (`1.root.json -> N.root.json`), channel release indexes with
  expiry and monotonic anti-rollback counters.
- Implemented streaming Zstandard `.distpkg` creation/extraction with strict
  POSIX pax/ustar security checks and reproducible timestamps.
- Implemented signed binary delta packages (`.distdelta`) using Zstandard
  prefix patching with bounded per-file memory limits and automatic full
  package fallback.
- Implemented versioned installation layout, atomic `install.json` commit,
  file locks, supervised trial launches, automatic rollback + version
  blocklisting, repair, and uninstall.
- Implemented loopback/HTTPS transport (`libcurl` + `Mbed TLS` on Linux with
  CA bundle discovery, retries, and HTTP Range resume; WinHTTP on Windows).

### Native Executables & Linux Packagers
- Built standalone `distributor` CLI, `distributor-launcher`, and
  `distributor-updater` (self-extracting setup bootstrapper + detached update
  applier + uninstaller).
- Built zero-external-tool native Linux writers for `.deb` (validated by
  `dpkg-deb`), `.rpm` v4, SquashFS 4.0 (validated by `unsquashfs`), and
  AppImage Type-2 assembly.

### Public C ABI, Native SDK, Dart FFI & Flutter
- Built single public shared library `libdistributor` (ABI v1) and header-only
  C++17+ SDK wrapper (`distributor.hpp`).
- Added CMake `find_package(Distributor CONFIG REQUIRED)` export,
  `sdk-manifest.json`, and CPack SDK archives, verified by an external C11 +
  C++17 consumer test.
- Added pure Dart package `bindings/dart` (`package:distributor`) and headless
  Flutter package `integrations/flutter` (`package:distributor_flutter`).
