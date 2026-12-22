// SPDX-License-Identifier: MIT
// Dart Native Assets build hook for package:distributor_flutter.
//
// Bundles ONLY the official libdistributor C ABI shared library for desktop
// targets (Windows, macOS, Linux). Never bundles the CLI or packaging engine,
// and emits zero assets on mobile/web targets.
//
// Resolution priority:
//   1. Explicit shared library path (`library_path` / `DISTRIBUTOR_LIBRARY_PATH`)
//   2. Explicit offline SDK directory (`sdk_dir` / `DISTRIBUTOR_SDK_DIR`)
//   3. Opt-in local build (`local_build: true` / `DISTRIBUTOR_LOCAL_BUILD=1`
//      or `build_from_source: true` / `DISTRIBUTOR_BUILD_FROM_SOURCE=1`)
//   4. Default: prebuilt SDK archive from GitHub Releases pinned by SHA-256 in
//      `DISTRIBUTOR_SDK.json` (cached in `outputDirectoryShared`).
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

    // 1. Explicit prebuilt shared library override (development / CI / offline).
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

    // 2. Explicit pre-extracted SDK prefix override (offline consumer / CI).
    final sdkDir = _define(defines, env, 'sdk_dir', 'DISTRIBUTOR_SDK_DIR');
    if (sdkDir != null) {
      final lib = _findInSdkPrefix(Directory(sdkDir), targetOS);
      if (lib == null) {
        throw StateError(
          'No libdistributor library found under SDK dir: $sdkDir',
        );
      }
      _emitAsset(input, output, lib);
      return;
    }

    // 3. Local monorepo build or opt-in build-from-source.
    final repoRoot = Directory(p.normalize(p.join(packageRoot.path, '..', '..')));
    final forceSourceBuild = _defineBool(
      defines,
      env,
      'build_from_source',
      'DISTRIBUTOR_BUILD_FROM_SOURCE',
    );
    final explicitLocalBuild = _defineOptionalBool(
      defines,
      env,
      'local_build',
      'DISTRIBUTOR_LOCAL_BUILD',
    );
    // Inside a Distributor source checkout, prefer an already-built native
    // library under build/<target>-{release,debug} unless local_build is
    // explicitly disabled (false). External pub.dev consumers never satisfy
    // _looksLikeMonorepo() and always use DISTRIBUTOR_SDK.json by default.
    if (!forceSourceBuild &&
        explicitLocalBuild != false &&
        _looksLikeMonorepo(repoRoot)) {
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
    if (forceSourceBuild || explicitLocalBuild == true) {
      final lib = await _buildFromSource(
        repoRoot: repoRoot,
        sharedOut: Directory.fromUri(input.outputDirectoryShared),
        targetOS: targetOS,
        arch: code.targetArchitecture,
        targetKey: targetKey,
        defines: defines,
        env: env,
      );
      _emitAsset(input, output, lib, trackDependency: false);
      return;
    }

    // 4. Default: official prebuilt Distributor SDK archive pinned in DISTRIBUTOR_SDK.json.
    final metaFile = File(p.join(packageRoot.path, 'DISTRIBUTOR_SDK.json'));
    if (!metaFile.existsSync()) {
      throw StateError(
        'Missing DISTRIBUTOR_SDK.json and no local override configured. '
        'Supply DISTRIBUTOR_LIBRARY_PATH, DISTRIBUTOR_SDK_DIR, or set '
        'hooks.user_defines.${input.packageName}.local_build: true.',
      );
    }
    output.dependencies.add(metaFile.uri);
    final meta =
        jsonDecode(metaFile.readAsStringSync()) as Map<String, Object?>;
    final lib = await _downloadPrebuiltSdk(
      meta: meta,
      packageName: input.packageName,
      targetKey: targetKey,
      targetOS: targetOS,
      cacheRoot: Directory.fromUri(input.outputDirectoryShared),
    );
    _emitAsset(input, output, lib, trackDependency: false);
  });
}

void _emitAsset(
  BuildInput input,
  BuildOutputBuilder output,
  File library, {
  bool trackDependency = true,
}) {
  // Dereference symlinks so consumers bundle the real binary bytes.
  final resolved = File(library.resolveSymbolicLinksSync());
  if (trackDependency) {
    output.dependencies.add(resolved.uri);
    if (library.path != resolved.path) {
      output.dependencies.add(library.uri);
    }
  }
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

bool? _defineOptionalBool(
  HookInputUserDefines defines,
  Map<String, String> env,
  String key,
  String envKey,
) {
  final dynamic v = defines[key];
  if (v is bool) return v;
  if (v is String) {
    final lower = v.trim().toLowerCase();
    if (lower == 'true' || lower == '1' || lower == 'yes' || lower == 'on') {
      return true;
    }
    if (lower == 'false' || lower == '0' || lower == 'no' || lower == 'off') {
      return false;
    }
  }
  final e = env[envKey]?.trim().toLowerCase();
  if (e == null || e.isEmpty) return null;
  if (e == 'true' || e == '1' || e == 'yes' || e == 'on') return true;
  if (e == 'false' || e == '0' || e == 'no' || e == 'off') return false;
  return null;
}

bool _defineBool(
  HookInputUserDefines defines,
  Map<String, String> env,
  String key,
  String envKey,
) =>
    _defineOptionalBool(defines, env, key, envKey) ?? false;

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
        p.join(prefix.path, 'libdistributor.so.1'),
        p.join(prefix.path, 'libdistributor.so'),
      ],
    OS.macOS => [
        p.join(prefix.path, 'lib', 'libdistributor.1.dylib'),
        p.join(prefix.path, 'lib', 'libdistributor.dylib'),
        p.join(prefix.path, 'libdistributor.1.dylib'),
        p.join(prefix.path, 'libdistributor.dylib'),
      ],
    OS.windows => [
        p.join(prefix.path, 'bin', 'distributor.dll'),
        p.join(prefix.path, 'distributor.dll'),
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
    throw StateError(
      'local_build / build_from_source requires a Distributor source checkout.',
    );
  }
  final vcpkgRoot = _define(defines, env, 'vcpkg_root', 'VCPKG_ROOT');
  if (vcpkgRoot == null) {
    throw StateError(
      'Building from source requires VCPKG_ROOT or hooks.user_defines.<pkg>.vcpkg_root.',
    );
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
    '-S',
    repoRoot.path,
    '-B',
    buildDir.path,
    '-G',
    'Ninja',
    '-DCMAKE_BUILD_TYPE=Release',
    '-DDISTRIBUTOR_BUILD_CLI=OFF',
    '-DDISTRIBUTOR_BUILD_TESTS=OFF',
    '-DCMAKE_TOOLCHAIN_FILE=${p.join(vcpkgRoot, 'scripts', 'buildsystems', 'vcpkg.cmake')}',
    '-DVCPKG_TARGET_TRIPLET=$triplet',
    '-DVCPKG_INSTALLED_DIR=${installRoot.path}',
  ]);
  if (configure.exitCode != 0) {
    throw StateError(
      'CMake configure failed:\n${configure.stdout}\n${configure.stderr}',
    );
  }
  final buildResult = await Process.run('cmake', [
    '--build',
    buildDir.path,
    '--target',
    'distributor_c_api',
  ]);
  if (buildResult.exitCode != 0) {
    throw StateError(
      'CMake build failed:\n${buildResult.stdout}\n${buildResult.stderr}',
    );
  }
  final lib = _findInBuildTree(buildDir, targetOS);
  if (lib == null) {
    throw StateError(
      'distributor_c_api built but library was not found in ${buildDir.path}',
    );
  }
  return lib;
}

Future<File> _downloadPrebuiltSdk({
  required Map<String, Object?> meta,
  required String packageName,
  required String targetKey,
  required OS targetOS,
  required Directory cacheRoot,
}) async {
  final version = meta['version'] as String;
  final baseUrl = meta['releaseBaseUrl'] as String;
  final targets = meta['targets'] as Map<String, Object?>;
  final target = targets[targetKey] as Map<String, Object?>?;
  if (target == null) {
    throw UnsupportedError(
      'No prebuilt Distributor SDK target for $targetKey. '
      'Supported targets: ${targets.keys.join(', ')}. '
      'Pass DISTRIBUTOR_LIBRARY_PATH, DISTRIBUTOR_SDK_DIR, or enable '
      'hooks.user_defines.$packageName.local_build: true.',
    );
  }
  final archiveName = target['archive'] as String;
  final relLib = _sanitizeArchiveEntryPath(
    target['libraryRelativePath'] as String,
  );
  final expectedArchiveSha =
      (target['archiveSha256'] as String).toLowerCase();
  final expectedLibSha = (target['librarySha256'] as String).toLowerCase();
  if (expectedArchiveSha.isEmpty || expectedLibSha.isEmpty) {
    throw StateError(
      'DISTRIBUTOR_SDK.json for $targetKey does not have published SHA-256 pins yet. '
      'Pass DISTRIBUTOR_LIBRARY_PATH, DISTRIBUTOR_SDK_DIR, or set '
      'hooks.user_defines.$packageName.local_build: true.',
    );
  }

  final targetCache =
      Directory(p.join(cacheRoot.path, 'distributor-sdk-$version-$targetKey'));
  final stagedLib = File(p.join(targetCache.path, p.basename(relLib)));
  if (stagedLib.existsSync() && await _sha256File(stagedLib) == expectedLibSha) {
    return stagedLib;
  }

  targetCache.createSync(recursive: true);
  final archiveFile = File(p.join(targetCache.path, archiveName));
  if (!archiveFile.existsSync() ||
      await _sha256File(archiveFile) != expectedArchiveSha) {
    final uri = Uri.parse('$baseUrl/$archiveName');
    await _downloadFile(
      uri: uri,
      destination: archiveFile,
      userAgent: '$packageName-native-assets-hook/$version',
    );
    final actual = await _sha256File(archiveFile);
    if (actual != expectedArchiveSha) {
      if (archiveFile.existsSync()) archiveFile.deleteSync();
      throw StateError(
        'Downloaded SDK archive SHA-256 mismatch for $archiveName: '
        'expected $expectedArchiveSha, got $actual',
      );
    }
  }

  final bytes = await archiveFile.readAsBytes();
  final Archive archive = archiveName.endsWith('.zip')
      ? ZipDecoder().decodeBytes(bytes)
      : TarDecoder().decodeBytes(GZipDecoder().decodeBytes(bytes));

  for (final entry in archive.files) {
    if (!entry.isFile) continue;
    final normalized = _sanitizeArchiveEntryPath(entry.name);
    if (normalized == relLib || normalized.endsWith('/$relLib')) {
      final tmpLib = File('${stagedLib.path}.part.$pid');
      try {
        await tmpLib.writeAsBytes(entry.content as List<int>, flush: true);
        final actual = await _sha256File(tmpLib);
        if (actual != expectedLibSha) {
          throw StateError(
            'Extracted library SHA-256 mismatch for $relLib: '
            'expected $expectedLibSha, got $actual',
          );
        }
        if (targetOS != OS.windows && !Platform.isWindows) {
          Process.runSync('chmod', ['0755', tmpLib.path]);
        }
        if (stagedLib.existsSync()) {
          stagedLib.deleteSync();
        }
        tmpLib.renameSync(stagedLib.path);
      } finally {
        if (tmpLib.existsSync()) {
          tmpLib.deleteSync();
        }
      }
      // Clean up the downloaded archive once the verified library is staged.
      if (archiveFile.existsSync()) {
        archiveFile.deleteSync();
      }
      return stagedLib;
    }
  }
  throw StateError('Library $relLib not found inside $archiveName');
}

Future<void> _downloadFile({
  required Uri uri,
  required File destination,
  required String userAgent,
}) async {
  final partFile = File('${destination.path}.part.$pid');
  final client = HttpClient()
    ..userAgent = userAgent
    ..connectionTimeout = const Duration(seconds: 30)
    ..findProxy = HttpClient.findProxyFromEnvironment;
  try {
    final req = await client.getUrl(uri);
    final res = await req.close();
    if (res.statusCode != HttpStatus.ok) {
      await res.drain<void>();
      throw StateError('Failed to download $uri (HTTP ${res.statusCode})');
    }
    final sink = partFile.openWrite();
    try {
      await res.pipe(sink);
    } catch (_) {
      await sink.close();
      rethrow;
    }
    if (destination.existsSync()) {
      destination.deleteSync();
    }
    partFile.renameSync(destination.path);
  } catch (_) {
    if (partFile.existsSync()) {
      partFile.deleteSync();
    }
    rethrow;
  } finally {
    client.close(force: true);
  }
}

String _sanitizeArchiveEntryPath(String rawName) {
  var normalized = rawName.replaceAll('\\', '/');
  while (normalized.startsWith('./')) {
    normalized = normalized.substring(2);
  }
  if (normalized.isEmpty ||
      normalized.startsWith('/') ||
      RegExp(r'^[A-Za-z]:').hasMatch(normalized)) {
    throw StateError('Refusing unsafe archive entry path: $rawName');
  }
  for (final segment in normalized.split('/')) {
    if (segment == '..') {
      throw StateError('Refusing path traversal archive entry: $rawName');
    }
  }
  return normalized;
}

Future<String> _sha256File(File file) async {
  final digest = await sha256.bind(file.openRead()).first;
  return digest.toString().toLowerCase();
}
