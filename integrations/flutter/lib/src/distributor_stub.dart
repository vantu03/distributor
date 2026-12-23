// SPDX-License-Identifier: MIT
// Non-desktop (iOS, Android, Web) pure-Dart fallback for package:distributor.
// Never opens links or renders UI: reports inAppInstallSupported = false while
// still allowing version evaluation from typed parameters so the application
// decides how to respond.
import 'types.dart';

bool get isDesktopNativeSupported => false;

int get abiVersion => throw const DistributorException(
      statusCode: 21,
      statusName: 'unsupported',
      message: 'Native Distributor core is only supported on desktop platforms.',
    );

String get libraryVersion => throw const DistributorException(
      statusCode: 21,
      statusName: 'unsupported',
      message: 'Native Distributor core is only supported on desktop platforms.',
    );

DistributorCapabilities get capabilities => const DistributorCapabilities(
      https: false,
      selfUpdate: false,
      rollback: false,
      delta: false,
    );

const _unsupportedInstall = DistributorException(
  statusCode: 21,
  statusName: 'unsupported',
  message: 'In-app installer/updater is not supported on this platform; handle updates externally.',
);

final class DistributorClient {
  DistributorClient._(this._options);

  final DistributorClientOptions _options;
  bool _autoUpdate = false;

  static DistributorUserPaths getUserPathsForApp(String appId) =>
      throw _unsupportedInstall;

  /// On non-desktop platforms, [open] succeeds in check-only mode when
  /// [options.currentVersion] is supplied (so [evaluateUpdate] still detects
  /// version changes and reports `inAppInstallSupported: false`), and throws
  /// [DistributorException.isUnsupported] otherwise.
  static DistributorClient open([
    DistributorClientOptions options = const DistributorClientOptions(),
  ]) {
    if (options.currentVersion == null || options.currentVersion!.isEmpty) {
      throw _unsupportedInstall;
    }
    return DistributorClient._(options).._autoUpdate = options.autoUpdate;
  }

  List<DistributorLogEntry> drainLogs() => const [];
  Stream<DistributorEvent> get events => const Stream<DistributorEvent>.empty();
  List<DistributorEvent> drainEvents() => const [];

  DistributorInstallInfo getInstallInfo() => DistributorInstallInfo(
        appId: _options.appId ?? '',
        appName: _options.appId ?? '',
        version: _options.currentVersion ?? '',
        channel: _options.channel ?? 'stable',
        os: _options.platform ?? 'unsupported',
        arch: _options.arch ?? '',
        installRoot: '',
        sourceUrl: _options.sourceUrl ?? '',
        pendingVersion: null,
        lastKnownGood: _options.currentVersion ?? '',
        lastError: '',
        inTrial: false,
        selfUpdateSupported: false,
        installKind: 'unsupported_platform',
        autoUpdate: _autoUpdate,
      );

  DistributorUserPaths getUserPaths() => throw _unsupportedInstall;

  bool getAutoUpdate() => _autoUpdate;
  void setAutoUpdate(bool enabled) => _autoUpdate = enabled;

  Future<DistributorUpdateInfo> checkForUpdates([
    DistributorCheckOptions? options,
  ]) async =>
      throw _unsupportedInstall;

  /// Evaluates typed release parameters on non-desktop platforms (iOS/Android/Web)
  /// so the calling application still knows whether a new version exists while
  /// receiving `inAppInstallSupported: false` (never opens links or UI).
  DistributorUpdateInfo evaluateUpdate(DistributorRemoteRelease release) {
    final current = release.currentVersion ?? _options.currentVersion ?? '0.0.0';
    final hasNewer = compareSemVer(release.version, current) > 0;
    return DistributorUpdateInfo(
      available: hasNewer,
      mandatory: hasNewer && release.mandatory,
      version: hasNewer ? release.version : '',
      notes: hasNewer ? release.notes : '',
      notesUrl: hasNewer ? release.notesUrl : '',
      downloadSize: hasNewer ? release.downloadSize : 0,
      downloadUrl: hasNewer ? release.downloadUrl : '',
      currentVersion: current,
      inAppInstallSupported: false,
    );
  }

  PreflightResult preflight({
    int requiredBytes = 0,
    int extraMarginBytes = 0,
  }) =>
      PreflightResult(
        ok: false,
        diskSpaceOk: false,
        writable: false,
        requiredBytes: requiredBytes + extraMarginBytes,
        shortfallBytes: requiredBytes + extraMarginBytes,
        issues: const {PreflightIssue.unsupportedInstall},
        message:
            'In-app installer/updater is not supported on this platform; handle updates externally.',
      );

  Stream<DownloadProgress> downloadUpdatesStream() => Stream.error(_unsupportedInstall);
  Future<void> downloadUpdates({void Function(DownloadProgress)? onProgress}) =>
      Future.error(_unsupportedInstall);
  bool pauseActiveDownload() => false;
  bool resumeActiveDownload() => false;
  bool get isDownloadPaused => false;
  void cancelActiveOperation() {}
  void apply({
    bool restart = true,
    List<String> restartArgs = const [],
    Duration exitTimeout = const Duration(seconds: 120),
  }) =>
      throw _unsupportedInstall;
  void uninstall({
    bool removeDesktopIntegration = true,
    Duration exitTimeout = const Duration(seconds: 120),
  }) =>
      throw _unsupportedInstall;
  bool markHealthy() => false;
  void rollback() => throw _unsupportedInstall;
  void dispose() {}
}
