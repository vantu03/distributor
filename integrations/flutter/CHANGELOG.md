## 1.0.8

- **Pre-download Preflight Check (`controller.runPreflight()` / `client.preflight()`):**
  - Exposes `PreflightResult` and `PreflightIssue` (`insufficientDiskSpace`, `stagingNotWritable`, `installNotWritable`, `readOnlyFilesystem`, `updateInProgress`, `incompatibleArch`, `alreadyInstalled`, `unsupportedInstall`) with `requiredBytes`, `availableBytes`, `shortfallBytes`, and `requiresElevation`, plus automatic fail-fast inside `downloadUpdate()`.
- **Structured Update Events (`controller.events` / `DistributorEvent`):**
  - Streams 22 typed Core lifecycle & diagnostic events (`download_retry` with attempt & HTTP status, `download_paused`, `download_resumed`, `delta_fallback`, `preflight_failed`, `verify_failed`, `stage_completed`, `rollback_triggered`, etc.) with `toAnalyticsMap()` for Firebase Analytics / Sentry.
- **Custom URL Schemes (`app.url_schemes` / `--url-scheme` / `controller.urlSchemes`):**
  - Packaging CLI registers deep-link URL schemes natively on Windows (`HKCU\Software\Classes\<scheme>`), macOS (`CFBundleURLTypes`), and Linux (`x-scheme-handler`), and runtime SDK exposes registered schemes via `controller.urlSchemes`.
- **Custom Install Directory (`install.allow_custom_dir` / `default_dir` / `--install-dir`):**
  - Desktop `-setup` installers let users choose custom install directories via native OS folder pickers with path-safety, disk-space, and user-data-isolation validation, and auto-discover custom installs on upgrade/uninstall.
- **Cooperative Download Pause & Resume (`pauseDownload()` / `resumeDownload()`):**
  - Adds `UpdatePhase.paused`, `DownloadStage.paused`, `isPaused`, `canPause`, `canResume`, `pauseDownload()`, and `resumeDownload()` backed by Core socket release, `.partial` flushing, frozen active `elapsed`, HTTP Range resume (`206` + `200 OK` fallback), and instant cancel-while-paused.
- **Updated native C ABI engine (`libdistributor` v1.0.8, 57 ABI v1 symbols, 100% ABI v1 backwards-compatible)** and prebuilt CLI archives across all 6 desktop targets pinned by SHA-256.

## 1.0.7

- **Single-source-of-truth Core progress & update lifecycle (`DownloadProgress` & `DownloadStage`):**
  - `DesktopUpdateController.progress` and `DistributorClient.downloadUpdatesStream()` now stream rich Core-computed progress directly from `libdistributor` (`receivedBytes`, `totalBytes`, `resumedBytes`, smoothed wire-only `bytesPerSecond`, `elapsed`, `remainingSeconds`, `stage`, `usingDelta`, `isIndeterminate`) with zero Dart timers and zero Dart-side speed/ETA recomputation.
  - Distinguishes `DownloadStage.downloading`, `verifying`, `applyingDelta`, `fallingBackToFull`, `extracting`, and `completed` — `completed` is emitted **only after** SHA-256 + Ed25519 verification, delta patch or archive extraction, and atomic state commit succeed.
  - Handles HTTP Range resume (`resumedBytes` excluded from wire speed), Range-ignore `200 OK` resets, unknown `Content-Length`, header-discovered `Content-Length` on WinHTTP and `libcurl`, automatic `.distdelta` → `.distpkg` fallback (`usingDelta: true → false`), retries, cancellation, checksum failures, and ~100 ms monotonic throttling via bounded FIFO `distributor_operation_pop_progress()`.
- **Self-managed custom UI positioning, Cupertino example & `.webp` previews:**
  - Updated package description for clearer self-managed custom-UI positioning, upgraded `example/lib/main.dart` to a full Cupertino custom-UI sample, and added 3 Cupertino `.webp` previews under `doc/assets/` (`screenshots:` in `pubspec.yaml`).
- **Updated native C ABI engine (`libdistributor` v1.0.7, 45 ABI v1 symbols)** and prebuilt CLI archives across all 6 desktop targets pinned by SHA-256.

## 1.0.6

- **Built-in Dart CLI (`dart run distributor_flutter:distributor`):**
  - Added pure-Dart executable entrypoint (`bin/distributor.dart` +
    `executables: distributor`) so Flutter and Dart developers can run every
    packaging, signing, delta, verification, and release command directly via
    `dart run distributor_flutter:distributor ...` (or
    `flutter pub global activate distributor_flutter`) without downloading or
    installing a standalone CLI separately.
  - On first invocation, lazily downloads and caches the SHA-256-verified native
    `distributor` CLI toolchain (`distributor`, `distributor-launcher`,
    `distributor-updater`, `distributor-cli-shim`) for the host OS/arch
    (`linux-x64`, `linux-arm64`, `macos-arm64`, `macos-x64`, `windows-x64`,
    `windows-arm64`) pinned in `DISTRIBUTOR_CLI.json` and compiled-in
    `cli_manifest.g.dart` (supporting both `dart run` JIT and `dart install`
    AOT).
  - Keeps shipped Flutter app bundles lean: `hook/build.dart` still bundles
    **only** `libdistributor`, never the CLI toolchain.
  - Supports offline/CI overrides (`DISTRIBUTOR_CLI_BIN`, `DISTRIBUTOR_CLI_DIR`,
    `DISTRIBUTOR_CACHE_DIR`, `DISTRIBUTOR_CLI_MANIFEST`) and transparent stdio,
    `--json`, signal forwarding, and exit code passthrough.
- **Updated native C ABI engine (`libdistributor` v1.0.6)** and prebuilt CLI
  archives across all 6 desktop targets pinned by SHA-256.

## 1.0.5

- **Updated native C ABI engine (`libdistributor` v1.0.5)** across all 6 desktop
  targets (`linux-x64`, `linux-arm64`, `macos-arm64`, `macos-x64`,
  `windows-x64`, `windows-arm64`) pinned by SHA-256 in `DISTRIBUTOR_SDK.json`.
- **macOS App Sandbox auto-detection & clean fallback:**
  - Automatically detects macOS App Sandbox (`APP_SANDBOX_CONTAINER_ID` /
    `/Library/Containers/`) and reports `selfUpdateSupported = false` and
    `inAppInstallSupported = false` (`check_only`), letting apps open their
    external installer or Mac App Store URL cleanly instead of failing on
    `posix_spawn` with `Operation not permitted`.
  - Clears any inherited `com.apple.quarantine` extended attribute on the copied
    `cache/distributor-updater` helper before launching in-place updates on
    non-sandboxed macOS direct-download `.app` bundles.

## 1.0.4

- **Updated native C ABI engine (`libdistributor` v1.0.4)** across all 6 desktop
  targets (`linux-x64`, `linux-arm64`, `macos-arm64`, `macos-x64`,
  `windows-x64`, `windows-arm64`) pinned by SHA-256 in `DISTRIBUTOR_SDK.json`.
- **Direct in-app self-update for macOS `.app` bundles & all Linux install formats:**
  - macOS `.app` bundles installed via `.dmg`, `.pkg`, or `.zip` (in `/Applications`
    or `~/Applications`) now auto-detect as self-updatable, patch directly via
    signed `.distdelta` (with full `.distpkg` fallback), stage into per-user
    `~/Library/Application Support/Distributor/Bundles/<app_id>`, swap atomically
    via `renamex_np(RENAME_SWAP)` (with 1-step rollback backup and macOS admin
    authorization fallback when needed), clear quarantine, and relaunch via `open`.
    Read-only DMG mounts (`/Volumes/`) and Gatekeeper `AppTranslocation` paths
    safely fall back to check-only mode.
  - Linux portable `.tar.zst` directories and `.deb`/`.rpm` `/opt/<app_id>`
    installs now auto-detect embedded `distributor-updater`, apply signed
    `.distdelta`/`.distpkg` in place with atomic rollback (and `pkexec` elevation
    for `/opt` while always relaunching as the normal user), and keep package
    metadata in sync.
  - `distributor package` automatically embeds `distributor-updater` +
    `distributor-root.json` into macOS `.app/Contents/Helpers/` (preserving
    ad-hoc/developer signatures & entitlements) and Linux packages.
- **Polished native desktop installer, updater, and uninstaller UX:**
  - Pure C++26 macOS `.DS_Store` generator (`DsStore.cpp`) producing a compact
    540×320 toolbar-free HFS+ DMG Finder window (`<App>.app` on left →
    `Applications` on right) with `kHasCustomIcon` properly applied to the HFS+
    volume root.
  - Native Windows `TaskDialogIndirect` and Linux `zenity`/`kdialog` progress,
    already-installed (Repair / Open Folder / Cancel), uninstall confirmation,
    and error dialogs, plus Windows Desktop shortcut creation, clean self-uninstall
    cleanup, and automatic remnant recovery on reinstall.

## 1.0.3

- **Updated native C ABI engine (`libdistributor` v1.0.3)** across all 6 desktop
  targets (`linux-x64`, `linux-arm64`, `macos-arm64`, `macos-x64`,
  `windows-x64`, `windows-arm64`) pinned by SHA-256 in `DISTRIBUTOR_SDK.json`.
- **Cleaner release packaging & desktop UX (CLI & native installers):**
  - Release filenames default to sanitized `app.name` (with `package.artifact_name`
    / `--artifact-name` override) instead of exposing reverse-DNS `app.id`.
  - macOS `.dmg` now stages `<App>.app` alongside an `Applications -> /Applications`
    drag-and-drop symlink and `.VolumeIcon.icns`; `.pkg` builds non-relocatable
    `productbuild` archives; `.zip` uses `ditto` to preserve bundle signatures and
    symlinks.
  - Windows `*-setup.exe` and `launcher.exe` now embed an `asInvoker` / Win10-11 /
    PerMonitorV2 manifest, run under the Windows GUI subsystem with DLL sideload
    hardening, and automatically patch app `VERSIONINFO` and icons (from `.ico`
    or extracted straight from the main entry `.exe`).
  - Linux `.deb` and `.rpm` packages install freedesktop `hicolor` app icons and
    support project-relative icon paths.
  - Expanded macOS signing/notarization with separate `macos_installer_identity`,
    App Store Connect `.p8` API key auth, automatic `notarytool log` diagnostics,
    and `spctl --assess` verification.
- **Safer desktop install integration:** Avoids pointing shortcuts or ARP
  `DisplayIcon` at non-existent relative icon paths, falling back cleanly to the
  icon-bearing launcher executable.

## 1.0.2

- **Incremental binary delta (`.distdelta`) support for app-owned custom APIs:**
  `DistributorRemoteRelease` now accepts optional `deltaUrl`, `deltaSha256`,
  `deltaSize`, and `deltaFromVersion` parameters alongside the full `.distpkg`
  artifact; the native engine automatically attempts the delta first and falls
  back to the full package on any failure.
- **Expanded headless controller & update metadata:** Added
  `DistributorUpdateInfo.usingDelta`, `DistributionCheckResult.usingDelta`,
  `DesktopUpdateController.usingDelta`, `DesktopUpdateController.cliName`,
  `DesktopUpdateController.cliBinDir`, and `downloadUpdate([release])` shorthand
  for custom-backend flows.
- **Prebuilt Native Assets via GitHub Releases + SHA-256 verification:**
  `hook/build.dart` now downloads the platform-specific `libdistributor` archive
  pinned in `DISTRIBUTOR_SDK.json` into Dart's shared hook cache (verifying both
  archive and library SHA-256 digests) instead of bundling multi-architecture
  binaries inside the package tarball. Supports offline overrides via
  `library_path`, `sdk_dir`, and opt-in `local_build: true`.
- Published and verified all 6 desktop prebuilt SDK archives at `v1.0.2`
  (`linux-x64`, `linux-arm64`, `macos-arm64`, `macos-x64`, `windows-x64`,
  `windows-arm64`).

## 1.0.1

- **Full 6-architecture desktop Native Assets coverage:** Added bundled prebuilt
  `libdistributor` v1.0.1 binaries for **Linux arm64 (`aarch64`)** and
  **Windows arm64 (`AA64`)** alongside **Linux x64**, **Windows x64**,
  **macOS arm64**, and **macOS x64**.
- Updated `hook/build.dart` and documentation for all 6 bundled desktop targets
  (zero network download, zero git dependency, zero desktop binaries on
  iOS/Android/Web).

## 1.0.0

- **Complete rewrite onto the independent Distributor C++26 Native Core**
  (replaces the legacy 0.3.x Velopack-based implementation with a clean,
  self-contained C ABI `libdistributor` v1.0.0 engine).
- **Direct bundled Native Assets (zero external download / zero git link):**
  Prebuilt `libdistributor` binaries are bundled directly in `blobs/` for
  **Windows x64**, **macOS arm64**, **macOS x64**, and **Linux x64** and wired
  automatically via Dart Native Assets (`hook/build.dart`).
- **100% headless API:** Zero UI widgets and zero automatic URL/store
  navigation. Auto-update is OFF by default (`autoUpdate == false`).
- **Typed C ABI & custom backend support:** Added `DistributorCheckOptions`
  (`feedUrl`, `currentVersion`, `channel`, `platform`, `arch`, `authToken`,
  `headers`, `autoUpdate`), `evaluateUpdate(DistributorRemoteRelease)`,
  `ManifestUpdateProvider`, and `CustomApiUpdateProvider`.
- **Safe desktop lifecycle:** Atomic staged updates, resumable HTTP downloads
  (WinHTTP on Windows, `curl[mbedtls]` on macOS/Linux), trial launch
  supervision with automatic 1-step rollback and blocklisting, isolated user
  data paths (`getUserPaths` / `getUserPathsForApp`), and clean uninstallation
  preserving user data.
- **Optional companion CLI metadata:** `DistributorInstallInfo` exposes
  `cliName` and `cliBinDir` when an application ships an optional CLI shim
  alongside the GUI app.
- **Check-only mobile/web/store support:** iOS, Android, Web, and externally
  managed packages report `hasUpdate` and `latestVersion` with
  `inAppInstallSupported == false` without bundling any desktop native assets.
