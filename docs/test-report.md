# Verification & Test Report

**Host Environment:** Linux x86_64, GCC 15.2.0 (`-std=c++26`), CMake 4.2.3, Ninja,
vcpkg baseline `0e54c56a29db185d784a3afeb864b8ca822c1866`, Dart 3.14.0, Flutter
3.50.1.

## 1. Native C++26 / CTest Suite (Release & Debug — Native Test Passed)

| # | Test Suite | Labels | Release Time | Result | Coverage |
| --- | --- | --- | --- | --- | --- |
| 1 | `distributor.foundation` | unit | 0.01 s | **PASS** | SemVer 2.0, atomic Fs, size limits, FileLock, SHA-256/Ed25519, RFC 3339, URL/scheme policy, file:// resume, no-shell Process |
| 2 | `distributor.fuzz_parsers` | security, fuzz | 0.02 s | **PASS** | 2000+ deterministic mutations across DSSE, root, release, manifest, delta, state, SemVer, tar, PE |
| 3 | `distributor.package` | unit, security | 0.12 s | **PASS** | Pax/ustar Unicode/long paths, reproducibility, hostile packages (traversal, symlinks, hard links, bombs, setuid, untrusted key, arch/OS mismatch, truncation), SFX bundle, PE cert table |
| 4 | `distributor.metadata` | unit, security | 0.01 s | **PASS** | Self-signed root, root rotation (`N -> N+1` dual-threshold), role separation, replay/rollback, expiry/freeze, tampering |
| 5 | `distributor.state` | unit, reliability | 0.11 s | **PASS** | Atomic state machine, activation, trial attempt counting, automatic rollback, blocklist, missing dir recovery, GC, exclusive locks |
| 6 | `distributor.c_api` | abi, integration | 1.06 s | **PASS** | Async check/download, progress & completion callbacks, header-only C++ SDK wrapper, loopback HTTP 503 retry + Range resume |
| 7 | `distributor.c_api_client` | abi | 0.00 s | **PASS** | Pure ISO C11 consumer, ABI version, error truncation, zero `struct_size` rejection, NULL safety |
| 8 | `distributor.delta_packagers` | unit, packagers, delta | 0.17 s | **PASS** | Signed `.distdelta` (copy/rename/patch/full, tampering, automatic full fallback in `UpdateClient`), native `.deb` validated by `/usr/bin/dpkg-deb`, native `.rpm` v4 verifier, native SquashFS 4.0 & AppImage validated by `/usr/bin/unsquashfs` |
| 9 | `distributor.e2e` | e2e, reliability | 1.87 s | **PASS** | Full lifecycle: CLI `keygen`/`package`/`verify`/`release`/`publish` -> SFX `setup` -> launcher v1.0.0 -> user data -> loopback HTTP (503 + mid-stream truncation) -> in-app update to v1.1.0 + restart + health mark + data intact -> broken v1.2.0 automatic rollback + blocklist -> root key rotation v2 + update to v1.3.0 -> corruption `repair` -> `uninstall` preserving user data |
| 10 | `distributor.abi_symbols` | abi | 0.03 s | **PASS** | Exact 27 `distributor_*@@DISTRIBUTOR_C_ABI_1` symbols via `nm -D`; zero non-system `NEEDED` libs or leaked host `RPATH` via `readelf -d` |
| 11 | `distributor.installed_sdk` | sdk, integration | 1.18 s | **PASS** | `cmake --install` to clean prefix + external C11 & C++17 consumer built & executed via `find_package(Distributor CONFIG REQUIRED)` without vcpkg |

**Total Native CTest:** **11/11 passed** (4.58 s in Release, 0 compiler warnings).

## 2. Dart FFI & Flutter Suites (Native Test Passed on Linux x64)

- `bindings/dart`: `dart analyze` (0 issues), `dart test` (**3/3 passed** — live
  Native Assets loading `libdistributor.so.0.1.0`, ABI & capability checks,
  structured exceptions, async check + real-time delta download progress stream
  + staging over loopback HTTP).
- `integrations/flutter`: `flutter analyze` (0 issues), `flutter test` (**2/2
  passed** — `UnifiedDistributor`, `StoreManagedProvider`, `GooglePlayProvider`).

## 3. Not Yet Natively Tested

- **Windows x64 / ARM64** (`HttpWin.cpp`, `IntegrationWin.cpp`, Authenticode
  signed `Setup.exe`): source-reviewed only; requires a native Windows MSVC host.
- **macOS ARM64 / x64** (`PlatformApple.cpp`, `.app` swap, DMG/PKG/notarization):
  source-reviewed only; requires a native macOS Xcode host.
- **Linux ARM64**: triplet/preset configured; requires an ARM64 host/runner.
