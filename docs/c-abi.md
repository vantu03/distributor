# Public C ABI and Native SDK

Distributor exports a single shared runtime library (`libdistributor.so.1`,
`libdistributor.1.dylib`, `distributor.dll`) defined by
[bindings/c/include/distributor/distributor.h](../bindings/c/include/distributor/distributor.h)
and exported strictly through
[bindings/c/distributor.map](../bindings/c/distributor.map).

## ABI Contract (`DISTRIBUTOR_ABI_VERSION == 1`)

- **ISO C11 header:** Verified by `distributor_test_c_api_client` (`C_STANDARD 11`,
  `C_EXTENSIONS OFF`).
- **45 exported symbols only (100% ABI v1 backwards-compatible):** Verified by
  `distributor.abi_symbols` using `nm -D` / `readelf -d` (Linux), `nm -gU` /
  `otool` (macOS), and `dumpbin /exports` (Windows). Zero C++ STL, `zstd`,
  `libsodium`, `libcurl`, or `Mbed TLS` symbols are exported; zero host paths
  appear in `RPATH`.
- **Forward- and backward-compatible versioned structs:** Caller-filled and
  event structs begin with `uint32_t struct_size` initialized via `*_init()`.
  Newer libraries populate only fields fitting the caller's `struct_size`.
- **Single-source-of-truth progress & update lifecycle (`distributor_progress_info`):**
  - Existing ABI v1 functions (`distributor_download`, `distributor_download_async`,
    `distributor_progress_fn`) remain unchanged and delegate to the same Core
    pipeline.
  - Extended ABI v1 functions add structured real-time telemetry without an ABI
    break:
    - `distributor_progress_info_init(distributor_progress_info*)`
    - `distributor_download_ex(ctx, distributor_progress_ex_fn, user_data)`
    - `distributor_download_async_ex(ctx, distributor_progress_ex_fn, on_done, user_data, &op)`
    - `distributor_operation_pop_progress(op, distributor_progress_info* out)`
      (bounded thread-safe FIFO queue for async FFI listeners such as Dart
      `NativeCallable.listener`, eliminating cross-thread pointer UAF while
      never dropping stage transitions or completion events)
  - `distributor_progress_info` exposes: `stage`
    (`DISTRIBUTOR_PROGRESS_STAGE_DOWNLOADING = 0`, `VERIFYING = 1`,
    `APPLYING_DELTA = 2`, `FALLING_BACK_TO_FULL = 3`, `EXTRACTING = 4`,
    `COMPLETED = 5`), `using_delta`, `received_bytes`, `total_bytes` (`0` if
    unknown), `resumed_bytes` (bytes already present on disk before Range
    resume), `elapsed_ms`, `bytes_per_second` (smoothed real wire throughput
    strictly excluding `resumed_bytes`), and `remaining_seconds` (`< 0` when
    unavailable).
  - Emits at ~100 ms intervals via a monotonic `steady_clock` throttle, while
    always delivering start, stage transitions, `Content-Length` discovery,
    Range-ignore resets, stage completion, and final `COMPLETED` immediately.
    `COMPLETED` is emitted **only** after verification, delta patching or
    extraction, and atomic `state/install.json` commit succeed.
- **Typed parameters — no forced JSON schema:** Callers can either let
  Distributor fetch a feed via `distributor_check_with_options()` (`feed_url`,
  `current_version`, `channel`, `platform`, `arch`, `auth_token`, custom HTTP
  `headers`, `auto_update = 0`), **or** query their own backend API and pass
  typed C parameters directly into `distributor_evaluate_update()`
  (`distributor_remote_release`).
- **Self-managed UI & check-only friendly:** Auto-update is OFF (`0`) by default
  (`distributor_get_auto_update` / `distributor_set_auto_update`). On
  externally-managed or non-installer platforms (`ios`, `android`, `web`,
  stores, read-only DMG / `AppTranslocation` mounts, or unmanaged dev builds),
  checks still report `available` (`has_update`), `version`, and `download_url`
  with `in_app_install_supported = 0` — Distributor never renders in-app UI or
  launches URLs. Desktop installs built with Distributor (including macOS `.app`
  bundles and Linux `-setup`, portable `.tar.zst`, and `/opt` `.deb`/`.rpm`
  packages with embedded `distributor-updater`) automatically enable in-app
  updates.
- **Isolated user data & uninstaller:** `distributor_get_user_paths()` and
  `distributor_get_user_paths_for_app()` return `data_dir`, `config_dir`, and
  `cache_dir` strictly outside `install_root`; `distributor_uninstall()` removes
  only the installation root and preserves user data by default.
- **No exceptions across C ABI:** Every entry point translates errors into
  `distributor_status` codes plus thread-local `distributor_last_error()`,
  per-operation `distributor_operation_error()`, and thread-safe buffered
  `distributor_pop_log()`.
- **Explicit ownership:** Output strings inside `distributor_install_info`,
  `distributor_update_info`, and `distributor_user_paths` are released by
  `distributor_*_free()`.

## CMake Native SDK Consumption (C, C++17+, Qt)

Install or extract `distributor-sdk-<version>-<os>-<arch>.tar.gz` and point
`CMAKE_PREFIX_PATH` at it (no vcpkg or C++26 required by consumers):

```cmake
find_package(Distributor CONFIG REQUIRED)
target_link_libraries(my_app PRIVATE Distributor::Distributor)
```

C++ consumers can include `<distributor/distributor.hpp>` for an inline
header-only RAII wrapper (`distributor::sdk::Updater`, including
`download_ex(const DownloadProgress&)` with `ProgressStage`) compatible with
C++17+.
