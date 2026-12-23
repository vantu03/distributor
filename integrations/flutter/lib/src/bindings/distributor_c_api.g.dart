// SPDX-License-Identifier: MIT
// ignore_for_file: type=lint, unused_element, unused_field, camel_case_types, non_constant_identifier_names
// FFI bindings for bindings/c/include/distributor/distributor.h (ABI v1).
@ffi.DefaultAsset('package:distributor_flutter/src/bindings/distributor_c_api.g.dart')
library;

import 'dart:ffi' as ffi;

const int DISTRIBUTOR_ABI_VERSION = 1;

const int DISTRIBUTOR_OK = 0;
const int DISTRIBUTOR_E_INVALID_ARGUMENT = 1;
const int DISTRIBUTOR_E_IO = 2;
const int DISTRIBUTOR_E_NOT_FOUND = 3;
const int DISTRIBUTOR_E_PERMISSION_DENIED = 4;
const int DISTRIBUTOR_E_DISK_FULL = 5;
const int DISTRIBUTOR_E_ALREADY_EXISTS = 6;
const int DISTRIBUTOR_E_BUSY = 7;
const int DISTRIBUTOR_E_CANCELLED = 8;
const int DISTRIBUTOR_E_NETWORK = 9;
const int DISTRIBUTOR_E_HTTP_STATUS = 10;
const int DISTRIBUTOR_E_TIMEOUT = 11;
const int DISTRIBUTOR_E_CORRUPT = 12;
const int DISTRIBUTOR_E_UNSAFE_PATH = 13;
const int DISTRIBUTOR_E_LIMIT_EXCEEDED = 14;
const int DISTRIBUTOR_E_HASH_MISMATCH = 15;
const int DISTRIBUTOR_E_SIGNATURE_INVALID = 16;
const int DISTRIBUTOR_E_UNTRUSTED = 17;
const int DISTRIBUTOR_E_EXPIRED = 18;
const int DISTRIBUTOR_E_ROLLBACK_DETECTED = 19;
const int DISTRIBUTOR_E_INCOMPATIBLE = 20;
const int DISTRIBUTOR_E_UNSUPPORTED = 21;
const int DISTRIBUTOR_E_NOT_INSTALLED = 22;
const int DISTRIBUTOR_E_STATE = 23;
const int DISTRIBUTOR_E_INTERNAL = 24;

const int DISTRIBUTOR_LOG_TRACE = 0;
const int DISTRIBUTOR_LOG_DEBUG = 1;
const int DISTRIBUTOR_LOG_INFO = 2;
const int DISTRIBUTOR_LOG_WARNING = 3;
const int DISTRIBUTOR_LOG_ERROR = 4;

const int DISTRIBUTOR_PROGRESS_STAGE_DOWNLOADING = 0;
const int DISTRIBUTOR_PROGRESS_STAGE_VERIFYING = 1;
const int DISTRIBUTOR_PROGRESS_STAGE_APPLYING_DELTA = 2;
const int DISTRIBUTOR_PROGRESS_STAGE_FALLING_BACK_TO_FULL = 3;
const int DISTRIBUTOR_PROGRESS_STAGE_EXTRACTING = 4;
const int DISTRIBUTOR_PROGRESS_STAGE_COMPLETED = 5;
const int DISTRIBUTOR_PROGRESS_STAGE_PAUSED = 6;

const int DISTRIBUTOR_CAP_HTTPS = 1 << 0;
const int DISTRIBUTOR_CAP_SELF_UPDATE = 1 << 1;
const int DISTRIBUTOR_CAP_ROLLBACK = 1 << 2;
const int DISTRIBUTOR_CAP_DELTA = 1 << 3;

final class distributor_context extends ffi.Opaque {}
final class distributor_operation extends ffi.Opaque {}

final class distributor_progress_info extends ffi.Struct {
  @ffi.Uint32()
  external int struct_size;
  @ffi.Int32()
  external int stage;
  @ffi.Int32()
  external int using_delta;
  @ffi.Uint32()
  external int reserved;
  @ffi.Uint64()
  external int received_bytes;
  @ffi.Uint64()
  external int total_bytes;
  @ffi.Uint64()
  external int resumed_bytes;
  @ffi.Uint64()
  external int elapsed_ms;
  @ffi.Double()
  external double bytes_per_second;
  @ffi.Double()
  external double remaining_seconds;
}

typedef distributor_log_fn_native = ffi.Void Function(
  ffi.Pointer<ffi.Void> user_data,
  ffi.Int32 level,
  ffi.Pointer<ffi.Char> message,
);
typedef distributor_progress_fn_native = ffi.Void Function(
  ffi.Pointer<ffi.Void> user_data,
  ffi.Uint64 done,
  ffi.Uint64 total,
);
typedef distributor_progress_ex_fn_native = ffi.Void Function(
  ffi.Pointer<ffi.Void> user_data,
  ffi.Pointer<distributor_progress_info> progress,
);
typedef distributor_complete_fn_native = ffi.Void Function(
  ffi.Pointer<ffi.Void> user_data,
  ffi.Int32 status,
  ffi.Pointer<ffi.Char> error_message,
);

final class distributor_http_header extends ffi.Struct {
  external ffi.Pointer<ffi.Char> name;
  external ffi.Pointer<ffi.Char> value;
}

final class distributor_context_options extends ffi.Struct {
  @ffi.Uint32()
  external int struct_size;
  external ffi.Pointer<ffi.Char> install_root;
  external ffi.Pointer<ffi.Char> source_url;
  external ffi.Pointer<ffi.Char> channel;
  @ffi.Int32()
  external int allow_insecure_http;
  external ffi.Pointer<ffi.NativeFunction<distributor_log_fn_native>> log_callback;
  external ffi.Pointer<ffi.Void> log_user_data;
  @ffi.Int32()
  external int log_level;
  external ffi.Pointer<ffi.Char> app_id;
  external ffi.Pointer<ffi.Char> current_version;
  external ffi.Pointer<ffi.Char> trusted_root_metadata;
  external ffi.Pointer<ffi.Char> trusted_public_key_b64;
  @ffi.Int32()
  external int require_os_signature;
  external ffi.Pointer<ffi.Char> platform;
  external ffi.Pointer<ffi.Char> arch;
  external ffi.Pointer<ffi.Char> auth_token;
  external ffi.Pointer<distributor_http_header> headers;
  @ffi.Size()
  external int header_count;
  @ffi.Int32()
  external int auto_update;
}

final class distributor_check_options extends ffi.Struct {
  @ffi.Uint32()
  external int struct_size;
  external ffi.Pointer<ffi.Char> feed_url;
  external ffi.Pointer<ffi.Char> current_version;
  external ffi.Pointer<ffi.Char> channel;
  external ffi.Pointer<ffi.Char> platform;
  external ffi.Pointer<ffi.Char> arch;
  external ffi.Pointer<ffi.Char> auth_token;
  external ffi.Pointer<distributor_http_header> headers;
  @ffi.Size()
  external int header_count;
  @ffi.Int32()
  external int auto_update;
  @ffi.Int32()
  external int allow_insecure_http;
}

final class distributor_remote_release extends ffi.Struct {
  @ffi.Uint32()
  external int struct_size;
  external ffi.Pointer<ffi.Char> version;
  external ffi.Pointer<ffi.Char> download_url;
  external ffi.Pointer<ffi.Char> sha256;
  external ffi.Pointer<ffi.Char> signature;
  external ffi.Pointer<ffi.Char> key_id;
  @ffi.Uint64()
  external int download_size;
  external ffi.Pointer<ffi.Char> notes;
  external ffi.Pointer<ffi.Char> notes_url;
  @ffi.Int32()
  external int mandatory;
  external ffi.Pointer<ffi.Char> min_app_version;
  external ffi.Pointer<ffi.Char> min_os_version;
  external ffi.Pointer<ffi.Char> current_version;
  external ffi.Pointer<ffi.Char> platform;
  external ffi.Pointer<ffi.Char> arch;
  @ffi.Int32()
  external int in_app_install_supported;
  external ffi.Pointer<ffi.Char> auth_token;
  external ffi.Pointer<distributor_http_header> headers;
  @ffi.Size()
  external int header_count;
  external ffi.Pointer<ffi.Char> delta_url;
  external ffi.Pointer<ffi.Char> delta_sha256;
  @ffi.Uint64()
  external int delta_size;
  external ffi.Pointer<ffi.Char> delta_from_version;
}

final class distributor_install_info extends ffi.Struct {
  @ffi.Uint32()
  external int struct_size;
  external ffi.Pointer<ffi.Char> app_id;
  external ffi.Pointer<ffi.Char> app_name;
  external ffi.Pointer<ffi.Char> version;
  external ffi.Pointer<ffi.Char> channel;
  external ffi.Pointer<ffi.Char> os;
  external ffi.Pointer<ffi.Char> arch;
  external ffi.Pointer<ffi.Char> install_root;
  external ffi.Pointer<ffi.Char> source_url;
  external ffi.Pointer<ffi.Char> pending_version;
  external ffi.Pointer<ffi.Char> last_known_good;
  external ffi.Pointer<ffi.Char> last_error;
  @ffi.Int32()
  external int in_trial;
  @ffi.Int32()
  external int self_update_supported;
  external ffi.Pointer<ffi.Char> install_kind;
  @ffi.Int32()
  external int auto_update;
  external ffi.Pointer<ffi.Char> cli_name;
  external ffi.Pointer<ffi.Char> cli_bin_dir;
  external ffi.Pointer<ffi.Char> url_schemes;
}

final class distributor_update_info extends ffi.Struct {
  @ffi.Uint32()
  external int struct_size;
  @ffi.Int32()
  external int available;
  @ffi.Int32()
  external int mandatory;
  external ffi.Pointer<ffi.Char> version;
  external ffi.Pointer<ffi.Char> notes;
  external ffi.Pointer<ffi.Char> notes_url;
  @ffi.Uint64()
  external int download_size;
  external ffi.Pointer<ffi.Char> download_url;
  external ffi.Pointer<ffi.Char> current_version;
  @ffi.Int32()
  external int in_app_install_supported;
  @ffi.Int32()
  external int using_delta;
}

final class distributor_user_paths extends ffi.Struct {
  @ffi.Uint32()
  external int struct_size;
  external ffi.Pointer<ffi.Char> data_dir;
  external ffi.Pointer<ffi.Char> config_dir;
  external ffi.Pointer<ffi.Char> cache_dir;
}

final class distributor_uninstall_options extends ffi.Struct {
  @ffi.Uint32()
  external int struct_size;
  @ffi.Int32()
  external int remove_desktop_integration;
  @ffi.Uint32()
  external int exit_timeout_seconds;
}

final class distributor_apply_options extends ffi.Struct {
  @ffi.Uint32()
  external int struct_size;
  @ffi.Int32()
  external int restart;
  external ffi.Pointer<ffi.Pointer<ffi.Char>> restart_args;
  @ffi.Size()
  external int restart_arg_count;
  @ffi.Uint32()
  external int exit_timeout_seconds;
}

@ffi.Native<ffi.Uint32 Function()>()
external int distributor_abi_version();

@ffi.Native<ffi.Pointer<ffi.Char> Function()>()
external ffi.Pointer<ffi.Char> distributor_version_string();

@ffi.Native<ffi.Uint64 Function()>()
external int distributor_capabilities();

@ffi.Native<ffi.Size Function(ffi.Pointer<ffi.Char>, ffi.Size)>()
external int distributor_last_error(ffi.Pointer<ffi.Char> buffer, int capacity);

@ffi.Native<ffi.Pointer<ffi.Char> Function(ffi.Int32)>()
external ffi.Pointer<ffi.Char> distributor_status_name(int status);

@ffi.Native<ffi.Void Function(ffi.Pointer<ffi.Void>)>()
external void distributor_free(ffi.Pointer<ffi.Void> memory);

@ffi.Native<ffi.Void Function(ffi.Pointer<distributor_context_options>)>()
external void distributor_context_options_init(
  ffi.Pointer<distributor_context_options> options,
);

@ffi.Native<
    ffi.Int32 Function(
      ffi.Pointer<distributor_context_options>,
      ffi.Pointer<ffi.Pointer<distributor_context>>,
    )>()
external int distributor_context_create(
  ffi.Pointer<distributor_context_options> options,
  ffi.Pointer<ffi.Pointer<distributor_context>> out_context,
);

@ffi.Native<ffi.Void Function(ffi.Pointer<distributor_context>)>()
external void distributor_context_destroy(ffi.Pointer<distributor_context> context);

@ffi.Native<ffi.Void Function(ffi.Pointer<distributor_install_info>)>()
external void distributor_install_info_init(
  ffi.Pointer<distributor_install_info> info,
);

@ffi.Native<
    ffi.Int32 Function(
      ffi.Pointer<distributor_context>,
      ffi.Pointer<distributor_install_info>,
    )>()
external int distributor_get_install_info(
  ffi.Pointer<distributor_context> context,
  ffi.Pointer<distributor_install_info> out_info,
);

@ffi.Native<ffi.Void Function(ffi.Pointer<distributor_install_info>)>()
external void distributor_install_info_free(
  ffi.Pointer<distributor_install_info> info,
);

@ffi.Native<ffi.Void Function(ffi.Pointer<distributor_update_info>)>()
external void distributor_update_info_init(
  ffi.Pointer<distributor_update_info> info,
);

@ffi.Native<ffi.Void Function(ffi.Pointer<distributor_update_info>)>()
external void distributor_update_info_free(
  ffi.Pointer<distributor_update_info> info,
);

@ffi.Native<
    ffi.Int32 Function(
      ffi.Pointer<distributor_context>,
      ffi.Pointer<distributor_update_info>,
    )>()
external int distributor_check(
  ffi.Pointer<distributor_context> context,
  ffi.Pointer<distributor_update_info> out_info,
);

@ffi.Native<
    ffi.Int32 Function(
      ffi.Pointer<distributor_context>,
      ffi.Pointer<distributor_update_info>,
    )>()
external int distributor_get_update_info(
  ffi.Pointer<distributor_context> context,
  ffi.Pointer<distributor_update_info> out_info,
);

@ffi.Native<
    ffi.Int32 Function(
      ffi.Pointer<distributor_context>,
      ffi.Pointer<ffi.NativeFunction<distributor_progress_fn_native>>,
      ffi.Pointer<ffi.Void>,
    )>()
external int distributor_download(
  ffi.Pointer<distributor_context> context,
  ffi.Pointer<ffi.NativeFunction<distributor_progress_fn_native>> progress,
  ffi.Pointer<ffi.Void> user_data,
);

@ffi.Native<ffi.Void Function(ffi.Pointer<distributor_progress_info>)>()
external void distributor_progress_info_init(
  ffi.Pointer<distributor_progress_info> info,
);

@ffi.Native<
    ffi.Int32 Function(
      ffi.Pointer<distributor_context>,
      ffi.Pointer<ffi.NativeFunction<distributor_progress_ex_fn_native>>,
      ffi.Pointer<ffi.Void>,
    )>()
external int distributor_download_ex(
  ffi.Pointer<distributor_context> context,
  ffi.Pointer<ffi.NativeFunction<distributor_progress_ex_fn_native>> progress,
  ffi.Pointer<ffi.Void> user_data,
);

@ffi.Native<
    ffi.Int32 Function(
      ffi.Pointer<distributor_context>,
      ffi.Pointer<ffi.NativeFunction<distributor_complete_fn_native>>,
      ffi.Pointer<ffi.Void>,
      ffi.Pointer<ffi.Pointer<distributor_operation>>,
    )>()
external int distributor_check_async(
  ffi.Pointer<distributor_context> context,
  ffi.Pointer<ffi.NativeFunction<distributor_complete_fn_native>> on_complete,
  ffi.Pointer<ffi.Void> user_data,
  ffi.Pointer<ffi.Pointer<distributor_operation>> out_operation,
);

@ffi.Native<
    ffi.Int32 Function(
      ffi.Pointer<distributor_context>,
      ffi.Pointer<ffi.NativeFunction<distributor_progress_fn_native>>,
      ffi.Pointer<ffi.NativeFunction<distributor_complete_fn_native>>,
      ffi.Pointer<ffi.Void>,
      ffi.Pointer<ffi.Pointer<distributor_operation>>,
    )>()
external int distributor_download_async(
  ffi.Pointer<distributor_context> context,
  ffi.Pointer<ffi.NativeFunction<distributor_progress_fn_native>> progress,
  ffi.Pointer<ffi.NativeFunction<distributor_complete_fn_native>> on_complete,
  ffi.Pointer<ffi.Void> user_data,
  ffi.Pointer<ffi.Pointer<distributor_operation>> out_operation,
);

@ffi.Native<
    ffi.Int32 Function(
      ffi.Pointer<distributor_context>,
      ffi.Pointer<ffi.NativeFunction<distributor_progress_ex_fn_native>>,
      ffi.Pointer<ffi.NativeFunction<distributor_complete_fn_native>>,
      ffi.Pointer<ffi.Void>,
      ffi.Pointer<ffi.Pointer<distributor_operation>>,
    )>()
external int distributor_download_async_ex(
  ffi.Pointer<distributor_context> context,
  ffi.Pointer<ffi.NativeFunction<distributor_progress_ex_fn_native>> progress,
  ffi.Pointer<ffi.NativeFunction<distributor_complete_fn_native>> on_complete,
  ffi.Pointer<ffi.Void> user_data,
  ffi.Pointer<ffi.Pointer<distributor_operation>> out_operation,
);

@ffi.Native<
    ffi.Int32 Function(
      ffi.Pointer<distributor_operation>,
      ffi.Pointer<distributor_progress_info>,
    )>()
external int distributor_operation_pop_progress(
  ffi.Pointer<distributor_operation> operation,
  ffi.Pointer<distributor_progress_info> out_info,
);

@ffi.Native<ffi.Int32 Function(ffi.Pointer<distributor_operation>)>()
external int distributor_operation_pause(
  ffi.Pointer<distributor_operation> operation,
);

@ffi.Native<ffi.Int32 Function(ffi.Pointer<distributor_operation>)>()
external int distributor_operation_resume(
  ffi.Pointer<distributor_operation> operation,
);

@ffi.Native<ffi.Int32 Function(ffi.Pointer<distributor_operation>)>()
external int distributor_operation_is_paused(
  ffi.Pointer<distributor_operation> operation,
);

@ffi.Native<ffi.Void Function(ffi.Pointer<distributor_operation>)>()
external void distributor_operation_cancel(
  ffi.Pointer<distributor_operation> operation,
);

@ffi.Native<ffi.Int32 Function(ffi.Pointer<distributor_operation>)>()
external int distributor_operation_wait(
  ffi.Pointer<distributor_operation> operation,
);

@ffi.Native<
    ffi.Size Function(
      ffi.Pointer<distributor_operation>,
      ffi.Pointer<ffi.Char>,
      ffi.Size,
    )>()
external int distributor_operation_error(
  ffi.Pointer<distributor_operation> operation,
  ffi.Pointer<ffi.Char> buffer,
  int capacity,
);

@ffi.Native<ffi.Void Function(ffi.Pointer<distributor_operation>)>()
external void distributor_operation_destroy(
  ffi.Pointer<distributor_operation> operation,
);

@ffi.Native<ffi.Void Function(ffi.Pointer<distributor_apply_options>)>()
external void distributor_apply_options_init(
  ffi.Pointer<distributor_apply_options> options,
);

@ffi.Native<
    ffi.Int32 Function(
      ffi.Pointer<distributor_context>,
      ffi.Pointer<distributor_apply_options>,
    )>()
external int distributor_apply(
  ffi.Pointer<distributor_context> context,
  ffi.Pointer<distributor_apply_options> options,
);

@ffi.Native<
    ffi.Int32 Function(
      ffi.Pointer<distributor_context>,
      ffi.Pointer<ffi.Int32>,
    )>()
external int distributor_mark_healthy(
  ffi.Pointer<distributor_context> context,
  ffi.Pointer<ffi.Int32> out_changed,
);

@ffi.Native<ffi.Void Function(ffi.Pointer<distributor_check_options>)>()
external void distributor_check_options_init(
  ffi.Pointer<distributor_check_options> options,
);

@ffi.Native<
    ffi.Int32 Function(
      ffi.Pointer<distributor_context>,
      ffi.Pointer<distributor_check_options>,
      ffi.Pointer<distributor_update_info>,
    )>()
external int distributor_check_with_options(
  ffi.Pointer<distributor_context> context,
  ffi.Pointer<distributor_check_options> options,
  ffi.Pointer<distributor_update_info> out_info,
);

@ffi.Native<ffi.Void Function(ffi.Pointer<distributor_remote_release>)>()
external void distributor_remote_release_init(
  ffi.Pointer<distributor_remote_release> release,
);

@ffi.Native<
    ffi.Int32 Function(
      ffi.Pointer<distributor_context>,
      ffi.Pointer<distributor_remote_release>,
      ffi.Pointer<distributor_update_info>,
    )>()
external int distributor_evaluate_update(
  ffi.Pointer<distributor_context> context,
  ffi.Pointer<distributor_remote_release> release,
  ffi.Pointer<distributor_update_info> out_info,
);

@ffi.Native<
    ffi.Int32 Function(
      ffi.Pointer<distributor_context>,
      ffi.Pointer<distributor_check_options>,
      ffi.Pointer<ffi.NativeFunction<distributor_complete_fn_native>>,
      ffi.Pointer<ffi.Void>,
      ffi.Pointer<ffi.Pointer<distributor_operation>>,
    )>()
external int distributor_check_async_with_options(
  ffi.Pointer<distributor_context> context,
  ffi.Pointer<distributor_check_options> options,
  ffi.Pointer<ffi.NativeFunction<distributor_complete_fn_native>> on_complete,
  ffi.Pointer<ffi.Void> user_data,
  ffi.Pointer<ffi.Pointer<distributor_operation>> out_operation,
);

@ffi.Native<ffi.Int32 Function(ffi.Pointer<distributor_context>)>()
external int distributor_rollback(ffi.Pointer<distributor_context> context);

@ffi.Native<ffi.Void Function(ffi.Pointer<distributor_user_paths>)>()
external void distributor_user_paths_init(
  ffi.Pointer<distributor_user_paths> paths,
);

@ffi.Native<
    ffi.Int32 Function(
      ffi.Pointer<distributor_context>,
      ffi.Pointer<distributor_user_paths>,
    )>()
external int distributor_get_user_paths(
  ffi.Pointer<distributor_context> context,
  ffi.Pointer<distributor_user_paths> out_paths,
);

@ffi.Native<
    ffi.Int32 Function(
      ffi.Pointer<ffi.Char>,
      ffi.Pointer<distributor_user_paths>,
    )>()
external int distributor_get_user_paths_for_app(
  ffi.Pointer<ffi.Char> app_id,
  ffi.Pointer<distributor_user_paths> out_paths,
);

@ffi.Native<ffi.Void Function(ffi.Pointer<distributor_user_paths>)>()
external void distributor_user_paths_free(
  ffi.Pointer<distributor_user_paths> paths,
);

@ffi.Native<
    ffi.Int32 Function(
      ffi.Pointer<distributor_context>,
      ffi.Pointer<ffi.Int32>,
    )>()
external int distributor_get_auto_update(
  ffi.Pointer<distributor_context> context,
  ffi.Pointer<ffi.Int32> out_enabled,
);

@ffi.Native<ffi.Int32 Function(ffi.Pointer<distributor_context>, ffi.Int32)>()
external int distributor_set_auto_update(
  ffi.Pointer<distributor_context> context,
  int enabled,
);

@ffi.Native<ffi.Void Function(ffi.Pointer<distributor_uninstall_options>)>()
external void distributor_uninstall_options_init(
  ffi.Pointer<distributor_uninstall_options> options,
);

@ffi.Native<
    ffi.Int32 Function(
      ffi.Pointer<distributor_context>,
      ffi.Pointer<distributor_uninstall_options>,
    )>()
external int distributor_uninstall(
  ffi.Pointer<distributor_context> context,
  ffi.Pointer<distributor_uninstall_options> options,
);

@ffi.Native<
    ffi.Size Function(
      ffi.Pointer<distributor_context>,
      ffi.Pointer<ffi.Int32>,
      ffi.Pointer<ffi.Char>,
      ffi.Size,
    )>()
external int distributor_pop_log(
  ffi.Pointer<distributor_context> context,
  ffi.Pointer<ffi.Int32> out_level,
  ffi.Pointer<ffi.Char> buffer,
  int capacity,
);

const int DISTRIBUTOR_PREFLIGHT_OK = 0;
const int DISTRIBUTOR_PREFLIGHT_UNSUPPORTED_INSTALL = 1 << 0;
const int DISTRIBUTOR_PREFLIGHT_INSUFFICIENT_DISK_SPACE = 1 << 1;
const int DISTRIBUTOR_PREFLIGHT_STAGING_NOT_WRITABLE = 1 << 2;
const int DISTRIBUTOR_PREFLIGHT_INSTALL_NOT_WRITABLE = 1 << 3;
const int DISTRIBUTOR_PREFLIGHT_READ_ONLY_FILESYSTEM = 1 << 4;
const int DISTRIBUTOR_PREFLIGHT_UPDATE_IN_PROGRESS = 1 << 5;
const int DISTRIBUTOR_PREFLIGHT_INCOMPATIBLE_ARCH = 1 << 6;
const int DISTRIBUTOR_PREFLIGHT_ALREADY_INSTALLED = 1 << 7;

final class distributor_preflight_options extends ffi.Struct {
  @ffi.Uint32()
  external int struct_size;

  @ffi.Uint32()
  external int reserved;

  @ffi.Uint64()
  external int required_bytes;

  @ffi.Uint64()
  external int extra_margin_bytes;
}

final class distributor_preflight_result extends ffi.Struct {
  @ffi.Uint32()
  external int struct_size;

  @ffi.Int32()
  external int ok;

  @ffi.Int32()
  external int disk_space_ok;

  @ffi.Int32()
  external int writable;

  @ffi.Int32()
  external int staging_writable;

  @ffi.Int32()
  external int install_writable;

  @ffi.Int32()
  external int requires_elevation;

  @ffi.Int32()
  external int read_only_filesystem;

  @ffi.Int32()
  external int update_in_progress;

  @ffi.Uint32()
  external int issues;

  @ffi.Uint64()
  external int required_bytes;

  @ffi.Uint64()
  external int available_bytes;

  @ffi.Uint64()
  external int shortfall_bytes;

  @ffi.Uint64()
  external int staging_available_bytes;

  @ffi.Uint64()
  external int install_available_bytes;

  external ffi.Pointer<ffi.Char> staging_path;

  external ffi.Pointer<ffi.Char> install_path;

  external ffi.Pointer<ffi.Char> message;
}

@ffi.Native<ffi.Void Function(ffi.Pointer<distributor_preflight_options>)>()
external void distributor_preflight_options_init(
  ffi.Pointer<distributor_preflight_options> options,
);

@ffi.Native<ffi.Void Function(ffi.Pointer<distributor_preflight_result>)>()
external void distributor_preflight_result_init(
  ffi.Pointer<distributor_preflight_result> result,
);

@ffi.Native<ffi.Void Function(ffi.Pointer<distributor_preflight_result>)>()
external void distributor_preflight_result_free(
  ffi.Pointer<distributor_preflight_result> result,
);

@ffi.Native<
    ffi.Int32 Function(
      ffi.Pointer<distributor_context>,
      ffi.Pointer<distributor_preflight_options>,
      ffi.Pointer<distributor_preflight_result>,
    )>()
external int distributor_preflight(
  ffi.Pointer<distributor_context> context,
  ffi.Pointer<distributor_preflight_options> options,
  ffi.Pointer<distributor_preflight_result> out_result,
);

const int DISTRIBUTOR_EVENT_CHECK_STARTED = 1;
const int DISTRIBUTOR_EVENT_CHECK_COMPLETED = 2;
const int DISTRIBUTOR_EVENT_CHECK_FAILED = 3;
const int DISTRIBUTOR_EVENT_PREFLIGHT_COMPLETED = 4;
const int DISTRIBUTOR_EVENT_PREFLIGHT_FAILED = 5;
const int DISTRIBUTOR_EVENT_DOWNLOAD_STARTED = 6;
const int DISTRIBUTOR_EVENT_DOWNLOAD_RETRY = 7;
const int DISTRIBUTOR_EVENT_DOWNLOAD_COMPLETED = 8;
const int DISTRIBUTOR_EVENT_DOWNLOAD_FAILED = 9;
const int DISTRIBUTOR_EVENT_DOWNLOAD_CANCELLED = 10;
const int DISTRIBUTOR_EVENT_VERIFY_STARTED = 11;
const int DISTRIBUTOR_EVENT_VERIFY_FAILED = 12;
const int DISTRIBUTOR_EVENT_DELTA_FALLBACK = 13;
const int DISTRIBUTOR_EVENT_STAGE_STARTED = 14;
const int DISTRIBUTOR_EVENT_STAGE_COMPLETED = 15;
const int DISTRIBUTOR_EVENT_APPLY_STARTED = 16;
const int DISTRIBUTOR_EVENT_APPLY_FAILED = 17;
const int DISTRIBUTOR_EVENT_HEALTHY_MARKED = 18;
const int DISTRIBUTOR_EVENT_ROLLBACK_TRIGGERED = 19;
const int DISTRIBUTOR_EVENT_ROOT_ROTATED = 20;
const int DISTRIBUTOR_EVENT_DOWNLOAD_PAUSED = 21;
const int DISTRIBUTOR_EVENT_DOWNLOAD_RESUMED = 22;

final class distributor_event extends ffi.Struct {
  @ffi.Uint32()
  external int struct_size;

  @ffi.Int32()
  external int type;

  @ffi.Int32()
  external int error_code;

  @ffi.Int32()
  external int using_delta;

  @ffi.Int32()
  external int attempt;

  @ffi.Uint32()
  external int reserved;

  @ffi.Int64()
  external int timestamp_unix_ms;

  @ffi.Int64()
  external int native_error;

  @ffi.Uint64()
  external int duration_ms;

  @ffi.Uint64()
  external int bytes;

  @ffi.Uint64()
  external int total_bytes;

  external ffi.Pointer<ffi.Char> version;

  external ffi.Pointer<ffi.Char> from_version;

  external ffi.Pointer<ffi.Char> message;
}

typedef distributor_event_fn_native = ffi.Void Function(
  ffi.Pointer<ffi.Void> user_data,
  ffi.Pointer<distributor_event> event,
);

@ffi.Native<ffi.Pointer<ffi.Char> Function(ffi.Int32)>()
external ffi.Pointer<ffi.Char> distributor_event_type_name(int event_type);

@ffi.Native<ffi.Void Function(ffi.Pointer<distributor_event>)>()
external void distributor_event_init(ffi.Pointer<distributor_event> event);

@ffi.Native<ffi.Void Function(ffi.Pointer<distributor_event>)>()
external void distributor_event_free(ffi.Pointer<distributor_event> event);

@ffi.Native<
    ffi.Int32 Function(
      ffi.Pointer<distributor_context>,
      ffi.Pointer<distributor_event>,
    )>()
external int distributor_pop_event(
  ffi.Pointer<distributor_context> context,
  ffi.Pointer<distributor_event> out_event,
);

@ffi.Native<
    ffi.Int32 Function(
      ffi.Pointer<distributor_context>,
      ffi.Pointer<ffi.NativeFunction<distributor_event_fn_native>>,
      ffi.Pointer<ffi.Void>,
    )>()
external int distributor_set_event_callback(
  ffi.Pointer<distributor_context> context,
  ffi.Pointer<ffi.NativeFunction<distributor_event_fn_native>> callback,
  ffi.Pointer<ffi.Void> user_data,
);
