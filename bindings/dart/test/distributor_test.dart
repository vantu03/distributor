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
      expect(events.any((e) => e.stage == DownloadStage.downloading), isTrue);
      expect(events.any((e) => e.stage == DownloadStage.verifying), isTrue);
      expect(events.any((e) => e.stage == DownloadStage.applyingDelta || e.stage == DownloadStage.extracting), isTrue);
      expect(events.last.stage, equals(DownloadStage.completed));
      expect(events.last.percent, equals(100));
      expect(events.last.receivedBytes, equals(events.last.totalBytes));
      expect(events.last.elapsed, greaterThanOrEqualTo(Duration.zero));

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
      expect(events.any((e) => e.stage == DownloadStage.downloading && e.usingDelta), isTrue);
      expect(events.any((e) => e.stage == DownloadStage.verifying && e.usingDelta), isTrue);
      expect(events.any((e) => e.stage == DownloadStage.applyingDelta && e.usingDelta), isTrue);
      expect(events.last.stage, equals(DownloadStage.completed));
      expect(events.last.usingDelta, isTrue);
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

  test('Dart progress stream reports delta fallback, Range resume, unknown total, and never completes on bad checksum',
      () async {
    final cli = _cliPath();
    final tmp = Directory.systemTemp.createTempSync('distributor-dart-progress-edge-');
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
      var prng = 0x55aa1234;
      final sharedBytes = List<int>.generate(262144, (_) {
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

      var omitContentLength = false;
      server = await HttpServer.bind(InternetAddress.loopbackIPv4, 0);
      server.listen((req) async {
        final rel = req.uri.path.replaceFirst(RegExp(r'^/+'), '');
        final file = File(p.join(repoDir.path, rel));
        if (!file.existsSync()) {
          req.response.statusCode = HttpStatus.notFound;
          await req.response.close();
          return;
        }
        final all = file.readAsBytesSync();
        final range = req.headers.value(HttpHeaders.rangeHeader);
        if (range != null && range.startsWith('bytes=')) {
          final start = int.parse(range.substring(6).split('-').first);
          final slice = all.sublist(start);
          req.response.statusCode = HttpStatus.partialContent;
          req.response.headers.set(HttpHeaders.contentRangeHeader, 'bytes $start-${all.length - 1}/${all.length}');
          req.response.headers.contentLength = slice.length;
          req.response.add(slice);
          await req.response.close();
          return;
        }
        if (omitContentLength) {
          req.response.headers.chunkedTransferEncoding = true;
          req.response.add(all);
          await req.response.close();
          return;
        }
        req.response.headers.contentLength = all.length;
        req.response.add(all);
        await req.response.close();
      });
      final repoUrl = 'http://127.0.0.1:${server.port}/';
      final publishPathYaml = repoDir.path.replaceAll('\\', '/');

      File(p.join(project.path, 'distributor.yaml')).writeAsStringSync('''
app:
  id: com.example.progedge
  name: Prog Edge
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
      await runCli(['release', '--version', '1.1.0', '--quiet']);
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

      final envelope = jsonDecode(File(p.join(repoDir.path, 'release.stable.json')).readAsStringSync())
          as Map<String, Object?>;
      final index = jsonDecode(utf8.decode(base64Decode(envelope['payload']! as String))) as Map<String, Object?>;
      final rel110 = (index['releases']! as List).cast<Map<String, Object?>>().firstWhere((r) => r['version'] == '1.1.0');
      final artifacts = (rel110['artifacts']! as List).cast<Map<String, Object?>>();
      final fullArt = artifacts.firstWhere((a) => a['kind'] == 'full');
      final deltaArt = artifacts.firstWhere((a) => a['kind'] == 'delta');

      client = DistributorClient.open(DistributorClientOptions(installRoot: installRoot.path));

      // 1. Bad full checksum must fail in verifying and NEVER emit DownloadStage.completed.
      client.evaluateUpdate(
        DistributorRemoteRelease(
          version: '1.1.0',
          downloadUrl: '$repoUrl${fullArt['url']}',
          sha256: '0' * 64,
          downloadSize: (fullArt['size']! as num).toInt(),
        ),
      );
      final badEvents = <DownloadProgress>[];
      Object? caught;
      try {
        await for (final ev in client.downloadUpdatesStream()) {
          badEvents.add(ev);
        }
      } catch (e) {
        caught = e;
      }
      expect(caught, isA<DistributorException>().having((e) => e.isSecurityError, 'isSecurityError', isTrue));
      expect(badEvents.any((e) => e.stage == DownloadStage.verifying), isTrue);
      expect(badEvents.any((e) => e.stage == DownloadStage.completed), isFalse);

      // 2. Corrupt delta + unknown Content-Length on full -> fallingBackToFull + indeterminate download + completed.
      final deltaFile = File(p.join(repoDir.path, deltaArt['url']! as String));
      final badDelta = deltaFile.readAsBytesSync();
      badDelta[badDelta.length ~/ 2] ^= 0xff;
      deltaFile.writeAsBytesSync(badDelta);
      omitContentLength = true;

      client.evaluateUpdate(
        DistributorRemoteRelease(
          version: '1.1.0',
          downloadUrl: '$repoUrl${fullArt['url']}',
          sha256: fullArt['sha256']! as String,
          downloadSize: 0, // unknown metadata size + chunked transfer without Content-Length
          deltaUrl: '$repoUrl${deltaArt['url']}',
          deltaSha256: deltaArt['sha256']! as String,
          deltaSize: (deltaArt['size']! as num).toInt(),
          deltaFromVersion: '1.0.0',
        ),
      );
      final fbEvents = <DownloadProgress>[];
      await for (final ev in client.downloadUpdatesStream()) {
        fbEvents.add(ev);
      }
      expect(fbEvents.any((e) => e.stage == DownloadStage.fallingBackToFull && !e.usingDelta), isTrue);
      expect(
        fbEvents.any((e) =>
            e.stage == DownloadStage.downloading && !e.usingDelta && e.totalBytes == 0 && e.isIndeterminate && e.remainingSeconds == null),
        isTrue,
      );
      expect(fbEvents.any((e) => e.stage == DownloadStage.extracting && !e.usingDelta), isTrue);
      expect(fbEvents.last.stage, equals(DownloadStage.completed));
      expect(fbEvents.last.usingDelta, isFalse);
      expect(fbEvents.last.receivedBytes, equals((fullArt['size']! as num).toInt()));
    } finally {
      client?.dispose();
      await server?.close(force: true);
      if (tmp.existsSync()) tmp.deleteSync(recursive: true);
    }
  });

  test('Dart client preflight reports disk space, shortfall, permissions, and check-only status', () async {
    final cli = _cliPath();

    // 1. Check-only client reports unsupportedInstall cleanly without throwing.
    final checkOnly = DistributorClient.open(
      const DistributorClientOptions(
        appId: 'com.example.checkonlypf',
        currentVersion: '1.0.0',
        platform: 'ios',
      ),
    );
    try {
      final roPf = checkOnly.preflight();
      expect(roPf.ok, isFalse);
      expect(roPf.issues, contains(PreflightIssue.unsupportedInstall));
      expect(roPf.message, isNotEmpty);
    } finally {
      checkOnly.dispose();
    }

    // 2. Real installed client checks disk space + shortfall + write permissions.
    final tmp = Directory.systemTemp.createTempSync('distributor-dart-preflight-');
    DistributorClient? client;
    try {
      final project = Directory(p.join(tmp.path, 'project'))..createSync();
      final installRoot = Directory(p.join(tmp.path, 'installed'));
      final v1Dir = Directory(p.join(tmp.path, 'v1'))..createSync();
      final os = _hostOs();
      final entryName = Platform.isWindows ? 'demo.exe' : 'demo';
      File(p.join(v1Dir.path, entryName)).writeAsStringSync('#!/bin/sh\necho 1.0.0\n');
      if (!Platform.isWindows) {
        await Process.run('chmod', ['+x', p.join(v1Dir.path, entryName)]);
      }
      File(p.join(project.path, 'distributor.yaml')).writeAsStringSync('''
app:
  id: com.example.dartpf
  name: Dart PF
  version: 1.0.0
  entry: $entryName
build:
  provider: prebuilt
targets:
  $os:
    formats: [distpkg]
updates:
  channel: stable
  repository: http://127.0.0.1/
signing:
  release_key: keys/release.key
  root_key: keys/root.key
  root_metadata: keys/root.json
output:
  dir: dist
  repository: dist/repository
package:
  zstd_level: 1
''');
      Future<void> runCli(List<String> args) async {
        final r = await Process.run(cli, args, workingDirectory: project.path);
        expect(r.exitCode, equals(0), reason: 'CLI failed: ${r.stdout}\n${r.stderr}');
      }

      await runCli(['keygen', '--quiet']);
      await runCli(['package', '--input', v1Dir.path, '--version', '1.0.0', '--quiet']);
      final pkg1 = Directory(p.join(project.path, 'dist', '1.0.0'))
          .listSync()
          .whereType<File>()
          .firstWhere((f) => f.path.endsWith('.distpkg'))
          .path;
      await runCli([
        'install',
        pkg1,
        '--install-root',
        installRoot.path,
        '--source',
        'http://127.0.0.1/',
        '--no-desktop',
        '--quiet',
      ]);

      client = DistributorClient.open(DistributorClientOptions(installRoot: installRoot.path));
      client.evaluateUpdate(
        DistributorRemoteRelease(
          version: '1.1.0',
          downloadUrl: 'http://127.0.0.1/pkg-1.1.0.distpkg',
          sha256: 'a' * 64,
          downloadSize: 2 * 1024 * 1024,
        ),
      );

      final okPf = client.preflight();
      expect(okPf.ok, isTrue);
      expect(okPf.diskSpaceOk, isTrue);
      expect(okPf.writable, isTrue);
      expect(okPf.stagingWritable, isTrue);
      expect(okPf.installWritable, isTrue);
      expect(okPf.availableBytes, greaterThan(0));
      expect(okPf.requiredBytes, greaterThan(0));
      expect(okPf.shortfallBytes, equals(0));
      expect(okPf.issues, isEmpty);
      expect(okPf.stagingPath, isNotEmpty);
      expect(okPf.installPath, isNotEmpty);

      const huge = 1 << 60;
      final lowDisk = client.preflight(requiredBytes: huge);
      expect(lowDisk.ok, isFalse);
      expect(lowDisk.diskSpaceOk, isFalse);
      expect(lowDisk.hasInsufficientDiskSpace, isTrue);
      expect(lowDisk.shortfallBytes, equals(huge - lowDisk.availableBytes));
      expect(lowDisk.message, contains('insufficient disk space'));
    } finally {
      client?.dispose();
      if (tmp.existsSync()) tmp.deleteSync(recursive: true);
    }
  });

  test('Dart client emits typed DistributorEvent stream and analytics map', () async {
    final receivedStream = <DistributorEvent>[];
    final receivedCallback = <DistributorEvent>[];
    final client = DistributorClient.open(
      DistributorClientOptions(
        appId: 'com.example.eventsdart',
        currentVersion: '1.0.0',
        platform: 'ios',
        onEvent: receivedCallback.add,
      ),
    );
    final sub = client.events.listen(receivedStream.add);
    try {
      client.evaluateUpdate(
        const DistributorRemoteRelease(
          version: '1.1.0',
          downloadUrl: 'https://example.invalid/app-1.1.0',
          downloadSize: 1024,
        ),
      );
      final pf = client.preflight();
      expect(pf.ok, isFalse);

      // Drain explicitly and also allow NativeCallable listener microtasks to flush.
      final drained = client.drainEvents();
      await Future<void>.delayed(const Duration(milliseconds: 20));
      expect(drained, isNotEmpty);
      expect(receivedCallback.length, equals(receivedStream.length));
      expect(
        receivedStream.any((e) => e.type == DistributorEventType.checkStarted),
        isTrue,
      );
      expect(
        receivedStream.any((e) =>
            e.type == DistributorEventType.checkCompleted &&
            e.version == '1.1.0' &&
            e.fromVersion == '1.0.0'),
        isTrue,
      );
      final pfEvent = receivedStream.firstWhere(
        (e) => e.type == DistributorEventType.preflightFailed,
      );
      expect(pfEvent.isError, isTrue);
      expect(pfEvent.errorName, equals('unsupported'));
      final analytics = pfEvent.toAnalyticsMap();
      expect(analytics['event'], equals('preflight_failed'));
      expect(analytics['error_name'], equals('unsupported'));
      expect(analytics['error_code'], equals(21));
    } finally {
      await sub.cancel();
      client.dispose();
    }
  });

  test('Dart client exposes registered urlSchemes from InstallInfo', () async {
    final cli = _cliPath();
    final tmp = Directory.systemTemp.createTempSync('distributor-dart-urlschemes-');
    DistributorClient? client;
    try {
      final project = Directory(p.join(tmp.path, 'project'))..createSync();
      final installRoot = Directory(p.join(tmp.path, 'installed'));
      final v1Dir = Directory(p.join(tmp.path, 'v1'))..createSync();
      final os = _hostOs();
      final entryName = Platform.isWindows ? 'demo.exe' : 'demo';
      File(p.join(v1Dir.path, entryName)).writeAsStringSync('#!/bin/sh\necho 1.0.0\n');
      if (!Platform.isWindows) {
        await Process.run('chmod', ['+x', p.join(v1Dir.path, entryName)]);
      }

      File(p.join(project.path, 'distributor.yaml')).writeAsStringSync('''
app:
  id: com.example.darturl
  name: DartUrl
  version: 1.0.0
  entry: $entryName
  url_schemes: [darturl, darturl-dev]
build:
  provider: prebuilt
targets:
  $os:
    formats: [distpkg]
updates:
  channel: stable
  repository: https://downloads.example.com/com.example.darturl/
signing:
  release_key: keys/release.key
  root_key: keys/root.key
  root_metadata: keys/root.json
output:
  dir: dist
package:
  zstd_level: 1
''');

      Future<void> runCli(List<String> args) async {
        final r = await Process.run(cli, args, workingDirectory: project.path);
        expect(r.exitCode, equals(0), reason: 'CLI failed: ${r.stdout}\n${r.stderr}');
      }

      await runCli(['keygen', '--quiet']);
      await runCli(['package', '--input', v1Dir.path, '--quiet']);
      final distV1 = Directory(p.join(project.path, 'dist', '1.0.0'));
      final pkgV1 = distV1.listSync().whereType<File>().firstWhere((f) => f.path.endsWith('.distpkg'));
      await runCli([
        'install',
        pkgV1.path,
        '--install-root',
        installRoot.path,
        '--root-metadata',
        p.join(project.path, 'keys', 'root.json'),
        '--no-desktop',
        '--quiet',
      ]);

      client = DistributorClient.open(
        DistributorClientOptions(installRoot: installRoot.path),
      );
      final info = client.getInstallInfo();
      expect(info.urlSchemes, equals(['darturl', 'darturl-dev']));
    } finally {
      client?.dispose();
      if (tmp.existsSync()) tmp.deleteSync(recursive: true);
    }
  });

  test('Dart client supports pauseActiveDownload and resumeActiveDownload with Range resume and events', () async {
    final cli = _cliPath();
    final tmp = Directory.systemTemp.createTempSync('distributor-dart-pause-');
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

      var prng = 0x77112233;
      final bigBytes = List<int>.generate(512 * 1024, (_) {
        prng = (prng * 1664525 + 1013904223) & 0xffffffff;
        return (prng >> 16) & 0xff;
      });
      File(p.join(v1Dir.path, entryName)).writeAsStringSync('#!/bin/sh\necho 1.0.0\n');
      File(p.join(v2Dir.path, entryName)).writeAsStringSync('#!/bin/sh\necho 1.1.0\n');
      File(p.join(v2Dir.path, 'blob.bin')).writeAsBytesSync(bigBytes);
      if (!Platform.isWindows) {
        await Process.run('chmod', ['+x', p.join(v1Dir.path, entryName), p.join(v2Dir.path, entryName)]);
      }

      var rangeRequests = 0;
      server = await HttpServer.bind(InternetAddress.loopbackIPv4, 0);
      server.listen((req) async {
        final rel = req.uri.path.replaceFirst(RegExp(r'^/+'), '');
        final file = File(p.join(repoDir.path, rel));
        if (!file.existsSync()) {
          req.response.statusCode = HttpStatus.notFound;
          await req.response.close();
          return;
        }
        final all = file.readAsBytesSync();
        var start = 0;
        final range = req.headers.value(HttpHeaders.rangeHeader);
        if (range != null && range.startsWith('bytes=')) {
          rangeRequests++;
          start = int.parse(range.substring(6).split('-').first);
          req.response.statusCode = HttpStatus.partialContent;
          req.response.headers.set(HttpHeaders.contentRangeHeader, 'bytes $start-${all.length - 1}/${all.length}');
          req.response.headers.contentLength = all.length - start;
        } else {
          req.response.headers.contentLength = all.length;
        }
        try {
          if (rel.endsWith('.distpkg')) {
            const chunk = 8192;
            for (var off = start; off < all.length; off += chunk) {
              final end = (off + chunk < all.length) ? off + chunk : all.length;
              req.response.add(all.sublist(off, end));
              await req.response.flush();
              await Future<void>.delayed(const Duration(milliseconds: 20));
            }
          } else {
            req.response.add(all.sublist(start));
          }
          await req.response.close();
        } catch (_) {
          try {
            await req.response.close();
          } catch (_) {}
        }
      });
      final repoUrl = 'http://127.0.0.1:${server.port}/';
      final publishPathYaml = repoDir.path.replaceAll('\\', '/');

      File(p.join(project.path, 'distributor.yaml')).writeAsStringSync('''
app:
  id: com.example.dartpause
  name: Dart Pause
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
      await runCli(['release', '--version', '1.0.0', '--quiet']);
      await runCli(['release', '--version', '1.1.0', '--quiet']);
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

      final evs = <DistributorEvent>[];
      client = DistributorClient.open(
        DistributorClientOptions(installRoot: installRoot.path, onEvent: evs.add),
      );
      final upd = await client.checkForUpdates();
      expect(upd.hasUpdate, isTrue);

      var didPause = false;
      var didResume = false;
      final stages = <DownloadStage>[];
      await for (final prog in client.downloadUpdatesStream()) {
        stages.add(prog.stage);
        if (!didPause && prog.stage == DownloadStage.downloading && prog.receivedBytes >= 64 * 1024) {
          didPause = true;
          expect(client.pauseActiveDownload(), isTrue);
        }
        if (didPause && !didResume && prog.stage == DownloadStage.paused) {
          didResume = true;
          expect(client.isDownloadPaused, isTrue);
          expect(prog.isPaused, isTrue);
          expect(prog.bytesPerSecond, equals(0.0));
          expect(prog.remainingSeconds, isNull);
          await Future<void>.delayed(const Duration(milliseconds: 120));
          expect(client.resumeActiveDownload(), isTrue);
        }
      }
      client.drainEvents();
      await Future<void>.delayed(const Duration(milliseconds: 20));

      expect(didPause, isTrue);
      expect(didResume, isTrue);
      expect(client.isDownloadPaused, isFalse);
      expect(rangeRequests, greaterThanOrEqualTo(1));
      expect(stages, contains(DownloadStage.paused));
      expect(stages.last, equals(DownloadStage.completed));
      expect(evs.any((e) => e.type == DistributorEventType.downloadPaused), isTrue);
      expect(evs.any((e) => e.type == DistributorEventType.downloadResumed), isTrue);
      expect(client.getInstallInfo().pendingVersion, equals('1.1.0'));
    } finally {
      client?.dispose();
      await server?.close(force: true);
      if (tmp.existsSync()) tmp.deleteSync(recursive: true);
    }
  });
}
