# Dart & Flutter Integration

Distributor provides two layered packages that never link a second copy of
Native Core and never bundle CLI/packaging tools into end-user apps:

1. **`bindings/dart` (`package:distributor`)** — Pure Dart FFI + Dart Native
   Assets package binding `libdistributor` (`@ffi.Native`, ABI v1). Works in
   command-line Dart apps and server tools without Flutter.
2. **`integrations/flutter` (`package:distributor_flutter`)** — Self-contained,
   headless Flutter package resolving the SHA-256-pinned prebuilt desktop native
   libraries via Dart Native Assets (`hook/build.dart` + `DISTRIBUTOR_SDK.json`)
   plus `DesktopUpdateController` and `UnifiedDistributor`.

## Recommended 4-Stage Update Architecture

| Stage | Recommended Owner | Technical Rationale |
| --- | --- | --- |
| **1. Check for updates** | **Application (`Dio` / `http`) + `evaluateUpdate(...)`** | Reuses app interceptors (Bearer/refresh tokens, device ID, retry, logging, proxy), avoids locking into a single `manifest.json` schema, and works identically across Desktop, iOS, Android, and Web. |
| **2. UI & timing** | **Application (UI & State)** | App controls release notes dialogs, "Update now" buttons, and `forceUpdate` — Distributor never displays UI or auto-updates silently. |
| **3. Large download & verification** | **Native (`distributor`)** | C++ engine handles HTTP Range resume, streams `.distdelta` / `.distpkg` straight to disk without Dart RAM spikes, verifies SHA-256 + Ed25519 natively, and automatically falls back from delta to full `.distpkg` on any failure. |
| **4. Apply & rollback** | **Native (`distributor`)** | OS-level atomic replacement (`renamex_np` on macOS, detached updater on Windows/Linux) with automatic rollback if the updated version crashes before calling `markHealthy()`. |

## Native Assets Resolution Order (`hook/build.dart`)

Desktop targets (`linux`, `macos`, `windows`) only; mobile/web emit zero native
assets:

1. `library_path` user-define / `DISTRIBUTOR_LIBRARY_PATH`
2. `sdk_dir` user-define / `DISTRIBUTOR_SDK_DIR` (offline pre-extracted SDK)
3. Opt-in `local_build: true` / `DISTRIBUTOR_LOCAL_BUILD=1` (uses monorepo
   `build/<os>-<arch>-{release,debug}/` or builds `distributor_c_api` via
   CMake + vcpkg when `build_from_source: true` / `DISTRIBUTOR_BUILD_FROM_SOURCE=1`)
4. **Default:** Prebuilt official Distributor SDK archive from GitHub Releases,
   pinned by archive + library SHA-256 in `DISTRIBUTOR_SDK.json` and cached in
   `outputDirectoryShared` (offline on subsequent builds)

## Isolate & Callback Safety

- `checkForUpdates()` and `downloadUpdatesStream()` run on `libdistributor`'s
  native background worker threads and never block the Flutter UI isolate.
- Completion and progress callbacks use `NativeCallable.listener` and retrieve
  error messages through thread-safe `distributor_operation_error()` before
  destroying the operation handle (eliminating cross-thread pointer UAF).

## Headless Usage (Zero UI, Zero Auto-Redirect)

- **Auto-update is OFF by default** (`autoUpdate == false`).
- **User data isolation:** `client.getUserPaths()` (or `DistributorClient.getUserPathsForApp(appId)`) returns `dataDir`, `configDir`, and `cacheDir` guaranteed outside `installRoot` so databases/projects/cache survive updates and uninstalls.
- **Optional CLI discovery:** `controller.cliName` and `controller.cliBinDir` expose the installed CLI command name and `<install_root>/bin` shim directory (empty when the app ships no CLI), allowing Settings UIs on Windows to offer a Copy PATH button without mutating `HKCU\Environment\Path`.
- **Direct desktop in-app self-updates & check-only fallback:** Windows `-setup.exe`, macOS `.app` bundles (`.dmg`/`.pkg`/`.zip`), and Linux `-setup`, portable `.tar.zst`, and Distributor `.deb`/`.rpm` installs all support signed `.distdelta` / `.distpkg` in-app updates with rollback. Non-installer platforms (iOS, Android, Web, stores, read-only mounts, `AppTranslocation`, unmanaged dev builds) still report `hasUpdate`, `latestVersion`, and `downloadUrl` with `inAppInstallSupported == false` and **never** open URLs or show UI.
- **App-owned custom backend APIs:** Fetch release metadata with your app's `Dio` / `http` client, pass typed `DistributorRemoteRelease` parameters (always keeping the full `.distpkg` in `downloadUrl`/`sha256` and passing any matching `.distdelta` in `deltaUrl`/`deltaSha256`/`deltaSize`/`deltaFromVersion`) to `controller.evaluateUpdate(...)`, and let native `distributor` handle download, delta fallback, verification, apply, and rollback.

```dart
final client = DistributorClient.open();
final controller = DesktopUpdateController(client);
controller.markHealthy();

// Isolated user data path (safe across updates & uninstall):
final paths = controller.userPaths;

// 1. App fetches release metadata from its own backend API (Dio/http):
final remote = DistributorRemoteRelease(
  version: apiResp.version,
  downloadUrl: apiResp.fullPackageUrl,
  sha256: apiResp.fullSha256,
  downloadSize: apiResp.fullSize,
  deltaUrl: apiResp.deltaUrl ?? '',
  deltaSha256: apiResp.deltaSha256 ?? '',
  deltaSize: apiResp.deltaSize ?? 0,
  deltaFromVersion: apiResp.deltaFromVersion ?? '',
  notes: apiResp.releaseNotes,
  mandatory: apiResp.forceUpdate,
);

final update = controller.evaluateUpdate(remote);
if (update != null && update.hasUpdate && update.inAppInstallSupported) {
  // 2. App displays its own UI; once user confirms, hand off to native engine:
  final ok = await controller.downloadUpdate();
  if (ok) {
    await controller.applyAndRestart(
      onBeforeExit: () async => saveOpenDocuments(),
      exitProcess: () => exit(0),
    );
  }
}
```

Use `UnifiedDistributor` to coordinate `NativeDesktopProvider` alongside `CustomApiUpdateProvider`, `ManifestUpdateProvider`, `AppStoreProvider`, `GooglePlayProvider`, and `StoreManagedProvider`. All HTTP code uses conditional imports so Flutter Web compiles without `dart:io`.
