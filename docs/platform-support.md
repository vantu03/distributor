# Platform Support Matrix

Distributor distinguishes strictly between **natively tested** targets and
targets that are only **source-reviewed** or **not yet tested**.

| Target | Core & C ABI | CLI & Packagers | Self-Update & Rollback | Verification Status |
| --- | --- | --- | --- | --- |
| **Linux x64** | `libdistributor.so.1` (GCC 15.2, C++26, static vcpkg) | `.distpkg`, `.distdelta`, `setup`, `.tar.zst`, `.deb`, `.rpm`, `.sqfs`, `AppImage` | Full E2E (`distributor-launcher` + `distributor-updater` + HTTP resume + rollback + rotation) | **Native test passed** (11/11 CTest + Dart FFI + Flutter tests) |
| **Linux ARM64** | Triplet & preset configured (`arm64-linux-distributor`) | Same as Linux x64 | Same as Linux x64 | **Not yet tested** (no ARM64 host in current environment) |
| **Windows x64 / ARM64** | Triplets & presets configured (`*-windows-distributor`), WinHTTP (`HttpWin.cpp`), Win32 `Process`/`Fs`/`FileLock`, `distributor.def`, PE cert-table overlay awareness | `.distpkg`, `.distdelta`, `setup.exe` overlay bootstrapper, `IntegrationWin.cpp` (IShellLinkW + AUMID + HKCU ARP) | Versioned dirs + launcher indirection + Win32 process wait | **Source-reviewed / Not yet tested** (requires Windows MSVC host) |
| **macOS ARM64 / x64** | Triplets & presets configured (`*-osx-distributor`, deployment target 12.0), Apple exported symbols list | `PlatformApple.cpp` (`hdiutil` DMG, `pkgbuild` PKG, `codesign` verify) | `renamex_np(RENAME_SWAP)` bundle swap + quarantine clear | **Source-reviewed / Not yet tested** (requires macOS Xcode host; HTTPS transport on macOS requires adding `curl[openssl]` or `NSURLSession` implementation) |
| **iOS / Android / Web (Flutter)** | Zero desktop native binaries bundled | N/A | Store-compliant providers (`AppStoreProvider`, `GooglePlayProvider`, `StoreManagedProvider`) in `distributor_flutter_sdk` | **Unit tested** (Dart/Flutter unit tests on Linux host) |
