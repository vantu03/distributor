// SPDX-License-Identifier: MIT
// Live Dart FFI + Native Assets integration tests against libdistributor.so.
import 'dart:io';

import 'package:distributor/distributor.dart';
import 'package:path/path.dart' as p;
import 'package:test/test.dart';

String _cliPath() {
  final repoRoot = p.normalize(p.join(Directory.current.path, '..', '..'));
  for (final preset in const ['linux-x64-release', 'linux-x64-debug']) {
    final exe = p.join(repoRoot, 'build', preset, 'bin', 'distributor');
    if (File(exe).existsSync()) return exe;
  }
  throw StateError('Built distributor CLI not found under $repoRoot/build');
}

void main() {
  test('Native Assets loads libdistributor with matching ABI and capabilities', () {
    expect(isDesktopNativeSupported, isTrue);
    expect(abiVersion, equals(1));
    expect(libraryVersion, isNotEmpty);
    expect(capabilities.https, isTrue);
    expect(capabilities.selfUpdate, isTrue);
    expect(capabilities.rollback, isTrue);
    expect(capabilities.delta, isTrue);
  });

  test('opening a missing installation throws structured DistributorException', () {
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

  test('end-to-end Dart FFI async check, delta download progress stream and staging', () async {
    final cli = _cliPath();
    final tmp = Directory.systemTemp.createTempSync('distributor-dart-test-');
    HttpServer? server;
    DistributorClient? client;
    try {
      final project = Directory(p.join(tmp.path, 'project'))..createSync();
      final repoDir = Directory(p.join(tmp.path, 'repo'))..createSync();
      final installRoot = Directory(p.join(tmp.path, 'installed'));
      final v1Dir = Directory(p.join(tmp.path, 'v1'))..createSync();
      final v2Dir = Directory(p.join(tmp.path, 'v2'))..createSync();

      File(p.join(v1Dir.path, 'demo')).writeAsStringSync('#!/bin/sh\necho 1.0.0\n');
      File(p.join(v1Dir.path, 'data.bin')).writeAsBytesSync(List<int>.filled(65536, 1));
      File(p.join(v2Dir.path, 'demo')).writeAsStringSync('#!/bin/sh\necho 1.1.0\n');
      File(p.join(v2Dir.path, 'data.bin')).writeAsBytesSync(List<int>.filled(65536, 1));
      await Process.run('chmod', ['+x', p.join(v1Dir.path, 'demo'), p.join(v2Dir.path, 'demo')]);

      server = await HttpServer.bind(InternetAddress.loopbackIPv4, 0);
      server.listen((req) async {
        final rel = req.uri.path.replaceFirst(RegExp(r'^/+'), '');
        final file = File(p.join(repoDir.path, rel));
        if (!file.existsSync()) {
          req.response.statusCode = HttpStatus.notFound;
          await req.response.close();
          return;
        }
        req.response.headers.contentLength = file.lengthSync();
        await file.openRead().pipe(req.response);
      });
      final repoUrl = 'http://127.0.0.1:${server.port}/';

      File(p.join(project.path, 'distributor.yaml')).writeAsStringSync('''
app:
  id: com.example.dartapp
  name: Dart App
  version: 1.0.0
  entry: demo
build:
  provider: prebuilt
targets:
  linux:
    formats: [distpkg]
updates:
  channel: stable
  repository: $repoUrl
signing:
  release_key: keys/release.key
  root_key: keys/root.key
  root_metadata: keys/root.json
output:
  dir: dist
  repository: dist/repository
publish:
  provider: local
  path: ${repoDir.path}
package:
  zstd_level: 1
''');

      Future<void> runCli(List<String> args) async {
        final r = await Process.run(cli, args, workingDirectory: project.path);
        expect(r.exitCode, equals(0), reason: 'CLI failed: ${r.stdout}\n${r.stderr}');
      }

      await runCli(['keygen', '--quiet']);
      await runCli(['package', '--input', v1Dir.path, '--version', '1.0.0', '--quiet']);
      await runCli(['package', '--input', v2Dir.path, '--version', '1.1.0', '--quiet']);
      final pkg1 = p.join(project.path, 'dist', '1.0.0', 'com.example.dartapp-1.0.0-linux-x64-full.distpkg');
      final pkg2 = p.join(project.path, 'dist', '1.1.0', 'com.example.dartapp-1.1.0-linux-x64-full.distpkg');
      await runCli(['delta', '--from', pkg1, '--to', pkg2, '--quiet']);
      await runCli(['release', '--version', '1.0.0', '--quiet']);
      await runCli(['release', '--version', '1.1.0', '--notes', 'From Dart FFI', '--quiet']);
      await runCli(['publish', '--quiet']);
      await runCli([
        'install',
        pkg1,
        '--install-root',
        installRoot.path,
        '--source',
        repoUrl,
        '--no-desktop',
        '--quiet',
      ]);

      client = DistributorClient.open(
        DistributorClientOptions(installRoot: installRoot.path),
      );
      final info = client.getInstallInfo();
      expect(info.appId, equals('com.example.dartapp'));
      expect(info.version, equals('1.0.0'));
      expect(info.pendingVersion, isNull);
      expect(info.selfUpdateSupported, isTrue);

      final update = await client.checkForUpdates();
      expect(update.available, isTrue);
      expect(update.version, equals('1.1.0'));
      expect(update.notes, equals('From Dart FFI'));
      expect(update.downloadSize, greaterThan(0));

      final events = <DownloadProgress>[];
      await for (final progress in client.downloadUpdatesStream()) {
        events.add(progress);
      }
      expect(events, isNotEmpty);
      expect(events.last.percent, equals(100));

      final after = client.getInstallInfo();
      expect(after.pendingVersion, equals('1.1.0'));
      expect(File(p.join(installRoot.path, 'versions', '1.1.0', 'demo')).existsSync(), isTrue);
    } finally {
      client?.dispose();
      await server?.close(force: true);
      if (tmp.existsSync()) tmp.deleteSync(recursive: true);
    }
  });
}
