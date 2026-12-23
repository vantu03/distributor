// SPDX-License-Identifier: MIT
import 'dart:convert';
import 'dart:io';

import 'package:distributor_flutter/distributor_flutter.dart';
import 'package:flutter/foundation.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:path/path.dart' as p;

String? _tryFindMonorepoCli() {
  final repoRoot = p.normalize(p.join(Directory.current.path, '..', '..'));
  final os = Platform.isWindows ? 'windows' : (Platform.isMacOS ? 'macos' : 'linux');
  final exeName = Platform.isWindows ? 'distributor.exe' : 'distributor';
  for (final arch in const ['x64', 'arm64']) {
    for (final cfg in const ['release', 'debug']) {
      final exe = p.join(repoRoot, 'build', '$os-$arch-$cfg', 'bin', exeName);
      if (File(exe).existsSync()) return exe;
    }
  }
  return null;
}

void main() {
  test('Prebuilt Native Assets loads libdistributor v1.0.8 with matching ABI and capabilities', () {
    expect(isDesktopNativeSupported, isTrue);
    expect(abiVersion, equals(1));
    expect(libraryVersion, equals('1.0.8'));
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

  test('DownloadProgress typed model preserves Core-provided values without recomputing speed or ETA', () {
    const downloading = DownloadProgress(
      receivedBytes: 15 * 1024 * 1024,
      totalBytes: 30 * 1024 * 1024,
      resumedBytes: 10 * 1024 * 1024,
      bytesPerSecond: 2.5 * 1024 * 1024,
      elapsed: Duration(seconds: 2),
      remainingSeconds: 6.0,
      stage: DownloadStage.downloading,
      usingDelta: true,
    );
    expect(downloading.received, equals(downloading.receivedBytes));
    expect(downloading.total, equals(downloading.totalBytes));
    expect(downloading.resumedBytes, equals(10 * 1024 * 1024));
    expect(downloading.bytesPerSecond, equals(2.5 * 1024 * 1024));
    expect(downloading.elapsed, equals(const Duration(seconds: 2)));
    expect(downloading.remainingSeconds, equals(6.0));
    expect(downloading.stage, equals(DownloadStage.downloading));
    expect(downloading.usingDelta, isTrue);
    expect(downloading.isIndeterminate, isFalse);
    expect(downloading.percent, equals(50));

    const unknownTotal = DownloadProgress(
      receivedBytes: 1024,
      totalBytes: 0,
      bytesPerSecond: 512.0,
      stage: DownloadStage.downloading,
    );
    expect(unknownTotal.isIndeterminate, isTrue);
    expect(unknownTotal.remainingSeconds, isNull);
    expect(unknownTotal.percent, equals(0));

    const done = DownloadProgress(
      receivedBytes: 1024,
      totalBytes: 1024,
      stage: DownloadStage.completed,
    );
    expect(done.isIndeterminate, isFalse);
    expect(done.fraction, equals(1.0));
    expect(done.percent, equals(100));
  });

  test('DesktopUpdateController streams Core stages, delta fallback, and resumedBytes end-to-end', () async {
    final cli = _tryFindMonorepoCli();
    if (cli == null || !isDesktopNativeSupported) return;

    final tmp = Directory.systemTemp.createTempSync('distributor-flutter-prog-');
    HttpServer? server;
    DesktopUpdateController? controller;
    try {
      final project = Directory(p.join(tmp.path, 'project'))..createSync();
      final repoDir = Directory(p.join(tmp.path, 'repo'))..createSync();
      final installRoot = Directory(p.join(tmp.path, 'installed'));
      final v1Dir = Directory(p.join(tmp.path, 'v1'))..createSync();
      final v2Dir = Directory(p.join(tmp.path, 'v2'))..createSync();
      final os = Platform.isWindows ? 'windows' : (Platform.isMacOS ? 'macos' : 'linux');
      final entryName = Platform.isWindows ? 'demo.exe' : 'demo';

      var prng = 0x99887766;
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
        req.response.headers.contentLength = all.length;
        req.response.add(all);
        await req.response.close();
      });
      final repoUrl = 'http://127.0.0.1:${server.port}/';
      final publishPathYaml = repoDir.path.replaceAll('\\', '/');

      File(p.join(project.path, 'distributor.yaml')).writeAsStringSync('''
app:
  id: com.example.flutterprog
  name: Flutter Prog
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

      // Corrupt the delta on server so controller observes delta -> fallingBackToFull -> full -> completed.
      final envelope = jsonDecode(File(p.join(repoDir.path, 'release.stable.json')).readAsStringSync())
          as Map<String, Object?>;
      final index = jsonDecode(utf8.decode(base64Decode(envelope['payload']! as String))) as Map<String, Object?>;
      final rel110 = (index['releases']! as List).cast<Map<String, Object?>>().firstWhere((r) => r['version'] == '1.1.0');
      final artifacts = (rel110['artifacts']! as List).cast<Map<String, Object?>>();
      final deltaArt = artifacts.firstWhere((a) => a['kind'] == 'delta');
      final deltaFile = File(p.join(repoDir.path, deltaArt['url']! as String));
      final badDelta = deltaFile.readAsBytesSync();
      badDelta[badDelta.length ~/ 2] ^= 0xff;
      deltaFile.writeAsBytesSync(badDelta);

      final client = DistributorClient.open(DistributorClientOptions(installRoot: installRoot.path));
      controller = DesktopUpdateController(client);
      final seen = <DownloadProgress>[];
      controller.addListener(() {
        final p = controller!.progress;
        if (p != null) seen.add(p);
      });

      final info = await controller.checkForUpdates();
      expect(info?.hasUpdate, isTrue);
      expect(controller.usingDelta, isTrue);

      final ok = await controller.downloadUpdate();
      expect(ok, isTrue);
      expect(controller.phase, equals(UpdatePhase.readyToApply));
      expect(controller.downloadStage, equals(DownloadStage.completed));
      expect(controller.usingDelta, isFalse);
      expect(seen.any((e) => e.stage == DownloadStage.fallingBackToFull && !e.usingDelta), isTrue);
      expect(seen.any((e) => e.stage == DownloadStage.extracting && !e.usingDelta), isTrue);
      expect(seen.last.stage, equals(DownloadStage.completed));
    } finally {
      controller?.dispose();
      await server?.close(force: true);
      if (tmp.existsSync()) tmp.deleteSync(recursive: true);
    }
  });

  test('DesktopUpdateController.runPreflight reports disk space, permissions, and shortfall', () async {
    // 1. Check-only controller preflight surfaces unsupportedInstall cleanly.
    final checkClient = DistributorClient.open(
      const DistributorClientOptions(
        appId: 'com.example.flutterpf.ro',
        currentVersion: '1.0.0',
        platform: 'ios',
      ),
    );
    final checkCtrl = DesktopUpdateController(checkClient);
    var notified = 0;
    checkCtrl.addListener(() => notified++);
    try {
      final ro = checkCtrl.runPreflight();
      expect(ro.ok, isFalse);
      expect(ro.issues, contains(PreflightIssue.unsupportedInstall));
      expect(checkCtrl.lastPreflight, same(ro));
      expect(notified, equals(1));
    } finally {
      checkCtrl.dispose();
    }

    // 2. Installed desktop controller preflight checks writable dir + disk shortfall.
    final cli = _tryFindMonorepoCli();
    if (cli == null) return;
    final tmp = Directory.systemTemp.createTempSync('distributor-flutter-preflight-');
    DesktopUpdateController? ctrl;
    try {
      final project = Directory(p.join(tmp.path, 'project'))..createSync();
      final installRoot = Directory(p.join(tmp.path, 'installed'));
      final v1Dir = Directory(p.join(tmp.path, 'v1'))..createSync();
      final os = Platform.isWindows ? 'windows' : (Platform.isMacOS ? 'macos' : 'linux');
      final entryName = Platform.isWindows ? 'demo.exe' : 'demo';
      File(p.join(v1Dir.path, entryName)).writeAsStringSync('#!/bin/sh\necho 1.0.0\n');
      if (!Platform.isWindows) {
        await Process.run('chmod', ['+x', p.join(v1Dir.path, entryName)]);
      }
      File(p.join(project.path, 'distributor.yaml')).writeAsStringSync('''
app:
  id: com.example.flutterpf
  name: Flutter PF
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

      final client = DistributorClient.open(DistributorClientOptions(installRoot: installRoot.path));
      ctrl = DesktopUpdateController(client);
      ctrl.evaluateUpdate(
        DistributorRemoteRelease(
          version: '1.1.0',
          downloadUrl: 'http://127.0.0.1/pkg-1.1.0.distpkg',
          sha256: 'b' * 64,
          downloadSize: 2 * 1024 * 1024,
        ),
      );

      final pfOk = ctrl.runPreflight();
      expect(pfOk.ok, isTrue);
      expect(pfOk.diskSpaceOk, isTrue);
      expect(pfOk.writable, isTrue);
      expect(pfOk.availableBytes, greaterThan(0));
      expect(pfOk.requiredBytes, greaterThan(0));
      expect(ctrl.lastPreflight, same(pfOk));

      final pfFail = ctrl.runPreflight(requiredBytes: 1 << 60);
      expect(pfFail.ok, isFalse);
      expect(pfFail.hasInsufficientDiskSpace, isTrue);
      expect(pfFail.shortfallBytes, greaterThan(0));
      expect(ctrl.lastPreflight, same(pfFail));
    } finally {
      ctrl?.dispose();
      if (tmp.existsSync()) tmp.deleteSync(recursive: true);
    }
  });

  test('DesktopUpdateController.events streams structured check and preflight events', () async {
    final client = DistributorClient.open(
      const DistributorClientOptions(
        appId: 'com.example.flutterevents',
        currentVersion: '1.0.0',
        platform: 'ios',
      ),
    );
    final ctrl = DesktopUpdateController(client);
    final events = <DistributorEvent>[];
    final sub = ctrl.events.listen(events.add);
    try {
      ctrl.evaluateUpdate(
        const DistributorRemoteRelease(
          version: '2.0.0',
          downloadUrl: 'https://example.invalid/app-2.0.0',
        ),
      );
      ctrl.runPreflight();
      ctrl.drainEvents();
      await Future<void>.delayed(const Duration(milliseconds: 20));

      expect(events.any((e) => e.type == DistributorEventType.checkStarted), isTrue);
      expect(
        events.any((e) => e.type == DistributorEventType.checkCompleted && e.version == '2.0.0'),
        isTrue,
      );
      final pfEv = events.firstWhere((e) => e.type == DistributorEventType.preflightFailed);
      expect(pfEv.errorCode, equals(21));
      expect(pfEv.toAnalyticsMap()['event'], equals('preflight_failed'));
    } finally {
      await sub.cancel();
      ctrl.dispose();
    }
  });

  test('DesktopUpdateController exposes registered urlSchemes from InstallInfo', () async {
    final cli = _tryFindMonorepoCli();
    if (cli == null || !isDesktopNativeSupported) return;
    final tmp = Directory.systemTemp.createTempSync('distributor-flutter-urlschemes-');
    DesktopUpdateController? ctrl;
    try {
      final project = Directory(p.join(tmp.path, 'project'))..createSync();
      final installRoot = Directory(p.join(tmp.path, 'installed'));
      final v1Dir = Directory(p.join(tmp.path, 'v1'))..createSync();
      final os = Platform.isWindows ? 'windows' : (Platform.isMacOS ? 'macos' : 'linux');
      final entryName = Platform.isWindows ? 'demo.exe' : 'demo';
      File(p.join(v1Dir.path, entryName)).writeAsStringSync('#!/bin/sh\necho 1.0.0\n');
      if (!Platform.isWindows) {
        await Process.run('chmod', ['+x', p.join(v1Dir.path, entryName)]);
      }

      File(p.join(project.path, 'distributor.yaml')).writeAsStringSync('''
app:
  id: com.example.flutterurl
  name: FlutterUrl
  version: 1.0.0
  entry: $entryName
  url_schemes: [flutterurl, flutterurl-beta]
build:
  provider: prebuilt
targets:
  $os:
    formats: [distpkg]
updates:
  channel: stable
  repository: https://downloads.example.com/com.example.flutterurl/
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

      final client = DistributorClient.open(
        DistributorClientOptions(installRoot: installRoot.path),
      );
      ctrl = DesktopUpdateController(client);
      expect(ctrl.installInfo.urlSchemes, equals(['flutterurl', 'flutterurl-beta']));
      expect(ctrl.urlSchemes, equals(['flutterurl', 'flutterurl-beta']));
    } finally {
      ctrl?.dispose();
      if (tmp.existsSync()) tmp.deleteSync(recursive: true);
    }
  });

  test('DesktopUpdateController pauseDownload, resumeDownload, and cancelDownload while paused', () async {
    final cli = _tryFindMonorepoCli();
    if (cli == null || !isDesktopNativeSupported) return;

    final tmp = Directory.systemTemp.createTempSync('distributor-flutter-pause-');
    HttpServer? server;
    DesktopUpdateController? ctrl;
    try {
      final project = Directory(p.join(tmp.path, 'project'))..createSync();
      final repoDir = Directory(p.join(tmp.path, 'repo'))..createSync();
      final installRoot = Directory(p.join(tmp.path, 'installed'));
      final v1Dir = Directory(p.join(tmp.path, 'v1'))..createSync();
      final v2Dir = Directory(p.join(tmp.path, 'v2'))..createSync();
      final os = Platform.isWindows ? 'windows' : (Platform.isMacOS ? 'macos' : 'linux');
      final entryName = Platform.isWindows ? 'demo.exe' : 'demo';

      var prng = 0x33445566;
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
  id: com.example.flutterpause
  name: Flutter Pause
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

      final client = DistributorClient.open(DistributorClientOptions(installRoot: installRoot.path));
      ctrl = DesktopUpdateController(client);
      final evs = <DistributorEvent>[];
      final sub = ctrl.events.listen(evs.add);
      try {
        final info = await ctrl.checkForUpdates();
        expect(info?.hasUpdate, isTrue);

        // 1. Pause mid-download -> wait for Core paused stage -> cancel while paused -> returns cleanly to available.
        var pausedForCancel = false;
        var cancelledWhilePaused = false;
        void cancelListener() {
          final c = ctrl!;
          final pr = c.progress;
          if (!pausedForCancel && c.canPause && pr != null && pr.receivedBytes >= 48 * 1024) {
            pausedForCancel = true;
            expect(c.pauseDownload(), isTrue);
          }
          if (pausedForCancel && !cancelledWhilePaused && c.downloadStage == DownloadStage.paused) {
            cancelledWhilePaused = true;
            expect(c.phase, equals(UpdatePhase.paused));
            expect(c.isPaused, isTrue);
            expect(c.canResume, isTrue);
            expect(pr?.bytesPerSecond, equals(0.0));
            c.cancelDownload();
          }
        }

        ctrl.addListener(cancelListener);
        final firstOk = await ctrl.downloadUpdate();
        ctrl.removeListener(cancelListener);
        expect(
          firstOk,
          isFalse,
          reason:
              'pausedForCancel=$pausedForCancel cancelledWhilePaused=$cancelledWhilePaused phase=${ctrl.phase} stage=${ctrl.downloadStage} progress=${ctrl.progress} events=${evs.map((e) => e.type.name).toList()}',
        );
        expect(pausedForCancel, isTrue);
        expect(cancelledWhilePaused, isTrue);
        expect(ctrl.phase, equals(UpdatePhase.available));
        expect(ctrl.isPaused, isFalse);

        // Allow cancelled worker thread to release update lock and flush download_cancelled event.
        for (var i = 0; i < 40; i++) {
          ctrl.drainEvents();
          if (evs.any((e) => e.type == DistributorEventType.downloadCancelled)) break;
          await Future<void>.delayed(const Duration(milliseconds: 25));
        }
        expect(evs.any((e) => e.type == DistributorEventType.downloadCancelled), isTrue);

        // 2. Restart download (resumes from preserved .partial), pause again, resume to completion.
        var didPause = false;
        var didResume = false;
        final phases = <UpdatePhase>[];
        void resumeListener() {
          final c = ctrl!;
          phases.add(c.phase);
          final pr = c.progress;
          if (!didPause && c.canPause && pr != null && pr.receivedBytes >= 128 * 1024) {
            didPause = true;
            expect(c.pauseDownload(), isTrue);
          }
          if (didPause && !didResume && c.downloadStage == DownloadStage.paused) {
            didResume = true;
            expect(c.phase, equals(UpdatePhase.paused));
            expect(c.isPaused, isTrue);
            expect(c.canResume, isTrue);
            expect(pr?.bytesPerSecond, equals(0.0));
            expect(pr?.remainingSeconds, isNull);
            Future<void>.delayed(const Duration(milliseconds: 120), () {
              if (!c.isDisposed) expect(c.resumeDownload(), isTrue);
            });
          }
        }

        ctrl.addListener(resumeListener);
        final ok = await ctrl.downloadUpdate();
        ctrl.removeListener(resumeListener);
        ctrl.drainEvents();
        await Future<void>.delayed(const Duration(milliseconds: 20));

        expect(ok, isTrue);
        expect(didPause, isTrue);
        expect(didResume, isTrue);
        expect(phases, contains(UpdatePhase.paused));
        expect(ctrl.phase, equals(UpdatePhase.readyToApply));
        expect(ctrl.isPaused, isFalse);
        expect(rangeRequests, greaterThanOrEqualTo(2));
        expect(evs.any((e) => e.type == DistributorEventType.downloadPaused), isTrue);
        expect(evs.any((e) => e.type == DistributorEventType.downloadResumed), isTrue);
      } finally {
        await sub.cancel();
      }
    } finally {
      ctrl?.dispose();
      await server?.close(force: true);
      if (tmp.existsSync()) tmp.deleteSync(recursive: true);
    }
  });
}
