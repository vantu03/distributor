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

  /// `true` when [totalBytes] is unknown (`0`) and the operation has not yet
  /// reached [DownloadStage.completed].
  bool get isIndeterminate =>
      totalBytes == 0 && stage != DownloadStage.completed;

  double get fraction => stage == DownloadStage.completed
      ? 1.0
      : (totalBytes > 0 ? (receivedBytes / totalBytes).clamp(0.0, 1.0) : 0.0);

  int get percent => (fraction * 100).round();
}

final class DistributorClientOptions {
  const DistributorClientOptions({
    this.installRoot,
    this.sourceUrl,
    this.channel,
    this.allowInsecureHttp = false,
    this.logLevel = DistributorLogLevel.info,
    this.onLog,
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
