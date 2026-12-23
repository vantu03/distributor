# distributor_flutter

[![pub.dev](https://img.shields.io/pub/v/distributor_flutter)](https://pub.dev/packages/distributor_flutter)
[![GitHub Release](https://img.shields.io/github/v/release/vantu03/distributor)](https://github.com/vantu03/distributor/releases/latest)
[![License: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](https://github.com/vantu03/distributor/blob/main/LICENSE)

**Native application updater & packager for Flutter with full self-managed UI
control**, backed by [Distributor](https://github.com/vantu03/distributor)'s
C++26 core (`libdistributor`, ISO C11 ABI v1, 57 exported symbols).

Your Flutter app builds and owns **100% of its update UI** (Cupertino, Material,
Fluent, or fully custom), while Distributor Core serves as the single native
source of truth for update checks, HTTP Range resume, smoothed wire download
speed, ETA, binary delta patching with automatic full-package fallback,
SHA-256 + Ed25519 verification, atomic staging, and 1-step rollback.

`distributor_flutter` also ships the built-in **`distributor` Dart CLI**
(`dart run distributor_flutter:distributor ...`) so Flutter teams can package
`.distpkg`, `.distdelta`, `-setup.exe`, `.dmg`, `.pkg`, `.deb`, `.rpm`, and
portable bundles without installing .NET, Rust, Python, Node.js, Inno Setup,
WiX, `dpkg-deb`, or `rpmbuild`.

---

## Custom UI Previews (Cupertino Example)

Built with [example/lib/main.dart](example/lib/main.dart) — the Flutter UI only
formats bytes, MB/s, ETA, and stage labels directly from Core's
`DownloadProgress`:

| Delta Update Flow (Light Cupertino) | HTTP Range Resume & Delta → Full Fallback (Dark Cupertino) |
| :---: | :---: |
| ![Delta update lifecycle preview](https://raw.githubusercontent.com/vantu03/distributor/main/integrations/flutter/doc/assets/preview_delta_update_light.webp) | ![HTTP Range resume and delta fallback preview](https://raw.githubusercontent.com/vantu03/distributor/main/integrations/flutter/doc/assets/preview_resume_fallback_dark.webp) |

<p align="center">
  <img src="https://raw.githubusercontent.com/vantu03/distributor/main/integrations/flutter/doc/assets/preview_check_only_light.webp" alt="Check-only mode on iOS, Android, Web, and Store builds" width="540" />
</p>

---

## Scope & Design Philosophy

### What `distributor_flutter` Does
- **100% self-managed UI (zero built-in dialogs or forced redirects):**
  Renders **zero UI** of its own, defaults to `autoUpdate = false`, never
  forces a restart after staging, and never auto-opens browsers or app stores.
- **Single-source-of-truth Core progress (`DownloadProgress` & `DownloadStage`):**
  C++ Core computes `receivedBytes`, `totalBytes` (`0` when unknown),
  `resumedBytes`, smoothed wire-only `bytesPerSecond` (never inflated by resumed
  bytes), `elapsed`, `remainingSeconds` (ETA), `stage` (`downloading`, `paused`,
  `verifying`, `applyingDelta`, `fallingBackToFull`, `extracting`, `completed`),
  and `usingDelta`, throttled at ~100 ms via monotonic clock while delivering
  every stage transition and terminal event immediately. `completed` is emitted
  **only after** verification, delta patching or extraction, and atomic state
  commit succeed.
- **Cooperative Download Pause & Resume (`pauseDownload()` / `resumeDownload()`):**
  Pauses active downloads cleanly in Core — flushing `.partial` to disk,
  closing the HTTP/TCP socket, freezing active `elapsed` time, zeroing
  `bytesPerSecond`, and emitting `UpdatePhase.paused` / `DownloadStage.paused`
  + `downloadPaused` — then resumes via HTTP Range (`206 Partial Content`, with
  automatic `200 OK` fallback if the server ignores Range) and supports instant
  cancellation while paused without losing `.partial`.
- **Pre-download Preflight Check (`runPreflight()` / `PreflightResult`):**
  Verifies free disk space (on both staging and target volumes, subtracting
  already-resumed `.partial` bytes), real OS write permissions & read-only
  mounts, elevation requirements (`osascript` / `pkexec`), and active lock
  state before downloading. Core also runs preflight automatically inside
  `downloadUpdate()` to fail fast (`isDiskFull` / `isPermissionDenied`) before
  transferring any bytes.
- **Structured Update Events (`controller.events` / `DistributorEvent`):**
  Broadcasts 22 typed Core lifecycle & diagnostic events (`download_retry` with
  attempt & HTTP status, `download_paused`, `download_resumed`,
  `delta_fallback`, `preflight_failed`, `verify_failed`, `stage_completed`,
  `rollback_triggered`, etc.) with `toAnalyticsMap()` ready for Firebase
  Analytics, Sentry, or app audit logs.
- **App-owned backend APIs or `manifest.json`:** Query your own backend with
  `Dio`/`http` and pass typed fields into
  `evaluateUpdate(DistributorRemoteRelease(...))`, or point `checkForUpdates()`
  at a signed Distributor repository / `manifest.json`.
- **Direct desktop in-app self-updates:** Supports Windows (`-setup.exe`),
  macOS `.app` bundles (installed via `.dmg`, `.pkg`, or `.zip`), and Linux
  (`-setup`, portable `.tar.zst`, and Distributor-built `.deb`/`.rpm`) with
  signed `.distdelta` binary patches, automatic `.distpkg` fallback, atomic
  replacement, and 1-step rollback.
- **Safe check-only mode on non-installer platforms:** On iOS, Android, Web,
  Store-managed installs, read-only `.dmg` mounts (`/Volumes/`), macOS
  `AppTranslocation`, and `flutter run` dev builds, checks still detect new
  versions and return `inAppInstallSupported == false` plus `downloadUrl` /
  `storeUri` as plain data.
- **User data isolation:** `client.getUserPaths()` and
  `DistributorClient.getUserPathsForApp(appId)` return OS-standard data, config,
  and cache directories strictly outside `installRoot` so updates never
  overwrite databases/projects and uninstall preserves user data by default.
- **Custom URL Schemes (Deep Linking):** Set `app.url_schemes` in
  `distributor.yaml` (or pass `--url-scheme`) to register per-user Windows
  `HKCU\Software\Classes\<scheme>` handlers, inject `CFBundleURLTypes` into
  macOS `.app/Contents/Info.plist`, and configure Linux `.desktop`
  `x-scheme-handler/<scheme>` across `-setup`, `.deb`, `.rpm`, and `AppImage`,
  with automatic refresh on upgrade, ownership-safe uninstall, and runtime
  inspection via `controller.urlSchemes`.
- **Custom Install Directory:** Interactive desktop setup installers let users
  choose a custom install folder (Windows `IFileOpenDialog`, Linux
  `zenity`/`kdialog`, macOS `osascript`, or CLI `--install-dir DIR`), enforce
  path-safety / disk-space / user-data-isolation checks, auto-discover existing
  custom installs on upgrade and uninstall, and expose the active path via
  `controller.installInfo.installRoot`.

### Explicit Non-Goals
- **No forced UI library or themes:** Dialogs, progress bars, release-note
  sheets, and "Restart to update" buttons belong to your Flutter app.
- **No hosted CDN or release server:** Host releases on GitHub Releases, S3/R2,
  or your own HTTPS server.
- **Does not bypass OS trust policies:** Windows SmartScreen and macOS
  Gatekeeper still require real Authenticode and Apple Developer ID +
  notarization certificates when distributing installers to end users.

---

## Platform Support, Native Footprint & Verification Status

Desktop targets automatically download the SHA-256-verified prebuilt
`libdistributor` binary via Dart Native Assets (`hook/build.dart` +
`DISTRIBUTOR_SDK.json`) and cache it in `.dart_tool/hooks_runner/shared/` for
offline reuse. Mobile and Web bundle **zero** native binaries.

| Target | In-App Self-Update | Prebuilt SDK Size (`v1.0.8`) | Verification Status |
| --- | --- | --- | --- |
| **Windows x64** | Yes (`-setup.exe`, detached updater, WinHTTP Range & pause/resume, rollback) | `800 KB` (static `/MT`) | **Natively tested on Windows 11 x64** (`19/19` CTest, `57/57` ABI, Dart `18/18` + Flutter `25/25`) |
| **Windows ARM64** | Yes (same as Windows x64) | `727 KB` (static `/MT`) | **Cross-compiled + `57/57` `AA64` PE/ABI verified** (native ARM64 hardware runtime pending) |
| **macOS ARM64** | Yes (`.app` via `.dmg`/`.pkg`/`.zip`, `renamex_np` swap + rollback) | `1.1 MB` (macOS 13.3+) | **Natively tested on Apple Silicon** (`18/18` CTest, `57/57` ABI, live GitHub delta upgrade, Dart `18/18` + Flutter `25/25`) |
| **macOS x64** | Yes (same as macOS ARM64) | `1.3 MB` (macOS 13.3+) | **`x86_64` slice & `57/57` ABI verified on Apple Silicon** (native Intel runtime pending) |
| **Linux x64** | Yes (`-setup` zero-`sudo`, portable `.tar.zst`, `.deb`/`.rpm` via `pkexec` with non-root relaunch) | `1.8 MB` (static `libstdc++` + `curl[mbedtls]`) | **Natively tested on Linux x64** (`19/19` CTest, `57/57` ABI, live GitHub delta upgrade, Dart `18/18` + Flutter `25/25`) |
| **Linux ARM64** | Yes (same as Linux x64) | `1.7 MB` (`libc`/`libm` only) | **Cross-compiled + QEMU verified** (`13/13` QEMU CTest + `57/57` ABI; native ARM64 hardware pending) |
| **iOS / Android / Web** | Check-only (`inAppInstallSupported == false`, data only) | `0 B` | **Unit tested** across Linux, Windows, and macOS |

**Requirements:** Dart SDK `^3.14.0`, Flutter `>=3.24.0` (with Dart Native
Assets). End-user Flutter projects do **not** need CMake, vcpkg, or a C++
compiler.

---

## Recommended Architecture (4-Stage Update Flow)

| Stage | Recommended Owner | Why |
| --- | --- | --- |
| **1. Check for updates** | **Application (`Dio` / `http`) + `evaluateUpdate(...)`** | Reuses your app's auth interceptors (Bearer/refresh tokens, device ID, retry, proxy), avoids locking into a single `manifest.json` schema, and shares one API across Desktop, iOS, Android, and Web. |
| **2. Self-managed UI & timing** | **Application (UI & State)** | Your app controls dialogs, release notes, formatting (`MB`, `MB/s`, `%`, ETA), "Update now", and `forceUpdate` — `distributor_flutter` never renders UI or auto-updates silently. |
| **3. Download, progress & verify** | **Native (`libdistributor` Core)** | C++ worker thread handles HTTP Range resume, Range-ignore resets, unknown `Content-Length`, throttled (~100 ms) wire-speed/ETA/stage computation, SHA-256 + Ed25519 verification, and automatic `.distdelta` → `.distpkg` fallback with zero Dart isolate blocking. |
| **4. Apply & rollback** | **Native (`distributor-updater`)** | Once the user explicitly clicks **Restart to update**, `applyAndRestart()` hands off to the native updater for atomic binary replacement with automatic 1-step rollback if the new version crashes before calling `markHealthy()`. |

---

## Installation

```yaml
dependencies:
  distributor_flutter: ^1.0.8
```

### Built-In Dart CLI (`dart run distributor_flutter:distributor`)

Once `distributor_flutter` is in your `pubspec.yaml`, run every Distributor
packaging, signing, delta, and release command directly through Dart — no manual
CLI download required:

```sh
dart run distributor_flutter:distributor --help
dart run distributor_flutter:distributor init --app-id com.example.myapp --name "MyApp"
dart run distributor_flutter:distributor keygen
dart run distributor_flutter:distributor package --input ./build/linux/x64/release/bundle --version 1.0.0 \
  --format distpkg --format setup --format deb --format portable
dart run distributor_flutter:distributor delta \
  --from dist/1.0.0/MyApp-1.0.0-linux-x64-full.distpkg \
  --to   dist/1.1.0/MyApp-1.1.0-linux-x64-full.distpkg
dart run distributor_flutter:distributor release --channel stable
```

Or install globally:

```sh
flutter pub global activate distributor_flutter
distributor --help
```

On first CLI run, `distributor_flutter` automatically downloads the
SHA-256-verified native `distributor` toolchain (`distributor` +
`distributor-launcher` + `distributor-updater` + `distributor-cli-shim`) for
your host OS/arch from GitHub Releases and caches it per-user
(`~/.cache/distributor_flutter/cli`, `~/Library/Caches/distributor_flutter/cli`,
or `%LOCALAPPDATA%\distributor_flutter\cli`). Shipped Flutter apps continue to
bundle **only** the compact `libdistributor` runtime library (`0.7–1.8 MB`),
never the CLI toolchain.

### Offline / Local Native Library & CLI Overrides
If your CI or local environment cannot reach GitHub Releases during build or packaging:
- **Runtime SDK (`hook/build.dart`):**
  - `library_path` (`DISTRIBUTOR_LIBRARY_PATH=/path/to/libdistributor.*`)
  - `sdk_dir` (`DISTRIBUTOR_SDK_DIR=/path/to/extracted-sdk`)
  - `local_build: true` (`DISTRIBUTOR_LOCAL_BUILD=1`)
- **CLI runner (`bin/distributor.dart`):**
  - `DISTRIBUTOR_CLI_BIN=/path/to/distributor`
  - `DISTRIBUTOR_CLI_DIR=/path/to/bin-dir`
  - `DISTRIBUTOR_CACHE_DIR=/path/to/cache-dir`

---

## Quick Start

### 1. Recommended Flow: App-Owned Backend API + Core Progress + Manual Restart

```dart
import 'dart:io';
import 'package:distributor_flutter/distributor_flutter.dart';

Future<void> checkAndStageWithOwnApi() async {
  final client = DistributorClient.open();
  final controller = DesktopUpdateController(client);

  // Confirm healthy startup after a trial update (auto-rollbacks on crash if skipped).
  controller.markHealthy();

  // Listen to ChangeNotifier updates in your UI widget; only format Core values:
  controller.addListener(() {
    final p = controller.progress;
    if (p == null) return;
    final mb = (p.receivedBytes / (1024 * 1024)).toStringAsFixed(2);
    final speed = (p.bytesPerSecond / (1024 * 1024)).toStringAsFixed(2);
    final eta = p.remainingSeconds != null ? '~${p.remainingSeconds!.ceil()}s' : '…';
    // p.stage: downloading | verifying | applyingDelta | fallingBackToFull | extracting | completed
    // p.usingDelta: true for .distdelta, flips to false automatically on fallback
    print('[${p.stage.name}] $mb MB (${p.percent}%) @ $speed MB/s (ETA $eta)');
  });

  // Stage 1: Fetch release metadata with your app's own HTTP client (Dio/http).
  // Always pass the full .distpkg in downloadUrl/sha256 plus any matching .distdelta.
  const release = DistributorRemoteRelease(
    version: '2.1.0',
    downloadUrl: 'https://cdn.example.com/MyApp-2.1.0-linux-x64-full.distpkg',
    sha256: '<64-hex-full-sha256>',
    downloadSize: 52428800,
    signature: '<optional-base64-ed25519-signature>',
    keyId: '<optional-key-id>',
    deltaUrl: 'https://cdn.example.com/MyApp-2.1.0-from-2.0.0-linux-x64.distdelta',
    deltaSha256: '<64-hex-delta-sha256>',
    deltaSize: 4194304,
    deltaFromVersion: '2.0.0',
    notes: 'Performance improvements',
    mandatory: false,
  );

  final update = controller.evaluateUpdate(release);

  // Stage 2: Run Core preflight (disk space + write permissions) before downloading.
  if (update != null && update.hasUpdate && update.inAppInstallSupported) {
    final preflight = controller.runPreflight();
    if (!preflight.ok) {
      // Surface preflight.shortfallBytes / preflight.issues / preflight.message in your UI.
      print('Preflight blocked: ${preflight.message}');
      controller.dispose();
      return;
    }
    // Stage 3: Native download with Core progress (`controller.progress`) and auto-fallback.
    // Ends in `UpdatePhase.readyToApply` without restarting the app automatically.
    final staged = await controller.downloadUpdate();
    if (staged && controller.phase == UpdatePhase.readyToApply) {
      // Show a "Restart to update" button in your UI; only call applyAndRestart()
      // once the user explicitly confirms:
      await controller.applyAndRestart(
        onBeforeExit: () async {
          // Flush open documents / SQLite databases before exit.
        },
        exitProcess: () => exit(0),
      );
    }
  }

  controller.dispose();
}
```

### 2. Optional: Built-In `manifest.json` / Repository Check

```dart
final update = await controller.checkForUpdates(
  const DistributorCheckOptions(
    feedUrl: 'https://updates.example.com/manifest.json',
    authToken: 'optional-bearer-token',
    autoUpdate: false,
  ),
);
```

### 3. Unified Cross-Platform Check (Desktop + iOS / Android / Web)

```dart
final distributor = UnifiedDistributor(
  currentVersion: '1.0.0',
  desktop: isDesktopNativeSupported
      ? NativeDesktopProvider(DistributorClient.open())
      : null,
  ios: ManifestUpdateProvider(
    channelType: DistributionChannelType.appStore,
    feedUrl: Uri.parse('https://updates.example.com/manifest.json'),
    platformKey: 'ios',
  ),
  android: ManifestUpdateProvider(
    channelType: DistributionChannelType.googlePlay,
    feedUrl: Uri.parse('https://updates.example.com/manifest.json'),
    platformKey: 'android',
  ),
);

final result = await distributor.checkForUpdates();
if (result != null && result.hasUpdate) {
  if (result.canApplyInApp) {
    // Trigger your desktop download / restart UI flow.
  } else {
    // Non-installer platform (iOS, Android, Web, dev run):
    // your app decides whether to present result.downloadUrl or continue.
  }
}
```

---

## Known Limitations & Caveats

- **`flutter run` dev builds run in `check_only` mode:** Running directly from
  `build/<platform>/debug/` has no packaged installation layout or embedded
  `distributor-updater`, so `inAppInstallSupported` intentionally returns
  `false` to avoid overwriting development build folders. Test in-app patching
  using a packaged build (`distributor package`).
- **OS code-signing is still required for trust:** Unsigned Windows `.exe`
  installers trigger SmartScreen warnings and unsigned macOS `.dmg`/`.pkg`
  bundles trigger Gatekeeper until signed and notarized with your own publisher
  certificates (`distributor sign`).
- **Ubuntu 24.04+ `.deb` double-click behavior:** Ubuntu 24.04+ defaults local
  `.deb` double-clicks to Archive Manager. Ship `sudo apt install ./MyApp.deb`
  instructions or distribute Distributor's per-user `-setup` GUI installer
  (no `sudo` required).
- **Single-file delta cap:** Individual modified files larger than `64 MiB` are
  stored as compressed full entries rather than prefix-patched to keep update
  memory bounded.

---

## Documentation & Links

- [Repository & Architecture Overview](https://github.com/vantu03/distributor#readme)
- [Public C ABI & Progress Telemetry](https://github.com/vantu03/distributor/blob/main/docs/c-abi.md)
- [Benchmarks (Linux, macOS, Windows)](https://github.com/vantu03/distributor/blob/main/docs/benchmarks.md)
- [CLI Packaging Reference](https://github.com/vantu03/distributor/blob/main/docs/cli.md)
- [Platform Support Matrix](https://github.com/vantu03/distributor/blob/main/docs/platform-support.md)
- [Threat Model & Security](https://github.com/vantu03/distributor/blob/main/docs/threat-model.md)
- [Prebuilt Desktop SDKs & CLI Releases](https://github.com/vantu03/distributor/releases)

## License

MIT License. See [LICENSE](LICENSE) and [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
