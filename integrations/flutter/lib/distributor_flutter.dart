// SPDX-License-Identifier: MIT
/// Native application update engine and cross-platform distribution SDK for
/// Flutter with full self-managed UI control.
///
/// Your Flutter application owns 100% of dialogs, banners, progress views, and
/// navigation while Distributor's C++ Core (`libdistributor`) serves as the
/// single source of truth for update checks, HTTP Range resume, smoothed wire
/// download speed, ETA, binary delta patching with full-package fallback,
/// SHA-256 + Ed25519 verification, atomic staging, restart-and-apply, and
/// automatic rollback (typed via [DownloadProgress] and [DownloadStage]).
///
/// Desktop targets (Windows x64/arm64, macOS arm64/x64, Linux x64/arm64) load
/// the prebuilt `libdistributor` C ABI shared library via Dart Native Assets
/// with zero external runtime dependencies. Non-installer platforms (iOS,
/// Android, Web, Mac App Store, Microsoft Store, unmanaged dev builds) remain
/// 100% pure-Dart check-only: they detect version changes and expose plain
/// metadata (`hasUpdate`, `latestVersion`, `storeUri` / `downloadUrl`) while
/// reporting `inAppInstallSupported == false` without auto-opening links.
library;

export 'src/native_client.dart';
export 'src/distribution.dart';
export 'src/update_controller.dart';
