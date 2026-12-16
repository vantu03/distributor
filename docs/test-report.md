# Verification & Test Report (`v1.0.4`)

Distributor distinguishes strictly between **natively tested on hardware** and
**cross-compiled / emulated** verification.

## 1. Native C++26 / CTest Matrix (`v1.0.4`)

| Target | Toolchain | CTest Result | Scope Verified |
| --- | --- | --- | --- |
| **Linux x64** (native) | GCC 15.2.0 (`-std=c++26`), CMake, Ninja, vcpkg static | **13/13 PASS** (0 warnings) | Foundation, 2,000+ mutation fuzz parsers, hostile packages, metadata/root rotation, state/rollback, C ABI + C11 client, `.distdelta` + native `.deb` (`dpkg-deb`) / `.rpm` / SquashFS (`unsquashfs`) / AppImage, CLI shim, full lifecycle E2E + in-place `.deb`/portable delta swap, 41/41 `nm`/`readelf` ABI audit, external `find_package(Distributor)` SDK consumer |
| **Windows x64** (native Windows 11) | MSVC 19.52 (`/std:c++latest`, `/MT`), vcpkg static | **13/13 PASS** (0 warnings) | All core, fuzz, security, WinHTTP 503 retry + Range resume, PE cert-table + icon/VERSIONINFO resource patching, `setup.exe` + Start Menu/Desktop/ARP + self-uninstall E2E, `dumpbin` 41/41 ABI/CRT audit, external C11/C++17 SDK consumer |
| **macOS ARM64** (native Apple Silicon) | Apple Clang 21 (`-std=c++26`, macOS 13.3+), vcpkg static | **12/12 PASS** (0 warnings) | All core, fuzz, security, `curl[mbedtls]` HTTPS + Range resume, `.DS_Store` compact `540×320` HFS+ DMG (`hdiutil verify`), `productbuild` `.pkg`, `lipo` Universal Binary, `.app` bundle in-place delta + `renamex_np(RENAME_SWAP)` + rollback + `AppTranslocation` guard, `codesign --verify`, `nm`/`otool`/`vtool` 41/41 ABI audit, external SDK consumer |
| **Linux ARM64** (cross + QEMU on Linux x64) | `aarch64-linux-gnu-g++` 15.2, vcpkg `arm64-linux-distributor` | **Cross + ABI PASS** (`2/2` cross + QEMU E2E) | `readelf`/`nm` AArch64 41/41 ABI audit (only `libc`/`libm`/`ld-linux-aarch64`), external SDK test, and `qemu-aarch64` E2E run |
| **Windows ARM64** (cross on Windows x64) | MSVC `Hostx64\arm64\cl.exe`, vcpkg `arm64-windows-distributor` | **2/2 Cross PASS** | `distributor.abi_symbols` (41/41 exports), `distributor.installed_sdk`, and `dumpbin /headers` `AA64 (ARM64)` verification on all 5 binaries |
| **macOS x64** (cross slice on Apple Silicon) | Apple Clang 21 `x86_64`, vcpkg `x64-osx-distributor` | **Mach-O slice + Universal PASS** | `x86_64` Mach-O library & CLI binaries verified and merged into Universal Binaries via `/usr/bin/lipo` |

## 2. Live End-to-End Release Upgrades Verified (`v1.0.4`)

- **macOS ARM64 live GitHub `.app` delta upgrade:** Installed a real Flutter desktop app (`MiniCut 1.0.1`) from `.dmg`, executed live in-app update against GitHub Releases (`1.0.1 -> 1.0.2`, `54 KB` signed `.distdelta`), verified `renamex_np` atomic swap, `Info.plist` `1.0.2`, `codesign --verify --deep --strict`, and 1-step `1.0.1` rollback backup.
- **Linux x64 live GitHub delta upgrade:** Installed `MiniCut 1.0.1` portable directory, executed live in-app update against GitHub Releases (`1.0.1 -> 1.0.2`, `16 KB` signed `.distdelta`), verified atomic swap and version bump.

## 3. Dart FFI & Flutter SDK Verification (`distributor_flutter 1.0.4`)

- `integrations/flutter`: `flutter analyze` (**0 issues**), `flutter test` (**10/10 PASS** — downloads `v1.0.4` prebuilt Native Assets SDK from GitHub Releases, verifies archive + library SHA-256 against `DISTRIBUTOR_SDK.json`, asserts `libraryVersion == "1.0.4"`, `abiVersion == 1`, typed custom API evaluation, delta fields, and iOS/Android/Web check-only behavior), `dart pub publish --dry-run` (**0 warnings**).
- Downstream Flutter app (`MiniCut` pulling `distributor_flutter: ^1.0.4` from pub.dev): `flutter analyze` (**0 issues**), `flutter test test/features/updater/` (**27/27 PASS**).

## 4. Not Yet Natively Runtime-Tested on Physical Hardware

- **Linux ARM64** physical hardware runtime (cross-compiled + `qemu-aarch64` E2E verified).
- **Windows ARM64** physical hardware runtime (cross-compiled + `AA64` PE/ABI & SDK verified).
- **macOS x64 (Intel)** physical hardware runtime (`x86_64` Mach-O slice & Universal Binary verified on Apple Silicon).
