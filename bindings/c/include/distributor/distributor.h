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

/* Capability bits returned by distributor_capabilities(). */
#define DISTRIBUTOR_CAP_HTTPS ((uint64_t)1 << 0)
#define DISTRIBUTOR_CAP_SELF_UPDATE ((uint64_t)1 << 1)
#define DISTRIBUTOR_CAP_ROLLBACK ((uint64_t)1 << 2)
#define DISTRIBUTOR_CAP_DELTA ((uint64_t)1 << 3)

typedef struct distributor_context distributor_context;
typedef struct distributor_operation distributor_operation;

typedef void (*distributor_log_fn)(void* user_data, int32_t level, const char* message);
typedef void (*distributor_progress_fn)(void* user_data, uint64_t done, uint64_t total);
/* Called exactly once when an asynchronous operation finishes. */
typedef void (*distributor_complete_fn)(void* user_data, distributor_status status, const char* error_message);

typedef struct distributor_context_options {
    uint32_t struct_size;
    const char* install_root;      /* NULL: discover from the running executable */
    const char* source_url;        /* NULL: repository URL recorded at install time */
    const char* channel;           /* NULL: installed channel */
    int32_t allow_insecure_http;   /* plain http:// to non-loopback hosts (testing only) */
    distributor_log_fn log_callback;
    void* log_user_data;
    int32_t log_level;             /* minimum DISTRIBUTOR_LOG_* level */
} distributor_context_options;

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
} distributor_install_info;

typedef struct distributor_update_info {
    uint32_t struct_size;
    int32_t available;
    int32_t mandatory;
    char* version;
    char* notes;
    char* notes_url;
    uint64_t download_size;
} distributor_update_info;

typedef struct distributor_apply_options {
    uint32_t struct_size;
    int32_t restart;                 /* relaunch the application after applying */
    const char* const* restart_args; /* arguments for the relaunched process */
    size_t restart_arg_count;
    uint32_t exit_timeout_seconds;   /* 0: default (120 s); the app is never killed */
} distributor_apply_options;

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
/* Result of the most recent successful check. */
DISTRIBUTOR_API distributor_status distributor_get_update_info(distributor_context* context,
                                                               distributor_update_info* out_info);

/* Blocking download + verification + staging of the last checked update. */
DISTRIBUTOR_API distributor_status distributor_download(distributor_context* context, distributor_progress_fn progress,
                                                        void* user_data);

DISTRIBUTOR_API distributor_status distributor_check_async(distributor_context* context,
                                                           distributor_complete_fn on_complete, void* user_data,
                                                           distributor_operation** out_operation);
DISTRIBUTOR_API distributor_status distributor_download_async(distributor_context* context,
                                                              distributor_progress_fn progress,
                                                              distributor_complete_fn on_complete, void* user_data,
                                                              distributor_operation** out_operation);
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

#ifdef __cplusplus
}
#endif

#endif /* DISTRIBUTOR_DISTRIBUTOR_H */
