// SPDX-License-Identifier: MIT
// Unified cross-platform distribution abstraction separating version discovery,
// update metadata, channel/store policy and execution.
import 'dart:convert';
import 'dart:io';

import 'package:distributor/distributor.dart';
import 'package:flutter/foundation.dart';

enum DistributionChannelType {
  desktopDirect,
  appStore,
  googlePlay,
  macAppStore,
  microsoftStore,
  web,
  custom,
}

final class DistributionCheckResult {
  const DistributionCheckResult({
    required this.channel,
    required this.currentVersion,
    required this.updateAvailable,
    required this.canApplyInApp,
    this.latestVersion,
    this.releaseNotes,
    this.storeUri,
    this.mandatory = false,
    this.downloadSize,
  });

  final DistributionChannelType channel;
  final String currentVersion;
  final bool updateAvailable;
  final bool canApplyInApp;
  final String? latestVersion;
  final String? releaseNotes;
  final Uri? storeUri;
  final bool mandatory;
  final int? downloadSize;
}

abstract interface class DistributionProvider {
  DistributionChannelType get channelType;
  Future<DistributionCheckResult> check(String currentVersion);
}

/// Desktop direct-distribution provider backed by Distributor's native C ABI.
final class NativeDesktopProvider implements DistributionProvider {
  NativeDesktopProvider(this.client);

  final DistributorClient client;

  @override
  DistributionChannelType get channelType => DistributionChannelType.desktopDirect;

  @override
  Future<DistributionCheckResult> check(String currentVersion) async {
    final info = client.getInstallInfo();
    final update = await client.checkForUpdates();
    return DistributionCheckResult(
      channel: channelType,
      currentVersion: info.version,
      updateAvailable: update.available,
      canApplyInApp: info.selfUpdateSupported,
      latestVersion: update.available ? update.version : null,
      releaseNotes: update.notes.isEmpty ? null : update.notes,
      mandatory: update.mandatory,
      downloadSize: update.available ? update.downloadSize : null,
    );
  }
}

/// Store-managed provider (Mac App Store, Microsoft Store, Linux deb/rpm):
/// respects store policy and never attempts in-app binary replacement.
final class StoreManagedProvider implements DistributionProvider {
  const StoreManagedProvider({
    required this.channelType,
    this.storeUri,
  });

  @override
  final DistributionChannelType channelType;
  final Uri? storeUri;

  @override
  Future<DistributionCheckResult> check(String currentVersion) async =>
      DistributionCheckResult(
        channel: channelType,
        currentVersion: currentVersion,
        updateAvailable: false,
        canApplyInApp: false,
        storeUri: storeUri,
      );
}

/// iOS Apple App Store lookup provider (pure Dart, zero native mobile SDK).
final class AppStoreProvider implements DistributionProvider {
  const AppStoreProvider({required this.bundleId, this.countryCode = 'us'});

  final String bundleId;
  final String countryCode;

  @override
  DistributionChannelType get channelType => DistributionChannelType.appStore;

  @override
  Future<DistributionCheckResult> check(String currentVersion) async {
    if (kIsWeb) {
      return DistributionCheckResult(
        channel: channelType,
        currentVersion: currentVersion,
        updateAvailable: false,
        canApplyInApp: false,
      );
    }
    final uri = Uri.https('itunes.apple.com', '/lookup', {
      'bundleId': bundleId,
      'country': countryCode,
    });
    final client = HttpClient();
    try {
      final req = await client.getUrl(uri);
      final res = await req.close();
      final body = await utf8.decodeStream(res);
      final decoded = jsonDecode(body) as Map<String, Object?>;
      final results = decoded['results'] as List<Object?>? ?? const [];
      if (results.isEmpty) {
        return DistributionCheckResult(
          channel: channelType,
          currentVersion: currentVersion,
          updateAvailable: false,
          canApplyInApp: false,
        );
      }
      final first = results.first as Map<String, Object?>;
      final latest = first['version'] as String?;
      final notes = first['releaseNotes'] as String?;
      final trackView = first['trackViewUrl'] as String?;
      final available =
          latest != null && _compareVersions(latest, currentVersion) > 0;
      return DistributionCheckResult(
        channel: channelType,
        currentVersion: currentVersion,
        updateAvailable: available,
        canApplyInApp: false,
        latestVersion: latest,
        releaseNotes: notes,
        storeUri: trackView != null ? Uri.tryParse(trackView) : null,
      );
    } finally {
      client.close();
    }
  }
}

/// Android Google Play / external store link provider.
final class GooglePlayProvider implements DistributionProvider {
  const GooglePlayProvider({required this.packageName});

  final String packageName;

  Uri get storeUri =>
      Uri.https('play.google.com', '/store/apps/details', {'id': packageName});

  @override
  DistributionChannelType get channelType => DistributionChannelType.googlePlay;

  @override
  Future<DistributionCheckResult> check(String currentVersion) async =>
      DistributionCheckResult(
        channel: channelType,
        currentVersion: currentVersion,
        updateAvailable: false,
        canApplyInApp: false,
        storeUri: storeUri,
      );
}

/// Coordinates provider selection across Desktop, Mobile and Web.
final class UnifiedDistributor {
  const UnifiedDistributor({
    required this.currentVersion,
    this.desktop,
    this.ios,
    this.android,
    this.web,
    this.fallback,
  });

  final String currentVersion;
  final DistributionProvider? desktop;
  final DistributionProvider? ios;
  final DistributionProvider? android;
  final DistributionProvider? web;
  final DistributionProvider? fallback;

  DistributionProvider? resolveProvider() {
    if (kIsWeb) return web ?? fallback;
    switch (defaultTargetPlatform) {
      case TargetPlatform.linux:
      case TargetPlatform.macOS:
      case TargetPlatform.windows:
        return desktop ?? fallback;
      case TargetPlatform.iOS:
        return ios ?? fallback;
      case TargetPlatform.android:
        return android ?? fallback;
      case TargetPlatform.fuchsia:
        return fallback;
    }
  }

  Future<DistributionCheckResult?> checkForUpdates() async {
    final provider = resolveProvider();
    if (provider == null) return null;
    return provider.check(currentVersion);
  }
}

int _compareVersions(String a, String b) {
  List<int> parse(String s) => s
      .split('-').first
      .split('+').first
      .split('.')
      .map((part) => int.tryParse(part) ?? 0)
      .toList();
  final pa = parse(a);
  final pb = parse(b);
  final len = pa.length > pb.length ? pa.length : pb.length;
  for (var i = 0; i < len; ++i) {
    final va = i < pa.length ? pa[i] : 0;
    final vb = i < pb.length ? pb[i] : 0;
    if (va != vb) return va.compareTo(vb);
  }
  return 0;
}
