# Public C ABI and Native SDK

Distributor exports a single shared runtime library (`libdistributor.so.1`,
`libdistributor.1.dylib`, `distributor.dll`) defined by
[bindings/c/include/distributor/distributor.h](../bindings/c/include/distributor/distributor.h)
and exported strictly through
[bindings/c/distributor.map](../bindings/c/distributor.map).

## ABI Contract (`DISTRIBUTOR_ABI_VERSION == 1`)

- **ISO C11 header:** Verified by `distributor_test_c_api_client` (`C_STANDARD 11`,
  `C_EXTENSIONS OFF`).
- **57 exported symbols only (100% ABI v1 backwards-compatible):** Verified by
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
    `COMPLETED = 5`, `PAUSED = 6`), `using_delta`, `received_bytes`, `total_bytes` (`0` if
    unknown), `resumed_bytes` (bytes already present on disk before Range
    resume), `elapsed_ms` (active transfer duration excluding paused intervals),
    `bytes_per_second` (smoothed real wire throughput strictly excluding
    `resumed_bytes`, `0.0` when paused), and `remaining_seconds` (`< 0` when
    unavailable or paused).
- **Cooperative Download Pause & Resume:**
  - Functions: `distributor_operation_pause(op)`,
    `distributor_operation_resume(op)`, and
    `distributor_operation_is_paused(op)`.
  - Pausing an active download flushes `.partial` cleanly to disk, closes the
    HTTP/TCP socket (no idle connection timeout or background CPU usage),
    emits `DISTRIBUTOR_PROGRESS_STAGE_PAUSED` and
    `DISTRIBUTOR_EVENT_DOWNLOAD_PAUSED`, and freezes active `elapsed_ms`.
  - Resuming emits `DISTRIBUTOR_EVENT_DOWNLOAD_RESUMED` and issues a fresh
    `Range: bytes=<offset>-` request (`206 Partial Content`, with automatic
    reset to byte `0` if the server ignores Range and replies `200 OK`).
  - Calling `distributor_operation_cancel(op)`, `distributor_operation_destroy(op)`,
    or `distributor_context_destroy(ctx)` while paused wakes the worker
    immediately without deadlock and preserves `.partial` on disk.
  - Non-download operations return `DISTRIBUTOR_E_UNSUPPORTED`; completed or
    cancelled operations return `DISTRIBUTOR_E_STATE`.
  - Emits at ~100 ms intervals via a monotonic `steady_clock` throttle, while
    always delivering start, stage transitions, `Content-Length` discovery,
    Range-ignore resets, stage completion, and final `COMPLETED` immediately.
    `COMPLETED` is emitted **only** after verification, delta patching or
    extraction, and atomic `state/install.json` commit succeed.
- **Pre-download Preflight Check (`distributor_preflight`):**
  - Verifies free disk space (on both staging and target volumes, subtracting
    already-resumed `.partial` bytes), direct write permissions via atomic probe
    file (`O_CREAT|O_EXCL|O_NOFOLLOW` / `CREATE_NEW`), read-only mounts
    (`ST_RDONLY` / `FILE_READ_ONLY_VOLUME`), OS elevation capability
    (`osascript` on macOS `/Applications`, `pkexec` on Linux `/opt`), and
    `update.lock` state prior to downloading.
  - Functions: `distributor_preflight_options_init`,
    `distributor_preflight_result_init`, `distributor_preflight_result_free`,
    and `distributor_preflight` (returns `DISTRIBUTOR_OK` with full
    `distributor_preflight_result` including `DISTRIBUTOR_PREFLIGHT_*` issue
    bitmask, `required_bytes`, `available_bytes`, `shortfall_bytes`,
    `staging_writable`, `install_writable`, `requires_elevation`, and
    human-readable `message`).
  - `distributor_download*` automatically runs the same preflight check before
    opening any HTTP connection, failing fast with `DISTRIBUTOR_E_DISK_FULL` or
    `DISTRIBUTOR_E_PERMISSION_DENIED`.
- **Structured Update Events (`distributor_event`):**
  - Emits 22 typed lifecycle & diagnostic events (`DISTRIBUTOR_EVENT_*`, e.g.,
    `check_started`, `check_completed`, `check_failed`, `preflight_completed`,
    `preflight_failed`, `download_started`, `download_retry` with attempt &
    HTTP status, `download_paused`, `download_resumed`, `download_completed`,
    `download_failed`, `download_cancelled`, `verify_started`, `verify_failed`,
    `delta_fallback`, `stage_started`, `stage_completed`, `apply_started`,
    `apply_failed`, `healthy_marked`, `rollback_triggered`, `root_rotated`).
  - Functions: `distributor_event_type_name`, `distributor_event_init`,
    `distributor_event_free`, thread-safe FIFO `distributor_pop_event`, and
    optional push callback `distributor_set_event_callback`.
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
`download_ex(const DownloadProgress&)` and `start_download(...)` returning an
RAII `DownloadOperation` with `pause()`, `resume()`, `is_paused()`, `cancel()`,
and `wait()`) compatible with C++17+.
