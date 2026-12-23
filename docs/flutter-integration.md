# Dart & Flutter Integration

Distributor provides two layered packages that never link a second copy of
Native Core and never bundle CLI/packaging tools into end-user apps:

1. **`bindings/dart` (`package:distributor`)** — Pure Dart FFI + Dart Native
   Assets package binding `libdistributor` (`@ffi.Native`, ABI v1, 57 symbols).
   Works in command-line Dart apps and server tools without Flutter.
2. **`integrations/flutter` (`package:distributor_flutter`)** — Self-contained
   Flutter package with **100% self-managed UI control**, resolving the
   SHA-256-pinned prebuilt desktop native libraries via Dart Native Assets
   (`hook/build.dart` + `DISTRIBUTOR_SDK.json`) plus `DesktopUpdateController`,
   `UnifiedDistributor`, and the built-in `distributor` packaging CLI.

## Recommended 4-Stage Update Architecture

| Stage | Recommended Owner | Technical Rationale |
| --- | --- | --- |
| **1. Check for updates** | **Application (`Dio` / `http`) + `evaluateUpdate(...)`** | Reuses app interceptors (Bearer/refresh tokens, device ID, retry, logging, proxy), avoids locking into a single `manifest.json` schema, and works identically across Desktop, iOS, Android, and Web. |
| **2. Self-managed UI & timing** | **Application (UI & State)** | App owns dialogs, release notes, progress formatting (MB, MB/s, %, ETA), "Update now", and "Restart to update" — Distributor never renders in-app UI or auto-updates silently. |
| **3. Download, progress & verification** | **Native (`libdistributor` Core)** | C++ engine is the **single source of truth** for `receivedBytes`, `totalBytes`, `resumedBytes`, smoothed wire `bytesPerSecond` (excluding resumed bytes), `elapsed`, `remainingSeconds` (ETA), `stage`, and `usingDelta`. Handles HTTP Range resume, Range-ignore resets, unknown `Content-Length`, SHA-256 + Ed25519 verification, and automatic `.distdelta` → `.distpkg` fallback. |
| **4. Apply & rollback** | **Native (`distributor-updater`)** | OS-level atomic replacement (`renamex_np` on macOS, detached updater on Windows/Linux) triggered only when the user explicitly confirms restart, with automatic rollback if the updated version crashes before calling `markHealthy()`. |

## Single-Source-of-Truth Progress Model (`DownloadProgress`)

Flutter/Dart never recomputes transfer speed, ETA, or stage transitions and
runs zero Dart polling timers. `controller.progress` (and
`client.downloadUpdatesStream()`) emit immutable `DownloadProgress` snapshots
computed directly by Distributor's C++ `ProgressTracker`:

| Field | Type | Semantics (Owned by Distributor Core) |
| --- | --- | --- |
| `receivedBytes` | `int` | Current bytes completed for the active stage (`0..totalBytes` when total is known) |
| `totalBytes` | `int` | Total bytes for the active stage, or `0` if `Content-Length` is unknown (`isIndeterminate == true`) |
| `resumedBytes` | `int` | Bytes already present on disk before HTTP Range resume (never inflates `bytesPerSecond`) |
| `bytesPerSecond` | `double` | Smoothed real wire throughput over a 2 s monotonic sliding window (`0.0` before enough samples or during stalls) |
| `elapsed` | `Duration` | Active monotonic elapsed time since download started (excludes paused intervals) |
| `remainingSeconds` | `double?` | ETA in seconds when `totalBytes > 0` and enough wire throughput samples exist; `null` otherwise or when paused |
| `stage` | `DownloadStage` | `downloading`, `paused`, `verifying`, `applyingDelta`, `fallingBackToFull`, `extracting`, `completed` |
| `usingDelta` | `bool` | `true` while processing `.distdelta`, automatically flips to `false` on `fallingBackToFull` |

`DownloadStage.completed` is emitted **only after** download, SHA-256 + Ed25519
verification, delta patching or archive extraction, and atomic state commit all
succeed — never when HTTP transfer finishes early.

## Cooperative Download Pause & Resume

`DesktopUpdateController` exposes `pauseDownload()`, `resumeDownload()`,
`isPaused`, `canPause`, `canResume`, and `UpdatePhase.paused` (backed by
`client.pauseActiveDownload()`, `client.resumeActiveDownload()`, and
`client.isDownloadPaused`):

- **Clean socket release:** Pausing flushes the `.partial` file to disk, closes
  the HTTP/TCP connection (preventing CDN idle timeouts and consuming 0% CPU),
  emits `DownloadStage.paused` (`bytesPerSecond == 0.0`, `remainingSeconds == null`)
  plus `DistributorEventType.downloadPaused`, and freezes active `elapsed`.
- **Automatic HTTP Range resume:** Resuming emits
  `DistributorEventType.downloadResumed` and opens a fresh `Range: bytes=<offset>-`
  request (falling back gracefully to a full `200 OK` restart if the server
  ignores Range), excluding already-downloaded `resumedBytes` from wire speed.
- **Cancel-safe while paused:** Calling `controller.cancelDownload()` while
  paused wakes Core immediately, preserves `.partial` on disk for a later
  attempt, and transitions cleanly back to `UpdatePhase.available`.

## Pre-Download Preflight Check (`PreflightResult` & `PreflightIssue`)

Call `controller.runPreflight()` (or `client.preflight()`) after checking or
evaluating an update so your UI can surface disk-space or permission warnings
before downloading:

- **Disk space:** Checks available user-accessible space on both staging and
  target volumes, automatically subtracting any existing `.partial` resume file,
  and exposes `requiredBytes`, `availableBytes`, `shortfallBytes`, and
  `diskSpaceOk`.
- **Write permissions & elevation:** Performs a real atomic probe on staging
  and installation directories across Linux, macOS, and Windows (including NTFS
  ACLs and read-only mounts). Reports `stagingWritable`, `installWritable`,
  `readOnlyFilesystem`, `requiresElevation` (`osascript` / `pkexec`), and
  `updateInProgress`.
- **Structured issues (`Set<PreflightIssue>`):** `unsupportedInstall`,
  `insufficientDiskSpace`, `stagingNotWritable`, `installNotWritable`,
  `readOnlyFilesystem`, `updateInProgress`, `incompatibleArch`,
  `alreadyInstalled`.
- **Automatic fail-fast in `downloadUpdate()`:** Even if the app skips calling
  `runPreflight()`, Core runs it before opening any HTTP connection and fails
  immediately with `DistributorException.isDiskFull` or `.isPermissionDenied`.

## Structured Update Events (`DistributorEvent` & `controller.events`)

Listen to `controller.events` (or `client.events` / `DistributorClientOptions(onEvent: ...)`)
to observe structured Core lifecycle events with typed error codes, native OS/HTTP
error numbers (e.g., HTTP `503`), retry attempt counts, durations, and delta fallback
reasons — ready to forward directly to Firebase Analytics or Sentry:

```dart
controller.events.listen((event) {
  // Forward directly to Firebase Analytics / Sentry:
  analytics.logEvent(
    name: 'distributor_${event.typeName}',
    parameters: event.toAnalyticsMap(),
  );
});
```

## Native Assets Resolution Order (`hook/build.dart`)

Desktop targets (`linux`, `macos`, `windows`) only; mobile/web emit zero native
assets:

1. `library_path` user-define / `DISTRIBUTOR_LIBRARY_PATH`
2. `sdk_dir` user-define / `DISTRIBUTOR_SDK_DIR` (offline pre-extracted SDK)
3. `local_build: true` / `DISTRIBUTOR_LOCAL_BUILD=1` (or existing monorepo
   `build/<os>-<arch>-{release,debug}/` library during monorepo development;
   optional `build_from_source: true` / `DISTRIBUTOR_BUILD_FROM_SOURCE=1`)
4. **Default:** Prebuilt official Distributor SDK archive from GitHub Releases,
   pinned by archive + library SHA-256 in `DISTRIBUTOR_SDK.json` and cached in
   `outputDirectoryShared` (offline on subsequent builds)

## Isolate & Callback Safety

- `checkForUpdates()` and `downloadUpdatesStream()` run on `libdistributor`'s
  native background worker threads and never block the Flutter UI isolate.
- Async progress uses `distributor_download_async_ex()`: native Core throttles
  updates to ~100 ms (while flushing all stage transitions and terminal events
  immediately), pushes structured events onto the operation's bounded FIFO
  queue, and wakes Dart via `NativeCallable.listener` to drain with
  `distributor_operation_pop_progress()`. This guarantees zero cross-thread
  pointer UAF, zero Dart timers, and zero dropped stage transitions.

## Self-Managed UI Usage (Zero Built-In UI, Zero Auto-Redirect)

- **Auto-update is OFF by default** (`autoUpdate == false`).
- **User data isolation:** `client.getUserPaths()` (or `DistributorClient.getUserPathsForApp(appId)`) returns `dataDir`, `configDir`, and `cacheDir` guaranteed outside `installRoot` so databases/projects/cache survive updates and uninstalls.
- **Optional CLI discovery:** `controller.cliName` and `controller.cliBinDir` expose the installed CLI command name and `<install_root>/bin` shim directory (empty when the app ships no CLI), allowing Settings UIs on Windows to offer a Copy PATH button without mutating `HKCU\Environment\Path`.
- **Custom URL Schemes (Deep Linking):** Declare `app.url_schemes: [myapp]` in `distributor.yaml` (or pass `--url-scheme myapp` to `dart run distributor_flutter:distributor package`). Distributor automatically registers per-user Windows `HKCU\Software\Classes\<scheme>` protocol handlers (ownership-safe on uninstall/upgrade), injects `CFBundleURLTypes` into macOS `.app/Contents/Info.plist`, and emits `MimeType=x-scheme-handler/<scheme>;` + `update-desktop-database` on Linux (`-setup`, `.deb`, `.rpm`, `AppImage`). `distributor-launcher` forwards deep-link URLs (`myapp://open/123`) directly to your Flutter app's `main(List<String> args)` (or packages like `app_links`), and your UI can inspect registered schemes at runtime via `controller.urlSchemes` (`client.getInstallInfo().urlSchemes`).
- **Custom Install Directory:** Desktop `-setup` installers let users choose a custom install folder via native OS folder pickers (or `--install-dir DIR`, configurable via `install.allow_custom_dir` and `install.default_dir` in `distributor.yaml`), while keeping user data strictly isolated in `controller.userPaths` and automatically running preflight/updates/uninstall against the custom `controller.installInfo.installRoot`.
- **Direct desktop in-app self-updates & check-only fallback:** Windows `-setup.exe`, macOS `.app` bundles (`.dmg`/`.pkg`/`.zip`), and Linux `-setup`, portable `.tar.zst`, and Distributor `.deb`/`.rpm` installs all support signed `.distdelta` / `.distpkg` in-app updates with rollback. Non-installer platforms (iOS, Android, Web, stores, read-only mounts, `AppTranslocation`, unmanaged dev builds) still report `hasUpdate`, `latestVersion`, and `downloadUrl` with `inAppInstallSupported == false` and **never** open URLs or render UI.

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
  // 2. Render your own UI using controller.progress (MB, MB/s, ETA, stage).
  final ok = await controller.downloadUpdate();
  if (ok && controller.phase == UpdatePhase.readyToApply) {
    // 3. Only restart once the user explicitly clicks "Restart to Update":
    await controller.applyAndRestart(
      onBeforeExit: () async => saveOpenDocuments(),
      exitProcess: () => exit(0),
    );
  }
}
```

See the complete Cupertino self-managed UI example in
[integrations/flutter/example/lib/main.dart](../integrations/flutter/example/lib/main.dart).

Use `UnifiedDistributor` to coordinate `NativeDesktopProvider` alongside
`CustomApiUpdateProvider`, `ManifestUpdateProvider`, `AppStoreProvider`,
`GooglePlayProvider`, and `StoreManagedProvider`. All HTTP code uses conditional
imports so Flutter Web compiles without `dart:io`.
