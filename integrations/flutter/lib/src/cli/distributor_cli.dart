// SPDX-License-Identifier: MIT
// Pure-Dart CLI runner for `distributor` (zero `package:flutter` imports so
// `dart run distributor_flutter:distributor`, `flutter pub global activate`,
// and `dart install` work natively under the standalone Dart VM).

import 'dart:async';
import 'dart:convert';
import 'dart:io';
import 'dart:isolate';

import 'package:archive/archive.dart';
import 'package:crypto/crypto.dart';
import 'package:path/path.dart' as p;

import 'cli_manifest.g.dart';

/// Standard POSIX exit code for configuration / environment errors (`EX_CONFIG`).
const int _exitCodeConfig = 78;

/// Standard POSIX exit code for internal software errors (`EX_SOFTWARE`).
const int _exitCodeSoftware = 70;

/// Exception raised when the native `distributor` CLI toolchain cannot be
/// resolved, downloaded, or verified.
class DistributorCliException implements Exception {
  const DistributorCliException(
    this.message, {
    this.exitCode = _exitCodeSoftware,
  });

  final String message;
  final int exitCode;

  @override
  String toString() => 'DistributorCliException: $message';
}

/// Pinned prebuilt archive metadata for a single host `<os>-<arch>` target.
class DistributorCliTarget {
  const DistributorCliTarget({
    required this.targetKey,
    required this.archive,
    required this.executableRelativePath,
    required this.archiveSize,
    required this.archiveSha256,
    required this.filesSha256,
  });

  factory DistributorCliTarget.fromJson(
    String targetKey,
    Map<String, Object?> json,
  ) {
    final archive = json['archive'];
    final executableRelativePath = json['executableRelativePath'];
    final archiveSha256 = json['archiveSha256'];
    final rawSize = json['archiveSize'];
    final rawFiles = json['filesSha256'];
    if (archive is! String ||
        archive.isEmpty ||
        executableRelativePath is! String ||
        executableRelativePath.isEmpty ||
        archiveSha256 is! String ||
        rawFiles is! Map<Object?, Object?>) {
      throw DistributorCliException(
        'Malformed CLI target entry "$targetKey" in DISTRIBUTOR_CLI.json.',
        exitCode: _exitCodeConfig,
      );
    }

    final files = <String, String>{};
    for (final entry in rawFiles.entries) {
      final k = entry.key;
      final v = entry.value;
      if (k is! String || v is! String) {
        throw DistributorCliException(
          'Malformed filesSha256 entry in CLI target "$targetKey".',
          exitCode: _exitCodeConfig,
        );
      }
      files[sanitizeCliArchiveEntryPath(k)] = v.toLowerCase();
    }

    return DistributorCliTarget(
      targetKey: targetKey,
      archive: archive,
      executableRelativePath: sanitizeCliArchiveEntryPath(
        executableRelativePath,
      ),
      archiveSize: rawSize is int ? rawSize : 0,
      archiveSha256: archiveSha256.toLowerCase(),
      filesSha256: Map<String, String>.unmodifiable(files),
    );
  }

  final String targetKey;
  final String archive;
  final String executableRelativePath;
  final int archiveSize;
  final String archiveSha256;
  final Map<String, String> filesSha256;

  bool get hasPublishedPins =>
      archiveSha256.isNotEmpty &&
      filesSha256.isNotEmpty &&
      filesSha256.values.every((sha) => sha.isNotEmpty);
}

/// Parsed representation of `DISTRIBUTOR_CLI.json`.
class DistributorCliManifest {
  const DistributorCliManifest({
    required this.version,
    required this.releaseBaseUrl,
    required this.targets,
  });

  factory DistributorCliManifest.parse(String rawJson) {
    final Object? decoded;
    try {
      decoded = jsonDecode(rawJson);
    } on FormatException catch (e) {
      throw DistributorCliException(
        'Invalid DISTRIBUTOR_CLI.json: ${e.message}',
        exitCode: _exitCodeConfig,
      );
    }
    if (decoded is! Map<Object?, Object?>) {
      throw const DistributorCliException(
        'DISTRIBUTOR_CLI.json root must be a JSON object.',
        exitCode: _exitCodeConfig,
      );
    }
    final version = decoded['version'];
    final releaseBaseUrl = decoded['releaseBaseUrl'];
    final rawTargets = decoded['targets'];
    if (version is! String ||
        version.isEmpty ||
        releaseBaseUrl is! String ||
        releaseBaseUrl.isEmpty ||
        rawTargets is! Map<Object?, Object?>) {
      throw const DistributorCliException(
        'DISTRIBUTOR_CLI.json is missing version, releaseBaseUrl, or targets.',
        exitCode: _exitCodeConfig,
      );
    }
    final targets = <String, DistributorCliTarget>{};
    for (final entry in rawTargets.entries) {
      final key = entry.key;
      final value = entry.value;
      if (key is! String || value is! Map<Object?, Object?>) {
        continue;
      }
      targets[key] = DistributorCliTarget.fromJson(
        key,
        value.cast<String, Object?>(),
      );
    }
    return DistributorCliManifest(
      version: version,
      releaseBaseUrl: releaseBaseUrl.endsWith('/')
          ? releaseBaseUrl.substring(0, releaseBaseUrl.length - 1)
          : releaseBaseUrl,
      targets: Map<String, DistributorCliTarget>.unmodifiable(targets),
    );
  }

  final String version;
  final String releaseBaseUrl;
  final Map<String, DistributorCliTarget> targets;
}

/// Callback signature used to download a remote CLI archive to [destination].
typedef CliArchiveDownloader = Future<void> Function(
  Uri uri,
  File destination,
  String userAgent,
);

/// Detects the current desktop host target key (`<os>-<arch>`), e.g.
/// `linux-x64`, `linux-arm64`, `macos-arm64`, `macos-x64`, `windows-x64`,
/// or `windows-arm64`.
String detectHostTargetKey({
  String? operatingSystem,
  String? platformVersion,
  Map<String, String>? environment,
}) {
  final os = (operatingSystem ?? Platform.operatingSystem).toLowerCase();
  final osSlug = switch (os) {
    'linux' => 'linux',
    'macos' => 'macos',
    'windows' => 'windows',
    _ => throw DistributorCliException(
      'The distributor CLI only runs on desktop hosts '
      '(Windows, macOS, Linux); current OS is "$os".',
      exitCode: _exitCodeConfig,
    ),
  };

  final version = platformVersion ?? Platform.version;
  final archSlug = _detectArchitectureSlug(
    osSlug: osSlug,
    platformVersion: version,
    environment: environment ?? Platform.environment,
  );
  return '$osSlug-$archSlug';
}

String _detectArchitectureSlug({
  required String osSlug,
  required String platformVersion,
  required Map<String, String> environment,
}) {
  // Dart's Platform.version embeds `on "<os>_<arch>"` (e.g. `on "macos_arm64"`).
  final match = RegExp(
    r'on\s+"[a-z]+_([a-z0-9_]+)"',
    caseSensitive: false,
  ).firstMatch(platformVersion);
  if (match != null) {
    final token = match.group(1)!.toLowerCase();
    if (token == 'arm64' || token == 'aarch64') return 'arm64';
    if (token == 'x64' || token == 'x86_64' || token == 'amd64') return 'x64';
  }

  if (osSlug == 'windows') {
    final procArch =
        (environment['PROCESSOR_ARCHITEW6432'] ??
                environment['PROCESSOR_ARCHITECTURE'] ??
                '')
            .trim()
            .toUpperCase();
    if (procArch == 'ARM64') return 'arm64';
    if (procArch == 'AMD64' || procArch == 'X64') return 'x64';
  } else {
    try {
      final result = Process.runSync('uname', const ['-m']);
      if (result.exitCode == 0) {
        final machine = result.stdout.toString().trim().toLowerCase();
        if (machine == 'arm64' || machine == 'aarch64') return 'arm64';
        if (machine == 'x86_64' || machine == 'amd64') return 'x64';
      }
    } on ProcessException {
      // Fall through to error below.
    }
  }

  throw DistributorCliException(
    'Unable to determine supported CPU architecture (x64 or arm64) from '
    'Platform.version="$platformVersion".',
    exitCode: _exitCodeConfig,
  );
}

/// Computes the per-user persistent cache directory for downloaded CLI toolchains.
Directory defaultCliCacheRoot({
  String? operatingSystem,
  Map<String, String>? environment,
  String packageName = 'distributor_flutter',
}) {
  final env = environment ?? Platform.environment;
  final override = env['DISTRIBUTOR_CACHE_DIR']?.trim();
  if (override != null && override.isNotEmpty) {
    return Directory(p.join(override, 'cli'));
  }

  final os = (operatingSystem ?? Platform.operatingSystem).toLowerCase();
  if (os == 'windows') {
    final localAppData = env['LOCALAPPDATA']?.trim();
    if (localAppData != null && localAppData.isNotEmpty) {
      return Directory(p.join(localAppData, packageName, 'cli'));
    }
    final userProfile = env['USERPROFILE']?.trim();
    if (userProfile != null && userProfile.isNotEmpty) {
      return Directory(
        p.join(userProfile, 'AppData', 'Local', packageName, 'cli'),
      );
    }
  } else if (os == 'macos') {
    final home = env['HOME']?.trim();
    if (home != null && home.isNotEmpty) {
      return Directory(p.join(home, 'Library', 'Caches', packageName, 'cli'));
    }
  } else {
    final xdgCache = env['XDG_CACHE_HOME']?.trim();
    if (xdgCache != null && xdgCache.isNotEmpty) {
      return Directory(p.join(xdgCache, packageName, 'cli'));
    }
    final home = env['HOME']?.trim();
    if (home != null && home.isNotEmpty) {
      return Directory(p.join(home, '.cache', packageName, 'cli'));
    }
  }

  return Directory(p.join(Directory.systemTemp.path, packageName, 'cli'));
}

/// Validates and normalizes an archive member path, rejecting path traversal,
/// absolute paths, and Windows drive-letter prefixes.
String sanitizeCliArchiveEntryPath(String rawName) {
  var normalized = rawName.replaceAll('\\', '/');
  while (normalized.startsWith('./')) {
    normalized = normalized.substring(2);
  }
  if (normalized.isEmpty ||
      normalized.startsWith('/') ||
      RegExp(r'^[A-Za-z]:').hasMatch(normalized)) {
    throw DistributorCliException(
      'Refusing unsafe archive entry path: $rawName',
    );
  }
  for (final segment in normalized.split('/')) {
    if (segment == '..') {
      throw DistributorCliException(
        'Refusing path traversal archive entry: $rawName',
      );
    }
  }
  return normalized;
}

/// Resolves the path to the native `distributor` executable for the current host.
///
/// Resolution priority:
///   1. `DISTRIBUTOR_CLI_BIN` (explicit path to `distributor` / `distributor.exe`)
///   2. `DISTRIBUTOR_CLI_DIR` (explicit directory containing `distributor` + stubs)
///   3. `DISTRIBUTOR_SDK_DIR` (explicit extracted SDK prefix containing `bin/distributor`)
///   4. Monorepo build tree (`build/<target>-{release,debug}/bin/distributor`) when
///      running directly from a `distributor` source checkout
///   5. SHA-256-verified prebuilt CLI archive pinned in `DISTRIBUTOR_CLI.json`
///      (cached under [defaultCliCacheRoot] and downloaded on first use)
Future<File> resolveDistributorCliExecutable({
  Map<String, String>? environment,
  Directory? cacheRootOverride,
  DistributorCliManifest? manifestOverride,
  CliArchiveDownloader? downloader,
  IOSink? logSink,
  String? targetKeyOverride,
  Directory? packageRootOverride,
  String packageName = 'distributor_flutter',
}) async {
  final env = environment ?? Platform.environment;
  final sink = logSink ?? stderr;
  final targetKey = targetKeyOverride ?? detectHostTargetKey(environment: env);
  final isWindowsTarget = targetKey.startsWith('windows-');
  final exeName = isWindowsTarget ? 'distributor.exe' : 'distributor';

  // 1. Explicit executable path override.
  final explicitBin = env['DISTRIBUTOR_CLI_BIN']?.trim();
  if (explicitBin != null && explicitBin.isNotEmpty) {
    final f = File(explicitBin);
    if (!f.existsSync()) {
      throw DistributorCliException(
        'DISTRIBUTOR_CLI_BIN does not exist: $explicitBin',
        exitCode: _exitCodeConfig,
      );
    }
    return f;
  }

  // 2. Explicit CLI directory override.
  final explicitDir = env['DISTRIBUTOR_CLI_DIR']?.trim();
  if (explicitDir != null && explicitDir.isNotEmpty) {
    final f = _findCliInDir(Directory(explicitDir), exeName);
    if (f == null) {
      throw DistributorCliException(
        'No $exeName executable found under DISTRIBUTOR_CLI_DIR: $explicitDir',
        exitCode: _exitCodeConfig,
      );
    }
    return f;
  }

  // 3. Explicit offline SDK prefix override (if it also contains bin/distributor).
  final sdkDir = env['DISTRIBUTOR_SDK_DIR']?.trim();
  if (sdkDir != null && sdkDir.isNotEmpty) {
    final f = _findCliInDir(Directory(sdkDir), exeName);
    if (f != null) {
      return f;
    }
  }

  // 4. Local monorepo build tree when running from a Distributor checkout.
  final packageRoot =
      packageRootOverride ?? await _resolvePackageRoot(packageName);
  if (packageRoot != null) {
    final repoRoot = Directory(
      p.normalize(p.join(packageRoot.path, '..', '..')),
    );
    if (_looksLikeMonorepo(repoRoot)) {
      for (final buildType in const ['release', 'debug']) {
        final buildDir = Directory(
          p.join(repoRoot.path, 'build', '$targetKey-$buildType'),
        );
        final localExe = _findCompleteLocalBuildCli(
          buildDir,
          isWindowsTarget: isWindowsTarget,
        );
        if (localExe != null) {
          return localExe;
        }
      }
    }
  }

  // 5. Default: prebuilt SHA-256-verified CLI toolchain from GitHub Releases.
  final manifest =
      manifestOverride ??
      await loadDistributorCliManifest(
        environment: env,
        packageRoot: packageRoot,
      );
  final target = manifest.targets[targetKey];
  if (target == null) {
    throw DistributorCliException(
      'No prebuilt distributor CLI bundle for "$targetKey". '
      'Supported targets: ${manifest.targets.keys.join(', ')}. '
      'Set DISTRIBUTOR_CLI_BIN or DISTRIBUTOR_CLI_DIR to use a custom build.',
      exitCode: _exitCodeConfig,
    );
  }
  if (!target.hasPublishedPins) {
    throw DistributorCliException(
      'DISTRIBUTOR_CLI.json for "$targetKey" does not have published SHA-256 '
      'pins yet. Build locally and set DISTRIBUTOR_CLI_BIN or '
      'DISTRIBUTOR_CLI_DIR.',
      exitCode: _exitCodeConfig,
    );
  }

  final cacheRoot =
      cacheRootOverride ??
      defaultCliCacheRoot(environment: env, packageName: packageName);
  final installDir = Directory(
    p.join(cacheRoot.path, manifest.version, targetKey),
  );
  final stagedExe = File(
    p.joinAll([installDir.path, ...target.executableRelativePath.split('/')]),
  );

  if (await _verifyInstalledToolchain(installDir, target)) {
    return stagedExe;
  }

  return _downloadAndStageCliToolchain(
    manifest: manifest,
    target: target,
    installDir: installDir,
    isWindowsTarget: isWindowsTarget,
    downloader: downloader ?? _defaultDownloadFile,
    logSink: sink,
    packageName: packageName,
  );
}

/// Loads `DISTRIBUTOR_CLI.json` from (1) `DISTRIBUTOR_CLI_MANIFEST` env var,
/// (2) `<packageRoot>/DISTRIBUTOR_CLI.json` on disk (JIT `dart run`), or
/// (3) the compiled-in `kEmbeddedDistributorCliManifestJson` constant (AOT).
Future<DistributorCliManifest> loadDistributorCliManifest({
  Map<String, String>? environment,
  Directory? packageRoot,
  String packageName = 'distributor_flutter',
}) async {
  final env = environment ?? Platform.environment;
  final overridePath = env['DISTRIBUTOR_CLI_MANIFEST']?.trim();
  if (overridePath != null && overridePath.isNotEmpty) {
    final file = File(overridePath);
    if (!file.existsSync()) {
      throw DistributorCliException(
        'DISTRIBUTOR_CLI_MANIFEST does not exist: $overridePath',
        exitCode: _exitCodeConfig,
      );
    }
    return DistributorCliManifest.parse(await file.readAsString());
  }

  final root = packageRoot ?? await _resolvePackageRoot(packageName);
  if (root != null) {
    final file = File(p.join(root.path, 'DISTRIBUTOR_CLI.json'));
    if (file.existsSync()) {
      return DistributorCliManifest.parse(await file.readAsString());
    }
  }

  return DistributorCliManifest.parse(kEmbeddedDistributorCliManifestJson);
}

/// Runs the native `distributor` CLI forwarding all [args], inheriting stdio,
/// forwarding termination signals, and returning the exact native exit code.
Future<int> runDistributorCli(
  List<String> args, {
  Map<String, String>? environment,
  Directory? cacheRootOverride,
  DistributorCliManifest? manifestOverride,
  CliArchiveDownloader? downloader,
  IOSink? errorSink,
  String? targetKeyOverride,
  Directory? packageRootOverride,
  String packageName = 'distributor_flutter',
}) async {
  final sink = errorSink ?? stderr;
  final env = environment ?? Platform.environment;

  final File executable;
  try {
    executable = await resolveDistributorCliExecutable(
      environment: env,
      cacheRootOverride: cacheRootOverride,
      manifestOverride: manifestOverride,
      downloader: downloader,
      logSink: sink,
      targetKeyOverride: targetKeyOverride,
      packageRootOverride: packageRootOverride,
      packageName: packageName,
    );
  } on DistributorCliException catch (e) {
    sink.writeln('distributor: ${e.message}');
    return e.exitCode;
  }

  if (_isVerboseEnv(env)) {
    sink.writeln('[distributor] Using ${executable.path}');
  }

  final Process process;
  try {
    process = await Process.start(
      executable.path,
      args,
      mode: ProcessStartMode.inheritStdio,
    );
  } on ProcessException catch (e) {
    sink.writeln('distributor: failed to launch ${executable.path}: $e');
    return _exitCodeSoftware;
  }

  final signalSubscriptions = <StreamSubscription<ProcessSignal>>[];
  void forwardSignal(ProcessSignal signal) {
    try {
      signalSubscriptions.add(
        signal.watch().listen((sig) {
          process.kill(sig);
        }),
      );
    } on UnsupportedError {
      // Ignore unsupported signals on platforms where watching is unavailable.
    }
  }

  forwardSignal(ProcessSignal.sigint);
  if (!Platform.isWindows) {
    forwardSignal(ProcessSignal.sigterm);
  }

  try {
    return await process.exitCode;
  } finally {
    for (final sub in signalSubscriptions) {
      await sub.cancel();
    }
  }
}

bool _isVerboseEnv(Map<String, String> env) {
  final raw = env['DISTRIBUTOR_CLI_VERBOSE']?.trim().toLowerCase();
  return raw == '1' || raw == 'true' || raw == 'yes';
}

Future<Directory?> _resolvePackageRoot(String packageName) async {
  try {
    final uri = await Isolate.resolvePackageUri(
      Uri.parse('package:$packageName/src/cli/distributor_cli.dart'),
    );
    if (uri == null || uri.scheme != 'file') return null;
    final scriptFile = File.fromUri(uri);
    // <packageRoot>/lib/src/cli/distributor_cli.dart -> <packageRoot>
    return scriptFile.parent.parent.parent.parent;
  } on UnsupportedError {
    return null;
  }
}

bool _looksLikeMonorepo(Directory dir) =>
    File(p.join(dir.path, 'CMakeLists.txt')).existsSync() &&
    File(p.join(dir.path, 'tools', 'cli', 'main.cpp')).existsSync();

File? _findCliInDir(Directory dir, String exeName) {
  if (!dir.existsSync()) return null;
  final candidates = [
    p.join(dir.path, exeName),
    p.join(dir.path, 'bin', exeName),
    p.join(dir.path, 'bin', 'Release', exeName),
  ];
  for (final c in candidates) {
    final f = File(c);
    if (f.existsSync()) return f;
  }
  return null;
}

File? _findCompleteLocalBuildCli(
  Directory buildDir, {
  required bool isWindowsTarget,
}) {
  if (!buildDir.existsSync()) return null;
  final suffix = isWindowsTarget ? '.exe' : '';
  const names = [
    'distributor',
    'distributor-cli-shim',
    'distributor-launcher',
    'distributor-updater',
  ];
  for (final binDir in [
    Directory(p.join(buildDir.path, 'bin')),
    Directory(p.join(buildDir.path, 'bin', 'Release')),
  ]) {
    if (!binDir.existsSync()) continue;
    var allPresent = true;
    for (final name in names) {
      if (!File(p.join(binDir.path, '$name$suffix')).existsSync()) {
        allPresent = false;
        break;
      }
    }
    if (allPresent) {
      return File(p.join(binDir.path, 'distributor$suffix'));
    }
  }
  return null;
}

Future<bool> _verifyInstalledToolchain(
  Directory installDir,
  DistributorCliTarget target,
) async {
  if (!installDir.existsSync()) return false;
  for (final entry in target.filesSha256.entries) {
    final file = File(p.joinAll([installDir.path, ...entry.key.split('/')]));
    if (!file.existsSync()) return false;
    final actual = await _sha256File(file);
    if (actual != entry.value) return false;
  }
  return true;
}

Future<File> _downloadAndStageCliToolchain({
  required DistributorCliManifest manifest,
  required DistributorCliTarget target,
  required Directory installDir,
  required bool isWindowsTarget,
  required CliArchiveDownloader downloader,
  required IOSink logSink,
  required String packageName,
}) async {
  installDir.parent.createSync(recursive: true);
  final archiveUri = Uri.parse('${manifest.releaseBaseUrl}/${target.archive}');
  final archiveFile = File(
    p.join(installDir.parent.path, '${target.archive}.part.$pid'),
  );
  final stageDir = Directory('${installDir.path}.stage.$pid');

  logSink.writeln(
    '[distributor] Downloading CLI ${manifest.version} (${target.targetKey}) '
    'from $archiveUri ...',
  );

  try {
    await downloader(
      archiveUri,
      archiveFile,
      '$packageName-cli/${manifest.version}',
    );
    final actualArchiveSha = await _sha256File(archiveFile);
    if (actualArchiveSha != target.archiveSha256) {
      throw DistributorCliException(
        'Downloaded CLI archive SHA-256 mismatch for ${target.archive}: '
        'expected ${target.archiveSha256}, got $actualArchiveSha',
      );
    }

    if (stageDir.existsSync()) {
      stageDir.deleteSync(recursive: true);
    }
    stageDir.createSync(recursive: true);

    final bytes = await archiveFile.readAsBytes();
    final Archive archive = target.archive.endsWith('.zip')
        ? ZipDecoder().decodeBytes(bytes)
        : TarDecoder().decodeBytes(GZipDecoder().decodeBytes(bytes));

    final extractedFiles = <String, File>{};
    for (final entry in archive.files) {
      if (!entry.isFile) continue;
      final normalized = sanitizeCliArchiveEntryPath(entry.name);
      final expectedKey = _matchExpectedFile(normalized, target.filesSha256);
      if (expectedKey == null) continue;
      final outFile = File(
        p.joinAll([stageDir.path, ...expectedKey.split('/')]),
      );
      outFile.parent.createSync(recursive: true);
      await outFile.writeAsBytes(entry.content as List<int>, flush: true);
      if (!isWindowsTarget && !Platform.isWindows) {
        Process.runSync('chmod', ['0755', outFile.path]);
      }
      extractedFiles[expectedKey] = outFile;
    }

    for (final entry in target.filesSha256.entries) {
      final outFile = extractedFiles[entry.key];
      if (outFile == null || !outFile.existsSync()) {
        throw DistributorCliException(
          'Expected file "${entry.key}" missing from ${target.archive}.',
        );
      }
      final actualSha = await _sha256File(outFile);
      if (actualSha != entry.value) {
        throw DistributorCliException(
          'Extracted file SHA-256 mismatch for ${entry.key}: '
          'expected ${entry.value}, got $actualSha',
        );
      }
    }

    if (Platform.isMacOS && !isWindowsTarget) {
      // Best-effort quarantine clear so macOS Gatekeeper does not block cached helpers.
      try {
        Process.runSync('xattr', [
          '-dr',
          'com.apple.quarantine',
          stageDir.path,
        ]);
      } on ProcessException {
        // Ignore if xattr is unavailable.
      }
    }

    try {
      if (installDir.existsSync()) {
        if (await _verifyInstalledToolchain(installDir, target)) {
          // Another concurrent process finished staging a valid toolchain.
          return File(
            p.joinAll([
              installDir.path,
              ...target.executableRelativePath.split('/'),
            ]),
          );
        }
        installDir.deleteSync(recursive: true);
      }
      stageDir.renameSync(installDir.path);
    } on FileSystemException {
      if (!await _verifyInstalledToolchain(installDir, target)) {
        rethrow;
      }
    }
    logSink.writeln('[distributor] Cached verified CLI at ${installDir.path}');

    return File(
      p.joinAll([installDir.path, ...target.executableRelativePath.split('/')]),
    );
  } finally {
    if (archiveFile.existsSync()) {
      try {
        archiveFile.deleteSync();
      } on FileSystemException {
        // Ignore best-effort cleanup failure.
      }
    }
    if (stageDir.existsSync()) {
      try {
        stageDir.deleteSync(recursive: true);
      } on FileSystemException {
        // Ignore best-effort cleanup failure.
      }
    }
  }
}

String? _matchExpectedFile(
  String normalizedEntry,
  Map<String, String> filesSha256,
) {
  if (filesSha256.containsKey(normalizedEntry)) return normalizedEntry;
  for (final key in filesSha256.keys) {
    if (normalizedEntry.endsWith('/$key')) return key;
  }
  return null;
}

Future<void> _defaultDownloadFile(
  Uri uri,
  File destination,
  String userAgent,
) async {
  final client = HttpClient()
    ..userAgent = userAgent
    ..connectionTimeout = const Duration(seconds: 30)
    ..findProxy = HttpClient.findProxyFromEnvironment;
  try {
    final req = await client.getUrl(uri);
    final res = await req.close();
    if (res.statusCode != HttpStatus.ok) {
      await res.drain<void>();
      throw DistributorCliException(
        'Failed to download $uri (HTTP ${res.statusCode}).',
      );
    }
    final sink = destination.openWrite();
    try {
      await res.pipe(sink);
    } catch (_) {
      await sink.close();
      rethrow;
    }
  } on SocketException catch (e) {
    throw DistributorCliException('Network error downloading $uri: $e');
  } on HttpException catch (e) {
    throw DistributorCliException('HTTP error downloading $uri: $e');
  } finally {
    client.close(force: true);
  }
}

Future<String> _sha256File(File file) async {
  final digest = await sha256.bind(file.openRead()).first;
  return digest.toString().toLowerCase();
}
