// SPDX-License-Identifier: MIT
// Headless ChangeNotifier controller for desktop Flutter apps. Imposes zero
// UI and zero automatic updates (auto-update is OFF by default); apps build
// their own banners/dialogs and decide whether to download, apply, or ignore.
import 'dart:async';

import 'native_client.dart';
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
  Completer<bool>? _downloadCompleter;

  UpdatePhase get phase => _phase;
  DistributorUpdateInfo? get availableUpdate => _update;
  bool get hasUpdate => _update?.hasUpdate ?? false;
  bool get inAppInstallSupported => _update?.inAppInstallSupported ?? false;
  bool get usingDelta => _progress?.usingDelta ?? _update?.usingDelta ?? false;
  DownloadProgress? get progress => _progress;
  DownloadStage? get downloadStage => _progress?.stage;
  DistributorException? get lastError => _error;
  DistributorInstallInfo get installInfo => _client.getInstallInfo();
  String get cliName => installInfo.cliName;
  String get cliBinDir => installInfo.cliBinDir;
  DistributorUserPaths get userPaths => _client.getUserPaths();
  bool get autoUpdate => _client.getAutoUpdate();

  void setAutoUpdate(bool enabled) {
    _client.setAutoUpdate(enabled);
    notifyListeners();
  }

  bool markHealthy() => _client.markHealthy();

  Future<DistributorUpdateInfo?> checkForUpdates([
    DistributorCheckOptions? options,
  ]) async {
    _setState(UpdatePhase.checking, error: null);
    try {
      final info = await _client.checkForUpdates(options);
      _update = info;
      _setState(info.available ? UpdatePhase.available : UpdatePhase.idle);
      return info;
    } on DistributorException catch (e) {
      _setState(UpdatePhase.error, error: e);
      return null;
    }
  }

  /// Evaluates typed release parameters fetched by the app's own backend API
  /// (zero Distributor JSON schema required).
  DistributorUpdateInfo? evaluateUpdate(DistributorRemoteRelease release) {
    try {
      final info = _client.evaluateUpdate(release);
      _update = info;
      _setState(info.available ? UpdatePhase.available : UpdatePhase.idle, error: null);
      return info;
    } on DistributorException catch (e) {
      _setState(UpdatePhase.error, error: e);
      return null;
    }
  }

  /// Downloads and cryptographically verifies the update in the native C++
  /// engine (supporting HTTP Range resume, `.distdelta` patches with automatic
  /// fallback to full `.distpkg`, SHA-256, and Ed25519 signature verification).
  ///
  /// If [release] is supplied, it is evaluated via [evaluateUpdate] first so
  /// apps using their own backend API (`Dio`/`http`) can trigger native
  /// download directly once the user confirms.
  Future<bool> downloadUpdate([DistributorRemoteRelease? release]) async {
    if (release != null) {
      final evaluated = evaluateUpdate(release);
      if (evaluated == null || !evaluated.available) return false;
    }
    if (_update == null || !_update!.available) return false;
    if (!_update!.inAppInstallSupported) {
      _setState(
        UpdatePhase.error,
        error: const DistributorException(
          statusCode: 21,
          statusName: 'unsupported',
          message: 'In-app update installation is not supported on this platform/install.',
        ),
      );
      return false;
    }
    _progress = null;
    _setState(UpdatePhase.downloading, error: null);
    final completer = Completer<bool>();
    _downloadCompleter = completer;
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
        if (identical(_downloadCompleter, completer)) _downloadCompleter = null;
      },
      onDone: () {
        if (!completer.isCompleted) {
          _setState(UpdatePhase.readyToApply);
          completer.complete(true);
        }
        if (identical(_downloadCompleter, completer)) _downloadCompleter = null;
      },
      cancelOnError: true,
    );
    return completer.future;
  }

  void cancelDownload() {
    _client.cancelActiveOperation();
    _subscription?.cancel();
    _subscription = null;
    final completer = _downloadCompleter;
    _downloadCompleter = null;
    if (completer != null && !completer.isCompleted) {
      completer.complete(false);
    }
    if (_phase == UpdatePhase.downloading) {
      _setState(UpdatePhase.available);
    }
  }

  /// Hands the staged update to the native updater. [onBeforeExit] runs first
  /// so the app can flush open documents/databases before exiting.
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

  /// Hands uninstallation to the native updater (removes only install_root,
  /// preserving isolated user data directories by default).
  Future<void> uninstall({
    Future<void> Function()? onBeforeExit,
    void Function()? exitProcess,
    bool removeDesktopIntegration = true,
  }) async {
    if (onBeforeExit != null) {
      await onBeforeExit();
    }
    _client.uninstall(removeDesktopIntegration: removeDesktopIntegration);
    if (exitProcess != null) {
      exitProcess();
    }
  }

  void rollback() {
    _client.rollback();
    notifyListeners();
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
    cancelDownload();
    _client.dispose();
    super.dispose();
  }
}
