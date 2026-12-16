// SPDX-License-Identifier: MIT
// Minimal headless example showing how an application queries distributor_flutter
// and keeps full control of its own UI and external navigation.
import 'package:distributor_flutter/distributor_flutter.dart';
import 'package:flutter/foundation.dart';

Future<void> main() async {
  // Pure-Dart / check-only custom API evaluation works on every platform
  // (Desktop, iOS, Android, Web) without requiring a Distributor installation.
  final provider = CustomApiUpdateProvider(
    channelType: DistributionChannelType.custom,
    fetchRelease: (currentVersion) async => const DistributorRemoteRelease(
      version: '2.0.0',
      downloadUrl: 'https://downloads.example.com/app-2.0.0',
      notes: 'Example release notes',
    ),
  );

  final result = await provider.check('1.0.0');

  debugPrint(
    'hasUpdate=${result.hasUpdate} '
    'latest=${result.latestVersion} '
    'canApplyInApp=${result.canApplyInApp} '
    'downloadUrl=${result.downloadUrl}',
  );

  if (isDesktopNativeSupported) {
    final paths = DistributorClient.getUserPathsForApp('com.example.demo');
    debugPrint(
      'Native ABI v$abiVersion ($libraryVersion) userData=${paths.dataDir}',
    );
  }
}
