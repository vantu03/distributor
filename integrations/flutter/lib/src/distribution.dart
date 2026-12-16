// SPDX-License-Identifier: MIT
// Unified, 100% headless cross-platform distribution abstraction.
//
// Core guarantees:
//  - Zero UI and zero automatic navigation/redirects: Distributor never opens
//    a browser, app store, or download URL on its own.
//  - Auto-update is OFF by default (`autoUpdateEnabled: false`).
//  - On unsupported / non-installer platforms (iOS, Android, Web, Mac App Store,
//    Microsoft Store, deb/rpm), version checks still report `hasUpdate` and
//    `latestVersion` with `inAppInstallSupported: false` so the calling
//    application decides whether to keep running or direct the user externally.
import 'dart:convert';

import 'native_client.dart';
import 'package:flutter/foundation.dart';

import 'http_get.dart';

typedef HttpTextFetcher = Future<String> Function(
  Uri uri, {
  Map<String, String> headers,
});

enum DistributionChannelType {
  desktopDirect,
  appStore,
  googlePlay,
  macAppStore,
  microsoftStore,
  web,
  custom,
}

enum InstallSupportStatus {
  /// Direct native in-app download + apply + rollback is supported.
  supported,

  /// Platform has no Distributor in-app installer (e.g. iOS, Android, Web).
  unsupportedPlatform,

  /// Installed via an OS store or package manager (deb, rpm, App Store, Store).
  externallyManaged,

  /// Running in check-only mode without an active Distributor installation.
  checkOnly,
}

final class DistributionCheckResult {
  const DistributionCheckResult({
    required this.channel,
    required this.currentVersion,
    required this.updateAvailable,
    required this.canApplyInApp,
    this.installSupport = InstallSupportStatus.checkOnly,
    this.latestVersion,
    this.releaseNotes,
    this.storeUri,
    this.mandatory = false,
    this.downloadSize,
    this.autoUpdateEnabled = false,
    this.usingDelta = false,
  });

  final DistributionChannelType channel;
  final String currentVersion;
  final bool updateAvailable;
  final bool canApplyInApp;
  final InstallSupportStatus installSupport;
  final String? latestVersion;
  final String? releaseNotes;

  /// Plain URL data (package download URL or external store URL). Distributor
  /// NEVER opens this URI automatically — the calling application decides.
  final Uri? storeUri;
  final bool mandatory;
  final int? downloadSize;
  final bool autoUpdateEnabled;
  final bool usingDelta;

  /// Alias matching `has_update` naming for UI decision-making.
  bool get hasUpdate => updateAvailable;

  /// Alias matching `in_app_install_supported`.
  bool get inAppInstallSupported => canApplyInApp;

  /// Alias for [storeUri] when representing a download or external link.
  Uri? get downloadUrl => storeUri;
}

abstract interface class DistributionProvider {
  DistributionChannelType get channelType;
  Future<DistributionCheckResult> check(String currentVersion);
}

/// Desktop direct-distribution provider backed by Distributor's native C ABI.
final class NativeDesktopProvider implements DistributionProvider {
  NativeDesktopProvider(this.client, {this.checkOptions});

  final DistributorClient client;
  final DistributorCheckOptions? checkOptions;

  @override
  DistributionChannelType get channelType => DistributionChannelType.desktopDirect;

  @override
  Future<DistributionCheckResult> check(String currentVersion) async {
    final info = client.getInstallInfo();
    final update = await client.checkForUpdates(checkOptions);
    final support = update.inAppInstallSupported
        ? InstallSupportStatus.supported
        : (info.installKind == 'check_only'
            ? InstallSupportStatus.checkOnly
            : InstallSupportStatus.externallyManaged);
    return DistributionCheckResult(
      channel: channelType,
      currentVersion: info.version.isNotEmpty ? info.version : currentVersion,
      updateAvailable: update.available,
      canApplyInApp: update.inAppInstallSupported,
      installSupport: support,
      latestVersion: update.available ? update.version : null,
      releaseNotes: update.notes.isEmpty ? null : update.notes,
      storeUri: update.downloadUrl.isNotEmpty ? Uri.tryParse(update.downloadUrl) : null,
      mandatory: update.mandatory,
      downloadSize: update.available ? update.downloadSize : null,
      autoUpdateEnabled: info.autoUpdate,
      usingDelta: update.usingDelta,
    );
  }

  /// Evaluates typed release parameters fetched by the app's own backend API
  /// (no Distributor JSON format required).
  DistributionCheckResult evaluateRemote(DistributorRemoteRelease release) {
    final info = client.getInstallInfo();
    final update = client.evaluateUpdate(release);
    final support = update.inAppInstallSupported
        ? InstallSupportStatus.supported
        : (info.installKind == 'check_only'
            ? InstallSupportStatus.checkOnly
            : InstallSupportStatus.externallyManaged);
    return DistributionCheckResult(
      channel: channelType,
      currentVersion: update.currentVersion.isNotEmpty ? update.currentVersion : info.version,
      updateAvailable: update.available,
      canApplyInApp: update.inAppInstallSupported,
      installSupport: support,
      latestVersion: update.available ? update.version : null,
      releaseNotes: update.notes.isEmpty ? null : update.notes,
      storeUri: update.downloadUrl.isNotEmpty ? Uri.tryParse(update.downloadUrl) : null,
      mandatory: update.mandatory,
      downloadSize: update.available ? update.downloadSize : null,
      autoUpdateEnabled: info.autoUpdate,
      usingDelta: update.usingDelta,
    );
  }
}

/// Pure-Dart provider for apps that call their OWN backend API and pass typed
/// [DistributorRemoteRelease] parameters directly (zero Distributor JSON schema
/// required). Works on iOS, Android, Web, and Desktop; never opens any link.
final class CustomApiUpdateProvider implements DistributionProvider {
  const CustomApiUpdateProvider({
    required this.fetchRelease,
    this.channelType = DistributionChannelType.custom,
    this.inAppInstallSupported = false,
    this.installSupport = InstallSupportStatus.unsupportedPlatform,
    this.autoUpdateEnabled = false,
  });

  final Future<DistributorRemoteRelease?> Function(String currentVersion) fetchRelease;
  @override
  final DistributionChannelType channelType;
  final bool inAppInstallSupported;
  final InstallSupportStatus installSupport;
  final bool autoUpdateEnabled;

  @override
  Future<DistributionCheckResult> check(String currentVersion) async {
    final remote = await fetchRelease(currentVersion);
    if (remote == null) {
      return DistributionCheckResult(
        channel: channelType,
        currentVersion: currentVersion,
        updateAvailable: false,
        canApplyInApp: false,
        installSupport: installSupport,
        autoUpdateEnabled: autoUpdateEnabled,
      );
    }
    final hasNewer = compareSemVer(remote.version, currentVersion) > 0;
    final canInstall = hasNewer && (remote.inAppInstallSupported ?? inAppInstallSupported);
    return DistributionCheckResult(
      channel: channelType,
      currentVersion: currentVersion,
      updateAvailable: hasNewer,
      canApplyInApp: canInstall,
      installSupport: canInstall ? InstallSupportStatus.supported : installSupport,
      latestVersion: hasNewer ? remote.version : null,
      releaseNotes: remote.notes.isEmpty ? null : remote.notes,
      storeUri: remote.downloadUrl.isNotEmpty ? Uri.tryParse(remote.downloadUrl) : null,
      mandatory: hasNewer && remote.mandatory,
      downloadSize: hasNewer && remote.downloadSize > 0 ? remote.downloadSize : null,
      autoUpdateEnabled: autoUpdateEnabled,
    );
  }
}

/// Platform-agnostic `manifest.json` version checker (works on iOS, Android,
/// Web, and Desktop without bundling native binaries). Always reports
/// `inAppInstallSupported: false` on non-installer platforms and NEVER opens
/// URLs or renders UI.
final class ManifestUpdateProvider implements DistributionProvider {
  const ManifestUpdateProvider({
    required this.feedUrl,
    required this.platformKey,
    this.arch,
    this.authToken,
    this.headers = const {},
    this.channelType = DistributionChannelType.custom,
    this.installSupport = InstallSupportStatus.unsupportedPlatform,
    this.fetcher,
  });

  final Uri feedUrl;
  final String platformKey; // e.g. 'ios', 'android', 'web', 'linux-x64'
  final String? arch;
  final String? authToken;
  final Map<String, String> headers;
  @override
  final DistributionChannelType channelType;
  final InstallSupportStatus installSupport;
  final HttpTextFetcher? fetcher;

  @override
  Future<DistributionCheckResult> check(String currentVersion) async {
    final reqHeaders = <String, String>{...headers};
    if (authToken != null &&
        authToken!.isNotEmpty &&
        !reqHeaders.keys.any((k) => k.toLowerCase() == 'authorization')) {
      reqHeaders['Authorization'] = 'Bearer $authToken';
    }
    final get = fetcher ??
        (Uri uri, {Map<String, String> headers = const {}}) =>
            httpGetText(uri, headers: headers);
    final body = await get(feedUrl, headers: reqHeaders);
    final decoded = jsonDecode(body) as Map<String, Object?>;
    final latest = decoded['version'] as String?;
    final notes = decoded['notes'] as String?;
    final mandatory = decoded['mandatory'] as bool? ?? false;
    final platforms = decoded['platforms'] as Map<String, Object?>? ?? const {};

    final fullKey = (arch != null && arch!.isNotEmpty) ? '$platformKey-$arch' : platformKey;
    final isMacos = platformKey == 'macos' || platformKey.startsWith('macos-');
    final rawPlat = (platforms[fullKey] ??
            (isMacos && fullKey != 'macos-universal' ? platforms['macos-universal'] : null) ??
            platforms[platformKey] ??
            (isMacos ? platforms['macos'] : null))
        as Map<String, Object?>?;
    final rawUrl = rawPlat?['download_url'] as String?;
    final size = (rawPlat?['size'] as num?)?.toInt();
    final resolvedUrl = (rawUrl != null && rawUrl.isNotEmpty)
        ? feedUrl.resolve(rawUrl)
        : null;

    final hasNewer = latest != null && compareSemVer(latest, currentVersion) > 0;
    return DistributionCheckResult(
      channel: channelType,
      currentVersion: currentVersion,
      updateAvailable: hasNewer,
      canApplyInApp: false, // ManifestUpdateProvider is strictly check-only
      installSupport: installSupport,
      latestVersion: hasNewer ? latest : null,
      releaseNotes: notes,
      storeUri: resolvedUrl,
      mandatory: hasNewer && mandatory,
      downloadSize: hasNewer && size != null && size > 0 ? size : null,
      autoUpdateEnabled: false,
    );
  }
}

/// Store-managed provider (Mac App Store, Microsoft Store, Linux deb/rpm):
/// respects store policy and never attempts in-app binary replacement or
/// automatic store redirection.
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
        installSupport: InstallSupportStatus.externallyManaged,
        storeUri: storeUri,
        autoUpdateEnabled: false,
      );
}

/// iOS Apple App Store lookup provider (pure Dart, zero native mobile SDK).
/// Reports `hasUpdate` and `storeUri` as plain data only; NEVER launches URLs.
final class AppStoreProvider implements DistributionProvider {
  const AppStoreProvider({
    required this.bundleId,
    this.countryCode = 'us',
    this.fetcher,
  });

  final String bundleId;
  final String countryCode;
  final HttpTextFetcher? fetcher;

  @override
  DistributionChannelType get channelType => DistributionChannelType.appStore;

  @override
  Future<DistributionCheckResult> check(String currentVersion) async {
    if (kIsWeb && fetcher == null) {
      return DistributionCheckResult(
        channel: channelType,
        currentVersion: currentVersion,
        updateAvailable: false,
        canApplyInApp: false,
        installSupport: InstallSupportStatus.unsupportedPlatform,
      );
    }
    final uri = Uri.https('itunes.apple.com', '/lookup', {
      'bundleId': bundleId,
      'country': countryCode,
    });
    final get = fetcher ??
        (Uri u, {Map<String, String> headers = const {}}) =>
            httpGetText(u, headers: headers);
    final body = await get(uri);
    final decoded = jsonDecode(body) as Map<String, Object?>;
    final results = decoded['results'] as List<Object?>? ?? const [];
    if (results.isEmpty) {
      return DistributionCheckResult(
        channel: channelType,
        currentVersion: currentVersion,
        updateAvailable: false,
        canApplyInApp: false,
        installSupport: InstallSupportStatus.unsupportedPlatform,
      );
    }
    final first = results.first as Map<String, Object?>;
    final latest = first['version'] as String?;
    final notes = first['releaseNotes'] as String?;
    final trackView = first['trackViewUrl'] as String?;
    final available = latest != null && compareSemVer(latest, currentVersion) > 0;
    return DistributionCheckResult(
      channel: channelType,
      currentVersion: currentVersion,
      updateAvailable: available,
      canApplyInApp: false,
      installSupport: InstallSupportStatus.unsupportedPlatform,
      latestVersion: latest,
      releaseNotes: notes,
      storeUri: trackView != null ? Uri.tryParse(trackView) : null,
      autoUpdateEnabled: false,
    );
  }
}

/// Android Google Play metadata provider. Optionally pairs with [feedUrl] or
/// [fetchRelease] to detect version changes while reporting
/// `inAppInstallSupported: false` and never opening links automatically.
final class GooglePlayProvider implements DistributionProvider {
  const GooglePlayProvider({
    required this.packageName,
    this.feedUrl,
    this.fetcher,
  });

  final String packageName;
  final Uri? feedUrl;
  final HttpTextFetcher? fetcher;

  Uri get storeUri =>
      Uri.https('play.google.com', '/store/apps/details', {'id': packageName});

  @override
  DistributionChannelType get channelType => DistributionChannelType.googlePlay;

  @override
  Future<DistributionCheckResult> check(String currentVersion) async {
    if (feedUrl != null) {
      final res = await ManifestUpdateProvider(
        feedUrl: feedUrl!,
        platformKey: 'android',
        channelType: channelType,
        installSupport: InstallSupportStatus.unsupportedPlatform,
        fetcher: fetcher,
      ).check(currentVersion);
      return DistributionCheckResult(
        channel: channelType,
        currentVersion: res.currentVersion,
        updateAvailable: res.updateAvailable,
        canApplyInApp: false,
        installSupport: InstallSupportStatus.unsupportedPlatform,
        latestVersion: res.latestVersion,
        releaseNotes: res.releaseNotes,
        storeUri: res.storeUri ?? storeUri,
        mandatory: res.mandatory,
        downloadSize: res.downloadSize,
        autoUpdateEnabled: false,
      );
    }
    return DistributionCheckResult(
      channel: channelType,
      currentVersion: currentVersion,
      updateAvailable: false,
      canApplyInApp: false,
      installSupport: InstallSupportStatus.unsupportedPlatform,
      storeUri: storeUri,
      autoUpdateEnabled: false,
    );
  }
}

/// Coordinates provider selection across Desktop, Mobile and Web.
/// Never auto-checks, never auto-updates, never opens links or renders UI.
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
