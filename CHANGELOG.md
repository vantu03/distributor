# Changelog

## 0.1.0 (Initial Independent Greenfield Release)

### Native Core (C++26) & Security
- Implemented `Distributor::Foundation`, `Distributor::Package`,
  `Distributor::Core`, and `Distributor::Packagers` in strict C++26 with
  strict vcpkg Manifest Mode (`baseline 0e54c56a`).
- Implemented Ed25519 + SHA-256 signing over DSSE envelopes, TUF-inspired root
  key rotation (`1.root.json -> N.root.json`), channel release indexes with
  expiry and monotonic anti-rollback counters.
- Implemented streaming Zstandard `.distpkg` creation/extraction with strict
  POSIX pax/ustar security checks and reproducible timestamps.
- Implemented signed binary delta packages (`.distdelta`) using Zstandard
  prefix patching with bounded per-file memory limits and automatic full
  package fallback.
- Implemented versioned installation layout, atomic `install.json` commit,
  file locks, supervised trial launches, automatic rollback + version
  blocklisting, repair, and uninstall.
- Implemented loopback/HTTPS transport (`libcurl` + `Mbed TLS` on Linux with
  CA bundle discovery, retries, and HTTP Range resume; WinHTTP source written
  for Windows).

### Native Executables & Linux Packagers
- Built standalone `distributor` CLI, `distributor-launcher`, and
  `distributor-updater` (self-extracting setup bootstrapper + detached update
  applier + uninstaller).
- Built zero-external-tool native Linux writers for `.deb` (validated by
  `dpkg-deb`), `.rpm` v4, SquashFS 4.0 (validated by `unsquashfs`), and
  AppImage Type-2 assembly.

### Public C ABI, Native SDK, Dart FFI & Flutter
- Built single public shared library `libdistributor` (ABI v1, 27 exported
  symbols audited by `nm`/`readelf`, zero leaked C++/third-party symbols) and
  header-only C++17+ SDK wrapper (`distributor.hpp`).
- Added CMake `find_package(Distributor CONFIG REQUIRED)` export,
  `sdk-manifest.json`, and CPack SDK archives, verified by an external C11 +
  C++17 consumer test.
- Added pure Dart package `bindings/dart` (`package:distributor`) with
  `@ffi.Native`, `NativeCallable.listener`, and Dart Native Assets build hook.
- Added thin headless Flutter package `integrations/flutter`
  (`package:distributor_flutter_sdk`) with unified desktop/store/web providers.
