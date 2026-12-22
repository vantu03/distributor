// SPDX-License-Identifier: MIT
// Desktop IO implementation over libdistributor's C ABI.
//
// Thread safety & isolate hygiene:
//  - Check and download run on libdistributor's background worker threads
//    (distributor_check_async_with_options / distributor_download_async) and
//    report back via NativeCallable.listener so the Dart/Flutter UI isolate is
//    never blocked.
//  - Native logs are buffered inside libdistributor's thread-safe queue and
//    drained safely via distributor_pop_log() on the Dart isolate, avoiding
//    cross-thread dangling C string pointers.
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

ffi.Pointer<c.distributor_http_header> _allocHeaders(
  Arena arena,
  Map<String, String> headers,
) {
  if (headers.isEmpty) return ffi.nullptr;
  final arr = arena<c.distributor_http_header>(headers.length);
  var i = 0;
  for (final entry in headers.entries) {
    arr[i].name = entry.key.toNativeUtf8(allocator: arena).cast();
    arr[i].value = entry.value.toNativeUtf8(allocator: arena).cast();
    ++i;
  }
  return arr;
}

final class DistributorClient {
  DistributorClient._(this._ctx, this._onLog);

  ffi.Pointer<c.distributor_context>? _ctx;
  ffi.Pointer<c.distributor_operation>? _activeOp;
  final void Function(DistributorLogEntry entry)? _onLog;

  static DistributorUserPaths getUserPathsForApp(String appId) {
    _ensureAbi();
    return using((arena) {
      final raw = arena<c.distributor_user_paths>();
      c.distributor_user_paths_init(raw);
      final idPtr = appId.toNativeUtf8(allocator: arena).cast<ffi.Char>();
      final st = c.distributor_get_user_paths_for_app(idPtr, raw);
      if (st != c.DISTRIBUTOR_OK) {
        throw _exceptionFor(st);
      }
      try {
        return DistributorUserPaths(
          dataDir: _cStr(raw.ref.data_dir),
          configDir: _cStr(raw.ref.config_dir),
          cacheDir: _cStr(raw.ref.cache_dir),
        );
      } finally {
        c.distributor_user_paths_free(raw);
      }
    });
  }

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
      if (options.appId != null) {
        opts.ref.app_id = options.appId!.toNativeUtf8(allocator: arena).cast();
      }
      if (options.currentVersion != null) {
        opts.ref.current_version = options.currentVersion!.toNativeUtf8(allocator: arena).cast();
      }
      if (options.trustedRootMetadata != null) {
        opts.ref.trusted_root_metadata =
            options.trustedRootMetadata!.toNativeUtf8(allocator: arena).cast();
      }
      if (options.trustedPublicKeyB64 != null) {
        opts.ref.trusted_public_key_b64 =
            options.trustedPublicKeyB64!.toNativeUtf8(allocator: arena).cast();
      }
      opts.ref.require_os_signature = options.requireOsSignature ? 1 : 0;
      if (options.platform != null) {
        opts.ref.platform = options.platform!.toNativeUtf8(allocator: arena).cast();
      }
      if (options.arch != null) {
        opts.ref.arch = options.arch!.toNativeUtf8(allocator: arena).cast();
      }
      if (options.authToken != null) {
        opts.ref.auth_token = options.authToken!.toNativeUtf8(allocator: arena).cast();
      }
      if (options.headers.isNotEmpty) {
        opts.ref.headers = _allocHeaders(arena, options.headers);
        opts.ref.header_count = options.headers.length;
      }
      opts.ref.auto_update = options.autoUpdate ? 1 : 0;

      final outCtx = arena<ffi.Pointer<c.distributor_context>>();
      final st = c.distributor_context_create(opts, outCtx);
      if (st != c.DISTRIBUTOR_OK) {
        throw _exceptionFor(st);
      }
      return DistributorClient._(outCtx.value, options.onLog);
    });
  }

  ffi.Pointer<c.distributor_context> _requireCtx() {
    final ctx = _ctx;
    if (ctx == null) {
      throw StateError('DistributorClient has already been disposed.');
    }
    return ctx;
  }

  /// Drains any buffered native log entries and forwards them to [onLog].
  List<DistributorLogEntry> drainLogs() {
    final ctx = _ctx;
    if (ctx == null) return const [];
    final entries = <DistributorLogEntry>[];
    using((arena) {
      final levelPtr = arena<ffi.Int32>();
      final buf = arena<ffi.Char>(1024);
      while (true) {
        final len = c.distributor_pop_log(ctx, levelPtr, buf, 1024);
        if (len == 0) break;
        final lvlIdx = levelPtr.value.clamp(0, DistributorLogLevel.values.length - 1);
        final entry = DistributorLogEntry(
          DistributorLogLevel.values[lvlIdx],
          buf.cast<Utf8>().toDartString(),
        );
        entries.add(entry);
        _onLog?.call(entry);
      }
    });
    return entries;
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
          installKind: _cStr(raw.ref.install_kind),
          autoUpdate: raw.ref.auto_update != 0,
          cliName: _cStr(raw.ref.cli_name),
          cliBinDir: _cStr(raw.ref.cli_bin_dir),
        );
      } finally {
        c.distributor_install_info_free(raw);
      }
    });
  }

  DistributorUserPaths getUserPaths() {
    final ctx = _requireCtx();
    return using((arena) {
      final raw = arena<c.distributor_user_paths>();
      c.distributor_user_paths_init(raw);
      final st = c.distributor_get_user_paths(ctx, raw);
      if (st != c.DISTRIBUTOR_OK) {
        throw _exceptionFor(st);
      }
      try {
        return DistributorUserPaths(
          dataDir: _cStr(raw.ref.data_dir),
          configDir: _cStr(raw.ref.config_dir),
          cacheDir: _cStr(raw.ref.cache_dir),
        );
      } finally {
        c.distributor_user_paths_free(raw);
      }
    });
  }

  bool getAutoUpdate() {
    final ctx = _requireCtx();
    return using((arena) {
      final enabled = arena<ffi.Int32>();
      final st = c.distributor_get_auto_update(ctx, enabled);
      if (st != c.DISTRIBUTOR_OK) {
        throw _exceptionFor(st);
      }
      return enabled.value != 0;
    });
  }

  void setAutoUpdate(bool enabled) {
    final ctx = _requireCtx();
    final st = c.distributor_set_auto_update(ctx, enabled ? 1 : 0);
    if (st != c.DISTRIBUTOR_OK) {
      throw _exceptionFor(st);
    }
  }

  Future<DistributorUpdateInfo> checkForUpdates([
    DistributorCheckOptions? options,
  ]) async {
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
        ffi.Pointer<c.distributor_check_options> coPtr = ffi.nullptr;
        if (options != null) {
          coPtr = arena<c.distributor_check_options>();
          c.distributor_check_options_init(coPtr);
          if (options.feedUrl != null) {
            coPtr.ref.feed_url = options.feedUrl!.toNativeUtf8(allocator: arena).cast();
          }
          if (options.currentVersion != null) {
            coPtr.ref.current_version = options.currentVersion!.toNativeUtf8(allocator: arena).cast();
          }
          if (options.channel != null) {
            coPtr.ref.channel = options.channel!.toNativeUtf8(allocator: arena).cast();
          }
          if (options.platform != null) {
            coPtr.ref.platform = options.platform!.toNativeUtf8(allocator: arena).cast();
          }
          if (options.arch != null) {
            coPtr.ref.arch = options.arch!.toNativeUtf8(allocator: arena).cast();
          }
          if (options.authToken != null) {
            coPtr.ref.auth_token = options.authToken!.toNativeUtf8(allocator: arena).cast();
          }
          if (options.headers.isNotEmpty) {
            coPtr.ref.headers = _allocHeaders(arena, options.headers);
            coPtr.ref.header_count = options.headers.length;
          }
          coPtr.ref.auto_update = options.autoUpdate ? 1 : 0;
          if (options.allowInsecureHttp != null) {
            coPtr.ref.allow_insecure_http = options.allowInsecureHttp! ? 1 : 0;
          }
        }
        final st = c.distributor_check_async_with_options(
          ctx,
          coPtr,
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
      drainLogs();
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

  /// Evaluates typed release parameters fetched by the calling app from its own
  /// custom backend API (zero Distributor JSON schema required).
  DistributorUpdateInfo evaluateUpdate(DistributorRemoteRelease release) {
    final ctx = _requireCtx();
    return using((arena) {
      final rel = arena<c.distributor_remote_release>();
      c.distributor_remote_release_init(rel);
      rel.ref.version = release.version.toNativeUtf8(allocator: arena).cast();
      if (release.downloadUrl.isNotEmpty) {
        rel.ref.download_url = release.downloadUrl.toNativeUtf8(allocator: arena).cast();
      }
      if (release.sha256.isNotEmpty) {
        rel.ref.sha256 = release.sha256.toNativeUtf8(allocator: arena).cast();
      }
      if (release.signature.isNotEmpty) {
        rel.ref.signature = release.signature.toNativeUtf8(allocator: arena).cast();
      }
      if (release.keyId.isNotEmpty) {
        rel.ref.key_id = release.keyId.toNativeUtf8(allocator: arena).cast();
      }
      rel.ref.download_size = release.downloadSize;
      if (release.notes.isNotEmpty) {
        rel.ref.notes = release.notes.toNativeUtf8(allocator: arena).cast();
      }
      if (release.notesUrl.isNotEmpty) {
        rel.ref.notes_url = release.notesUrl.toNativeUtf8(allocator: arena).cast();
      }
      rel.ref.mandatory = release.mandatory ? 1 : 0;
      if (release.minAppVersion.isNotEmpty) {
        rel.ref.min_app_version = release.minAppVersion.toNativeUtf8(allocator: arena).cast();
      }
      if (release.minOsVersion.isNotEmpty) {
        rel.ref.min_os_version = release.minOsVersion.toNativeUtf8(allocator: arena).cast();
      }
      if (release.currentVersion != null) {
        rel.ref.current_version = release.currentVersion!.toNativeUtf8(allocator: arena).cast();
      }
      if (release.platform != null) {
        rel.ref.platform = release.platform!.toNativeUtf8(allocator: arena).cast();
      }
      if (release.arch != null) {
        rel.ref.arch = release.arch!.toNativeUtf8(allocator: arena).cast();
      }
      if (release.inAppInstallSupported != null) {
        rel.ref.in_app_install_supported = release.inAppInstallSupported! ? 1 : 0;
      }
      if (release.authToken != null) {
        rel.ref.auth_token = release.authToken!.toNativeUtf8(allocator: arena).cast();
      }
      if (release.headers.isNotEmpty) {
        rel.ref.headers = _allocHeaders(arena, release.headers);
        rel.ref.header_count = release.headers.length;
      }
      if (release.deltaUrl.isNotEmpty) {
        rel.ref.delta_url = release.deltaUrl.toNativeUtf8(allocator: arena).cast();
      }
      if (release.deltaSha256.isNotEmpty) {
        rel.ref.delta_sha256 = release.deltaSha256.toNativeUtf8(allocator: arena).cast();
      }
      rel.ref.delta_size = release.deltaSize;
      if (release.deltaFromVersion.isNotEmpty) {
        rel.ref.delta_from_version =
            release.deltaFromVersion.toNativeUtf8(allocator: arena).cast();
      }

      final raw = arena<c.distributor_update_info>();
      c.distributor_update_info_init(raw);
      final st = c.distributor_evaluate_update(ctx, rel, raw);
      drainLogs();
      if (st != c.DISTRIBUTOR_OK) {
        throw _exceptionFor(st);
      }
      try {
        return _convertUpdateInfo(raw);
      } finally {
        c.distributor_update_info_free(raw);
      }
    });
  }

  DistributorUpdateInfo _convertUpdateInfo(ffi.Pointer<c.distributor_update_info> raw) =>
      DistributorUpdateInfo(
        available: raw.ref.available != 0,
        mandatory: raw.ref.mandatory != 0,
        version: _cStr(raw.ref.version),
        notes: _cStr(raw.ref.notes),
        notesUrl: _cStr(raw.ref.notes_url),
        downloadSize: raw.ref.download_size,
        downloadUrl: _cStr(raw.ref.download_url),
        currentVersion: _cStr(raw.ref.current_version),
        inAppInstallSupported: raw.ref.in_app_install_supported != 0,
        usingDelta: raw.ref.using_delta != 0,
      );

  DistributorUpdateInfo _readUpdateInfo(ffi.Pointer<c.distributor_context> ctx) {
    return using((arena) {
      final raw = arena<c.distributor_update_info>();
      c.distributor_update_info_init(raw);
      final st = c.distributor_get_update_info(ctx, raw);
      if (st != c.DISTRIBUTOR_OK) {
        throw _exceptionFor(st);
      }
      try {
        return _convertUpdateInfo(raw);
      } finally {
        c.distributor_update_info_free(raw);
      }
    });
  }

  static DownloadStage _stageFromNative(int stage) {
    switch (stage) {
      case c.DISTRIBUTOR_PROGRESS_STAGE_VERIFYING:
        return DownloadStage.verifying;
      case c.DISTRIBUTOR_PROGRESS_STAGE_APPLYING_DELTA:
        return DownloadStage.applyingDelta;
      case c.DISTRIBUTOR_PROGRESS_STAGE_FALLING_BACK_TO_FULL:
        return DownloadStage.fallingBackToFull;
      case c.DISTRIBUTOR_PROGRESS_STAGE_EXTRACTING:
        return DownloadStage.extracting;
      case c.DISTRIBUTOR_PROGRESS_STAGE_COMPLETED:
        return DownloadStage.completed;
      case c.DISTRIBUTOR_PROGRESS_STAGE_DOWNLOADING:
      default:
        return DownloadStage.downloading;
    }
  }

  Stream<DownloadProgress> downloadUpdatesStream() {
    final ctx = _requireCtx();
    late final StreamController<DownloadProgress> controller;
    ffi.Pointer<c.distributor_operation>? op;
    ffi.NativeCallable<c.distributor_progress_ex_fn_native>? progressCb;
    ffi.NativeCallable<c.distributor_complete_fn_native>? completeCb;
    var cleaned = false;

    void drainProgress() {
      final active = op;
      if (active == null || controller.isClosed) return;
      using((arena) {
        final raw = arena<c.distributor_progress_info>();
        c.distributor_progress_info_init(raw);
        while (!controller.isClosed &&
            c.distributor_operation_pop_progress(active, raw) != 0) {
          final rem = raw.ref.remaining_seconds;
          controller.add(
            DownloadProgress(
              receivedBytes: raw.ref.received_bytes,
              totalBytes: raw.ref.total_bytes,
              resumedBytes: raw.ref.resumed_bytes,
              bytesPerSecond: raw.ref.bytes_per_second,
              elapsed: Duration(milliseconds: raw.ref.elapsed_ms),
              remainingSeconds: rem >= 0.0 && rem.isFinite ? rem : null,
              stage: _stageFromNative(raw.ref.stage),
              usingDelta: raw.ref.using_delta != 0,
            ),
          );
          c.distributor_progress_info_init(raw);
        }
      });
    }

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
      drainLogs();
    }

    controller = StreamController<DownloadProgress>(
      onListen: () {
        progressCb = ffi.NativeCallable<c.distributor_progress_ex_fn_native>.listener(
          (ffi.Pointer<ffi.Void> _, ffi.Pointer<c.distributor_progress_info> _) {
            drainProgress();
          },
        );
        completeCb = ffi.NativeCallable<c.distributor_complete_fn_native>.listener(
          (ffi.Pointer<ffi.Void> _, int status, ffi.Pointer<ffi.Char> _) {
            drainProgress();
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
            final st = c.distributor_download_async_ex(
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
          drainProgress();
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
      drainLogs();
      if (st != c.DISTRIBUTOR_OK) {
        throw _exceptionFor(st);
      }
    });
  }

  /// Launches the detached native uninstaller which waits for this process to
  /// exit and removes only the installation root (preserving user data).
  void uninstall({
    bool removeDesktopIntegration = true,
    Duration exitTimeout = const Duration(seconds: 120),
  }) {
    final ctx = _requireCtx();
    using((arena) {
      final opts = arena<c.distributor_uninstall_options>();
      c.distributor_uninstall_options_init(opts);
      opts.ref.remove_desktop_integration = removeDesktopIntegration ? 1 : 0;
      opts.ref.exit_timeout_seconds = exitTimeout.inSeconds.clamp(1, 3600);
      final st = c.distributor_uninstall(ctx, opts);
      drainLogs();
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
      drainLogs();
      if (st != c.DISTRIBUTOR_OK) {
        throw _exceptionFor(st);
      }
      return changed.value != 0;
    });
  }

  void rollback() {
    final ctx = _requireCtx();
    final st = c.distributor_rollback(ctx);
    drainLogs();
    if (st != c.DISTRIBUTOR_OK) {
      throw _exceptionFor(st);
    }
  }

  void dispose() {
    final op = _activeOp;
    if (op != null) {
      c.distributor_operation_cancel(op);
    }
    drainLogs();
    final ctx = _ctx;
    _ctx = null;
    if (ctx != null) {
      c.distributor_context_destroy(ctx);
    }
  }
}
