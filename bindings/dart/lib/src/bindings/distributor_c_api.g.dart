// SPDX-License-Identifier: MIT
// ignore_for_file: type=lint, unused_element, unused_field, camel_case_types, non_constant_identifier_names
// FFI bindings for bindings/c/include/distributor/distributor.h (ABI v1).
@ffi.DefaultAsset('package:distributor/src/bindings/distributor_c_api.g.dart')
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

const int DISTRIBUTOR_CAP_HTTPS = 1 << 0;
const int DISTRIBUTOR_CAP_SELF_UPDATE = 1 << 1;
const int DISTRIBUTOR_CAP_ROLLBACK = 1 << 2;
const int DISTRIBUTOR_CAP_DELTA = 1 << 3;

final class distributor_context extends ffi.Opaque {}
final class distributor_operation extends ffi.Opaque {}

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
typedef distributor_complete_fn_native = ffi.Void Function(
  ffi.Pointer<ffi.Void> user_data,
  ffi.Int32 status,
  ffi.Pointer<ffi.Char> error_message,
);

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

@ffi.Native<ffi.Int32 Function(ffi.Pointer<distributor_context>)>()
external int distributor_rollback(ffi.Pointer<distributor_context> context);
