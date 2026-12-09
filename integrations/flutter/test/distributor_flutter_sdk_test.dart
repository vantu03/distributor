// SPDX-License-Identifier: MIT
import 'package:distributor_flutter_sdk/distributor_flutter_sdk.dart';
import 'package:flutter_test/flutter_test.dart';

void main() {
  test('UnifiedDistributor resolves store-managed providers cleanly', () async {
    const distributor = UnifiedDistributor(
      currentVersion: '1.0.0',
      desktop: StoreManagedProvider(
        channelType: DistributionChannelType.macAppStore,
      ),
      android: GooglePlayProvider(packageName: 'com.example.app'),
    );
    final result = await distributor.checkForUpdates();
    expect(result, isNotNull);
    expect(result!.canApplyInApp, isFalse);
    expect(result.currentVersion, equals('1.0.0'));
  });

  test('GooglePlayProvider exposes canonical store URI', () {
    const gp = GooglePlayProvider(packageName: 'com.example.demo');
    expect(
      gp.storeUri.toString(),
      equals('https://play.google.com/store/apps/details?id=com.example.demo'),
    );
  });
}
