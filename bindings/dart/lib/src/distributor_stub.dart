// SPDX-License-Identifier: MIT
import 'types.dart';

bool get isDesktopNativeSupported => false;

int get abiVersion => throw UnsupportedError('Distributor native core is only supported on desktop IO.');
String get libraryVersion => throw UnsupportedError('Distributor native core is only supported on desktop IO.');
DistributorCapabilities get capabilities => const DistributorCapabilities(
      https: false,
      selfUpdate: false,
      rollback: false,
      delta: false,
    );

final class DistributorClient {
  DistributorClient._();

  static DistributorClient open([DistributorClientOptions options = const DistributorClientOptions()]) {
    throw const DistributorException(
      statusCode: 21,
      statusName: 'unsupported',
      message: 'Native Distributor engine is not available on this platform.',
    );
  }

  DistributorInstallInfo getInstallInfo() => throw UnsupportedError('Unsupported');
  Future<DistributorUpdateInfo> checkForUpdates() => throw UnsupportedError('Unsupported');
  Stream<DownloadProgress> downloadUpdatesStream() => throw UnsupportedError('Unsupported');
  Future<void> downloadUpdates({void Function(DownloadProgress)? onProgress}) => throw UnsupportedError('Unsupported');
  void cancelActiveOperation() {}
  void apply({bool restart = true, List<String> restartArgs = const [], Duration exitTimeout = const Duration(seconds: 120)}) =>
      throw UnsupportedError('Unsupported');
  bool markHealthy() => false;
  void rollback() => throw UnsupportedError('Unsupported');
  void dispose() {}
}
