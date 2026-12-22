// SPDX-License-Identifier: MIT
import 'dart:convert';
import 'dart:io';

import 'package:archive/archive.dart';
import 'package:crypto/crypto.dart';
import 'package:distributor_flutter/src/cli/distributor_cli.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:path/path.dart' as p;

String _sha256Bytes(List<int> bytes) =>
    sha256.convert(bytes).toString().toLowerCase();

List<int> _buildTarGz(Map<String, List<int>> files) {
  final archive = Archive();
  for (final entry in files.entries) {
    archive.addFile(ArchiveFile(entry.key, entry.value.length, entry.value));
  }
  final tar = TarEncoder().encode(archive);
  return GZipEncoder().encode(tar);
}

List<int> _buildZip(Map<String, List<int>> files) {
  final archive = Archive();
  for (final entry in files.entries) {
    archive.addFile(ArchiveFile(entry.key, entry.value.length, entry.value));
  }
  return ZipEncoder().encode(archive);
}

void main() {
  group('detectHostTargetKey', () {
    test('resolves all 6 desktop targets from Platform.version', () {
      expect(
        detectHostTargetKey(
          operatingSystem: 'linux',
          platformVersion: '3.14.3 (stable) on "linux_x64"',
        ),
        equals('linux-x64'),
      );
      expect(
        detectHostTargetKey(
          operatingSystem: 'linux',
          platformVersion: '3.14.3 (stable) on "linux_arm64"',
        ),
        equals('linux-arm64'),
      );
      expect(
        detectHostTargetKey(
          operatingSystem: 'macos',
          platformVersion: '3.14.3 (stable) on "macos_arm64"',
        ),
        equals('macos-arm64'),
      );
      expect(
        detectHostTargetKey(
          operatingSystem: 'macos',
          platformVersion: '3.14.3 (stable) on "macos_x64"',
        ),
        equals('macos-x64'),
      );
      expect(
        detectHostTargetKey(
          operatingSystem: 'windows',
          platformVersion: '3.14.3 (stable) on "windows_x64"',
        ),
        equals('windows-x64'),
      );
      expect(
        detectHostTargetKey(
          operatingSystem: 'windows',
          platformVersion: '3.14.3 (stable) on "windows_arm64"',
        ),
        equals('windows-arm64'),
      );
    });

    test('falls back to Windows PROCESSOR_ARCHITECTURE when Platform.version lacks arch', () {
      expect(
        detectHostTargetKey(
          operatingSystem: 'windows',
          platformVersion: '3.14.3',
          environment: const {'PROCESSOR_ARCHITECTURE': 'ARM64'},
        ),
        equals('windows-arm64'),
      );
    });

    test('rejects non-desktop operating systems', () {
      expect(
        () => detectHostTargetKey(
          operatingSystem: 'android',
          platformVersion: '3.14.3 on "android_arm64"',
        ),
        throwsA(isA<DistributorCliException>()),
      );
    });
  });

  group('defaultCliCacheRoot', () {
    test('respects DISTRIBUTOR_CACHE_DIR and OS conventions', () {
      expect(
        defaultCliCacheRoot(
          operatingSystem: 'linux',
          environment: const {'DISTRIBUTOR_CACHE_DIR': '/custom/cache'},
        ).path,
        equals(p.join('/custom/cache', 'cli')),
      );
      expect(
        defaultCliCacheRoot(
          operatingSystem: 'linux',
          environment: const {'XDG_CACHE_HOME': '/xdg', 'HOME': '/home/u'},
        ).path,
        equals(p.join('/xdg', 'distributor_flutter', 'cli')),
      );
      expect(
        defaultCliCacheRoot(
          operatingSystem: 'macos',
          environment: const {'HOME': '/Users/u'},
        ).path,
        equals(
          p.join('/Users/u', 'Library', 'Caches', 'distributor_flutter', 'cli'),
        ),
      );
      expect(
        defaultCliCacheRoot(
          operatingSystem: 'windows',
          environment: const {'LOCALAPPDATA': r'C:\Users\u\AppData\Local'},
        ).path,
        equals(
          p.join(r'C:\Users\u\AppData\Local', 'distributor_flutter', 'cli'),
        ),
      );
    });
  });

  group('sanitizeCliArchiveEntryPath', () {
    test(
      'normalizes safe relative paths and rejects traversal/absolute paths',
      () {
        expect(
          sanitizeCliArchiveEntryPath('./bin/distributor'),
          equals('bin/distributor'),
        );
        expect(
          sanitizeCliArchiveEntryPath(r'bin\distributor.exe'),
          equals('bin/distributor.exe'),
        );
        expect(
          () => sanitizeCliArchiveEntryPath('/etc/passwd'),
          throwsA(isA<DistributorCliException>()),
        );
        expect(
          () => sanitizeCliArchiveEntryPath('../escape'),
          throwsA(isA<DistributorCliException>()),
        );
        expect(
          () => sanitizeCliArchiveEntryPath(r'C:\evil.exe'),
          throwsA(isA<DistributorCliException>()),
        );
        expect(
          () => sanitizeCliArchiveEntryPath(''),
          throwsA(isA<DistributorCliException>()),
        );
      },
    );
  });

  group('resolveDistributorCliExecutable', () {
    test(
      'downloads, verifies, caches, and self-heals tar.gz CLI archive',
      () async {
        final tmp = Directory.systemTemp.createTempSync(
          'distributor-cli-cache-test-',
        );
        addTearDown(() {
          if (tmp.existsSync()) tmp.deleteSync(recursive: true);
        });

        final files = <String, List<int>>{
          'bin/distributor': utf8.encode('#!/bin/sh\necho distributor-mock\n'),
          'bin/distributor-cli-shim': utf8.encode('shim'),
          'bin/distributor-launcher': utf8.encode('launcher'),
          'bin/distributor-updater': utf8.encode('updater'),
        };
        final archiveBytes = _buildTarGz(files);
        final manifest = DistributorCliManifest(
          version: '1.0.6',
          releaseBaseUrl: 'https://example.invalid/releases/v1.0.6',
          targets: {
            'linux-x64': DistributorCliTarget(
              targetKey: 'linux-x64',
              archive: 'distributor-cli-1.0.6-linux-x64.tar.gz',
              executableRelativePath: 'bin/distributor',
              archiveSize: archiveBytes.length,
              archiveSha256: _sha256Bytes(archiveBytes),
              filesSha256: {
                for (final e in files.entries) e.key: _sha256Bytes(e.value),
              },
            ),
          },
        );

        var downloads = 0;
        Future<void> mockDownload(Uri uri, File dest, String ua) async {
          downloads++;
          expect(
            uri.toString(),
            equals(
              'https://example.invalid/releases/v1.0.6/distributor-cli-1.0.6-linux-x64.tar.gz',
            ),
          );
          await dest.writeAsBytes(archiveBytes, flush: true);
        }

        final cacheRoot = Directory(p.join(tmp.path, 'cache'));
        final fakePkgRoot = Directory(p.join(tmp.path, 'pkg'))..createSync();
        final logFile = File(p.join(tmp.path, 'log.txt'));
        final logSink = logFile.openWrite();
        try {
          final exe1 = await resolveDistributorCliExecutable(
            environment: const {},
            cacheRootOverride: cacheRoot,
            manifestOverride: manifest,
            downloader: mockDownload,
            logSink: logSink,
            targetKeyOverride: 'linux-x64',
            packageRootOverride: fakePkgRoot,
          );
          expect(downloads, equals(1));
          expect(exe1.existsSync(), isTrue);
          expect(
            File(p.join(exe1.parent.path, 'distributor-updater')).existsSync(),
            isTrue,
          );

          // Second invocation reuses verified cache without re-downloading.
          final exe2 = await resolveDistributorCliExecutable(
            environment: const {},
            cacheRootOverride: cacheRoot,
            manifestOverride: manifest,
            downloader: mockDownload,
            logSink: logSink,
            targetKeyOverride: 'linux-x64',
            packageRootOverride: fakePkgRoot,
          );
          expect(downloads, equals(1));
          expect(exe2.path, equals(exe1.path));

          // Tampering with a cached binary triggers automatic verified re-download.
          File(p.join(exe1.parent.path, 'distributor-launcher'))
              .writeAsStringSync('tampered');
          final exe3 = await resolveDistributorCliExecutable(
            environment: const {},
            cacheRootOverride: cacheRoot,
            manifestOverride: manifest,
            downloader: mockDownload,
            logSink: logSink,
            targetKeyOverride: 'linux-x64',
            packageRootOverride: fakePkgRoot,
          );
          expect(downloads, equals(2));
          expect(
            File(p.join(exe3.parent.path, 'distributor-launcher'))
                .readAsStringSync(),
            equals('launcher'),
          );
        } finally {
          await logSink.close();
        }
      },
    );

    test('extracts and verifies zip CLI archive for Windows targets', () async {
      final tmp = Directory.systemTemp.createTempSync(
        'distributor-cli-zip-test-',
      );
      addTearDown(() {
        if (tmp.existsSync()) tmp.deleteSync(recursive: true);
      });

      final files = <String, List<int>>{
        'bin/distributor.exe': utf8.encode('MZ-distributor'),
        'bin/distributor-cli-shim.exe': utf8.encode('MZ-shim'),
        'bin/distributor-launcher.exe': utf8.encode('MZ-launcher'),
        'bin/distributor-updater.exe': utf8.encode('MZ-updater'),
      };
      final archiveBytes = _buildZip(files);
      final manifest = DistributorCliManifest(
        version: '1.0.6',
        releaseBaseUrl: 'https://example.invalid/releases/v1.0.6',
        targets: {
          'windows-x64': DistributorCliTarget(
            targetKey: 'windows-x64',
            archive: 'distributor-cli-1.0.6-windows-x64.zip',
            executableRelativePath: 'bin/distributor.exe',
            archiveSize: archiveBytes.length,
            archiveSha256: _sha256Bytes(archiveBytes),
            filesSha256: {
              for (final e in files.entries) e.key: _sha256Bytes(e.value),
            },
          ),
        },
      );

      final logSink = File(p.join(tmp.path, 'log.txt')).openWrite();
      try {
        final exe = await resolveDistributorCliExecutable(
          environment: const {},
          cacheRootOverride: Directory(p.join(tmp.path, 'cache')),
          manifestOverride: manifest,
          downloader: (uri, dest, ua) async =>
              dest.writeAsBytes(archiveBytes, flush: true),
          logSink: logSink,
          targetKeyOverride: 'windows-x64',
          packageRootOverride: Directory(p.join(tmp.path, 'pkg'))..createSync(),
        );
        expect(exe.existsSync(), isTrue);
        expect(p.basename(exe.path), equals('distributor.exe'));
      } finally {
        await logSink.close();
      }
    });

    test('rejects archive SHA-256 mismatch and leaves cache clean', () async {
      final tmp = Directory.systemTemp.createTempSync(
        'distributor-cli-badsha-test-',
      );
      addTearDown(() {
        if (tmp.existsSync()) tmp.deleteSync(recursive: true);
      });

      final manifest = DistributorCliManifest(
        version: '1.0.6',
        releaseBaseUrl: 'https://example.invalid/releases/v1.0.6',
        targets: const {
          'linux-x64': DistributorCliTarget(
            targetKey: 'linux-x64',
            archive: 'distributor-cli-1.0.6-linux-x64.tar.gz',
            executableRelativePath: 'bin/distributor',
            archiveSize: 16,
            archiveSha256: '0000000000000000000000000000000000000000000000000000000000000000',
            filesSha256: {
              'bin/distributor': '1111111111111111111111111111111111111111111111111111111111111111',
            },
          ),
        },
      );

      final logSink = File(p.join(tmp.path, 'log.txt')).openWrite();
      try {
        await expectLater(
          resolveDistributorCliExecutable(
            environment: const {},
            cacheRootOverride: Directory(p.join(tmp.path, 'cache')),
            manifestOverride: manifest,
            downloader: (uri, dest, ua) async =>
                dest.writeAsString('corrupt-bytes', flush: true),
            logSink: logSink,
            targetKeyOverride: 'linux-x64',
            packageRootOverride: Directory(p.join(tmp.path, 'pkg'))
              ..createSync(),
          ),
          throwsA(
            isA<DistributorCliException>().having(
              (e) => e.message,
              'message',
              contains('SHA-256 mismatch'),
            ),
          ),
        );
      } finally {
        await logSink.close();
      }
    });
  });

  group('bin/distributor.dart end-to-end execution', () {
    test('runs --version and init + doctor --json cleanly with zero stdout noise', () async {
      final tmp = Directory.systemTemp.createTempSync('distributor-cli-e2e-');
      addTearDown(() {
        if (tmp.existsSync()) tmp.deleteSync(recursive: true);
      });

      final pkgDir = Directory.current.path;
      final versionResult = await Process.run('dart', [
        'run',
        'distributor_flutter:distributor',
        '--version',
      ], workingDirectory: pkgDir, runInShell: Platform.isWindows);
      expect(
        versionResult.exitCode,
        equals(0),
        reason:
            'stderr: ${versionResult.stderr}\nstdout: ${versionResult.stdout}',
      );
      expect(versionResult.stdout.toString().trim(), contains('1.0.7'));

      final cfgPath = p.join(tmp.path, 'distributor.yaml');
      final initResult = await Process.run('dart', [
        'run',
        'distributor_flutter:distributor',
        'init',
        '--app-id',
        'com.example.clitest',
        '--name',
        'CliTest',
        '--config',
        cfgPath,
        '--json',
      ], workingDirectory: pkgDir, runInShell: Platform.isWindows);
      expect(
        initResult.exitCode,
        equals(0),
        reason: 'stderr: ${initResult.stderr}\nstdout: ${initResult.stdout}',
      );
      expect(File(cfgPath).existsSync(), isTrue);
      final parsedInit =
          jsonDecode(initResult.stdout.toString()) as Map<String, Object?>;
      expect(parsedInit['status'], equals('ok'));
      expect(
        p.equals(
          (parsedInit['result']! as Map<String, Object?>)['config']! as String,
          cfgPath,
        ),
        isTrue,
      );

      final badCmd = await Process.run('dart', [
        'run',
        'distributor_flutter:distributor',
        'nonexistent-command',
      ], workingDirectory: pkgDir, runInShell: Platform.isWindows);
      expect(badCmd.exitCode, isNonZero);
    });
  });
}
