// SPDX-License-Identifier: MIT
// Minimal Cupertino Flutter app demonstrating distributor_flutter with a
// self-managed custom UI driven directly by Distributor Core's DownloadProgress.
//
// Notice: The Flutter UI ONLY formats bytes, speed (MB/s), ETA, percentage,
// and stage labels — Distributor Core owns all speed smoothing, ETA, Range
// resume, delta fallback, SHA-256 + Ed25519 verification, and lifecycle state.
import 'dart:async';
import 'dart:io';

import 'package:distributor_flutter/distributor_flutter.dart';
// ignore: deprecated_member_use
import 'package:flutter/cupertino.dart';

void main() {
  runApp(const BlankCupertinoUpdaterApp());
}

/// Minimal blank Cupertino app with a self-managed software update sheet.
class BlankCupertinoUpdaterApp extends StatefulWidget {
  const BlankCupertinoUpdaterApp({super.key});

  @override
  State<BlankCupertinoUpdaterApp> createState() =>
      _BlankCupertinoUpdaterAppState();
}

class _BlankCupertinoUpdaterAppState extends State<BlankCupertinoUpdaterApp> {
  DesktopUpdateController? _controller;
  DistributionCheckResult? _checkOnlyResult;
  bool _darkMode = false;
  bool _sheetOpen = false;
  String _currentVersion = '1.0.0';
  String? _statusNote;

  @override
  void initState() {
    super.initState();
    if (isDesktopNativeSupported) {
      try {
        final client = DistributorClient.open();
        final controller = DesktopUpdateController(client);
        controller.markHealthy();
        controller.addListener(_onControllerChanged);
        _controller = controller;
        _currentVersion = controller.installInfo.version;
      } catch (_) {
        // Running via `flutter run` (uninstalled dev build): falls back to
        // pure-Dart check-only evaluation without crashing.
      }
    }
  }

  @override
  void dispose() {
    _controller?.removeListener(_onControllerChanged);
    _controller?.dispose();
    super.dispose();
  }

  void _onControllerChanged() {
    if (mounted) setState(() {});
  }

  Future<void> _checkForUpdates() async {
    // Pass typed release fields fetched from your own backend API (Dio/http).
    const release = DistributorRemoteRelease(
      version: '1.1.0',
      downloadUrl: 'https://cdn.example.com/BlankApp-1.1.0-linux-x64-full.distpkg',
      sha256: '0000000000000000000000000000000000000000000000000000000000000000',
      downloadSize: 54945382,
      deltaUrl:
          'https://cdn.example.com/BlankApp-1.1.0-from-1.0.0-linux-x64.distdelta',
      deltaSha256:
          '1111111111111111111111111111111111111111111111111111111111111111',
      deltaSize: 4404019,
      deltaFromVersion: '1.0.0',
      notes:
          'Faster startup, native HTTP Range resume, and verified binary deltas.',
      mandatory: false,
    );

    final controller = _controller;
    if (controller != null) {
      controller.evaluateUpdate(release);
      // Run Core preflight (disk space & write permissions) so the UI can warn
      // the user before clicking Update Now.
      controller.runPreflight();
      setState(() {
        _sheetOpen = true;
        _statusNote = null;
      });
      return;
    }

    // Pure-Dart check-only fallback (iOS, Android, Web, or `flutter run`).
    final provider = CustomApiUpdateProvider(
      channelType: DistributionChannelType.custom,
      fetchRelease: (_) async => release,
    );
    final result = await provider.check(_currentVersion);
    if (!mounted) return;
    setState(() {
      _checkOnlyResult = result;
      _sheetOpen = true;
      _statusNote = null;
    });
  }

  @override
  Widget build(BuildContext context) {
    final brightness = _darkMode ? Brightness.dark : Brightness.light;
    final controller = _controller;
    final update = controller?.availableUpdate;
    final progress = controller?.progress;
    final phase = controller?.phase ?? UpdatePhase.idle;

    final inAppSupported =
        update?.inAppInstallSupported ?? _checkOnlyResult?.canApplyInApp ?? false;
    final latestVersion =
        update?.version ?? _checkOnlyResult?.latestVersion ?? '1.1.0';
    final notes = update?.notes.isNotEmpty == true
        ? update!.notes
        : (_checkOnlyResult?.releaseNotes ??
            'Faster startup, native HTTP Range resume, and verified binary deltas.');

    return CupertinoApp(
      debugShowCheckedModeBanner: false,
      theme: CupertinoThemeData(brightness: brightness),
      home: CupertinoUpdateShowcaseFrame(
        appName: 'BlankApp',
        currentVersion: _currentVersion,
        darkMode: _darkMode,
        onToggleTheme: () => setState(() => _darkMode = !_darkMode),
        onCheckForUpdates: _checkForUpdates,
        statusNote: _statusNote,
        modal: _sheetOpen
            ? CupertinoUpdateSheet(
                appName: 'BlankApp',
                currentVersion: _currentVersion,
                targetVersion: latestVersion,
                releaseNotes: notes,
                phase: phase,
                progress: progress,
                preflight: controller?.lastPreflight,
                inAppInstallSupported: inAppSupported,
                usingDelta: controller?.usingDelta ?? true,
                estimatedBytes: update?.downloadSize ?? 4404019,
                darkMode: _darkMode,
                onDismiss: () => setState(() => _sheetOpen = false),
                onStartDownload: () async {
                  if (controller != null && inAppSupported) {
                    await controller.downloadUpdate();
                  } else {
                    setState(() {
                      _statusNote =
                          'Check-only mode: app handles external download URL.';
                      _sheetOpen = false;
                    });
                  }
                },
                onCancel: () => controller?.cancelDownload(),
                onRestartToUpdate: () async {
                  await controller?.applyAndRestart(
                    onBeforeExit: () async {},
                    exitProcess: () => exit(0),
                  );
                },
              )
            : null,
      ),
    );
  }
}

/// Minimal blank Cupertino desktop window surface with an optional modal sheet.
class CupertinoUpdateShowcaseFrame extends StatelessWidget {
  const CupertinoUpdateShowcaseFrame({
    super.key,
    required this.appName,
    required this.currentVersion,
    this.darkMode = false,
    this.modal,
    this.statusNote,
    this.onToggleTheme,
    this.onCheckForUpdates,
    this.platformBadge,
  });

  final String appName;
  final String currentVersion;
  final bool darkMode;
  final Widget? modal;
  final String? statusNote;
  final VoidCallback? onToggleTheme;
  final VoidCallback? onCheckForUpdates;
  final String? platformBadge;

  @override
  Widget build(BuildContext context) {
    final outerBg = darkMode
        ? const Color(0xFF0E1015)
        : const Color(0xFFEDF0F5);
    final windowBg = darkMode
        ? const Color(0xFF1C1C1E)
        : const Color(0xFFFFFFFF);
    final titleBarBg = darkMode
        ? const Color(0xFF262629)
        : const Color(0xFFF7F7FA);
    final borderColor = darkMode
        ? const Color(0xFF38383D)
        : const Color(0xFFDCDCE3);
    final textPrimary = darkMode
        ? const Color(0xFFF5F5F7)
        : const Color(0xFF1D1D1F);
    final textMuted = darkMode
        ? const Color(0xFF98989F)
        : const Color(0xFF6E6E73);
    final canvasTile = darkMode
        ? const Color(0xFF232327)
        : const Color(0xFFF5F6FA);

    return Container(
      color: outerBg,
      padding: const EdgeInsets.all(24),
      child: Center(
        child: Container(
          constraints: const BoxConstraints(maxWidth: 792, maxHeight: 472),
          decoration: BoxDecoration(
            color: windowBg,
            borderRadius: BorderRadius.circular(14),
            border: Border.all(color: borderColor, width: 1),
            boxShadow: [
              BoxShadow(
                color: Color(darkMode ? 0x66000000 : 0x1F000000),
                blurRadius: 32,
                offset: const Offset(0, 14),
              ),
            ],
          ),
          clipBehavior: Clip.antiAlias,
          child: Column(
            children: [
              // macOS / Cupertino window toolbar
              Container(
                height: 40,
                padding: const EdgeInsets.symmetric(horizontal: 14),
                decoration: BoxDecoration(
                  color: titleBarBg,
                  border: Border(
                    bottom: BorderSide(color: borderColor, width: 0.75),
                  ),
                ),
                child: Row(
                  children: [
                    const _TrafficLights(),
                    const SizedBox(width: 14),
                    Text(
                      '$appName  ·  v$currentVersion',
                      style: TextStyle(
                        fontSize: 12.5,
                        fontWeight: FontWeight.w600,
                        color: textPrimary,
                        letterSpacing: -0.1,
                      ),
                    ),
                    if (platformBadge != null) ...[
                      const SizedBox(width: 8),
                      _PillBadge(
                        label: platformBadge!,
                        background: darkMode
                            ? const Color(0xFF323238)
                            : const Color(0xFFE7E9F0),
                        foreground: textMuted,
                      ),
                    ],
                    const Spacer(),
                    if (onToggleTheme != null)
                      CupertinoButton(
                        padding: const EdgeInsets.symmetric(
                          horizontal: 10,
                          vertical: 4,
                        ),
                        minimumSize: Size.zero,
                        onPressed: onToggleTheme,
                        child: Text(
                          darkMode ? 'Light' : 'Dark',
                          style: TextStyle(fontSize: 12, color: textMuted),
                        ),
                      ),
                    CupertinoButton(
                      padding: const EdgeInsets.symmetric(
                        horizontal: 10,
                        vertical: 4,
                      ),
                      minimumSize: Size.zero,
                      onPressed: onCheckForUpdates,
                      child: Text(
                        'Check for Updates',
                        style: TextStyle(
                          fontSize: 12,
                          fontWeight: FontWeight.w500,
                          color: darkMode
                              ? const Color(0xFF0A84FF)
                              : const Color(0xFF007AFF),
                        ),
                      ),
                    ),
                  ],
                ),
              ),
              // Minimal blank app body + modal overlay
              Expanded(
                child: Stack(
                  children: [
                    Padding(
                      padding: const EdgeInsets.all(24),
                      child: Column(
                        crossAxisAlignment: CrossAxisAlignment.start,
                        children: [
                          Row(
                            children: [
                              Container(
                                width: 120,
                                height: 12,
                                decoration: BoxDecoration(
                                  color: canvasTile,
                                  borderRadius: BorderRadius.circular(6),
                                ),
                              ),
                              const Spacer(),
                              Container(
                                width: 72,
                                height: 12,
                                decoration: BoxDecoration(
                                  color: canvasTile,
                                  borderRadius: BorderRadius.circular(6),
                                ),
                              ),
                            ],
                          ),
                          const SizedBox(height: 18),
                          Expanded(
                            child: Row(
                              children: [
                                Container(
                                  width: 150,
                                  decoration: BoxDecoration(
                                    color: canvasTile,
                                    borderRadius: BorderRadius.circular(10),
                                  ),
                                ),
                                const SizedBox(width: 16),
                                Expanded(
                                  child: Container(
                                    decoration: BoxDecoration(
                                      color: canvasTile,
                                      borderRadius: BorderRadius.circular(10),
                                    ),
                                    child: statusNote == null
                                        ? null
                                        : Center(
                                            child: Text(
                                              statusNote!,
                                              style: TextStyle(
                                                fontSize: 13,
                                                color: textMuted,
                                              ),
                                            ),
                                          ),
                                  ),
                                ),
                              ],
                            ),
                          ),
                        ],
                      ),
                    ),
                    if (modal != null) ...[
                      Positioned.fill(
                        child: Container(
                          color: Color(darkMode ? 0x82000000 : 0x360B1220),
                        ),
                      ),
                      Center(child: modal!),
                    ],
                  ],
                ),
              ),
            ],
          ),
        ),
      ),
    );
  }
}

/// Self-managed Cupertino software update sheet consuming [DownloadProgress]
/// straight from Distributor Core without recomputing speed, ETA, or stages.
class CupertinoUpdateSheet extends StatelessWidget {
  const CupertinoUpdateSheet({
    super.key,
    required this.appName,
    required this.currentVersion,
    required this.targetVersion,
    required this.releaseNotes,
    required this.phase,
    required this.progress,
    this.preflight,
    required this.inAppInstallSupported,
    required this.usingDelta,
    required this.estimatedBytes,
    this.darkMode = false,
    this.channelLabel,
    this.downloadUrlPreview,
    this.onDismiss,
    this.onStartDownload,
    this.onCancel,
    this.onRestartToUpdate,
  });

  final String appName;
  final String currentVersion;
  final String targetVersion;
  final String releaseNotes;
  final UpdatePhase phase;
  final DownloadProgress? progress;
  final PreflightResult? preflight;
  final bool inAppInstallSupported;
  final bool usingDelta;
  final int estimatedBytes;
  final bool darkMode;
  final String? channelLabel;
  final String? downloadUrlPreview;
  final VoidCallback? onDismiss;
  final VoidCallback? onStartDownload;
  final VoidCallback? onCancel;
  final VoidCallback? onRestartToUpdate;

  @override
  Widget build(BuildContext context) {
    final surface = darkMode
        ? const Color(0xFF242428)
        : const Color(0xFFFFFFFF);
    final border = darkMode
        ? const Color(0xFF3E3E45)
        : const Color(0xFFE3E4EA);
    final subtleSurface = darkMode
        ? const Color(0xFF2E2E34)
        : const Color(0xFFF5F6FA);
    final textPrimary = darkMode
        ? const Color(0xFFF5F5F7)
        : const Color(0xFF1D1D1F);
    final textSecondary = darkMode
        ? const Color(0xFFA1A1AA)
        : const Color(0xFF636369);
    final accentBlue = darkMode
        ? const Color(0xFF0A84FF)
        : const Color(0xFF007AFF);
    final accentGreen = darkMode
        ? const Color(0xFF30D158)
        : const Color(0xFF28A745);
    final accentAmber = darkMode
        ? const Color(0xFFFFD60A)
        : const Color(0xFFD97706);

    final activeDelta = progress?.usingDelta ?? usingDelta;
    final stage = progress?.stage;
    final isReady =
        phase == UpdatePhase.readyToApply || stage == DownloadStage.completed;
    final isActive =
        phase == UpdatePhase.downloading ||
        (stage != null && stage != DownloadStage.completed);
    final isFallback = stage == DownloadStage.fallingBackToFull;

    final badgeColor = !inAppInstallSupported
        ? (darkMode ? const Color(0xFF3A3A42) : const Color(0xFFEAECEF))
        : isFallback
            ? accentAmber.withValues(alpha: darkMode ? 0.22 : 0.14)
            : activeDelta
                ? accentBlue.withValues(alpha: darkMode ? 0.22 : 0.12)
                : (darkMode
                    ? const Color(0xFF34343C)
                    : const Color(0xFFEAECEF));
    final badgeFg = !inAppInstallSupported
        ? textSecondary
        : isFallback
            ? accentAmber
            : activeDelta
                ? accentBlue
                : textSecondary;
    final badgeText = !inAppInstallSupported
        ? (channelLabel ?? 'Check-Only')
        : isFallback
            ? 'Fallback → Full'
            : activeDelta
                ? 'Delta · ${formatBytes(progress?.totalBytes != null && progress!.totalBytes > 0 ? progress!.totalBytes : estimatedBytes)}'
                : 'Full · ${formatBytes(progress?.totalBytes != null && progress!.totalBytes > 0 ? progress!.totalBytes : estimatedBytes)}';

    return Container(
      width: 456,
      padding: const EdgeInsets.all(22),
      decoration: BoxDecoration(
        color: surface,
        borderRadius: BorderRadius.circular(16),
        border: Border.all(color: border, width: 1),
        boxShadow: [
          BoxShadow(
            color: Color(darkMode ? 0x80000000 : 0x26000000),
            blurRadius: 36,
            offset: const Offset(0, 18),
          ),
        ],
      ),
      child: Column(
        mainAxisSize: MainAxisSize.min,
        crossAxisAlignment: CrossAxisAlignment.start,
        children: [
          // Header
          Row(
            children: [
              _AppUpdateBadge(
                accent: isReady
                    ? accentGreen
                    : isFallback
                        ? accentAmber
                        : accentBlue,
                completed: isReady,
                warning: isFallback,
              ),
              const SizedBox(width: 12),
              Expanded(
                child: Column(
                  crossAxisAlignment: CrossAxisAlignment.start,
                  children: [
                    Text(
                      isReady
                          ? 'Update Ready to Install'
                          : isActive
                              ? 'Updating $appName'
                              : 'Update Available',
                      style: TextStyle(
                        fontSize: 16,
                        fontWeight: FontWeight.w700,
                        color: textPrimary,
                        letterSpacing: -0.2,
                      ),
                    ),
                    const SizedBox(height: 2),
                    Text(
                      'v$currentVersion → v$targetVersion',
                      style: TextStyle(
                        fontSize: 12.5,
                        color: textSecondary,
                        fontFeatures: const [FontFeature.tabularFigures()],
                      ),
                    ),
                  ],
                ),
              ),
              _PillBadge(
                label: badgeText,
                background: badgeColor,
                foreground: badgeFg,
              ),
            ],
          ),

          const SizedBox(height: 16),

          // Body: either release notes, active Core telemetry, or check-only info
          if (!isActive && !isReady) ...[
            Container(
              width: double.infinity,
              padding: const EdgeInsets.all(13),
              decoration: BoxDecoration(
                color: subtleSurface,
                borderRadius: BorderRadius.circular(10),
              ),
              child: Column(
                crossAxisAlignment: CrossAxisAlignment.start,
                children: [
                  Text(
                    'WHAT’S NEW',
                    style: TextStyle(
                      fontSize: 10.5,
                      fontWeight: FontWeight.w700,
                      letterSpacing: 0.6,
                      color: textSecondary,
                    ),
                  ),
                  const SizedBox(height: 6),
                  Text(
                    releaseNotes,
                    style: TextStyle(
                      fontSize: 13,
                      height: 1.4,
                      color: textPrimary,
                    ),
                  ),
                ],
              ),
            ),
            if (!inAppInstallSupported) ...[
              const SizedBox(height: 10),
              Container(
                width: double.infinity,
                padding: const EdgeInsets.symmetric(
                  horizontal: 12,
                  vertical: 9,
                ),
                decoration: BoxDecoration(
                  color: accentBlue.withValues(alpha: darkMode ? 0.14 : 0.08),
                  borderRadius: BorderRadius.circular(9),
                  border: Border.all(
                    color: accentBlue.withValues(alpha: 0.25),
                  ),
                ),
                child: Column(
                  crossAxisAlignment: CrossAxisAlignment.start,
                  children: [
                    Text(
                      'inAppInstallSupported == false · Zero auto-redirect',
                      style: TextStyle(
                        fontSize: 11.5,
                        fontWeight: FontWeight.w600,
                        color: accentBlue,
                      ),
                    ),
                    if (downloadUrlPreview != null) ...[
                      const SizedBox(height: 2),
                      Text(
                        downloadUrlPreview!,
                        maxLines: 1,
                        overflow: TextOverflow.ellipsis,
                        style: TextStyle(
                          fontSize: 11,
                          color: textSecondary,
                        ),
                      ),
                    ],
                  ],
                ),
              ),
            ],
            if (inAppInstallSupported && preflight != null && !preflight!.ok) ...[
              const SizedBox(height: 10),
              Container(
                width: double.infinity,
                padding: const EdgeInsets.symmetric(
                  horizontal: 12,
                  vertical: 9,
                ),
                decoration: BoxDecoration(
                  color: accentAmber.withValues(alpha: darkMode ? 0.18 : 0.1),
                  borderRadius: BorderRadius.circular(9),
                  border: Border.all(
                    color: accentAmber.withValues(alpha: 0.35),
                  ),
                ),
                child: Text(
                  preflight!.hasInsufficientDiskSpace
                      ? 'Need ${formatBytes(preflight!.requiredBytes)} free '
                          '(${formatBytes(preflight!.availableBytes)} available, '
                          'short by ${formatBytes(preflight!.shortfallBytes)})'
                      : preflight!.message,
                  style: TextStyle(
                    fontSize: 11.5,
                    fontWeight: FontWeight.w500,
                    color: accentAmber,
                  ),
                ),
              ),
            ],
          ] else ...[
            // Stage row + optional HTTP Range Resume pill
            Row(
              children: [
                Expanded(
                  child: Text(
                    formatStageLabel(stage ?? DownloadStage.downloading),
                    style: TextStyle(
                      fontSize: 13,
                      fontWeight: FontWeight.w600,
                      color: isFallback ? accentAmber : textPrimary,
                    ),
                  ),
                ),
                if (progress != null &&
                    progress!.resumedBytes > 0 &&
                    stage == DownloadStage.downloading)
                  _PillBadge(
                    label: 'Resumed +${formatBytes(progress!.resumedBytes)}',
                    background:
                        accentGreen.withValues(alpha: darkMode ? 0.2 : 0.13),
                    foreground: accentGreen,
                  ),
              ],
            ),
            const SizedBox(height: 10),

            // Progress bar directly driven by Core's receivedBytes / totalBytes
            _CupertinoProgressBar(
              fraction: isReady
                  ? 1.0
                  : isFallback || (progress?.isIndeterminate ?? true)
                      ? null
                      : progress!.fraction,
              trackColor: subtleSurface,
              fillColor: isReady
                  ? accentGreen
                  : isFallback
                      ? accentAmber
                      : accentBlue,
            ),
            const SizedBox(height: 10),

            // Telemetry row formatted directly from Core DownloadProgress
            Row(
              children: [
                Text(
                  _formatTransferSummary(progress, isReady),
                  style: TextStyle(
                    fontSize: 12,
                    color: textSecondary,
                    fontFeatures: const [FontFeature.tabularFigures()],
                  ),
                ),
                const Spacer(),
                Text(
                  _formatSpeedAndEta(progress, isReady),
                  style: TextStyle(
                    fontSize: 12,
                    fontWeight: FontWeight.w500,
                    color: isReady ? accentGreen : textPrimary,
                    fontFeatures: const [FontFeature.tabularFigures()],
                  ),
                ),
              ],
            ),

            const SizedBox(height: 14),

            // Lifecycle pipeline pills (Download -> Verify -> Patch/Extract -> Ready)
            _LifecycleStepStrip(
              stage: isReady
                  ? DownloadStage.completed
                  : (stage ?? DownloadStage.downloading),
              usingDelta: activeDelta,
              darkMode: darkMode,
              accentBlue: accentBlue,
              accentGreen: accentGreen,
              accentAmber: accentAmber,
            ),

            if (isReady) ...[
              const SizedBox(height: 12),
              Text(
                '$appName v$targetVersion is verified and staged. '
                'Restart whenever you are ready — updates never force-close your work.',
                style: TextStyle(
                  fontSize: 12,
                  height: 1.38,
                  color: textSecondary,
                ),
              ),
            ],
          ],

          const SizedBox(height: 18),

          // Footer buttons (100% app-controlled)
          Row(
            mainAxisAlignment: MainAxisAlignment.end,
            children: [
              if (isActive && !isReady)
                _CupertinoActionButton(
                  label: 'Cancel',
                  primary: false,
                  darkMode: darkMode,
                  accent: accentBlue,
                  onPressed: onCancel,
                )
              else ...[
                _CupertinoActionButton(
                  label: isReady ? 'Later' : 'Not Now',
                  primary: false,
                  darkMode: darkMode,
                  accent: accentBlue,
                  onPressed: onDismiss,
                ),
                const SizedBox(width: 10),
                _CupertinoActionButton(
                  label: isReady
                      ? 'Restart to Update'
                      : inAppInstallSupported
                          ? 'Update Now'
                          : 'Open Download Page',
                  primary: true,
                  darkMode: darkMode,
                  accent: isReady ? accentGreen : accentBlue,
                  onPressed: isReady ? onRestartToUpdate : onStartDownload,
                ),
              ],
            ],
          ),
        ],
      ),
    );
  }

  String _formatTransferSummary(DownloadProgress? p, bool isReady) {
    if (isReady && p != null && p.totalBytes > 0) {
      return '${formatBytes(p.totalBytes)} · 100%';
    }
    if (p == null) return 'Starting…';
    if (p.stage == DownloadStage.fallingBackToFull) {
      return 'Switching to full .distpkg';
    }
    if (p.totalBytes > 0) {
      return '${formatBytes(p.receivedBytes)} / ${formatBytes(p.totalBytes)} (${p.percent}%)';
    }
    return '${formatBytes(p.receivedBytes)} downloaded';
  }

  String _formatSpeedAndEta(DownloadProgress? p, bool isReady) {
    if (isReady) {
      final secs = p?.elapsed.inMilliseconds ?? 0;
      return secs > 0
          ? 'Done in ${(secs / 1000.0).toStringAsFixed(1)}s'
          : 'Verified';
    }
    if (p == null) return 'Preparing…';
    if (p.stage == DownloadStage.fallingBackToFull) return 'Retrying full…';
    if (p.stage == DownloadStage.verifying) return 'SHA-256 + Ed25519';
    if (p.stage == DownloadStage.applyingDelta) return 'Zstd delta patch';
    if (p.stage == DownloadStage.extracting) return 'Staging files';

    // Downloading stage: render Core-computed smoothed bytesPerSecond & ETA.
    final speed = p.bytesPerSecond > 0
        ? '${formatBytes(p.bytesPerSecond.round())}/s'
        : 'Connecting…';
    final eta = p.remainingSeconds != null
        ? ' · ${formatEta(p.remainingSeconds!)}'
        : '';
    return '$speed$eta';
  }
}

/// Pure display formatter — never computes speed or ETA.
String formatBytes(int bytes) {
  if (bytes >= 1024 * 1024 * 1024) {
    return '${(bytes / (1024 * 1024 * 1024)).toStringAsFixed(2)} GB';
  }
  if (bytes >= 1024 * 1024) {
    return '${(bytes / (1024 * 1024)).toStringAsFixed(2)} MB';
  }
  if (bytes >= 1024) {
    return '${(bytes / 1024).toStringAsFixed(0)} KB';
  }
  return '$bytes B';
}

/// Pure display formatter for Core's `remainingSeconds`.
String formatEta(double seconds) {
  final rounded = seconds.ceil().clamp(0, 86400);
  if (rounded >= 60) {
    final m = rounded ~/ 60;
    final s = rounded % 60;
    return '~${m}m ${s}s left';
  }
  return '~${rounded}s left';
}

/// Pure display mapper for Core's [DownloadStage].
String formatStageLabel(DownloadStage stage) {
  return switch (stage) {
    DownloadStage.downloading => 'Downloading update…',
    DownloadStage.paused => 'Download paused',
    DownloadStage.verifying => 'Verifying SHA-256 & Ed25519 signature…',
    DownloadStage.applyingDelta => 'Applying binary delta patch…',
    DownloadStage.fallingBackToFull =>
      'Delta mismatch — falling back to full package…',
    DownloadStage.extracting => 'Extracting verified package…',
    DownloadStage.completed => 'Verified & staged — ready to restart',
  };
}

class _TrafficLights extends StatelessWidget {
  const _TrafficLights();

  @override
  Widget build(BuildContext context) {
    return Row(
      mainAxisSize: MainAxisSize.min,
      children: const [
        _Dot(Color(0xFFFF5F57)),
        SizedBox(width: 7),
        _Dot(Color(0xFFFEBC2E)),
        SizedBox(width: 7),
        _Dot(Color(0xFF28C840)),
      ],
    );
  }
}

class _Dot extends StatelessWidget {
  const _Dot(this.color);
  final Color color;

  @override
  Widget build(BuildContext context) {
    return Container(
      width: 11,
      height: 11,
      decoration: BoxDecoration(color: color, shape: BoxShape.circle),
    );
  }
}

class _PillBadge extends StatelessWidget {
  const _PillBadge({
    required this.label,
    required this.background,
    required this.foreground,
  });

  final String label;
  final Color background;
  final Color foreground;

  @override
  Widget build(BuildContext context) {
    return Container(
      padding: const EdgeInsets.symmetric(horizontal: 9, vertical: 4),
      decoration: BoxDecoration(
        color: background,
        borderRadius: BorderRadius.circular(999),
      ),
      child: Text(
        label,
        style: TextStyle(
          fontSize: 11,
          fontWeight: FontWeight.w600,
          color: foreground,
          fontFeatures: const [FontFeature.tabularFigures()],
        ),
      ),
    );
  }
}

class _AppUpdateBadge extends StatelessWidget {
  const _AppUpdateBadge({
    required this.accent,
    required this.completed,
    required this.warning,
  });

  final Color accent;
  final bool completed;
  final bool warning;

  @override
  Widget build(BuildContext context) {
    return Container(
      width: 40,
      height: 40,
      decoration: BoxDecoration(
        gradient: LinearGradient(
          begin: Alignment.topLeft,
          end: Alignment.bottomRight,
          colors: [
            accent.withValues(alpha: 0.92),
            accent,
          ],
        ),
        borderRadius: BorderRadius.circular(11),
      ),
      child: CustomPaint(
        painter: _BadgeIconPainter(completed: completed, warning: warning),
      ),
    );
  }
}

class _BadgeIconPainter extends CustomPainter {
  const _BadgeIconPainter({required this.completed, required this.warning});

  final bool completed;
  final bool warning;

  @override
  void paint(Canvas canvas, Size size) {
    final paint = Paint()
      ..color = const Color(0xFFFFFFFF)
      ..strokeWidth = 2.4
      ..strokeCap = StrokeCap.round
      ..strokeJoin = StrokeJoin.round
      ..style = PaintingStyle.stroke;

    final cx = size.width / 2;
    final cy = size.height / 2;

    if (completed) {
      final path = Path()
        ..moveTo(cx - 7, cy + 0.5)
        ..lineTo(cx - 2, cy + 5.5)
        ..lineTo(cx + 7.5, cy - 5.5);
      canvas.drawPath(path, paint);
      return;
    }

    if (warning) {
      canvas.drawLine(Offset(cx, cy - 7), Offset(cx, cy + 1.5), paint);
      canvas.drawCircle(
        Offset(cx, cy + 6),
        1.4,
        Paint()..color = const Color(0xFFFFFFFF),
      );
      return;
    }

    // Crisp download arrow + tray
    canvas.drawLine(Offset(cx, cy - 7), Offset(cx, cy + 3.5), paint);
    final arrow = Path()
      ..moveTo(cx - 5, cy - 1)
      ..lineTo(cx, cy + 4)
      ..lineTo(cx + 5, cy - 1);
    canvas.drawPath(arrow, paint);
    canvas.drawLine(Offset(cx - 7, cy + 8), Offset(cx + 7, cy + 8), paint);
  }

  @override
  bool shouldRepaint(covariant _BadgeIconPainter oldDelegate) =>
      oldDelegate.completed != completed || oldDelegate.warning != warning;
}

class _CupertinoProgressBar extends StatelessWidget {
  const _CupertinoProgressBar({
    required this.fraction,
    required this.trackColor,
    required this.fillColor,
  });

  final double? fraction;
  final Color trackColor;
  final Color fillColor;

  @override
  Widget build(BuildContext context) {
    final clamped = (fraction ?? 0.35).clamp(0.0, 1.0);
    return Container(
      height: 7,
      width: double.infinity,
      decoration: BoxDecoration(
        color: trackColor,
        borderRadius: BorderRadius.circular(999),
      ),
      clipBehavior: Clip.antiAlias,
      child: LayoutBuilder(
        builder: (context, constraints) {
          final width = constraints.maxWidth * clamped;
          return Align(
            alignment: fraction == null
                ? Alignment.center
                : Alignment.centerLeft,
            child: Container(
              width: width.clamp(8.0, constraints.maxWidth),
              height: 7,
              decoration: BoxDecoration(
                color: fillColor,
                borderRadius: BorderRadius.circular(999),
              ),
            ),
          );
        },
      ),
    );
  }
}

class _LifecycleStepStrip extends StatelessWidget {
  const _LifecycleStepStrip({
    required this.stage,
    required this.usingDelta,
    required this.darkMode,
    required this.accentBlue,
    required this.accentGreen,
    required this.accentAmber,
  });

  final DownloadStage stage;
  final bool usingDelta;
  final bool darkMode;
  final Color accentBlue;
  final Color accentGreen;
  final Color accentAmber;

  int get _activeIndex => switch (stage) {
        DownloadStage.downloading || DownloadStage.paused => 0,
        DownloadStage.fallingBackToFull => 0,
        DownloadStage.verifying => 1,
        DownloadStage.applyingDelta || DownloadStage.extracting => 2,
        DownloadStage.completed => 3,
      };

  @override
  Widget build(BuildContext context) {
    final steps = [
      'Download',
      'Verify',
      usingDelta ? 'Apply Delta' : 'Extract',
      'Ready',
    ];
    final activeIdx = _activeIndex;
    final inactiveBg = darkMode
        ? const Color(0xFF2D2D33)
        : const Color(0xFFF2F3F7);
    final inactiveFg = darkMode
        ? const Color(0xFF7D7D86)
        : const Color(0xFF8C8C94);

    return Row(
      children: [
        for (var i = 0; i < steps.length; i++) ...[
          if (i > 0) const SizedBox(width: 6),
          Expanded(
            child: Container(
              padding: const EdgeInsets.symmetric(vertical: 5),
              decoration: BoxDecoration(
                color: i < activeIdx || (i == 3 && stage == DownloadStage.completed)
                    ? accentGreen.withValues(alpha: darkMode ? 0.2 : 0.12)
                    : i == activeIdx
                        ? (stage == DownloadStage.fallingBackToFull
                                ? accentAmber
                                : accentBlue)
                            .withValues(alpha: darkMode ? 0.22 : 0.13)
                        : inactiveBg,
                borderRadius: BorderRadius.circular(7),
              ),
              child: Text(
                steps[i],
                textAlign: TextAlign.center,
                style: TextStyle(
                  fontSize: 10.5,
                  fontWeight:
                      i <= activeIdx ? FontWeight.w600 : FontWeight.w500,
                  color: i < activeIdx ||
                          (i == 3 && stage == DownloadStage.completed)
                      ? accentGreen
                      : i == activeIdx
                          ? (stage == DownloadStage.fallingBackToFull
                              ? accentAmber
                              : accentBlue)
                          : inactiveFg,
                ),
              ),
            ),
          ),
        ],
      ],
    );
  }
}

class _CupertinoActionButton extends StatelessWidget {
  const _CupertinoActionButton({
    required this.label,
    required this.primary,
    required this.darkMode,
    required this.accent,
    this.onPressed,
  });

  final String label;
  final bool primary;
  final bool darkMode;
  final Color accent;
  final VoidCallback? onPressed;

  @override
  Widget build(BuildContext context) {
    final bg = primary
        ? accent
        : (darkMode ? const Color(0xFF34343B) : const Color(0xFFEEEEF3));
    final fg = primary
        ? const Color(0xFFFFFFFF)
        : (darkMode ? const Color(0xFFE5E5EA) : const Color(0xFF1D1D1F));

    return GestureDetector(
      onTap: onPressed,
      child: Container(
        padding: const EdgeInsets.symmetric(horizontal: 15, vertical: 8),
        decoration: BoxDecoration(
          color: bg,
          borderRadius: BorderRadius.circular(8),
        ),
        child: Text(
          label,
          style: TextStyle(
            fontSize: 12.5,
            fontWeight: FontWeight.w600,
            color: fg,
          ),
        ),
      ),
    );
  }
}
