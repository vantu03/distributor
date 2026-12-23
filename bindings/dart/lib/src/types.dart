// SPDX-License-Identifier: MIT
// Pure Dart data types shared across IO and Web/mobile/stub implementations.

enum DistributorLogLevel { trace, debug, info, warning, error }

final class DistributorLogEntry {
  const DistributorLogEntry(this.level, this.message);
  final DistributorLogLevel level;
  final String message;

  @override
  String toString() => '[${level.name}] $message';
}

final class DistributorCapabilities {
  const DistributorCapabilities({
    required this.https,
    required this.selfUpdate,
    required this.rollback,
    required this.delta,
  });

  final bool https;
  final bool selfUpdate;
  final bool rollback;
  final bool delta;
}

final class DistributorException implements Exception {
  const DistributorException({
    required this.statusCode,
    required this.statusName,
    required this.message,
  });

  final int statusCode;
  final String statusName;
  final String message;

  bool get isPermissionDenied => statusCode == 4;
  bool get isDiskFull => statusCode == 5;
  bool get isBusy => statusCode == 7;
  bool get isCancelled => statusCode == 8;
  bool get isUnsupported => statusCode == 21;
  bool get isNotInstalled => statusCode == 22;
  bool get isSecurityError => statusCode >= 15 && statusCode <= 19;

  @override
  String toString() => 'DistributorException($statusName/$statusCode): $message';
}

final class DistributorUserPaths {
  const DistributorUserPaths({
    required this.dataDir,
    required this.configDir,
    required this.cacheDir,
  });

  /// Per-user application data directory (e.g. sqlite DB, user projects).
  /// Guaranteed strictly outside the installation root so updates never
  /// overwrite user data and uninstall preserves it by default.
  final String dataDir;
  final String configDir;
  final String cacheDir;
}

final class DistributorInstallInfo {
  const DistributorInstallInfo({
    required this.appId,
    required this.appName,
    required this.version,
    required this.channel,
    required this.os,
    required this.arch,
    required this.installRoot,
    required this.sourceUrl,
    required this.pendingVersion,
    required this.lastKnownGood,
    required this.lastError,
    required this.inTrial,
    required this.selfUpdateSupported,
    this.installKind = 'distributor',
    this.autoUpdate = false,
    this.cliName = '',
    this.cliBinDir = '',
    this.urlSchemes = const [],
  });

  final String appId;
  final String appName;
  final String version;
  final String channel;
  final String os;
  final String arch;
  final String installRoot;
  final String sourceUrl;
  final String? pendingVersion;
  final String lastKnownGood;
  final String lastError;
  final bool inTrial;
  final bool selfUpdateSupported;
  final String installKind;
  final bool autoUpdate;

  /// Optional installed CLI command name (empty if this app/install has no CLI).
  final String cliName;

  /// Optional `<install_root>/bin` directory containing the CLI shim (empty if none).
  /// On Windows (where Distributor never mutates `HKCU\Environment\Path`), apps
  /// can display this path with a Copy PATH button in Settings.
  final String cliBinDir;

  /// Optional custom URL schemes registered for deep linking (e.g. `['myapp']`).
  final List<String> urlSchemes;
}

final class DistributorUpdateInfo {
  const DistributorUpdateInfo({
    required this.available,
    required this.mandatory,
    required this.version,
    required this.notes,
    required this.notesUrl,
    required this.downloadSize,
    this.downloadUrl = '',
    this.currentVersion = '',
    this.inAppInstallSupported = false,
    this.usingDelta = false,
  });

  final bool available;
  final bool mandatory;
  final String version;
  final String notes;
  final String notesUrl;
  final int downloadSize;

  /// Resolved download/external URL as plain data. Distributor NEVER launches
  /// URLs or renders UI; callers decide what to do.
  final String downloadUrl;
  final String currentVersion;

  /// True when in-app download + apply is supported on this platform/install;
  /// false on unsupported platforms (iOS, Android, Web) or store/distro installs.
  final bool inAppInstallSupported;

  /// True when native download will attempt a matching `.distdelta` patch first
  /// (falling back automatically to the full `.distpkg` on any failure).
  final bool usingDelta;

  /// Alias for [available] matching checklist naming (`has_update`).
  bool get hasUpdate => available;
}

/// Real lifecycle stage emitted by Distributor Core during download/staging.
enum DownloadStage {
  downloading,
  verifying,
  applyingDelta,
  fallingBackToFull,
  extracting,
  completed,
  paused,
}

/// Typed download and staging progress snapshot emitted directly by Distributor
/// Core (C++). Applications should render/format these values directly without
/// recomputing speed, ETA, or guessing stages in Dart/Flutter.
final class DownloadProgress {
  const DownloadProgress({
    required this.receivedBytes,
    required this.totalBytes,
    this.resumedBytes = 0,
    this.bytesPerSecond = 0.0,
    this.elapsed = Duration.zero,
    this.remainingSeconds,
    this.stage = DownloadStage.downloading,
    this.usingDelta = false,
  });

  /// Current bytes of the active package/stage.
  final int receivedBytes;

  /// Total bytes if known, or `0` when Content-Length is unknown.
  final int totalBytes;

  /// Bytes already present on disk before resuming an HTTP download.
  final int resumedBytes;

  /// Smoothed active download rate in bytes/second (excludes [resumedBytes]).
  /// `0.0` when unavailable, stalled, or outside [DownloadStage.downloading].
  final double bytesPerSecond;

  /// Monotonic elapsed duration since the update operation began.
  final Duration elapsed;

  /// Estimated remaining time in seconds during [DownloadStage.downloading], or
  /// `null` when unavailable (unknown total, insufficient samples, zero speed,
  /// or non-downloading stage).
  final double? remainingSeconds;

  /// Current lifecycle stage reported by Distributor Core.
  final DownloadStage stage;

  /// `true` while using a `.distdelta` patch; `false` when using a full
  /// `.distpkg` (including after falling back from a failed delta).
  final bool usingDelta;

  /// Backwards-compatible aliases for [receivedBytes] and [totalBytes].
  int get received => receivedBytes;
  int get total => totalBytes;

  /// `true` when the active download is paused in Distributor Core.
  bool get isPaused => stage == DownloadStage.paused;

  /// `true` when [totalBytes] is unknown (`0`) and the operation has not yet
  /// reached [DownloadStage.completed].
  bool get isIndeterminate =>
      totalBytes == 0 && stage != DownloadStage.completed;

  double get fraction => stage == DownloadStage.completed
      ? 1.0
      : (totalBytes > 0 ? (receivedBytes / totalBytes).clamp(0.0, 1.0) : 0.0);

  int get percent => (fraction * 100).round();
}

/// Specific blocking issue reported by Distributor Core's preflight check.
enum PreflightIssue {
  unsupportedInstall,
  insufficientDiskSpace,
  stagingNotWritable,
  installNotWritable,
  readOnlyFilesystem,
  updateInProgress,
  incompatibleArch,
  alreadyInstalled,
}

/// Structured pre-download preflight report produced by Distributor Core
/// (disk space, write permissions, read-only mount, elevation, and lock state).
final class PreflightResult {
  const PreflightResult({
    required this.ok,
    required this.diskSpaceOk,
    required this.writable,
    this.stagingWritable = false,
    this.installWritable = false,
    this.requiresElevation = false,
    this.readOnlyFilesystem = false,
    this.updateInProgress = false,
    this.requiredBytes = 0,
    this.availableBytes = 0,
    this.shortfallBytes = 0,
    this.stagingAvailableBytes = 0,
    this.installAvailableBytes = 0,
    this.stagingPath = '',
    this.installPath = '',
    this.issues = const <PreflightIssue>{},
    this.message = '',
  });

  /// `true` when all blocking preflight checks passed and download can proceed.
  final bool ok;

  /// `true` when [availableBytes] >= [requiredBytes] on staging & target volumes.
  final bool diskSpaceOk;

  /// `true` when staging is directly writable and install target is directly
  /// writable or supports OS elevation ([requiresElevation]).
  final bool writable;

  /// `true` when staging/cache/state directories are directly writable.
  final bool stagingWritable;

  /// `true` when the installation target directory is directly writable.
  final bool installWritable;

  /// `true` when OS elevation (`osascript` on macOS `/Applications` or `pkexec`
  /// on Linux `/opt`) will be prompted on apply. Informational (does not block).
  final bool requiresElevation;

  /// `true` when the staging or installation volume is mounted read-only.
  final bool readOnlyFilesystem;

  /// `true` when another process currently holds the update lock.
  final bool updateInProgress;

  /// Estimated minimum free bytes required on the limiting volume.
  final int requiredBytes;

  /// Free bytes available to the current user on the limiting volume.
  final int availableBytes;

  /// Additional bytes needed (`max(0, requiredBytes - availableBytes)`).
  final int shortfallBytes;

  /// Free bytes available on the staging/cache volume.
  final int stagingAvailableBytes;

  /// Free bytes available on the installation target volume.
  final int installAvailableBytes;

  final String stagingPath;
  final String installPath;

  /// Set of blocking [PreflightIssue] flags (empty when [ok] is `true`).
  final Set<PreflightIssue> issues;

  /// Human-readable diagnostic summary from Distributor Core.
  final String message;

  bool get hasInsufficientDiskSpace =>
      issues.contains(PreflightIssue.insufficientDiskSpace);

  bool get hasPermissionIssue =>
      issues.contains(PreflightIssue.stagingNotWritable) ||
      issues.contains(PreflightIssue.installNotWritable) ||
      issues.contains(PreflightIssue.readOnlyFilesystem);
}

/// Structured lifecycle & diagnostic event types emitted by Distributor Core.
enum DistributorEventType {
  checkStarted,
  checkCompleted,
  checkFailed,
  preflightCompleted,
  preflightFailed,
  downloadStarted,
  downloadRetry,
  downloadCompleted,
  downloadFailed,
  downloadCancelled,
  verifyStarted,
  verifyFailed,
  deltaFallback,
  stageStarted,
  stageCompleted,
  applyStarted,
  applyFailed,
  healthyMarked,
  rollbackTriggered,
  rootRotated,
  downloadPaused,
  downloadResumed,
}

/// Immutable structured update lifecycle event emitted by Distributor Core for
/// application observability, analytics (Firebase/Sentry), and UI diagnostics.
final class DistributorEvent {
  const DistributorEvent({
    required this.type,
    required this.typeName,
    this.errorCode = 0,
    this.errorName = 'ok',
    this.usingDelta = false,
    this.attempt = 0,
    required this.timestamp,
    this.nativeError = 0,
    this.duration = Duration.zero,
    this.bytes = 0,
    this.totalBytes = 0,
    this.version = '',
    this.fromVersion = '',
    this.message = '',
  });

  final DistributorEventType type;

  /// Canonical snake_case name from Core (e.g. `delta_fallback`, `download_retry`).
  final String typeName;

  /// Distributor status code (`0` = ok, `4` = permission_denied, `5` = disk_full,
  /// `8` = cancelled, `9` = network, `10` = http_status, `15` = hash_mismatch, etc.).
  final int errorCode;

  /// Canonical error status name from Core (e.g. `ok`, `disk_full`, `hash_mismatch`).
  final String errorName;

  final bool usingDelta;

  /// 1-based attempt index for [DistributorEventType.downloadRetry], `0` otherwise.
  final int attempt;

  /// UTC timestamp when the event was recorded in Core.
  final DateTime timestamp;

  /// Native OS errno / GetLastError or HTTP status code (e.g. `503`), `0` if none.
  final int nativeError;

  final Duration duration;
  final int bytes;
  final int totalBytes;
  final String version;
  final String fromVersion;
  final String message;

  bool get isError => errorCode != 0;

  /// Returns a flat map of primitive values (`String`/`int`) ready for analytics
  /// SDKs such as Firebase Analytics or Sentry breadcrumbs.
  Map<String, Object> toAnalyticsMap() => <String, Object>{
        'event': typeName,
        'error_code': errorCode,
        'error_name': errorName,
        'native_error': nativeError,
        'using_delta': usingDelta ? 1 : 0,
        'attempt': attempt,
        'duration_ms': duration.inMilliseconds,
        'bytes': bytes,
        'total_bytes': totalBytes,
        if (version.isNotEmpty) 'version': version,
        if (fromVersion.isNotEmpty) 'from_version': fromVersion,
        if (message.isNotEmpty) 'message': message,
      };

  @override
  String toString() =>
      'DistributorEvent($typeName, error=$errorName/$errorCode, '
      'native=$nativeError, v=$version, delta=$usingDelta'
      '${message.isNotEmpty ? ', msg=$message' : ''})';
}

final class DistributorClientOptions {
  const DistributorClientOptions({
    this.installRoot,
    this.sourceUrl,
    this.channel,
    this.allowInsecureHttp = false,
    this.logLevel = DistributorLogLevel.info,
    this.onLog,
    this.onEvent,
    this.appId,
    this.currentVersion,
    this.trustedRootMetadata,
    this.trustedPublicKeyB64,
    this.requireOsSignature = false,
    this.platform,
    this.arch,
    this.authToken,
    this.headers = const {},
    this.autoUpdate = false,
  });

  final String? installRoot;
  final String? sourceUrl;
  final String? channel;
  final bool allowInsecureHttp;
  final DistributorLogLevel logLevel;
  final void Function(DistributorLogEntry entry)? onLog;
  final void Function(DistributorEvent event)? onEvent;
  final String? appId;
  final String? currentVersion;
  final String? trustedRootMetadata;
  final String? trustedPublicKeyB64;
  final bool requireOsSignature;
  final String? platform;
  final String? arch;
  final String? authToken;
  final Map<String, String> headers;
  final bool autoUpdate;
}

/// Per-check parameters passed directly by the application (no forced manifest
/// path or auto-update side effects).
final class DistributorCheckOptions {
  const DistributorCheckOptions({
    this.feedUrl,
    this.currentVersion,
    this.channel,
    this.platform,
    this.arch,
    this.authToken,
    this.headers = const {},
    this.autoUpdate = false,
    this.allowInsecureHttp,
  });

  final String? feedUrl;
  final String? currentVersion;
  final String? channel;
  final String? platform;
  final String? arch;
  final String? authToken;
  final Map<String, String> headers;
  final bool autoUpdate;
  final bool? allowInsecureHttp;
}

/// Typed release parameters obtained by the calling application from its own
/// backend API (no Distributor JSON format required).
final class DistributorRemoteRelease {
  const DistributorRemoteRelease({
    required this.version,
    this.downloadUrl = '',
    this.sha256 = '',
    this.signature = '',
    this.keyId = '',
    this.downloadSize = 0,
    this.notes = '',
    this.notesUrl = '',
    this.mandatory = false,
    this.minAppVersion = '',
    this.minOsVersion = '',
    this.currentVersion,
    this.platform,
    this.arch,
    this.inAppInstallSupported,
    this.authToken,
    this.headers = const {},
    this.deltaUrl = '',
    this.deltaSha256 = '',
    this.deltaSize = 0,
    this.deltaFromVersion = '',
  });

  final String version;
  final String downloadUrl;
  final String sha256;
  final String signature;
  final String keyId;
  final int downloadSize;
  final String notes;
  final String notesUrl;
  final bool mandatory;
  final String minAppVersion;
  final String minOsVersion;
  final String? currentVersion;
  final String? platform;
  final String? arch;
  final bool? inAppInstallSupported;
  final String? authToken;
  final Map<String, String> headers;

  /// Optional `.distdelta` patch URL. Native download tries this patch first
  /// (verifying [deltaSha256] and embedded Ed25519 signature) and automatically
  /// falls back to the full [downloadUrl] `.distpkg` on any error.
  final String deltaUrl;

  /// 64-character lowercase hex SHA-256 of [deltaUrl].
  final String deltaSha256;

  /// Optional byte size of [deltaUrl] (0 if unknown).
  final int deltaSize;

  /// Optional source version this delta patches from (empty: current version).
  final String deltaFromVersion;
}

/// Pure-Dart SemVer 2.0 comparison shared across desktop, mobile and web.
int compareSemVer(String a, String b) {
  (List<int>, List<String>) parse(String raw) {
    final cleaned = raw.trim().startsWith('v') ? raw.trim().substring(1) : raw.trim();
    final noBuild = cleaned.split('+').first;
    final dashIdx = noBuild.indexOf('-');
    final coreStr = dashIdx >= 0 ? noBuild.substring(0, dashIdx) : noBuild;
    final preStr = dashIdx >= 0 ? noBuild.substring(dashIdx + 1) : '';
    final core = coreStr.split('.').map((p) => int.tryParse(p) ?? 0).toList();
    while (core.length < 3) {
      core.add(0);
    }
    final pre = preStr.isEmpty ? const <String>[] : preStr.split('.');
    return (core, pre);
  }

  final (ca, pa) = parse(a);
  final (cb, pb) = parse(b);
  for (var i = 0; i < 3; ++i) {
    if (ca[i] != cb[i]) return ca[i].compareTo(cb[i]);
  }
  if (pa.isEmpty && pb.isEmpty) return 0;
  if (pa.isEmpty) return 1; // release > prerelease
  if (pb.isEmpty) return -1;
  final len = pa.length < pb.length ? pa.length : pb.length;
  for (var i = 0; i < len; ++i) {
    final ia = int.tryParse(pa[i]);
    final ib = int.tryParse(pb[i]);
    if (ia != null && ib != null) {
      if (ia != ib) return ia.compareTo(ib);
    } else if (ia != null) {
      return -1;
    } else if (ib != null) {
      return 1;
    } else {
      final cmp = pa[i].compareTo(pb[i]);
      if (cmp != 0) return cmp;
    }
  }
  return pa.length.compareTo(pb.length);
}
