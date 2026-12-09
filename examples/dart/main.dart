// SPDX-License-Identifier: MIT
// Minimal pure-Dart example using package:distributor (no Flutter required).
import 'dart:io';

import 'package:distributor/distributor.dart';

Future<void> main(List<String> args) async {
  stdout.writeln(
    'Distributor ABI v$abiVersion (libdistributor $libraryVersion, '
    'delta=${capabilities.delta}, https=${capabilities.https})',
  );
  final installRoot = args.isNotEmpty ? args.first : null;
  final client = DistributorClient.open(
    DistributorClientOptions(installRoot: installRoot),
  );
  try {
    final info = client.getInstallInfo();
    stdout.writeln('Installed: ${info.appName} ${info.version} (${info.os}/${info.arch})');
    client.markHealthy();

    final update = await client.checkForUpdates();
    if (!update.available) {
      stdout.writeln('Already up to date.');
      return;
    }
    stdout.writeln('Update ${update.version} available (${update.downloadSize} bytes).');
    await for (final p in client.downloadUpdatesStream()) {
      stdout.write('\rDownloading ${p.percent}% (${p.received}/${p.total})');
    }
    stdout.writeln('\nStaged. Applying and restarting...');
    client.apply(restart: true);
  } finally {
    client.dispose();
  }
}
