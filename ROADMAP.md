# Roadmap

## Completed & Verified (`v1.0.4`)

- **M1 — Native Foundation:** C++26 workspace, strict vcpkg Manifest Mode, Foundation library (`Error`, `Fs`, `Crypto`, `Version`, `Process`, `Http`), Public C ABI (`libdistributor`, ABI v1, 41 exported symbols), ABI symbol audit, C11/C++17 SDK export.
- **M2 — Packaging Foundation:** Standalone native CLI (`init`, `doctor`, `keygen`, `rotate-key`, `build`, `lipo`, `package`, `sign`, `delta`, `release`, `publish`, `inspect`, `verify`, `install`, `uninstall`, `rollback`, `repair`), `.distpkg` format, DSSE Ed25519 signatures, strict secure extraction.
- **M3 & M4 — Native Installer, Update Engine & Transactional Reliability:** Self-extracting setup bundle with native OS dialogs (Win32 `TaskDialogIndirect`, Linux `zenity`/`kdialog`), `distributor-launcher`, `distributor-updater`, `distributor-cli-shim`, versioned directories, atomic `install.json`, trial supervision, automatic rollback, blocklisting, root key rotation, HTTP Range resume, repair, uninstall, 2,000+ mutation parser fuzz suite.
- **M5 — Cross-Platform Packagers & Native Hardware Verification:**
  - **Linux x64 & ARM64:** Zero-external-tool `.deb` (validated by `dpkg-deb`), `.rpm` v4, SquashFS 4.0 (validated by `unsquashfs`), AppImage Type-2, portable `.tar.zst`, XDG desktop integration, and direct in-app self-update across `-setup`, portable dirs, and `/opt` `.deb`/`.rpm` (`pkexec` swap + non-root relaunch).
  - **Windows x64 & ARM64:** Native WinHTTP (`HttpWin.cpp`), `IntegrationWin.cpp`, PE Authenticode overlay & icon/VERSIONINFO patching, `WinVerifyTrust`, `signtool`, Start Menu/Desktop/ARP integration, clean self-uninstall. Natively tested on Windows 11 x64 (`13/13` CTest); ARM64 cross-compiled & PE/ABI-audited.
  - **macOS ARM64 & x64 (Universal):** Pure C++26 `.DS_Store` (`540×320` compact drag-and-drop HFS+ DMG + `kHasCustomIcon`), non-relocatable `productbuild` `.pkg`, `ditto` `.zip`, `lipo` Universal Binaries, `codesign` + `notarytool` + `stapler` + `spctl`, and direct `.app` bundle self-update via `renamex_np(RENAME_SWAP)` + rollback. Natively tested on Apple Silicon (`12/12` CTest).
- **M6 (Delta & Local Publish):** Signed `.distdelta` binary diff via Zstandard prefix patching with automatic full-package fallback (both manifest and app-owned API flows), verified local release repository publishing, real throughput/size/RSS benchmark.
- **M7 — Native SDK, Dart FFI & Flutter Integration:** CMake package export, 6 prebuilt SHA-256-pinned SDK archives published on GitHub Releases (`v1.0.4`), `package:distributor` (Dart FFI), and `distributor_flutter 1.0.4` published on pub.dev with Dart Native Assets hooks.

## Remaining Work

- **Remote Uploaders in `distributor publish`:** Add built-in GitHub Releases, GitLab, Gitea, and S3-compatible remote uploaders directly to `distributor publish` (currently validates and stages locally via `provider: local`).
- **Large Single-File Streaming Delta (> 64 MiB):** Add an optional streaming HDiffPatch codec so individual modified files larger than `64 MiB` can be delta-patched within bounded RAM instead of falling back to a compressed full file entry.
- **Native ARM64 Hardware & Intel macOS Runtime CI:** Run full native runtime test suites directly on physical Linux ARM64, Windows ARM64, and macOS x64 hardware (currently verified via cross-compilation, PE/Mach-O/ELF ABI audits, and QEMU E2E on Linux ARM64).
- **Continuous Security Fuzzing:** Add libFuzzer + ASan/UBSan continuous fuzzing harnesses alongside the existing deterministic 2,000+ mutation fuzz suite.
