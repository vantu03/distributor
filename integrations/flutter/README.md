# distributor_flutter

Headless native application update engine and cross-platform distribution SDK
for Flutter.

## Key Design Principles

- **100% Headless (API & update flow only):** `distributor_flutter` renders
  **zero UI** and **never** auto-opens URLs, browsers, or app stores. Your
  application owns all dialogs, banners, prompts, and external navigation.
- **Auto-update OFF by default:** `autoUpdate` defaults to `false`. Checks only
  report update availability (`hasUpdate`, `latestVersion`, `downloadUrl`,
  `inAppInstallSupported`) so your UI decides when to download or apply.
- **Prebuilt Native Assets via `hook/build.dart` (SHA-256 verified, cached locally):**
  Desktop targets automatically download the pinned `libdistributor` C ABI shared
  library from GitHub Releases (verified against `DISTRIBUTOR_SDK.json` SHA-256
  checksums and cached in `.dart_tool/hooks_runner/shared/` for offline reuse):
  - **Windows x64 & arm64** (`distributor.dll`, static CRT `/MT`, native WinHTTP + `WinVerifyTrust`)
  - **macOS arm64 & x64** (`libdistributor.1.dylib`, deployment target 13.3+, static `curl[mbedtls]`, `renamex_np` swap + `codesign`)
  - **Linux x64 & arm64** (`libdistributor.so.1`, static `curl[mbedtls]` + static libstdc++)
  - **Offline / C++ dev overrides:** pass `library_path` (`DISTRIBUTOR_LIBRARY_PATH`),
    `sdk_dir` (`DISTRIBUTOR_SDK_DIR`), or `hooks.user_defines.distributor_flutter.local_build: true`
    (`DISTRIBUTOR_LOCAL_BUILD=1`) to use a local build without network access.
- **Direct desktop in-app self-updates:** Windows installers (`-setup.exe`),
  macOS `.app` bundles (installed via `.dmg`, `.pkg`, or `.zip`), and Linux
  installs (`-setup`, `.deb`, `.rpm`, and `portable.tar.zst`) all support signed
  `.distdelta` / `.distpkg` in-app updates with atomic replacement and 1-step
  rollback.
- **Non-installer platforms (iOS, Android, Web, Store, read-only mounts):** Zero
  desktop binaries are bundled. Version checks still detect new releases and
  return `inAppInstallSupported == false` along with `latestVersion` and
  `downloadUrl` / `storeUri` as plain data.
- **User data isolation:** `client.getUserPaths()` / `DistributorClient.getUserPathsForApp(appId)`
  resolve OS-standard data, config, and cache directories strictly outside the
  installation directory so updates never overwrite user databases/projects and
  uninstallation preserves user data by default.
- **App-owned custom backend APIs supported:** Pass per-check parameters
  (`feedUrl`, `currentVersion`, `channel`, `platform`, `arch`, `authToken`,
  `headers`) or call your own backend API and pass typed fields directly into
  `evaluateUpdate(DistributorRemoteRelease(...))` without being forced into a
  single JSON schema.

## Recommended Architecture (4-Stage Update Flow)

| Stage | Recommended Owner | Why |
| --- | --- | --- |
| **1. Check for updates** | **Application (`Dio` / `http`) + `evaluateUpdate(...)`** | Reuses your app's interceptors (Bearer/refresh tokens, device ID, retry, logging, proxy), imposes zero rigid `manifest.json` schema, and shares the same API across Desktop, iOS, Android, and Web. |
| **2. Decide UI & timing** | **Application (UI & State)** | Your app owns dialogs, release notes, "Update now", and `forceUpdate` — Distributor never renders UI or silently auto-updates. |
| **3. Download & verify** | **Native (`distributor`)** | C++ engine handles HTTP Range resume, streams `.distdelta` / `.distpkg` directly to disk (zero Dart RAM pressure), verifies SHA-256 + Ed25519 signatures natively, and automatically falls back from delta to full `.distpkg` on failure. |
| **4. Apply & rollback** | **Native (`distributor`)** | OS-level binary replacement (`renamex_np` on macOS, detached updater on Windows/Linux) with automatic rollback if the updated app crashes before calling `markHealthy()`. |

## Quick Start

### 1. Recommended Flow: App-Owned Backend API (`Dio`/`http`) + Native Download/Apply

```dart
import 'dart:io';
import 'package:distributor_flutter/distributor_flutter.dart';

Future<void> checkAndUpdateWithOwnApi() async {
  final client = DistributorClient.open();
  final controller = DesktopUpdateController(client);

  // Confirm healthy startup after a trial update (auto-rollbacks on crash if skipped).
  controller.markHealthy();

  // Stage 1: Fetch release metadata with your app's own HTTP client (Dio/http).
  // Pass the full .distpkg in downloadUrl/sha256 and any matching .distdelta in delta*.
  final release = const DistributorRemoteRelease(
    version: '2.1.0',
    downloadUrl: 'https://cdn.example.com/app-2.1.0-linux-x64.distpkg',
    sha256: '<64-hex-full-sha256>',
    downloadSize: 52428800,
    signature: '<optional-base64-ed25519-signature>',
    keyId: '<optional-key-id>',
    deltaUrl: 'https://cdn.example.com/app-2.0.0-to-2.1.0-linux-x64.distdelta',
    deltaSha256: '<64-hex-delta-sha256>',
    deltaSize: 4194304,
    deltaFromVersion: '2.0.0',
    notes: 'Performance improvements',
    mandatory: false,
  );

  final update = controller.evaluateUpdate(release);

  // Stage 2: Your app owns the dialog/banner and waits for explicit user confirmation.
  if (update != null && update.hasUpdate && update.inAppInstallSupported) {
    // Stage 3: Native C++ downloads (.distdelta first, auto-fallback to .distpkg),
    // resumes via HTTP Range, and verifies SHA-256 + Ed25519.
    final ok = await controller.downloadUpdate();
    if (ok) {
      // Stage 4: Native updater swaps binaries cleanly and auto-rollbacks on crash.
      await controller.applyAndRestart(
        onBeforeExit: () async { /* flush open documents/databases */ },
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
    // Trigger your desktop update UI flow.
  } else {
    // Non-installer platform: your app decides whether to show result.downloadUrl
    // or continue running.
  }
}
```

## License

MIT License. See [LICENSE](LICENSE) and [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
