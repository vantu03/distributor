# distributor_flutter

[![pub.dev](https://img.shields.io/pub/v/distributor_flutter)](https://pub.dev/packages/distributor_flutter)
[![GitHub Release](https://img.shields.io/github/v/release/vantu03/distributor)](https://github.com/vantu03/distributor/releases/latest)
[![License: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](https://github.com/vantu03/distributor/blob/main/LICENSE)

**Headless native application update engine and cross-platform distribution SDK
for Flutter**, backed by [Distributor](https://github.com/vantu03/distributor)'s
C++26 core (`libdistributor`, ISO C11 ABI v1, 41 exported symbols).

`distributor_flutter` provides **both** the headless in-app update runtime
(`libdistributor`) **and** the built-in **`distributor` Dart CLI**
(`dart run distributor_flutter:distributor ...`) — Flutter users no longer need
to download or install a separate CLI binary manually (zero .NET, Rust, Python,
Node.js, Inno Setup, WiX, `dpkg-deb`, or `rpmbuild` required).

---

## Scope & Design Philosophy

### What `distributor_flutter` Does
- **100% headless (API & update lifecycle only):** Renders **zero UI**, never
  silently auto-updates (`autoUpdate` defaults to `false`), never forces a
  restart after download, and never auto-opens browsers or app stores.
- **App-owned backend APIs or `manifest.json`:** Query your own backend with
  `Dio`/`http` and pass typed fields into `evaluateUpdate(DistributorRemoteRelease(...))`,
  or point `checkForUpdates()` at a signed Distributor repository / `manifest.json`.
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

### Explicit Non-Goals
- **No built-in UI widgets:** Dialogs, progress bars, release-note sheets, and
  "Restart to update" buttons are owned by your Flutter app.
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

| Target | In-App Self-Update | Prebuilt SDK Size (`v1.0.6`) | Verification Status |
| --- | --- | --- | --- |
| **Windows x64** | Yes (`-setup.exe`, detached updater, WinHTTP Range resume, rollback) | `767 KB` (static `/MT`) | **Natively tested on Windows 11 x64** |
| **Windows ARM64** | Yes (same as Windows x64) | `695 KB` (static `/MT`) | **Cross-compiled + PE/ABI verified** (native ARM64 hardware runtime pending) |
| **macOS ARM64** | Yes (`.app` via `.dmg`/`.pkg`/`.zip`, `renamex_np` swap + rollback) | `1.1 MB` (macOS 13.3+) | **Natively tested on Apple Silicon** (including live GitHub `.app` delta upgrade) |
| **macOS x64** | Yes (same as macOS ARM64) | `1.2 MB` (macOS 13.3+) | **`x86_64` slice & Universal verified on Apple Silicon** (native Intel runtime pending) |
| **Linux x64** | Yes (`-setup` zero-`sudo`, portable `.tar.zst`, `.deb`/`.rpm` via `pkexec` with non-root relaunch) | `1.8 MB` (static `libstdc++` + `curl[mbedtls]`) | **Natively tested on Linux x64** (including live GitHub delta upgrade) |
| **Linux ARM64** | Yes (same as Linux x64) | `1.6 MB` (`libc`/`libm` only) | **Cross-compiled + QEMU E2E verified** (native ARM64 hardware runtime pending) |
| **iOS / Android / Web** | Check-only (`inAppInstallSupported == false`, data only) | `0 B` | **Unit tested** across Linux, Windows, and macOS |

**Requirements:** Dart SDK `^3.14.0`, Flutter `>=3.24.0` (with Dart Native
Assets). End-user Flutter projects do **not** need CMake, vcpkg, or a C++
compiler.

---

## Recommended Architecture (4-Stage Update Flow)

| Stage | Recommended Owner | Why |
| --- | --- | --- |
| **1. Check for updates** | **Application (`Dio` / `http`) + `evaluateUpdate(...)`** | Reuses your app's auth interceptors (Bearer/refresh tokens, device ID, retry, proxy), avoids locking into a single `manifest.json` schema, and shares one API across Desktop, iOS, Android, and Web. |
| **2. Decide UI & timing** | **Application (UI & State)** | Your app controls dialogs, release notes, "Update now", and `forceUpdate` — `distributor_flutter` never renders UI or auto-updates silently. |
| **3. Download & verify** | **Native (`libdistributor`)** | C++ worker thread handles HTTP Range resume, streams `.distdelta` / `.distpkg` straight to disk (zero Dart isolate blocking or RAM spikes), verifies SHA-256 + Ed25519 natively, and falls back from delta to full `.distpkg` automatically. |
| **4. Apply & rollback** | **Native (`distributor-updater`)** | Once the user explicitly clicks **Restart to update**, `applyAndRestart()` hands off to the native updater for atomic binary replacement with automatic 1-step rollback if the new version crashes before calling `markHealthy()`. |

---

## Installation

```yaml
dependencies:
  distributor_flutter: ^1.0.6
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

### 1. Recommended Flow: App-Owned Backend API + Manual User Restart

```dart
import 'dart:io';
import 'package:distributor_flutter/distributor_flutter.dart';

Future<void> checkAndStageWithOwnApi() async {
  final client = DistributorClient.open();
  final controller = DesktopUpdateController(client);

  // Confirm healthy startup after a trial update (auto-rollbacks on crash if skipped).
  controller.markHealthy();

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

  // Stage 2: Your UI listens to `controller` (ChangeNotifier) and waits for user action.
  if (update != null && update.hasUpdate && update.inAppInstallSupported) {
    // Stage 3: Native download with progress (`controller.progress`) and auto-fallback.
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

### 4. Packaging Your Flutter Desktop App for In-App Updates

Build your Flutter desktop release and package it straight from your Flutter
project using `dart run distributor_flutter:distributor` — `distributor-updater`
and your Ed25519 trust root are embedded automatically:

```sh
dart run distributor_flutter:distributor init --app-id com.example.myapp --name "MyApp"
dart run distributor_flutter:distributor keygen
dart run distributor_flutter:distributor package --input ./build/linux/x64/release/bundle --version 1.0.0 \
  --format distpkg --format setup --format deb --format portable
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
- [CLI Packaging Reference](https://github.com/vantu03/distributor/blob/main/docs/cli.md)
- [Platform Support Matrix](https://github.com/vantu03/distributor/blob/main/docs/platform-support.md)
- [Threat Model & Security](https://github.com/vantu03/distributor/blob/main/docs/threat-model.md)
- [Prebuilt Desktop SDKs & CLI Releases](https://github.com/vantu03/distributor/releases)

## License

MIT License. See [LICENSE](LICENSE) and [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
