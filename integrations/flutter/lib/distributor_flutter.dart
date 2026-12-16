// SPDX-License-Identifier: MIT
/// Headless cross-platform application update engine and distribution SDK for
/// Flutter.
///
/// Desktop targets (Windows x64, macOS arm64/x64, Linux x64) execute native
/// in-app checks, verified downloads, atomic staging, restart-and-apply, and
/// automatic rollback through the bundled `libdistributor` C ABI shared library
/// (loaded via Dart Native Assets with zero external runtime dependencies).
///
/// Non-installer platforms (iOS, Android, Web, Mac App Store, Microsoft Store,
/// Linux deb/rpm) remain 100% pure-Dart check-only: they detect version changes
/// and expose metadata (`hasUpdate`, `latestVersion`, `storeUri` /
/// `downloadUrl`) while reporting `inAppInstallSupported == false`, leaving UI
/// and external navigation entirely to the calling application.
library;

export 'src/native_client.dart';
export 'src/distribution.dart';
export 'src/update_controller.dart';
