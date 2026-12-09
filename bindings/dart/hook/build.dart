// SPDX-License-Identifier: MIT
// Dart Native Assets build hook for package:distributor.
//
// Bundles ONLY the official libdistributor C ABI shared library for desktop
// targets (Windows, macOS, Linux). Never bundles the CLI or packaging engine,
// and emits zero assets on mobile/web targets.
import 'dart:convert';
import 'dart:io';

import 'package:archive/archive.dart';
import 'package:code_assets/code_assets.dart';
import 'package:crypto/crypto.dart';
import 'package:hooks/hooks.dart';
import 'package:path/path.dart' as p;

const _assetName = 'src/bindings/distributor_c_api.g.dart';

Future<void> main(List<String> args) async {
  await build(args, (input, output) async {
    if (!input.config.buildCodeAssets) {
      return;
    }

    final code = input.config.code;
    final targetOS = code.targetOS;
    if (targetOS != OS.linux &&
        targetOS != OS.windows &&
        targetOS != OS.macOS) {
      return;
    }

    final targetKey = _targetKey(targetOS, code.targetArchitecture);
    final packageRoot = Directory.fromUri(input.packageRoot);
    final defines = input.userDefines;
    final env = Platform.environment;

    // 1. Explicit prebuilt shared library override (development / CI).
    final explicitLib =
        _define(defines, env, 'library_path', 'DISTRIBUTOR_LIBRARY_PATH');
    if (explicitLib != null) {
      final lib = File(explicitLib);
      if (!lib.existsSync()) {
        throw StateError('DISTRIBUTOR_LIBRARY_PATH does not exist: $explicitLib');
      }
      _emitAsset(input, output, lib);
      return;
    }

    // 2. Explicit installed SDK prefix override (offline consumer / CI).
    final sdkDir = _define(defines, env, 'sdk_dir', 'DISTRIBUTOR_SDK_DIR');
    if (sdkDir != null) {
      final lib = _findInSdkPrefix(Directory(sdkDir), targetOS);
      if (lib == null) {
        throw StateError('No libdistributor library found under SDK dir: $sdkDir');
      }
      _emitAsset(input, output, lib);
      return;
    }

    // 3. Monorepo in-tree build detection (release preferred, then debug).
    final repoRoot = Directory(p.normalize(p.join(packageRoot.path, '..', '..')));
    if (_looksLikeMonorepo(repoRoot)) {
      for (final buildType in const ['release', 'debug']) {
        final buildDir = Directory(
          p.join(repoRoot.path, 'build', '$targetKey-$buildType'),
        );
        final lib = _findInBuildTree(buildDir, targetOS);
        if (lib != null) {
          _emitAsset(input, output, lib);
          return;
        }
      }
    }

    // 4. Opt-in source build via CMake + vcpkg (builds ONLY distributor_c_api).
    final buildFromSource =
        _define(defines, env, 'build_from_source', 'DISTRIBUTOR_BUILD_FROM_SOURCE');
    if (buildFromSource == 'true' || buildFromSource == '1') {
      final lib = await _buildFromSource(
        repoRoot: repoRoot,
        sharedOut: Directory.fromUri(input.outputDirectoryShared),
        targetOS: targetOS,
        arch: code.targetArchitecture,
        targetKey: targetKey,
        defines: defines,
        env: env,
      );
      _emitAsset(input, output, lib);
      return;
    }

    // 5. Official prebuilt Distributor SDK archive (pinned in DISTRIBUTOR_SDK.json).
    final metaFile = File(p.join(packageRoot.path, 'DISTRIBUTOR_SDK.json'));
    if (!metaFile.existsSync()) {
      throw StateError(
        'Missing DISTRIBUTOR_SDK.json and no local libdistributor found. '
        'Pass DISTRIBUTOR_LIBRARY_PATH, DISTRIBUTOR_SDK_DIR, or build the native library first.',
      );
    }
    output.dependencies.add(metaFile.uri);
    final meta = jsonDecode(metaFile.readAsStringSync()) as Map<String, Object?>;
    final lib = await _downloadPrebuiltSdk(
      meta: meta,
      targetKey: targetKey,
      targetOS: targetOS,
      cacheRoot: Directory.fromUri(input.outputDirectoryShared),
    );
    _emitAsset(input, output, lib);
  });
}

void _emitAsset(BuildInput input, BuildOutputBuilder output, File library) {
  // Dereference symlinks so consumers bundle the real binary bytes.
  final resolved = File(library.resolveSymbolicLinksSync());
  output.dependencies.add(resolved.uri);
  output.assets.code.add(
    CodeAsset(
      package: input.packageName,
      name: _assetName,
      linkMode: DynamicLoadingBundled(),
      file: resolved.uri,
    ),
  );
}

String? _define(
  HookInputUserDefines defines,
  Map<String, String> env,
  String key,
  String envKey,
) {
  final dynamic v = defines[key];
  if (v is String && v.isNotEmpty) return v;
  final e = env[envKey];
  if (e != null && e.isNotEmpty) return e;
  return null;
}

String _targetKey(OS os, Architecture arch) {
  final osName = switch (os) {
    OS.linux => 'linux',
    OS.macOS => 'macos',
    OS.windows => 'windows',
    _ => throw UnsupportedError('Unsupported desktop OS: $os'),
  };
  final archName = switch (arch) {
    Architecture.x64 => 'x64',
    Architecture.arm64 => 'arm64',
    _ => throw UnsupportedError('Unsupported architecture: $arch'),
  };
  return '$osName-$archName';
}

bool _looksLikeMonorepo(Directory dir) =>
    File(p.join(dir.path, 'CMakeLists.txt')).existsSync() &&
    File(p.join(dir.path, 'bindings', 'c', 'CMakeLists.txt')).existsSync();

File? _findInBuildTree(Directory buildDir, OS os) {
  if (!buildDir.existsSync()) return null;
  final candidates = switch (os) {
    OS.linux => [
        p.join(buildDir.path, 'lib', 'libdistributor.so.1'),
        p.join(buildDir.path, 'lib', 'libdistributor.so'),
      ],
    OS.macOS => [
        p.join(buildDir.path, 'lib', 'libdistributor.1.dylib'),
        p.join(buildDir.path, 'lib', 'libdistributor.dylib'),
      ],
    OS.windows => [
        p.join(buildDir.path, 'bin', 'distributor.dll'),
        p.join(buildDir.path, 'bin', 'Release', 'distributor.dll'),
      ],
    _ => const <String>[],
  };
  for (final c in candidates) {
    final f = File(c);
    if (f.existsSync()) return f;
  }
  return null;
}

File? _findInSdkPrefix(Directory prefix, OS os) {
  if (!prefix.existsSync()) return null;
  final candidates = switch (os) {
    OS.linux => [
        p.join(prefix.path, 'lib', 'libdistributor.so.1'),
        p.join(prefix.path, 'lib', 'libdistributor.so'),
      ],
    OS.macOS => [
        p.join(prefix.path, 'lib', 'libdistributor.1.dylib'),
        p.join(prefix.path, 'lib', 'libdistributor.dylib'),
      ],
    OS.windows => [
        p.join(prefix.path, 'bin', 'distributor.dll'),
      ],
    _ => const <String>[],
  };
  for (final c in candidates) {
    final f = File(c);
    if (f.existsSync()) return f;
  }
  return null;
}

Future<File> _buildFromSource({
  required Directory repoRoot,
  required Directory sharedOut,
  required OS targetOS,
  required Architecture arch,
  required String targetKey,
  required HookInputUserDefines defines,
  required Map<String, String> env,
}) async {
  if (!_looksLikeMonorepo(repoRoot)) {
    throw StateError('build_from_source requires a Distributor source checkout.');
  }
  final vcpkgRoot = _define(defines, env, 'vcpkg_root', 'VCPKG_ROOT');
  if (vcpkgRoot == null) {
    throw StateError('build_from_source requires VCPKG_ROOT or vcpkg_root user-define.');
  }
  final archSlug = arch == Architecture.arm64 ? 'arm64' : 'x64';
  final osTriplet = switch (targetOS) {
    OS.linux => 'linux',
    OS.macOS => 'osx',
    OS.windows => 'windows',
    _ => throw UnsupportedError('Unsupported OS'),
  };
  final triplet = '$archSlug-$osTriplet-distributor';
  final buildDir = Directory(p.join(sharedOut.path, 'cmake-$targetKey-release'));
  final installRoot = Directory(p.join(sharedOut.path, 'vcpkg_installed'));

  final configure = await Process.run('cmake', [
    '-S', repoRoot.path,
    '-B', buildDir.path,
    '-G', 'Ninja',
    '-DCMAKE_BUILD_TYPE=Release',
    '-DDISTRIBUTOR_BUILD_CLI=OFF',
    '-DDISTRIBUTOR_BUILD_TESTS=OFF',
    '-DCMAKE_TOOLCHAIN_FILE=${p.join(vcpkgRoot, 'scripts', 'buildsystems', 'vcpkg.cmake')}',
    '-DVCPKG_TARGET_TRIPLET=$triplet',
    '-DVCPKG_INSTALLED_DIR=${installRoot.path}',
  ]);
  if (configure.exitCode != 0) {
    throw StateError('CMake configure failed:\n${configure.stdout}\n${configure.stderr}');
  }
  final build = await Process.run('cmake', [
    '--build', buildDir.path,
    '--target', 'distributor_c_api',
  ]);
  if (build.exitCode != 0) {
    throw StateError('CMake build failed:\n${build.stdout}\n${build.stderr}');
  }
  final lib = _findInBuildTree(buildDir, targetOS);
  if (lib == null) {
    throw StateError('distributor_c_api built but library was not found in ${buildDir.path}');
  }
  return lib;
}

Future<File> _downloadPrebuiltSdk({
  required Map<String, Object?> meta,
  required String targetKey,
  required OS targetOS,
  required Directory cacheRoot,
}) async {
  final version = meta['version'] as String;
  final baseUrl = meta['releaseBaseUrl'] as String;
  final targets = meta['targets'] as Map<String, Object?>;
  final target = targets[targetKey] as Map<String, Object?>?;
  if (target == null) {
    throw UnsupportedError('No prebuilt Distributor SDK target for $targetKey');
  }
  final archiveName = target['archive'] as String;
  final relLib = target['libraryRelativePath'] as String;
  final expectedArchiveSha = (target['archiveSha256'] as String).toLowerCase();
  final expectedLibSha = (target['librarySha256'] as String).toLowerCase();
  if (expectedArchiveSha.isEmpty || expectedLibSha.isEmpty) {
    throw StateError(
      'DISTRIBUTOR_SDK.json for $targetKey does not have published SHA-256 pins yet. '
      'Build the native library locally (`cmake --preset $targetKey-release`) or pass '
      'DISTRIBUTOR_LIBRARY_PATH / DISTRIBUTOR_SDK_DIR.',
    );
  }

  final targetCache = Directory(p.join(cacheRoot.path, 'distributor-sdk-$version-$targetKey'));
  final stagedLib = File(p.join(targetCache.path, p.basename(relLib)));
  if (stagedLib.existsSync() && _sha256File(stagedLib) == expectedLibSha) {
    return stagedLib;
  }

  targetCache.createSync(recursive: true);
  final archiveFile = File(p.join(targetCache.path, archiveName));
  if (!archiveFile.existsSync() || _sha256File(archiveFile) != expectedArchiveSha) {
    final uri = Uri.parse('$baseUrl/$archiveName');
    final client = HttpClient();
    try {
      final req = await client.getUrl(uri);
      final res = await req.close();
      if (res.statusCode != 200) {
        throw StateError('Failed to download $uri (HTTP ${res.statusCode})');
      }
      final sink = archiveFile.openWrite();
      await res.pipe(sink);
    } finally {
      client.close();
    }
    final actual = _sha256File(archiveFile);
    if (actual != expectedArchiveSha) {
      archiveFile.deleteSync();
      throw StateError(
        'Downloaded SDK archive SHA-256 mismatch: expected $expectedArchiveSha, got $actual',
      );
    }
  }

  final bytes = archiveFile.readAsBytesSync();
  final Archive archive = archiveName.endsWith('.zip')
      ? ZipDecoder().decodeBytes(bytes)
      : TarDecoder().decodeBytes(GZipDecoder().decodeBytes(bytes));

  for (final entry in archive.files) {
    if (!entry.isFile) continue;
    final normalized = entry.name.replaceAll('\\', '/');
    if (normalized.endsWith('/$relLib') || normalized == relLib) {
      stagedLib.writeAsBytesSync(entry.content as List<int>, flush: true);
      final actual = _sha256File(stagedLib);
      if (actual != expectedLibSha) {
        stagedLib.deleteSync();
        throw StateError(
          'Extracted library SHA-256 mismatch: expected $expectedLibSha, got $actual',
        );
      }
      return stagedLib;
    }
  }
  throw StateError('Library $relLib not found inside $archiveName');
}

String _sha256File(File file) => sha256.convert(file.readAsBytesSync()).toString().toLowerCase();
