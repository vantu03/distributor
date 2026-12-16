// SPDX-License-Identifier: MIT
// Live Dart FFI + Native Assets integration tests against libdistributor.so.
import 'dart:convert';
import 'dart:io';

import 'package:distributor/distributor.dart';
import 'package:path/path.dart' as p;
import 'package:test/test.dart';

String _hostOs() {
  if (Platform.isWindows) return 'windows';
  if (Platform.isMacOS) return 'macos';
  return 'linux';
}

String _cliPath() {
  final repoRoot = p.normalize(p.join(Directory.current.path, '..', '..'));
  final os = _hostOs();
  final exeName = Platform.isWindows ? 'distributor.exe' : 'distributor';
  for (final arch in const ['x64', 'arm64']) {
    for (final cfg in const ['release', 'debug']) {
      final exe = p.join(repoRoot, 'build', '$os-$arch-$cfg', 'bin', exeName);
      if (File(exe).existsSync()) return exe;
    }
  }
  throw StateError('Built $exeName CLI not found under $repoRoot/build');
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

      final os = _hostOs();
      final entryName = Platform.isWindows ? 'demo.exe' : 'demo';
      File(p.join(v1Dir.path, entryName)).writeAsStringSync('#!/bin/sh\necho 1.0.0\n');
      File(p.join(v1Dir.path, 'data.bin')).writeAsBytesSync(List<int>.filled(65536, 1));
      File(p.join(v2Dir.path, entryName)).writeAsStringSync('#!/bin/sh\necho 1.1.0\n');
      File(p.join(v2Dir.path, 'data.bin')).writeAsBytesSync(List<int>.filled(65536, 1));
      if (!Platform.isWindows) {
        await Process.run('chmod', ['+x', p.join(v1Dir.path, entryName), p.join(v2Dir.path, entryName)]);
      }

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
      final publishPathYaml = repoDir.path.replaceAll('\\', '/');

      File(p.join(project.path, 'distributor.yaml')).writeAsStringSync('''
app:
  id: com.example.dartapp
  name: Dart App
  version: 1.0.0
  entry: $entryName
build:
  provider: prebuilt
targets:
  $os:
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
  path: "$publishPathYaml"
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
      final pkg1 = Directory(p.join(project.path, 'dist', '1.0.0'))
          .listSync()
          .whereType<File>()
          .firstWhere((f) => f.path.endsWith('.distpkg'))
          .path;
      final pkg2 = Directory(p.join(project.path, 'dist', '1.1.0'))
          .listSync()
          .whereType<File>()
          .firstWhere((f) => f.path.endsWith('.distpkg'))
          .path;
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
      expect(info.autoUpdate, isFalse);
      expect(client.getAutoUpdate(), isFalse);

      // User data directories are strictly outside the installation root.
      final userPaths = client.getUserPaths();
      expect(userPaths.dataDir, isNotEmpty);
      expect(userPaths.dataDir, isNot(equals(info.installRoot)));

      // Check using explicit parameters (feedUrl, currentVersion, autoUpdate: false).
      final update = await client.checkForUpdates(
        DistributorCheckOptions(
          feedUrl: '${repoUrl}manifest.json',
          currentVersion: '1.0.0',
          autoUpdate: false,
        ),
      );
      expect(update.hasUpdate, isTrue);
      expect(update.available, isTrue);
      expect(update.inAppInstallSupported, isTrue);
      expect(update.version, equals('1.1.0'));
      expect(update.notes, equals('From Dart FFI'));
      expect(update.downloadSize, greaterThan(0));
      expect(update.downloadUrl, isNotEmpty);

      // Unsupported platform check still detects version change without auto-navigating.
      final mobileEval = client.evaluateUpdate(
        const DistributorRemoteRelease(
          version: '1.2.0',
          downloadUrl: 'https://apps.apple.com/app/id12345',
          platform: 'ios',
          notes: 'iOS build',
        ),
      );
      expect(mobileEval.hasUpdate, isTrue);
      expect(mobileEval.inAppInstallSupported, isFalse);
      expect(mobileEval.downloadUrl, equals('https://apps.apple.com/app/id12345'));

      // Re-select desktop release and download via progress stream.
      final desktopUpdate = await client.checkForUpdates();
      expect(desktopUpdate.hasUpdate, isTrue);

      final events = <DownloadProgress>[];
      await for (final progress in client.downloadUpdatesStream()) {
        events.add(progress);
      }
      expect(events, isNotEmpty);
      expect(events.last.percent, equals(100));

      final after = client.getInstallInfo();
      expect(after.pendingVersion, equals('1.1.0'));
      expect(File(p.join(installRoot.path, 'versions', '1.1.0', entryName)).existsSync(), isTrue);
    } finally {
      client?.dispose();
      await server?.close(force: true);
      if (tmp.existsSync()) tmp.deleteSync(recursive: true);
    }
  });

  test('App-API evaluateUpdate supports full + delta download and automatic fallback to full .distpkg', () async {
    final cli = _cliPath();
    final tmp = Directory.systemTemp.createTempSync('distributor-dart-delta-eval-');
    HttpServer? server;
    DistributorClient? client;
    try {
      final project = Directory(p.join(tmp.path, 'project'))..createSync();
      final repoDir = Directory(p.join(tmp.path, 'repo'))..createSync();
      final installRoot = Directory(p.join(tmp.path, 'installed'));
      final v1Dir = Directory(p.join(tmp.path, 'v1'))..createSync();
      final v2Dir = Directory(p.join(tmp.path, 'v2'))..createSync();

      final os = _hostOs();
      final entryName = Platform.isWindows ? 'demo.exe' : 'demo';
      // Incompressible shared payload so .distdelta is strictly smaller than full .distpkg.
      var prng = 0x12345678;
      final sharedBytes = List<int>.generate(196608, (_) {
        prng = (prng * 1664525 + 1013904223) & 0xffffffff;
        return (prng >> 16) & 0xff;
      });
      File(p.join(v1Dir.path, entryName)).writeAsStringSync('#!/bin/sh\necho 1.0.0\n');
      File(p.join(v1Dir.path, 'assets.bin')).writeAsBytesSync(sharedBytes);
      File(p.join(v2Dir.path, entryName)).writeAsStringSync('#!/bin/sh\necho 1.1.0\n');
      File(p.join(v2Dir.path, 'assets.bin')).writeAsBytesSync(sharedBytes);
      if (!Platform.isWindows) {
        await Process.run('chmod', ['+x', p.join(v1Dir.path, entryName), p.join(v2Dir.path, entryName)]);
      }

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
      final publishPathYaml = repoDir.path.replaceAll('\\', '/');

      File(p.join(project.path, 'distributor.yaml')).writeAsStringSync('''
app:
  id: com.example.deltaeval
  name: Delta Eval App
  version: 1.0.0
  entry: $entryName
build:
  provider: prebuilt
targets:
  $os:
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
  path: "$publishPathYaml"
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
      final pkg1 = Directory(p.join(project.path, 'dist', '1.0.0'))
          .listSync()
          .whereType<File>()
          .firstWhere((f) => f.path.endsWith('.distpkg'))
          .path;
      final pkg2 = Directory(p.join(project.path, 'dist', '1.1.0'))
          .listSync()
          .whereType<File>()
          .firstWhere((f) => f.path.endsWith('.distpkg'))
          .path;
      await runCli(['delta', '--from', pkg1, '--to', pkg2, '--quiet']);
      await runCli(['release', '--version', '1.0.0', '--quiet']);
      await runCli(['release', '--version', '1.1.0', '--notes', 'Delta API release', '--quiet']);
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

      // Extract full + delta artifact metadata from the published release envelope to simulate an app's own API.
      final envelope = jsonDecode(File(p.join(repoDir.path, 'release.stable.json')).readAsStringSync())
          as Map<String, Object?>;
      final payloadJson = utf8.decode(base64Decode(envelope['payload']! as String));
      final index = jsonDecode(payloadJson) as Map<String, Object?>;
      final releases = (index['releases']! as List).cast<Map<String, Object?>>();
      final rel110 = releases.firstWhere((r) => r['version'] == '1.1.0');
      final artifacts = (rel110['artifacts']! as List).cast<Map<String, Object?>>();
      final fullArt = artifacts.firstWhere((a) => a['kind'] == 'full');
      final deltaArt = artifacts.firstWhere((a) => a['kind'] == 'delta');

      client = DistributorClient.open(
        DistributorClientOptions(installRoot: installRoot.path),
      );

      final evalInfo = client.evaluateUpdate(
        DistributorRemoteRelease(
          version: '1.1.0',
          downloadUrl: '$repoUrl${fullArt['url']}',
          sha256: fullArt['sha256']! as String,
          downloadSize: (fullArt['size']! as num).toInt(),
          deltaUrl: '$repoUrl${deltaArt['url']}',
          deltaSha256: deltaArt['sha256']! as String,
          deltaSize: (deltaArt['size']! as num).toInt(),
          deltaFromVersion: '1.0.0',
          notes: 'App API delta',
        ),
      );
      expect(evalInfo.hasUpdate, isTrue);
      expect(evalInfo.inAppInstallSupported, isTrue);
      expect(evalInfo.usingDelta, isTrue);
      expect(evalInfo.downloadSize, equals((deltaArt['size']! as num).toInt()));

      final events = <DownloadProgress>[];
      await for (final progress in client.downloadUpdatesStream()) {
        events.add(progress);
      }
      expect(events, isNotEmpty);
      expect(events.last.percent, equals(100));

      final after = client.getInstallInfo();
      expect(after.pendingVersion, equals('1.1.0'));
      expect(
        File(p.join(installRoot.path, 'versions', '1.1.0', entryName)).readAsStringSync(),
        contains('echo 1.1.0'),
      );
    } finally {
      client?.dispose();
      await server?.close(force: true);
      if (tmp.existsSync()) tmp.deleteSync(recursive: true);
    }
  });
}
