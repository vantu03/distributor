# Roadmap

## Completed & Natively Verified on Linux x64

- **M1 — Native Foundation:** C++26 workspace, strict vcpkg Manifest Mode,
  Foundation library (`Error`, `Fs`, `Crypto`, `Version`, `Process`, `Http`),
  Public C ABI (`libdistributor`), ABI symbol audit, C11/C++17 SDK export.
- **M2 — Packaging Foundation:** Standalone native CLI (`init`, `doctor`,
  `keygen`, `build`, `package`, `release`, `publish`, `inspect`, `verify`,
  `install`, `uninstall`, `rollback`, `repair`, `delta`), `.distpkg` format,
  DSSE Ed25519 signatures, strict secure extraction.
- **M3 & M4 — Native Installer, Update Engine & Transactional Reliability:**
  Self-extracting setup bundle, `distributor-launcher`, `distributor-updater`,
  versioned directories, atomic `install.json`, trial supervision, automatic
  rollback, blocklisting, root key rotation, HTTP Range resume, repair,
  uninstall, 2000-mutation parser fuzz suite.
- **M5 (Linux) — Zero-External-Tool Linux Packagers:** Native `.deb` writer
  (validated by `dpkg-deb`), `.rpm` v4 writer, SquashFS 4.0 writer (validated
  by `unsquashfs`), AppImage Type-2 assembly, portable `.tar.zst`, XDG desktop
  integration.
- **M6 (Delta & Local Publish):** Signed `.distdelta` binary diff via Zstandard
  prefix patching with automatic full-package fallback, verified local release
  repository publishing, real throughput/size/RSS benchmark.
- **M7 — Native SDK, Dart FFI & Flutter Integration:** CMake package export,
  CPack SDK archive, `package:distributor` (Dart FFI + Native Assets verified
  with live `dart test`), `package:distributor_flutter_sdk` (thin headless
  Flutter integration verified with `flutter test`).

## Remaining for Multi-Platform Production Readiness

- **M5 (Windows & macOS native verification):** Build and natively test
  `HttpWin.cpp`, `IntegrationWin.cpp`, signed PE Authenticode overlay
  `Setup.exe`, Windows x64/ARM64; build and natively test macOS x64/ARM64
  `NSURLSession` / `curl+SecTrust`, `renamex_np(RENAME_SWAP)` `.app` swap,
  `codesign` Designated Requirement verification, `hdiutil` DMG, `pkgbuild`
  PKG, and notarization on actual Windows and macOS hardware.
- **M6 (Remote Publishers & Large-File Delta):** Add GitHub Releases, GitLab,
  Gitea, and S3-compatible remote uploaders to `distributor publish`; add
  optional streaming HDiffPatch codec for modified individual files > 64 MiB.
- **M8 (Production Hardening):** Native Windows/macOS/Linux-ARM64 test matrix,
  libFuzzer/ASan/UBSan continuous fuzzing harnesses, OS code-signature
  enforcement (`WinVerifyTrust` / `SecStaticCodeCheckValidity`), and published
  signed prebuilt SDK checksums in `DISTRIBUTOR_SDK.json`.
