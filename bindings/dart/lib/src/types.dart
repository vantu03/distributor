// SPDX-License-Identifier: MIT
// Pure Dart data types shared across IO and Web/stub implementations.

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
  bool get isNotInstalled => statusCode == 22;
  bool get isSecurityError =>
      statusCode >= 15 && statusCode <= 19;

  @override
  String toString() => 'DistributorException($statusName/$statusCode): $message';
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
}

final class DistributorUpdateInfo {
  const DistributorUpdateInfo({
    required this.available,
    required this.mandatory,
    required this.version,
    required this.notes,
    required this.notesUrl,
    required this.downloadSize,
  });

  final bool available;
  final bool mandatory;
  final String version;
  final String notes;
  final String notesUrl;
  final int downloadSize;
}

final class DownloadProgress {
  const DownloadProgress({required this.received, required this.total});

  final int received;
  final int total;

  double get fraction => total > 0 ? (received / total).clamp(0.0, 1.0) : 0.0;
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
  });

  final String? installRoot;
  final String? sourceUrl;
  final String? channel;
  final bool allowInsecureHttp;
  final DistributorLogLevel logLevel;
  final void Function(DistributorLogEntry entry)? onLog;
}
