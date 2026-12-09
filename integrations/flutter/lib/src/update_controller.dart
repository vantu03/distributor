// SPDX-License-Identifier: MIT
// Headless ChangeNotifier controller for desktop Flutter apps. Imposes zero
// UI; apps build their own update banners/dialogs around its state.
import 'dart:async';

import 'package:distributor/distributor.dart';
import 'package:flutter/foundation.dart';

enum UpdatePhase { idle, checking, available, downloading, readyToApply, applying, error }

final class DesktopUpdateController extends ChangeNotifier {
  DesktopUpdateController(this._client);

  final DistributorClient _client;

  UpdatePhase _phase = UpdatePhase.idle;
  DistributorUpdateInfo? _update;
  DownloadProgress? _progress;
  DistributorException? _error;
  StreamSubscription<DownloadProgress>? _subscription;

  UpdatePhase get phase => _phase;
  DistributorUpdateInfo? get availableUpdate => _update;
  DownloadProgress? get progress => _progress;
  DistributorException? get lastError => _error;
  DistributorInstallInfo get installInfo => _client.getInstallInfo();

  bool markHealthy() => _client.markHealthy();

  Future<DistributorUpdateInfo?> checkForUpdates() async {
    _setState(UpdatePhase.checking, error: null);
    try {
      final info = await _client.checkForUpdates();
      _update = info;
      _setState(info.available ? UpdatePhase.available : UpdatePhase.idle);
      return info;
    } on DistributorException catch (e) {
      _setState(UpdatePhase.error, error: e);
      return null;
    }
  }

  Future<bool> downloadUpdate() async {
    if (_update == null || !_update!.available) return false;
    _progress = const DownloadProgress(received: 0, total: 0);
    _setState(UpdatePhase.downloading, error: null);
    final completer = Completer<bool>();
    _subscription = _client.downloadUpdatesStream().listen(
      (p) {
        _progress = p;
        notifyListeners();
      },
      onError: (Object err) {
        _error = err is DistributorException
            ? err
            : DistributorException(
                statusCode: 24,
                statusName: 'internal',
                message: err.toString(),
              );
        _setState(UpdatePhase.error, error: _error);
        if (!completer.isCompleted) completer.complete(false);
      },
      onDone: () {
        if (!completer.isCompleted) {
          _setState(UpdatePhase.readyToApply);
          completer.complete(true);
        }
      },
      cancelOnError: true,
    );
    return completer.future;
  }

  void cancelDownload() {
    _client.cancelActiveOperation();
    _subscription?.cancel();
    _subscription = null;
    if (_phase == UpdatePhase.downloading) {
      _setState(UpdatePhase.available);
    }
  }

  /// Hands the staged update to the native updater. [onBeforeExit] runs first
  /// so the app can flush open documents before exiting.
  Future<void> applyAndRestart({
    Future<void> Function()? onBeforeExit,
    void Function()? exitProcess,
    List<String> restartArgs = const [],
  }) async {
    _setState(UpdatePhase.applying);
    if (onBeforeExit != null) {
      await onBeforeExit();
    }
    _client.apply(restart: true, restartArgs: restartArgs);
    if (exitProcess != null) {
      exitProcess();
    }
  }

  void _setState(UpdatePhase phase, {DistributorException? error}) {
    _phase = phase;
    if (error != null || phase != UpdatePhase.error) {
      _error = error;
    }
    notifyListeners();
  }

  @override
  void dispose() {
    _subscription?.cancel();
    _client.dispose();
    super.dispose();
  }
}
