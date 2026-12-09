# Dart & Flutter Integration

Distributor provides two layered packages that never link a second copy of
Native Core and never bundle CLI/packaging tools into end-user apps:

1. **`bindings/dart` (`package:distributor`)** — Pure Dart FFI + Dart Native
   Assets package binding `libdistributor` (`@ffi.Native`, ABI v1). Works in
   command-line Dart apps and server tools without Flutter.
2. **`integrations/flutter` (`package:distributor_flutter_sdk`)** — Thin,
   headless Flutter integration depending on `package:distributor` (named
   distinctly so it never conflicts with legacy `distributor_flutter`).

## Native Assets Resolution Order (`bindings/dart/hook/build.dart`)

Desktop targets (`linux`, `macos`, `windows`) only; mobile/web emit zero native
assets:

1. `library_path` user-define / `DISTRIBUTOR_LIBRARY_PATH`
2. `sdk_dir` user-define / `DISTRIBUTOR_SDK_DIR`
3. In-tree monorepo `build/<os>-<arch>-{release,debug}/lib/`
4. Opt-in `build_from_source=true` / `DISTRIBUTOR_BUILD_FROM_SOURCE=1` (builds
   only `distributor_c_api`)
5. Prebuilt official Distributor SDK download pinned by SHA-256 in
   `DISTRIBUTOR_SDK.json` (with local cache and corrupt-cache recovery)

## Isolate & Callback Safety

- `checkForUpdates()` and `downloadUpdatesStream()` run on `libdistributor`'s
  native background worker threads and never block the Flutter UI isolate.
- Completion and progress callbacks use `NativeCallable.listener` and retrieve
  error messages through thread-safe `distributor_operation_error()` before
  destroying the operation handle (eliminating cross-thread pointer UAF).

## Headless Flutter Usage

```dart
final client = DistributorClient.open();
final controller = DesktopUpdateController(client);
controller.markHealthy();

final update = await controller.checkForUpdates();
if (update != null && update.available) {
  final ok = await controller.downloadUpdate();
  if (ok) {
    await controller.applyAndRestart(
      onBeforeExit: () async => saveOpenDocuments(),
      exitProcess: () => exit(0),
    );
  }
}
```

Use `UnifiedDistributor` to coordinate desktop direct updates alongside
`AppStoreProvider`, `GooglePlayProvider`, `StoreManagedProvider` (Mac App Store
/ Microsoft Store), and custom providers.
