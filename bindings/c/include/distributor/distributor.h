/* SPDX-License-Identifier: MIT
 *
 * Distributor public C ABI (libdistributor).
 *
 * Conventions
 *  - Every function returns distributor_status (0 = DISTRIBUTOR_OK) or a value
 *    documented otherwise. No C++ exception ever crosses this boundary.
 *  - Detailed error text for the calling thread: distributor_last_error().
 *  - Caller-filled structs start with `struct_size`; initialise them with the
 *    matching *_init() function. Newer libraries accept older (smaller)
 *    structs; fields are only ever appended.
 *  - Strings are UTF-8 and NUL-terminated. Input strings are borrowed for the
 *    duration of the call. Output strings inside result structs are owned by
 *    the struct and released by its *_free() function.
 *  - Contexts are thread-safe. Callbacks run on an internal worker thread and
 *    must not call distributor_operation_destroy() for their own operation.
 *  - Only one long-running operation (check or download) may run per context
 *    at a time; a second one fails with DISTRIBUTOR_E_BUSY.
 */
#ifndef DISTRIBUTOR_DISTRIBUTOR_H
#define DISTRIBUTOR_DISTRIBUTOR_H

#include <stddef.h>
#include <stdint.h>

#if defined(_WIN32)
#  if defined(DISTRIBUTOR_C_API_BUILD)
#    define DISTRIBUTOR_API __declspec(dllexport)
#  elif defined(DISTRIBUTOR_C_API_STATIC)
#    define DISTRIBUTOR_API
#  else
#    define DISTRIBUTOR_API __declspec(dllimport)
#  endif
#elif defined(__GNUC__) || defined(__clang__)
#  define DISTRIBUTOR_API __attribute__((visibility("default")))
#else
#  define DISTRIBUTOR_API
#endif

#define DISTRIBUTOR_ABI_VERSION 1u

#ifdef __cplusplus
extern "C" {
#endif

typedef int32_t distributor_status;

enum {
    DISTRIBUTOR_OK = 0,
    DISTRIBUTOR_E_INVALID_ARGUMENT = 1,
    DISTRIBUTOR_E_IO = 2,
    DISTRIBUTOR_E_NOT_FOUND = 3,
    DISTRIBUTOR_E_PERMISSION_DENIED = 4,
    DISTRIBUTOR_E_DISK_FULL = 5,
    DISTRIBUTOR_E_ALREADY_EXISTS = 6,
    DISTRIBUTOR_E_BUSY = 7,
    DISTRIBUTOR_E_CANCELLED = 8,
    DISTRIBUTOR_E_NETWORK = 9,
    DISTRIBUTOR_E_HTTP_STATUS = 10,
    DISTRIBUTOR_E_TIMEOUT = 11,
    DISTRIBUTOR_E_CORRUPT = 12,
    DISTRIBUTOR_E_UNSAFE_PATH = 13,
    DISTRIBUTOR_E_LIMIT_EXCEEDED = 14,
    DISTRIBUTOR_E_HASH_MISMATCH = 15,
    DISTRIBUTOR_E_SIGNATURE_INVALID = 16,
    DISTRIBUTOR_E_UNTRUSTED = 17,
    DISTRIBUTOR_E_EXPIRED = 18,
    DISTRIBUTOR_E_ROLLBACK_DETECTED = 19,
    DISTRIBUTOR_E_INCOMPATIBLE = 20,
    DISTRIBUTOR_E_UNSUPPORTED = 21,
    DISTRIBUTOR_E_NOT_INSTALLED = 22,
    DISTRIBUTOR_E_STATE = 23,
    DISTRIBUTOR_E_INTERNAL = 24
};

enum {
    DISTRIBUTOR_LOG_TRACE = 0,
    DISTRIBUTOR_LOG_DEBUG = 1,
    DISTRIBUTOR_LOG_INFO = 2,
    DISTRIBUTOR_LOG_WARNING = 3,
    DISTRIBUTOR_LOG_ERROR = 4
};

enum {
    DISTRIBUTOR_PROGRESS_STAGE_DOWNLOADING = 0,
    DISTRIBUTOR_PROGRESS_STAGE_VERIFYING = 1,
    DISTRIBUTOR_PROGRESS_STAGE_APPLYING_DELTA = 2,
    DISTRIBUTOR_PROGRESS_STAGE_FALLING_BACK_TO_FULL = 3,
    DISTRIBUTOR_PROGRESS_STAGE_EXTRACTING = 4,
    DISTRIBUTOR_PROGRESS_STAGE_COMPLETED = 5,
    DISTRIBUTOR_PROGRESS_STAGE_PAUSED = 6
};

/* Capability bits returned by distributor_capabilities(). */
#define DISTRIBUTOR_CAP_HTTPS ((uint64_t)1 << 0)
#define DISTRIBUTOR_CAP_SELF_UPDATE ((uint64_t)1 << 1)
#define DISTRIBUTOR_CAP_ROLLBACK ((uint64_t)1 << 2)
#define DISTRIBUTOR_CAP_DELTA ((uint64_t)1 << 3)

typedef struct distributor_context distributor_context;
typedef struct distributor_operation distributor_operation;

typedef struct distributor_progress_info {
    uint32_t struct_size;
    int32_t stage;              /* DISTRIBUTOR_PROGRESS_STAGE_* */
    int32_t using_delta;        /* 1: .distdelta patch active; 0: full .distpkg */
    uint32_t reserved;          /* reserved, always 0 */
    uint64_t received_bytes;    /* current bytes of active package/stage */
    uint64_t total_bytes;       /* total bytes if known, 0 if unknown */
    uint64_t resumed_bytes;     /* bytes already on disk before resuming HTTP */
    uint64_t elapsed_ms;        /* monotonic elapsed milliseconds */
    double bytes_per_second;    /* smoothed active download rate excluding resumed_bytes (0 if unavailable) */
    double remaining_seconds;   /* estimated ETA in seconds (< 0 when unavailable) */
} distributor_progress_info;

typedef void (*distributor_log_fn)(void* user_data, int32_t level, const char* message);
typedef void (*distributor_progress_fn)(void* user_data, uint64_t done, uint64_t total);
/* Extended progress callback backed by the single core lifecycle tracker.
 * Note: `progress` points to an event valid for the duration of the callback;
 * asynchronous FFI listeners (e.g. Dart NativeCallable.listener) should drain
 * events safely via distributor_operation_pop_progress(). */
typedef void (*distributor_progress_ex_fn)(void* user_data, const distributor_progress_info* progress);
/* Called exactly once when an asynchronous operation finishes. */
typedef void (*distributor_complete_fn)(void* user_data, distributor_status status, const char* error_message);

typedef struct distributor_http_header {
    const char* name;
    const char* value;
} distributor_http_header;

typedef struct distributor_context_options {
    uint32_t struct_size;
    const char* install_root;            /* NULL: discover from the running executable */
    const char* source_url;              /* NULL: repository URL recorded at install time (or feed URL) */
    const char* channel;                 /* NULL: installed channel */
    int32_t allow_insecure_http;         /* plain http:// to non-loopback hosts (testing only) */
    distributor_log_fn log_callback;
    void* log_user_data;
    int32_t log_level;                   /* minimum DISTRIBUTOR_LOG_* level */
    /* Optional check-only / custom-backend mode fields: */
    const char* app_id;                  /* NULL unless running check-only */
    const char* current_version;         /* NULL unless running check-only */
    const char* trusted_root_metadata;   /* optional root.json envelope for check-only verification */
    const char* trusted_public_key_b64;  /* optional Ed25519 pubkey for signature verification */
    int32_t require_os_signature;        /* 1: enforce OS code signature (codesign / WinVerifyTrust) on update */
    const char* platform;                /* NULL: host OS ("linux","windows","macos","ios","android","web") */
    const char* arch;                    /* NULL: host arch ("x64","arm64") */
    const char* auth_token;              /* optional Bearer token */
    const distributor_http_header* headers;
    size_t header_count;
    int32_t auto_update;                 /* default 0 (OFF); Distributor never auto-updates on its own */
} distributor_context_options;

typedef struct distributor_check_options {
    uint32_t struct_size;
    const char* feed_url;                /* NULL: use context/install source_url */
    const char* current_version;         /* NULL: use installed/context version */
    const char* channel;                 /* NULL: use installed/context channel */
    const char* platform;                /* NULL: host OS ("linux","windows","macos","ios","android","web") */
    const char* arch;                    /* NULL: host arch ("x64","arm64") */
    const char* auth_token;              /* optional Bearer token for authenticated feeds */
    const distributor_http_header* headers;
    size_t header_count;
    int32_t auto_update;                 /* default 0 (OFF); check never triggers download/apply */
    int32_t allow_insecure_http;         /* -1: inherit context; 0/1: override */
} distributor_check_options;

/* Typed release parameters passed directly by an application that calls its
 * own backend API (no Distributor JSON format required). */
typedef struct distributor_remote_release {
    uint32_t struct_size;
    const char* version;                 /* required SemVer string from caller's backend API */
    const char* download_url;            /* artifact URL or external URL (data only) */
    const char* sha256;                  /* 64-char hex SHA-256 (required for in-app install) */
    const char* signature;               /* optional base64 Ed25519 signature */
    const char* key_id;                  /* optional hex SHA-256 key_id */
    uint64_t download_size;              /* optional byte size (0 if unknown) */
    const char* notes;
    const char* notes_url;
    int32_t mandatory;
    const char* min_app_version;
    const char* min_os_version;
    const char* current_version;         /* NULL: use installed/context version */
    const char* platform;                /* NULL: host OS */
    const char* arch;                    /* NULL: host arch */
    int32_t in_app_install_supported;    /* -1: auto-detect; 0: check-only; 1: installable */
    const char* auth_token;              /* optional Bearer token for subsequent download */
    const distributor_http_header* headers;
    size_t header_count;
    const char* delta_url;               /* optional .distdelta URL (falls back to full download_url on failure) */
    const char* delta_sha256;            /* 64-char hex SHA-256 of delta_url */
    uint64_t delta_size;                 /* optional delta byte size (0 if unknown) */
    const char* delta_from_version;      /* optional source version (NULL: current installed version) */
} distributor_remote_release;

typedef struct distributor_install_info {
    uint32_t struct_size;
    char* app_id;
    char* app_name;
    char* version;
    char* channel;
    char* os;
    char* arch;
    char* install_root;
    char* source_url;
    char* pending_version;   /* NULL when nothing is staged */
    char* last_known_good;
    char* last_error;        /* last recovery message, may be empty */
    int32_t in_trial;        /* the running version has not been marked healthy yet */
    int32_t self_update_supported;
    char* install_kind;      /* "distributor", "deb", "rpm", "check_only", etc. */
    int32_t auto_update;     /* 0 (OFF) by default; callers decide when to check/update */
    char* cli_name;          /* optional installed CLI command name (empty if none) */
    char* cli_bin_dir;       /* optional <install_root>/bin directory containing CLI shim (empty if none) */
    char* url_schemes;       /* optional comma-separated custom URL schemes (empty if none) */
} distributor_install_info;

typedef struct distributor_update_info {
    uint32_t struct_size;
    int32_t available;               /* 1 when a newer version exists (has_update) */
    int32_t mandatory;
    char* version;
    char* notes;
    char* notes_url;
    uint64_t download_size;
    char* download_url;              /* resolved URL (data only; Distributor never opens links) */
    char* current_version;           /* currently installed version */
    int32_t in_app_install_supported; /* 1: download/apply supported; 0: check-only / external */
    int32_t using_delta;              /* 1 when a matching .distdelta patch will be attempted first */
} distributor_update_info;

typedef struct distributor_user_paths {
    uint32_t struct_size;
    char* data_dir;    /* per-user data (e.g. sqlite DB, projects); never inside install_root */
    char* config_dir;  /* per-user configuration */
    char* cache_dir;   /* per-user cache */
} distributor_user_paths;

typedef struct distributor_uninstall_options {
    uint32_t struct_size;
    int32_t remove_desktop_integration; /* default 1 */
    uint32_t exit_timeout_seconds;      /* 0: default (120 s) */
} distributor_uninstall_options;

typedef struct distributor_apply_options {
    uint32_t struct_size;
    int32_t restart;                 /* relaunch the application after applying */
    const char* const* restart_args; /* arguments for the relaunched process */
    size_t restart_arg_count;
    uint32_t exit_timeout_seconds;   /* 0: default (120 s); the app is never killed */
} distributor_apply_options;

/* Preflight issue bitmask flags returned in distributor_preflight_result.issues. */
enum {
    DISTRIBUTOR_PREFLIGHT_OK = 0u,
    DISTRIBUTOR_PREFLIGHT_UNSUPPORTED_INSTALL = 1u << 0,
    DISTRIBUTOR_PREFLIGHT_INSUFFICIENT_DISK_SPACE = 1u << 1,
    DISTRIBUTOR_PREFLIGHT_STAGING_NOT_WRITABLE = 1u << 2,
    DISTRIBUTOR_PREFLIGHT_INSTALL_NOT_WRITABLE = 1u << 3,
    DISTRIBUTOR_PREFLIGHT_READ_ONLY_FILESYSTEM = 1u << 4,
    DISTRIBUTOR_PREFLIGHT_UPDATE_IN_PROGRESS = 1u << 5,
    DISTRIBUTOR_PREFLIGHT_INCOMPATIBLE_ARCH = 1u << 6,
    DISTRIBUTOR_PREFLIGHT_ALREADY_INSTALLED = 1u << 7
};

typedef struct distributor_preflight_options {
    uint32_t struct_size;
    uint32_t reserved;
    uint64_t required_bytes;     /* 0: derive from last checked update (if any) */
    uint64_t extra_margin_bytes; /* optional extra free-space headroom */
} distributor_preflight_options;

typedef struct distributor_preflight_result {
    uint32_t struct_size;
    int32_t ok;                      /* 1 when all preflight checks pass */
    int32_t disk_space_ok;           /* 1 when available_bytes >= required_bytes */
    int32_t writable;                /* 1 when staging is writable and install is writable or elevatable */
    int32_t staging_writable;        /* 1 when staging/cache directory is directly writable */
    int32_t install_writable;        /* 1 when installation directory is directly writable */
    int32_t requires_elevation;      /* 1 when OS admin prompt (osascript/pkexec) is needed on apply */
    int32_t read_only_filesystem;    /* 1 when staging or installation mount is read-only */
    int32_t update_in_progress;      /* 1 when another process holds update.lock */
    uint32_t issues;                 /* bitmask of DISTRIBUTOR_PREFLIGHT_* */
    uint64_t required_bytes;         /* estimated minimum bytes required on limiting volume */
    uint64_t available_bytes;        /* free bytes available to current user on limiting volume */
    uint64_t shortfall_bytes;        /* max(0, required_bytes - available_bytes) */
    uint64_t staging_available_bytes;
    uint64_t install_available_bytes;
    char* staging_path;              /* UTF-8 staging directory checked; freed by *_free */
    char* install_path;              /* UTF-8 installation target checked; freed by *_free */
    char* message;                   /* human-readable summary; freed by *_free */
} distributor_preflight_result;

/* Structured update lifecycle & diagnostic event types. */
enum {
    DISTRIBUTOR_EVENT_CHECK_STARTED = 1,
    DISTRIBUTOR_EVENT_CHECK_COMPLETED = 2,
    DISTRIBUTOR_EVENT_CHECK_FAILED = 3,
    DISTRIBUTOR_EVENT_PREFLIGHT_COMPLETED = 4,
    DISTRIBUTOR_EVENT_PREFLIGHT_FAILED = 5,
    DISTRIBUTOR_EVENT_DOWNLOAD_STARTED = 6,
    DISTRIBUTOR_EVENT_DOWNLOAD_RETRY = 7,
    DISTRIBUTOR_EVENT_DOWNLOAD_COMPLETED = 8,
    DISTRIBUTOR_EVENT_DOWNLOAD_FAILED = 9,
    DISTRIBUTOR_EVENT_DOWNLOAD_CANCELLED = 10,
    DISTRIBUTOR_EVENT_VERIFY_STARTED = 11,
    DISTRIBUTOR_EVENT_VERIFY_FAILED = 12,
    DISTRIBUTOR_EVENT_DELTA_FALLBACK = 13,
    DISTRIBUTOR_EVENT_STAGE_STARTED = 14,
    DISTRIBUTOR_EVENT_STAGE_COMPLETED = 15,
    DISTRIBUTOR_EVENT_APPLY_STARTED = 16,
    DISTRIBUTOR_EVENT_APPLY_FAILED = 17,
    DISTRIBUTOR_EVENT_HEALTHY_MARKED = 18,
    DISTRIBUTOR_EVENT_ROLLBACK_TRIGGERED = 19,
    DISTRIBUTOR_EVENT_ROOT_ROTATED = 20,
    DISTRIBUTOR_EVENT_DOWNLOAD_PAUSED = 21,
    DISTRIBUTOR_EVENT_DOWNLOAD_RESUMED = 22
};

typedef struct distributor_event {
    uint32_t struct_size;
    int32_t type;              /* DISTRIBUTOR_EVENT_* */
    int32_t error_code;        /* distributor_status (DISTRIBUTOR_OK on success) */
    int32_t using_delta;       /* 1 if event pertains to a .distdelta, 0 otherwise */
    int32_t attempt;           /* 1-based attempt number for retries, 0 otherwise */
    uint32_t reserved;
    int64_t timestamp_unix_ms; /* wall-clock UTC ms when the event occurred */
    int64_t native_error;      /* OS errno / GetLastError / HTTP status code, 0 if none */
    uint64_t duration_ms;      /* elapsed operation duration in ms, 0 if N/A */
    uint64_t bytes;            /* stage bytes (transferred, available disk, etc.) */
    uint64_t total_bytes;      /* expected or required bytes, 0 if unknown/N/A */
    char* version;             /* target or active version; freed by distributor_event_free */
    char* from_version;        /* source or previous version; freed by distributor_event_free */
    char* message;             /* human-readable diagnostic summary; freed by distributor_event_free */
} distributor_event;

typedef void (*distributor_event_fn)(void* user_data, const distributor_event* event);

/* --- Library ------------------------------------------------------------ */

DISTRIBUTOR_API uint32_t distributor_abi_version(void);
/* Static string, never freed. */
DISTRIBUTOR_API const char* distributor_version_string(void);
DISTRIBUTOR_API uint64_t distributor_capabilities(void);
/* Copies the calling thread's last error message into `buffer` (always
 * NUL-terminated when capacity > 0) and returns the full message length. */
DISTRIBUTOR_API size_t distributor_last_error(char* buffer, size_t capacity);
DISTRIBUTOR_API const char* distributor_status_name(distributor_status status);
DISTRIBUTOR_API void distributor_free(void* memory);

/* --- Context ------------------------------------------------------------ */

DISTRIBUTOR_API void distributor_context_options_init(distributor_context_options* options);
DISTRIBUTOR_API distributor_status distributor_context_create(const distributor_context_options* options,
                                                              distributor_context** out_context);
/* Cancels and joins outstanding operations, then frees the context. */
DISTRIBUTOR_API void distributor_context_destroy(distributor_context* context);

DISTRIBUTOR_API void distributor_install_info_init(distributor_install_info* info);
DISTRIBUTOR_API distributor_status distributor_get_install_info(distributor_context* context,
                                                                distributor_install_info* out_info);
DISTRIBUTOR_API void distributor_install_info_free(distributor_install_info* info);

/* --- Updates ------------------------------------------------------------ */

DISTRIBUTOR_API void distributor_update_info_init(distributor_update_info* info);
DISTRIBUTOR_API void distributor_update_info_free(distributor_update_info* info);

/* Blocking check. Verifies root rotation, signatures, expiry and rollback
 * protection before reporting an update. The result is also remembered by the
 * context for distributor_download(). */
DISTRIBUTOR_API distributor_status distributor_check(distributor_context* context, distributor_update_info* out_info);
DISTRIBUTOR_API void distributor_check_options_init(distributor_check_options* options);
DISTRIBUTOR_API distributor_status distributor_check_with_options(distributor_context* context,
                                                                  const distributor_check_options* options,
                                                                  distributor_update_info* out_info);
/* Evaluates typed release parameters obtained from the calling application's
 * own backend API (no Distributor JSON format required). Verifies version
 * ordering, blocklist, optional signature and platform install capability, and
 * remembers the result on the context for distributor_download(). */
DISTRIBUTOR_API void distributor_remote_release_init(distributor_remote_release* release);
DISTRIBUTOR_API distributor_status distributor_evaluate_update(distributor_context* context,
                                                               const distributor_remote_release* release,
                                                               distributor_update_info* out_info);
/* Result of the most recent successful check or evaluate_update. */
DISTRIBUTOR_API distributor_status distributor_get_update_info(distributor_context* context,
                                                               distributor_update_info* out_info);

/* Preflight check: verifies available disk space, write permissions, read-only
 * mounts, elevation capability, and update lock state prior to downloading.
 * Uses the last checked/evaluated update if available (unless options->required_bytes
 * overrides the space requirement). Returns DISTRIBUTOR_OK whenever the check
 * completes, even if out_result->ok == 0. */
DISTRIBUTOR_API void distributor_preflight_options_init(distributor_preflight_options* options);
DISTRIBUTOR_API void distributor_preflight_result_init(distributor_preflight_result* result);
DISTRIBUTOR_API void distributor_preflight_result_free(distributor_preflight_result* result);
DISTRIBUTOR_API distributor_status distributor_preflight(distributor_context* context,
                                                         const distributor_preflight_options* options,
                                                         distributor_preflight_result* out_result);

/* Blocking download + verification + staging of the last checked update. */
DISTRIBUTOR_API distributor_status distributor_download(distributor_context* context, distributor_progress_fn progress,
                                                        void* user_data);
DISTRIBUTOR_API void distributor_progress_info_init(distributor_progress_info* info);
DISTRIBUTOR_API distributor_status distributor_download_ex(distributor_context* context,
                                                           distributor_progress_ex_fn progress, void* user_data);

DISTRIBUTOR_API distributor_status distributor_check_async(distributor_context* context,
                                                           distributor_complete_fn on_complete, void* user_data,
                                                           distributor_operation** out_operation);
DISTRIBUTOR_API distributor_status distributor_check_async_with_options(distributor_context* context,
                                                                        const distributor_check_options* options,
                                                                        distributor_complete_fn on_complete,
                                                                        void* user_data,
                                                                        distributor_operation** out_operation);
DISTRIBUTOR_API distributor_status distributor_download_async(distributor_context* context,
                                                              distributor_progress_fn progress,
                                                              distributor_complete_fn on_complete, void* user_data,
                                                              distributor_operation** out_operation);
DISTRIBUTOR_API distributor_status distributor_download_async_ex(distributor_context* context,
                                                                 distributor_progress_ex_fn progress,
                                                                 distributor_complete_fn on_complete, void* user_data,
                                                                 distributor_operation** out_operation);
/* Pops the oldest buffered progress event from an async download operation
 * started with distributor_download_async_ex(). Returns 1 if an event was
 * written to out_info, 0 if empty. Safe to call from any thread (e.g. Dart
 * NativeCallable.listener). Caller must initialise out_info->struct_size via
 * distributor_progress_info_init(). */
DISTRIBUTOR_API int32_t distributor_operation_pop_progress(distributor_operation* operation,
                                                           distributor_progress_info* out_info);
/* Thread-safe pause/resume for an active async download operation.
 * Pause flushes and closes the .partial file and releases the network
 * connection cleanly; resume continues via HTTP Range from the exact saved
 * byte offset (or restarts cleanly from 0 if the server ignores Range). */
DISTRIBUTOR_API distributor_status distributor_operation_pause(distributor_operation* operation);
DISTRIBUTOR_API distributor_status distributor_operation_resume(distributor_operation* operation);
DISTRIBUTOR_API int32_t distributor_operation_is_paused(distributor_operation* operation);
/* Thread-safe; may be called from callbacks. */
DISTRIBUTOR_API void distributor_operation_cancel(distributor_operation* operation);
/* Blocks until the operation has finished and returns its status. */
DISTRIBUTOR_API distributor_status distributor_operation_wait(distributor_operation* operation);
/* Copies the operation's error message after it has finished (safe from any
 * thread, e.g. Dart NativeCallable.listener). Returns full message length. */
DISTRIBUTOR_API size_t distributor_operation_error(distributor_operation* operation, char* buffer, size_t capacity);
/* Waits for completion (implicitly) and frees the handle. */
DISTRIBUTOR_API void distributor_operation_destroy(distributor_operation* operation);

DISTRIBUTOR_API void distributor_apply_options_init(distributor_apply_options* options);
/* Starts the native updater, which waits for this process to exit, activates
 * the staged update and optionally relaunches. After DISTRIBUTOR_OK the
 * application should save its state and exit. */
DISTRIBUTOR_API distributor_status distributor_apply(distributor_context* context,
                                                     const distributor_apply_options* options);

/* Ends the trial of a freshly updated version. Call once the application is
 * fully functional; otherwise the launcher rolls back after repeated failed
 * starts. `out_changed` (optional) receives 1 if a trial was ended. */
DISTRIBUTOR_API distributor_status distributor_mark_healthy(distributor_context* context, int32_t* out_changed);
/* Switches back to the last known good version (effective on next launch). */
DISTRIBUTOR_API distributor_status distributor_rollback(distributor_context* context);

/* --- User Data Paths (strictly outside install_root) -------------------- */

DISTRIBUTOR_API void distributor_user_paths_init(distributor_user_paths* paths);
DISTRIBUTOR_API distributor_status distributor_get_user_paths(distributor_context* context,
                                                              distributor_user_paths* out_paths);
DISTRIBUTOR_API distributor_status distributor_get_user_paths_for_app(const char* app_id,
                                                                      distributor_user_paths* out_paths);
DISTRIBUTOR_API void distributor_user_paths_free(distributor_user_paths* paths);

/* --- Auto-Update Policy (OFF by default) -------------------------------- */

DISTRIBUTOR_API distributor_status distributor_get_auto_update(distributor_context* context, int32_t* out_enabled);
DISTRIBUTOR_API distributor_status distributor_set_auto_update(distributor_context* context, int32_t enabled);

/* --- Uninstaller (preserves user data by default) ----------------------- */

DISTRIBUTOR_API void distributor_uninstall_options_init(distributor_uninstall_options* options);
DISTRIBUTOR_API distributor_status distributor_uninstall(distributor_context* context,
                                                         const distributor_uninstall_options* options);

/* --- Buffered Log Polling (thread-safe for FFI/Dart callers) ------------ */
/* Pops the oldest buffered log entry when available. Returns the full message
 * length (> 0) if a log was popped, or 0 if the queue is empty. */
DISTRIBUTOR_API size_t distributor_pop_log(distributor_context* context, int32_t* out_level, char* buffer,
                                           size_t capacity);

/* --- Structured Update Events (for analytics, Sentry & UI telemetry) ---- */
/* Static event type name (e.g. "delta_fallback", "download_retry"), never freed. */
DISTRIBUTOR_API const char* distributor_event_type_name(int32_t event_type);
DISTRIBUTOR_API void distributor_event_init(distributor_event* event);
DISTRIBUTOR_API void distributor_event_free(distributor_event* event);
/* Pops the oldest buffered structured event from context's thread-safe FIFO
 * queue into out_event (caller must initialise struct_size via
 * distributor_event_init and release strings via distributor_event_free).
 * Returns 1 if an event was popped, 0 if the queue is empty. */
DISTRIBUTOR_API int32_t distributor_pop_event(distributor_context* context, distributor_event* out_event);
/* Registers (or clears when callback == NULL) an optional push listener invoked
 * whenever Core emits a structured event (in addition to FIFO buffering). */
DISTRIBUTOR_API distributor_status distributor_set_event_callback(distributor_context* context,
                                                                  distributor_event_fn callback, void* user_data);

#ifdef __cplusplus
}
#endif

#endif /* DISTRIBUTOR_DISTRIBUTOR_H */
