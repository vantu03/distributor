# Verification & Test Report

Distributor distinguishes strictly between **natively tested on hardware** and
**cross-compiled / emulated** verification.

## 1. Native C++26 / CTest Matrix

| Target | Toolchain | CTest Result | Scope Verified |
| --- | --- | --- | --- |
| **Linux x64** (native) | GCC 15.2.0 (`-std=c++26`), CMake, Ninja, vcpkg static | **14/14 PASS** (0 warnings) | Foundation, 2,000+ mutation fuzz parsers, hostile packages, metadata/root rotation, state/rollback, **`distributor.progress`** (monotonic throttling, Range resume, Range-ignore `200 OK`, unknown `Content-Length`, delta fallback, 503 retry, cancellation, full checksum failure, zero/stalled speed, C ABI v1 & extended FIFO), C ABI + C11 client, `.distdelta` + native `.deb` (`dpkg-deb`) / `.rpm` / SquashFS (`unsquashfs`) / AppImage, CLI shim, full lifecycle E2E, **45/45** `nm`/`readelf` ABI audit, external `find_package(Distributor)` SDK consumer |
| **Windows x64** (native Windows 11) | MSVC 19.52 (`/std:c++latest`, `/MT`), vcpkg static | **14/14 PASS** (0 warnings) | All core, fuzz, security, **`distributor.progress`** (WinHTTP `Content-Length` & `Content-Range` parsing, Range resume, Range-ignore `200 OK`, unknown total, delta fallback, 503 retry, cancel, checksum failure, throttling), PE cert-table + icon/VERSIONINFO resource patching, `setup.exe` + Start Menu/Desktop/ARP + self-uninstall E2E, `dumpbin` **45/45** ABI/CRT audit, external C11/C++17 SDK consumer |
| **macOS ARM64** (native Apple Silicon) | Apple Clang 21 (`-std=c++26`, macOS 13.3+), vcpkg static | **13/13 PASS** (0 warnings) | All core, fuzz, security, **`distributor.progress`** (`curl[mbedtls]` Range resume, Range-ignore `200 OK`, unknown total, delta fallback, 503 retry, cancel, checksum failure, throttling), `.DS_Store` compact `540×320` HFS+ DMG (`hdiutil verify`), `productbuild` `.pkg`, `lipo` Universal Binary, `.app` bundle in-place delta + `renamex_np(RENAME_SWAP)` + rollback + `AppTranslocation` guard, `codesign --verify`, **45/45** `nm -gU` ABI audit, external SDK consumer |
| **Linux ARM64** (cross + QEMU on Linux x64) | `aarch64-linux-gnu-g++` 15.2, vcpkg `arm64-linux-distributor` | **4/4 QEMU + ABI PASS** | `distributor.progress`, `distributor.c_api`, `distributor.c_api_client`, and `readelf`/`nm` AArch64 **45/45** ABI audit (`libc`/`libm`/`ld-linux-aarch64` only) verified via `qemu-aarch64` |
| **Windows ARM64** (cross on Windows x64) | MSVC `Hostx64\arm64\cl.exe`, vcpkg `arm64-windows-distributor` | **Cross + ABI Verified (`v1.0.6`)** | `distributor.abi_symbols`, `distributor.installed_sdk`, and `dumpbin /headers` `AA64 (ARM64)` verification on all 5 binaries |
| **macOS x64** (cross slice on Apple Silicon) | Apple Clang 21 `x86_64`, vcpkg `x64-osx-distributor` | **Mach-O slice + Universal Verified (`v1.0.6`)** | `x86_64` Mach-O library & CLI binaries verified and merged into Universal Binaries via `/usr/bin/lipo` |

## 2. Dart FFI & Flutter SDK Verification (All 3 Desktop OSes)

| Platform | `bindings/dart` (`package:distributor`) | `integrations/flutter` (`package:distributor_flutter`) | Highlights Verified |
| --- | --- | --- | --- |
| **Linux x64** (native) | `dart analyze` 0 issues · **`14/14 PASS`** | `flutter analyze` 0 issues · **`21/21 PASS`** · `example` 0 issues | Core `DownloadProgress` + `DownloadStage` FIFO stream, HTTP Range resume (`resumedBytes`), delta → full fallback (`usingDelta: true → false`), unknown `Content-Length`, bad checksum never emits `completed`, CLI runner E2E, iOS/Android/Web check-only, `dart pub publish --dry-run` (0 package issues) |
| **macOS ARM64** (native) | `dart analyze` 0 issues · **`14/14 PASS`** | `flutter analyze` 0 issues · **`21/21 PASS`** | Full native progress lifecycle + `DesktopUpdateController` stages/fallback/resume + CLI runner E2E |
| **Windows 11 x64** (native) | `dart analyze` 0 issues · **`14/14 PASS`** | `flutter analyze` 0 issues · **`21/21 PASS`** | Full WinHTTP native progress lifecycle + `DesktopUpdateController` stages/fallback/resume + CLI runner E2E |

## 3. Progress Engine Benchmarks Summary

Full tables in [docs/benchmarks.md](benchmarks.md):
- **Callback reduction:** `100,000 → 101` (`-99.90%`) on synthetic 10 s stress; `130–259 → 12` (`-90.8%` to `-95.4%`) on real loopback fresh HTTP; `66–131 → 7` (`-89.4%` to `-94.7%`) on 50% resumed HTTP.
- **CPU overhead:** `9–42 ns/chunk` across macOS ARM64, Linux x64, and Windows 11 x64.
- **Wire-speed accuracy:** `0.1%–2.9%` error across all three OSes, with `resumed_bytes` strictly excluded from speed and ETA.

## 4. Live End-to-End Release Upgrades Verified

- **macOS ARM64 live GitHub `.app` delta upgrade:** Installed a real Flutter desktop app (`MiniCut 1.0.1`) from `.dmg`, executed live in-app update against GitHub Releases (`1.0.1 -> 1.0.2`, `54 KB` signed `.distdelta`), verified `renamex_np` atomic swap, `Info.plist` `1.0.2`, `codesign --verify --deep --strict`, and 1-step `1.0.1` rollback backup.
- **Linux x64 live GitHub delta upgrade:** Installed `MiniCut 1.0.1` portable directory, executed live in-app update against GitHub Releases (`1.0.1 -> 1.0.2`, `16 KB` signed `.distdelta`), verified atomic swap and version bump.

## 5. Not Yet Natively Runtime-Tested on Physical Hardware

- **Linux ARM64** physical hardware runtime (cross-compiled + `qemu-aarch64` verified).
- **Windows ARM64** physical hardware runtime (cross-compiled + `AA64` PE/ABI & SDK verified).
- **macOS x64 (Intel)** physical hardware runtime (`x86_64` Mach-O slice & Universal Binary verified on Apple Silicon).
