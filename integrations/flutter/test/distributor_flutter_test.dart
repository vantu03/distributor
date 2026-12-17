// SPDX-License-Identifier: MIT
import 'dart:convert';

import 'package:distributor_flutter/distributor_flutter.dart';
import 'package:flutter/foundation.dart';
import 'package:flutter_test/flutter_test.dart';

void main() {
  test('Prebuilt Native Assets loads libdistributor v1.0.5 with matching ABI and capabilities', () {
    expect(isDesktopNativeSupported, isTrue);
    expect(abiVersion, equals(1));
    expect(libraryVersion, equals('1.0.5'));
    expect(capabilities.https, isTrue);
    expect(capabilities.selfUpdate, isTrue);
    expect(capabilities.rollback, isTrue);
    expect(capabilities.delta, isTrue);

    final paths = DistributorClient.getUserPathsForApp('com.example.fluttertest');
    expect(paths.dataDir, isNotEmpty);
    expect(paths.configDir, isNotEmpty);
    expect(paths.cacheDir, isNotEmpty);
  });

  test('Native check-only client evaluates typed remote release without auto-installing', () {
    final client = DistributorClient.open(
      const DistributorClientOptions(
        appId: 'com.example.fluttertest',
        currentVersion: '1.0.0',
        platform: 'ios',
      ),
    );
    try {
      final update = client.evaluateUpdate(
        const DistributorRemoteRelease(
          version: '1.2.0',
          downloadUrl: 'https://apps.apple.com/app/id999999',
          notes: 'iOS release via native check-only mode',
        ),
      );
      expect(update.hasUpdate, isTrue);
      expect(update.version, equals('1.2.0'));
      expect(update.inAppInstallSupported, isFalse);
      expect(update.usingDelta, isFalse);
      expect(update.downloadUrl, equals('https://apps.apple.com/app/id999999'));
    } finally {
      client.dispose();
    }
  });

  test('DesktopUpdateController exposes evaluateUpdate, usingDelta, cliName/cliBinDir, and downloadUpdate(release)',
      () async {
    final client = DistributorClient.open(
      const DistributorClientOptions(
        appId: 'com.example.fluttertest',
        currentVersion: '1.0.0',
        platform: 'ios',
      ),
    );
    final controller = DesktopUpdateController(client);
    try {
      expect(controller.cliName, isEmpty);
      expect(controller.cliBinDir, isEmpty);
      expect(controller.usingDelta, isFalse);

      const remote = DistributorRemoteRelease(
        version: '1.3.0',
        downloadUrl: 'https://cdn.example.com/app-1.3.0.distpkg',
        sha256: '0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef',
        downloadSize: 2048,
        deltaUrl: 'https://cdn.example.com/app-1.0.0-to-1.3.0.distdelta',
        deltaSha256: 'fedcba9876543210fedcba9876543210fedcba9876543210fedcba9876543210',
        deltaSize: 512,
        deltaFromVersion: '1.0.0',
        notes: 'API release',
      );
      final info = controller.evaluateUpdate(remote);
      expect(info, isNotNull);
      expect(info!.hasUpdate, isTrue);
      expect(info.version, equals('1.3.0'));
      expect(controller.phase, equals(UpdatePhase.available));
      // Check-only iOS platform cannot apply in-app, so downloadUpdate(remote) fails cleanly with unsupported.
      final downloaded = await controller.downloadUpdate(remote);
      expect(downloaded, isFalse);
      expect(controller.phase, equals(UpdatePhase.error));
      expect(controller.lastError?.isUnsupported, isTrue);
    } finally {
      controller.dispose();
    }
  });

  test('Opening a missing installation throws structured DistributorException', () {
    expect(
      () => DistributorClient.open(
        const DistributorClientOptions(installRoot: '/nonexistent/distributor/root'),
      ),
      throwsA(
        isA<DistributorException>()
            .having((e) => e.isNotInstalled, 'isNotInstalled', isTrue)
            .having((e) => e.statusName, 'statusName', 'not_installed'),
      ),
    );
  });

  test('UnifiedDistributor resolves store-managed and mobile providers cleanly', () async {
    const distributor = UnifiedDistributor(
      currentVersion: '1.0.0',
      desktop: StoreManagedProvider(
        channelType: DistributionChannelType.macAppStore,
      ),
      android: GooglePlayProvider(packageName: 'com.example.app'),
    );

    // Default flutter_test platform is Android -> GooglePlayProvider (unsupportedPlatform).
    final androidRes = await distributor.checkForUpdates();
    expect(androidRes, isNotNull);
    expect(androidRes!.canApplyInApp, isFalse);
    expect(androidRes.inAppInstallSupported, isFalse);
    expect(androidRes.autoUpdateEnabled, isFalse);
    expect(androidRes.installSupport, equals(InstallSupportStatus.unsupportedPlatform));
    expect(androidRes.currentVersion, equals('1.0.0'));

    // Desktop macOS -> StoreManagedProvider (externallyManaged).
    debugDefaultTargetPlatformOverride = TargetPlatform.macOS;
    try {
      final desktopRes = await distributor.checkForUpdates();
      expect(desktopRes, isNotNull);
      expect(desktopRes!.inAppInstallSupported, isFalse);
      expect(desktopRes.installSupport, equals(InstallSupportStatus.externallyManaged));
    } finally {
      debugDefaultTargetPlatformOverride = null;
    }
  });

  test('GooglePlayProvider exposes canonical store URI without auto-navigating', () {
    const gp = GooglePlayProvider(packageName: 'com.example.demo');
    expect(
      gp.storeUri.toString(),
      equals('https://play.google.com/store/apps/details?id=com.example.demo'),
    );
  });

  test('ManifestUpdateProvider detects version changes on iOS/Android with inAppInstallSupported=false',
      () async {
    String? seenAuth;
    final manifestJson = jsonEncode({
      'format_version': 1,
      'app_id': 'com.example.minicut',
      'version': '2.1.0',
      'notes': 'New codec support',
      'mandatory': false,
      'platforms': {
        'ios': {
          'download_url': 'https://apps.apple.com/app/id123456',
          'sha256': '',
          'size': 0,
          'in_app_install': false,
        },
        'android': {
          'download_url': 'https://play.google.com/store/apps/details?id=com.example.minicut',
          'sha256': '',
          'size': 0,
          'in_app_install': false,
        },
      },
    });

    final iosProvider = ManifestUpdateProvider(
      feedUrl: Uri.parse('https://updates.example.com/manifest.json'),
      platformKey: 'ios',
      authToken: 'tok-123',
      channelType: DistributionChannelType.appStore,
      fetcher: (uri, {headers = const {}}) async {
        seenAuth = headers['Authorization'];
        return manifestJson;
      },
    );

    final res = await iosProvider.check('2.0.0');
    expect(seenAuth, equals('Bearer tok-123'));
    expect(res.hasUpdate, isTrue);
    expect(res.latestVersion, equals('2.1.0'));
    expect(res.inAppInstallSupported, isFalse);
    expect(res.installSupport, equals(InstallSupportStatus.unsupportedPlatform));
    expect(res.downloadUrl.toString(), equals('https://apps.apple.com/app/id123456'));
    expect(res.autoUpdateEnabled, isFalse);

    final upToDate = await iosProvider.check('2.1.0');
    expect(upToDate.hasUpdate, isFalse);
  });

  test('CustomApiUpdateProvider accepts typed params from app backend (no Distributor JSON)',
      () async {
    final provider = CustomApiUpdateProvider(
      channelType: DistributionChannelType.custom,
      inAppInstallSupported: false,
      installSupport: InstallSupportStatus.unsupportedPlatform,
      fetchRelease: (currentVersion) async => const DistributorRemoteRelease(
        version: '1.5.0',
        downloadUrl: 'https://my-api.example.com/download/android',
        notes: 'Fetched from custom app API',
      ),
    );

    final res = await provider.check('1.4.2');
    expect(res.hasUpdate, isTrue);
    expect(res.latestVersion, equals('1.5.0'));
    expect(res.inAppInstallSupported, isFalse);
    expect(res.downloadUrl.toString(), equals('https://my-api.example.com/download/android'));
    expect(res.releaseNotes, equals('Fetched from custom app API'));
  });

  test('ManifestUpdateProvider resolves macos-arm64 when present and falls back to macos-universal', () async {
    final universalOnlyJson = jsonEncode({
      'format_version': 1,
      'app_id': 'com.example.macapp',
      'version': '2.0.0',
      'platforms': {
        'macos-universal': {
          'download_url': 'packages/app-2.0.0-macos-universal.distpkg',
          'sha256': '',
          'size': 2048,
          'in_app_install': true,
        },
      },
    });
    final allThreeJson = jsonEncode({
      'format_version': 1,
      'app_id': 'com.example.macapp',
      'version': '2.0.0',
      'platforms': {
        'macos-arm64': {
          'download_url': 'packages/app-2.0.0-macos-arm64.distpkg',
          'sha256': '',
          'size': 1024,
          'in_app_install': true,
        },
        'macos-universal': {
          'download_url': 'packages/app-2.0.0-macos-universal.distpkg',
          'sha256': '',
          'size': 2048,
          'in_app_install': true,
        },
      },
    });

    final fallbackProvider = ManifestUpdateProvider(
      feedUrl: Uri.parse('https://updates.example.com/manifest.json'),
      platformKey: 'macos',
      arch: 'arm64',
      fetcher: (uri, {headers = const {}}) async => universalOnlyJson,
    );
    final fallbackRes = await fallbackProvider.check('1.0.0');
    expect(fallbackRes.hasUpdate, isTrue);
    expect(
      fallbackRes.downloadUrl.toString(),
      equals('https://updates.example.com/packages/app-2.0.0-macos-universal.distpkg'),
    );
    expect(fallbackRes.downloadSize, equals(2048));

    final nativeProvider = ManifestUpdateProvider(
      feedUrl: Uri.parse('https://updates.example.com/manifest.json'),
      platformKey: 'macos',
      arch: 'arm64',
      fetcher: (uri, {headers = const {}}) async => allThreeJson,
    );
    final nativeRes = await nativeProvider.check('1.0.0');
    expect(nativeRes.hasUpdate, isTrue);
    expect(
      nativeRes.downloadUrl.toString(),
      equals('https://updates.example.com/packages/app-2.0.0-macos-arm64.distpkg'),
    );
    expect(nativeRes.downloadSize, equals(1024));
  });

  test('compareSemVer orders prereleases and numeric versions properly', () {
    expect(compareSemVer('1.2.0', '1.1.9'), greaterThan(0));
    expect(compareSemVer('1.2.0-beta.2', '1.2.0-beta.10'), lessThan(0));
    expect(compareSemVer('1.2.0', '1.2.0-rc.1'), greaterThan(0));
    expect(compareSemVer('1.2.0+build.1', '1.2.0'), equals(0));
  });
}
