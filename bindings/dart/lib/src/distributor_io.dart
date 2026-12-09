// SPDX-License-Identifier: MIT
// Desktop IO implementation over libdistributor's C ABI.
//
// Thread safety & isolate hygiene:
//  - Check and download run on libdistributor's background worker threads
//    (distributor_check_async / distributor_download_async) and report back
//    via NativeCallable.listener so the Dart/Flutter UI isolate is never
//    blocked.
//  - Native strings copied from callbacks are read inside the Dart listener
//    or copied via thread-local error queries; notice C guarantees the
//    on_complete error_message string stays alive until on_complete returns,
//    and NativeCallable.listener invokes Dart asynchronously, so we copy
//    error status cleanly without dereferencing freed C stack buffers!
import 'dart:async';
import 'dart:ffi' as ffi;
import 'dart:io';

import 'package:ffi/ffi.dart';

import 'bindings/distributor_c_api.g.dart' as c;
import 'types.dart';

bool get isDesktopNativeSupported =>
    Platform.isLinux || Platform.isWindows || Platform.isMacOS;

bool _abiChecked = false;

void _ensureAbi() {
  if (_abiChecked) return;
  if (!isDesktopNativeSupported) {
    throw const DistributorException(
      statusCode: c.DISTRIBUTOR_E_UNSUPPORTED,
      statusName: 'unsupported',
      message: 'Native Distributor core is only supported on Linux, macOS and Windows.',
    );
  }
  final v = c.distributor_abi_version();
  if (v != c.DISTRIBUTOR_ABI_VERSION) {
    throw DistributorException(
      statusCode: c.DISTRIBUTOR_E_INCOMPATIBLE,
      statusName: 'incompatible',
      message:
          'libdistributor ABI mismatch: expected ${c.DISTRIBUTOR_ABI_VERSION}, got $v',
    );
  }
  _abiChecked = true;
}

int get abiVersion {
  _ensureAbi();
  return c.distributor_abi_version();
}

String get libraryVersion {
  _ensureAbi();
  return c.distributor_version_string().cast<Utf8>().toDartString();
}

DistributorCapabilities get capabilities {
  _ensureAbi();
  final bits = c.distributor_capabilities();
  return DistributorCapabilities(
    https: (bits & c.DISTRIBUTOR_CAP_HTTPS) != 0,
    selfUpdate: (bits & c.DISTRIBUTOR_CAP_SELF_UPDATE) != 0,
    rollback: (bits & c.DISTRIBUTOR_CAP_ROLLBACK) != 0,
    delta: (bits & c.DISTRIBUTOR_CAP_DELTA) != 0,
  );
}

String _readLastError() {
  final needed = c.distributor_last_error(ffi.nullptr, 0);
  if (needed == 0) return '';
  return using((arena) {
    final buf = arena<ffi.Char>(needed + 1);
    c.distributor_last_error(buf, needed + 1);
    return buf.cast<Utf8>().toDartString();
  });
}

String _readOpError(ffi.Pointer<c.distributor_operation> op) {
  final needed = c.distributor_operation_error(op, ffi.nullptr, 0);
  if (needed == 0) return '';
  return using((arena) {
    final buf = arena<ffi.Char>(needed + 1);
    c.distributor_operation_error(op, buf, needed + 1);
    return buf.cast<Utf8>().toDartString();
  });
}

DistributorException _exceptionFor(int status, [String? overrideMessage]) {
  final name = c.distributor_status_name(status).cast<Utf8>().toDartString();
  final msg = (overrideMessage != null && overrideMessage.isNotEmpty)
      ? overrideMessage
      : _readLastError();
  return DistributorException(
    statusCode: status,
    statusName: name,
    message: msg.isEmpty ? name : msg,
  );
}

String _cStr(ffi.Pointer<ffi.Char> ptr) =>
    ptr == ffi.nullptr ? '' : ptr.cast<Utf8>().toDartString();

String? _cStrNullable(ffi.Pointer<ffi.Char> ptr) =>
    ptr == ffi.nullptr ? null : ptr.cast<Utf8>().toDartString();

final class DistributorClient {
  DistributorClient._(this._ctx);

  ffi.Pointer<c.distributor_context>? _ctx;
  ffi.Pointer<c.distributor_operation>? _activeOp;

  static DistributorClient open([
    DistributorClientOptions options = const DistributorClientOptions(),
  ]) {
    _ensureAbi();
    return using((arena) {
      final opts = arena<c.distributor_context_options>();
      c.distributor_context_options_init(opts);
      if (options.installRoot != null) {
        opts.ref.install_root = options.installRoot!.toNativeUtf8(allocator: arena).cast();
      }
      if (options.sourceUrl != null) {
        opts.ref.source_url = options.sourceUrl!.toNativeUtf8(allocator: arena).cast();
      }
      if (options.channel != null) {
        opts.ref.channel = options.channel!.toNativeUtf8(allocator: arena).cast();
      }
      opts.ref.allow_insecure_http = options.allowInsecureHttp ? 1 : 0;
      opts.ref.log_level = options.logLevel.index;

      final outCtx = arena<ffi.Pointer<c.distributor_context>>();
      final st = c.distributor_context_create(opts, outCtx);
      if (st != c.DISTRIBUTOR_OK) {
        throw _exceptionFor(st);
      }
      return DistributorClient._(outCtx.value);
    });
  }

  ffi.Pointer<c.distributor_context> _requireCtx() {
    final ctx = _ctx;
    if (ctx == null) {
      throw StateError('DistributorClient has already been disposed.');
    }
    return ctx;
  }

  DistributorInstallInfo getInstallInfo() {
    final ctx = _requireCtx();
    return using((arena) {
      final raw = arena<c.distributor_install_info>();
      c.distributor_install_info_init(raw);
      final st = c.distributor_get_install_info(ctx, raw);
      if (st != c.DISTRIBUTOR_OK) {
        throw _exceptionFor(st);
      }
      try {
        return DistributorInstallInfo(
          appId: _cStr(raw.ref.app_id),
          appName: _cStr(raw.ref.app_name),
          version: _cStr(raw.ref.version),
          channel: _cStr(raw.ref.channel),
          os: _cStr(raw.ref.os),
          arch: _cStr(raw.ref.arch),
          installRoot: _cStr(raw.ref.install_root),
          sourceUrl: _cStr(raw.ref.source_url),
          pendingVersion: _cStrNullable(raw.ref.pending_version),
          lastKnownGood: _cStr(raw.ref.last_known_good),
          lastError: _cStr(raw.ref.last_error),
          inTrial: raw.ref.in_trial != 0,
          selfUpdateSupported: raw.ref.self_update_supported != 0,
        );
      } finally {
        c.distributor_install_info_free(raw);
      }
    });
  }

  Future<DistributorUpdateInfo> checkForUpdates() async {
    final ctx = _requireCtx();
    final completer = Completer<int>();
    final completeCb = ffi.NativeCallable<c.distributor_complete_fn_native>.listener(
      (ffi.Pointer<ffi.Void> _, int status, ffi.Pointer<ffi.Char> _) {
        if (!completer.isCompleted) {
          completer.complete(status);
        }
      },
    );

    ffi.Pointer<c.distributor_operation>? op;
    try {
      final created = using((arena) {
        final outOp = arena<ffi.Pointer<c.distributor_operation>>();
        final st = c.distributor_check_async(
          ctx,
          completeCb.nativeFunction,
          ffi.nullptr,
          outOp,
        );
        if (st != c.DISTRIBUTOR_OK) {
          throw _exceptionFor(st);
        }
        return outOp.value;
      });
      op = created;
      _activeOp = created;
      final status = await completer.future;
      final opErr = status != c.DISTRIBUTOR_OK ? _readOpError(created) : '';
      c.distributor_operation_destroy(created);
      _activeOp = null;
      op = null;
      if (status != c.DISTRIBUTOR_OK) {
        throw _exceptionFor(status, opErr);
      }
      return _readUpdateInfo(ctx);
    } finally {
      if (op != null) {
        c.distributor_operation_cancel(op);
        c.distributor_operation_destroy(op);
        _activeOp = null;
      }
      completeCb.close();
    }
  }

  DistributorUpdateInfo _readUpdateInfo(ffi.Pointer<c.distributor_context> ctx) {
    return using((arena) {
      final raw = arena<c.distributor_update_info>();
      c.distributor_update_info_init(raw);
      final st = c.distributor_get_update_info(ctx, raw);
      if (st != c.DISTRIBUTOR_OK) {
        throw _exceptionFor(st);
      }
      try {
        return DistributorUpdateInfo(
          available: raw.ref.available != 0,
          mandatory: raw.ref.mandatory != 0,
          version: _cStr(raw.ref.version),
          notes: _cStr(raw.ref.notes),
          notesUrl: _cStr(raw.ref.notes_url),
          downloadSize: raw.ref.download_size,
        );
      } finally {
        c.distributor_update_info_free(raw);
      }
    });
  }

  Stream<DownloadProgress> downloadUpdatesStream() {
    final ctx = _requireCtx();
    late final StreamController<DownloadProgress> controller;
    ffi.Pointer<c.distributor_operation>? op;
    ffi.NativeCallable<c.distributor_progress_fn_native>? progressCb;
    ffi.NativeCallable<c.distributor_complete_fn_native>? completeCb;
    var cleaned = false;

    void cleanup() {
      if (cleaned) return;
      cleaned = true;
      if (op != null) {
        c.distributor_operation_destroy(op!);
        if (_activeOp == op) _activeOp = null;
        op = null;
      }
      progressCb?.close();
      completeCb?.close();
    }

    controller = StreamController<DownloadProgress>(
      onListen: () {
        progressCb = ffi.NativeCallable<c.distributor_progress_fn_native>.listener(
          (ffi.Pointer<ffi.Void> _, int done, int total) {
            if (!controller.isClosed) {
              controller.add(DownloadProgress(received: done, total: total));
            }
          },
        );
        completeCb = ffi.NativeCallable<c.distributor_complete_fn_native>.listener(
          (ffi.Pointer<ffi.Void> _, int status, ffi.Pointer<ffi.Char> _) {
            final opErr = (status != c.DISTRIBUTOR_OK && op != null)
                ? _readOpError(op!)
                : '';
            cleanup();
            if (!controller.isClosed) {
              if (status != c.DISTRIBUTOR_OK) {
                controller.addError(_exceptionFor(status, opErr));
              }
              controller.close();
            }
          },
        );
        try {
          op = using((arena) {
            final outOp = arena<ffi.Pointer<c.distributor_operation>>();
            final st = c.distributor_download_async(
              ctx,
              progressCb!.nativeFunction,
              completeCb!.nativeFunction,
              ffi.nullptr,
              outOp,
            );
            if (st != c.DISTRIBUTOR_OK) {
              throw _exceptionFor(st);
            }
            return outOp.value;
          });
          _activeOp = op;
        } catch (e, st) {
          cleanup();
          controller.addError(e, st);
          controller.close();
        }
      },
      onCancel: () {
        if (op != null) {
          c.distributor_operation_cancel(op!);
        }
      },
    );
    return controller.stream;
  }

  Future<void> downloadUpdates({
    void Function(DownloadProgress progress)? onProgress,
  }) async {
    await for (final progress in downloadUpdatesStream()) {
      onProgress?.call(progress);
    }
  }

  void cancelActiveOperation() {
    final op = _activeOp;
    if (op != null) {
      c.distributor_operation_cancel(op);
    }
  }

  void apply({
    bool restart = true,
    List<String> restartArgs = const [],
    Duration exitTimeout = const Duration(seconds: 120),
  }) {
    final ctx = _requireCtx();
    using((arena) {
      final opts = arena<c.distributor_apply_options>();
      c.distributor_apply_options_init(opts);
      opts.ref.restart = restart ? 1 : 0;
      opts.ref.exit_timeout_seconds = exitTimeout.inSeconds.clamp(1, 3600);
      if (restartArgs.isNotEmpty) {
        final ptrs = arena<ffi.Pointer<ffi.Char>>(restartArgs.length);
        for (var i = 0; i < restartArgs.length; ++i) {
          ptrs[i] = restartArgs[i].toNativeUtf8(allocator: arena).cast();
        }
        opts.ref.restart_args = ptrs;
        opts.ref.restart_arg_count = restartArgs.length;
      }
      final st = c.distributor_apply(ctx, opts);
      if (st != c.DISTRIBUTOR_OK) {
        throw _exceptionFor(st);
      }
    });
  }

  bool markHealthy() {
    final ctx = _requireCtx();
    return using((arena) {
      final changed = arena<ffi.Int32>();
      final st = c.distributor_mark_healthy(ctx, changed);
      if (st != c.DISTRIBUTOR_OK) {
        throw _exceptionFor(st);
      }
      return changed.value != 0;
    });
  }

  void rollback() {
    final ctx = _requireCtx();
    final st = c.distributor_rollback(ctx);
    if (st != c.DISTRIBUTOR_OK) {
      throw _exceptionFor(st);
    }
  }

  void dispose() {
    final op = _activeOp;
    if (op != null) {
      c.distributor_operation_cancel(op);
    }
    final ctx = _ctx;
    _ctx = null;
    if (ctx != null) {
      c.distributor_context_destroy(ctx);
    }
  }
}
