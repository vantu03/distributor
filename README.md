# Distributor

[![Release](https://img.shields.io/github/v/release/vantu03/distributor)](https://github.com/vantu03/distributor/releases/latest)
[![pub.dev](https://img.shields.io/pub/v/distributor_flutter)](https://pub.dev/packages/distributor_flutter)
[![License: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)

**Distributor** is an independent, MIT-licensed **C++26 application packaging CLI and native self-update engine with full custom-UI control** for desktop applications, with check-only version detection on mobile and web.

It combines two distinct concerns under one codebase without depending on Velopack, Sparkle, .NET, Rust/Cargo, Electron, Inno Setup, WiX, NSIS, Fastforge, Node.js, Python, `dpkg-deb`, `rpmbuild`, or `mksquashfs`:

1. **Packaging & Release Tooling (`distributor` CLI):** Builds signed update archives (`.distpkg`), binary deltas (`.distdelta`), self-extracting installers (`-setup.exe` / `-setup`), macOS `.dmg` / `.pkg` / Universal `lipo` bundles, and clean-room Linux `.deb` / `.rpm` / `SquashFS` / `AppImage` / `.tar.zst` packages.
2. **Self-Managed-UI Update Runtime (`libdistributor`):** A single shared library exporting a strict **ISO C11 ABI (`57` symbols, 100% ABI v1 backwards-compatible)** for C, C++17+, Qt, Dart, and Flutter (`distributor_flutter`) applications. Distributor Core is the single source of truth for pre-download preflight checks (disk space & write permissions), structured update lifecycle & error events, cooperative download pause/resume, real-time download progress, smoothed wire speed, ETA, HTTP Range resume, delta fallback, verification, and atomic staging — while your application owns 100% of its UI.

---

## Scope, Design Philosophy & Non-Goals

To evaluate Distributor accurately, it helps to separate what it **owns** from what it **intentionally leaves to the host application**:

### What Distributor Owns
- **Self-managed-UI in-app update API (`libdistributor`):** Version checking, Ed25519 + SHA-256 verification, TUF-inspired root key rotation, cooperative download pause/resume (flushing `.partial`, releasing the TCP socket, freezing active elapsed time, and resuming via `Range: bytes=<offset>-` or graceful `200 OK` restart), HTTP Range resume (including header-discovered `Content-Length` across WinHTTP and `libcurl`), real-time Core progress & lifecycle telemetry (`received_bytes`, `total_bytes`, `resumed_bytes`, wire-only smoothed `bytes_per_second`, `elapsed_ms`, `remaining_seconds`, `stage`, `using_delta`), binary delta patching with automatic full-package fallback, atomic installation, trial supervision, and 1-step rollback.
- **Explicit user control by default:** `auto_update` defaults to `false` (`0`). Update checks return plain data (`available`, `version`, `download_url`, `in_app_install_supported`, `using_delta`). Distributor never renders in-app UI, never silently auto-updates, never auto-restarts without an explicit `apply` call, and never auto-opens browser or app-store URLs.
- **Backend independence:** Applications can either use Distributor's signed `manifest.json` / `release.<channel>.json` indexes **or** call their own HTTP backend (e.g. `Dio`, `reqwest`, `libcurl`) and pass typed release fields straight into `distributor_evaluate_update()`.
- **Non-installer platform contract:** On iOS, Android, Web, Store-managed installs, read-only DMG mounts (`/Volumes/`), Gatekeeper `AppTranslocation` paths, or unmanaged dev builds, checks still detect new versions and return `in_app_install_supported = false` alongside `download_url` so the app decides how to respond.
- **User data isolation:** `distributor_get_user_paths()` resolves OS-standard data, config, and cache directories strictly outside `install_root` so updates never overwrite user databases/projects and uninstallation preserves user data by default.
- **Custom URL Schemes (Deep Linking):** Configure `app.url_schemes` in `distributor.yaml` (or `--url-scheme`) to register per-user Windows `HKCU\Software\Classes\<scheme>` protocol handlers (ownership-safe on upgrade/uninstall), inject `CFBundleURLTypes` into macOS `.app/Contents/Info.plist`, and emit `MimeType=x-scheme-handler/<scheme>;` + `update-desktop-database` hooks on Linux (`-setup`, `.deb`, `.rpm`, `AppImage`) with RFC 3986 validation and a reserved-scheme denylist.
- **Lightweight OS-native installer / updater UX (`distributor-updater`):** Standalone setup, apply, and uninstall executables render native OS dialogs (Win32 `TaskDialogIndirect` + `IFileOpenDialog` custom folder picker on Windows, `zenity`/`kdialog` on Linux, `osascript` / compact `540×320` drag-and-drop Finder `.DS_Store` DMG on macOS) with live path safety, disk-space, and user-data-isolation validation, automatic discovery of custom install directories on upgrade/uninstall, and zero embedded webview or UI framework.

### Explicit Non-Goals
- **Not an in-app UI library:** Update banners, release-note modals, progress bars, and "Restart to update" prompts belong to your application.
- **Not a hosted release SaaS / CDN:** Host artifacts on GitHub Releases, S3/R2, or your own HTTPS server.
- **Does not bypass OS trust gates:** Windows SmartScreen and macOS Gatekeeper require real Authenticode and Apple Developer ID + notarization certificates. Distributor integrates `signtool`, `codesign`, `productsign`, `xcrun notarytool`, `xcrun stapler`, and `spctl --assess`, but unsigned binaries will still trigger OS warnings.
- **Not a store publisher:** Does not submit packages to the Apple App Store, Google Play, Microsoft Store, Snapcraft, or Flathub.

---

## Architecture at a Glance

```text
Strict vcpkg Manifest Mode (static PIC dependencies; zero system/Homebrew leak)
  ├── Distributor::Foundation   C++26: Error (std::expected), atomic Fs, FileLock,
  │                             Crypto (libsodium Ed25519 + SHA-256), SemVer 2.0,
  │                             argv-only Process, Http (WinHTTP / libcurl+Mbed TLS)
  ├── Distributor::Package      C++26: Zstd streams, strict pax/ustar, DSSE signing,
  │                             TUF-lite root/release metadata, .distpkg, .distdelta,
  │                             SFX bundles, PE resources, macOS .DS_Store & lipo
  ├── Distributor::Core         C++26: versioned layout, atomic install.json state,
  │                             trial/rollback, UpdateClient, Install/Uninstall/Repair,
  │                             OS desktop integration
  └── Distributor::Packagers    C++26 (CLI-only, never linked into runtime):
                                native .deb, .rpm v4, SquashFS 4.0, AppImage Type-2
        │
        ├── libdistributor.{so.1,1.dylib,dll}   Single public C ABI (57 exported symbols, ABI v1)
        │     ├── bindings/c/include/distributor/distributor.h    (ISO C11 ABI)
        │     ├── bindings/c/include/distributor/distributor.hpp  (header-only C++17+ RAII)
        │     ├── bindings/dart/                                  (pure Dart FFI + Native Assets)
        │     └── integrations/flutter/                           (self-managed-UI Flutter SDK on pub.dev)
        └── Standalone Native Executables
              ├── distributor            Build, package, lipo, sign, delta, release, verify CLI
              ├── distributor-launcher   Stable entry point, trial supervision, auto-rollback
              ├── distributor-updater    SFX setup GUI, detached update applier, uninstaller
              └── distributor-cli-shim   Optional PATH CLI launcher for bundled command tools
```

### 4-Stage In-App Update Lifecycle

| Stage | Owner | Behavior |
| --- | --- | --- |
| **1. Check** | App backend (`Dio`/`http`) + `evaluate_update()` **or** `check_with_options()` | Compares SemVer, validates channel/OS/arch, verifies signatures/expiry when using signed indexes, and reports `available`, `mandatory`, `using_delta`, `in_app_install_supported`. |
| **2. Decide UI** | Host Application | Shows release notes / progress / prompts on its own terms. No silent downloads or forced restarts. |
| **3. Download, Progress & Verify** | Native `libdistributor` | Streams `.distdelta` (if matching) or `.distpkg` directly to disk with HTTP Range resume, emits throttled (~100 ms) Core-computed progress (`received_bytes`, `total_bytes`, `resumed_bytes`, smoothed wire `bytes_per_second`, ETA, and exact stage `downloading` → `verifying` → `applying_delta` / `falling_back_to_full` → `extracting` → `completed`), verifies SHA-256 + Ed25519 natively, and falls back from delta to full `.distpkg` automatically. |
| **4. Apply & Rollback** | Native `distributor-updater` + `distributor-launcher` | Waits for app exit (never kills the app), atomically commits the new version (or swaps `.app` via `renamex_np` / Linux dir swap), keeps 1-step rollback backup, and automatically rolls back + blocklists a broken release if it crashes before calling `mark_healthy()`. |

---

## Platform & Format Support Matrix (v1.0.8)

Distributor distinguishes strictly between **natively tested on hardware**, **cross-compiled / QEMU-verified**, and **unit-tested** targets.

| Target | Packaging Formats | In-App Self-Update Mechanism | Prebuilt SDK Size (`v1.0.8`) | Verification Status |
| --- | --- | --- | --- | --- |
| **Windows x64** | `.distpkg`, `.distdelta`, `-setup.exe` (GUI + icon/VERSIONINFO + folder picker), `.zip`, `signtool` | Per-user `%LOCALAPPDATA%\Programs\<id>` (or custom dir), detached `distributor-updater.exe`, WinHTTP Range resume & pause/resume, Start Menu/Desktop/ARP + URL schemes, clean self-uninstall | `800 KB` (`.zip`, static `/MT` CRT) | **Natively tested on Windows 11 x64** (`19/19` CTest, `dumpbin` 57/57 ABI audit, WinHTTP pause/resume & progress, Dart `18/18` + Flutter `25/25`) |
| **Windows ARM64** | Same as Windows x64 | Same as Windows x64 | `727 KB` (`.zip`, static `/MT` CRT) | **Cross-compiled on Windows x64** (`2/2` cross CTest + `57/57` `AA64` PE/ABI audit on all 5 binaries; native ARM64 hardware runtime pending) |
| **macOS ARM64** | `.distpkg`, `.distdelta`, `.dmg` (`540×320` HFS+ drag-and-drop + volume icon), `.pkg` (non-relocatable), `.zip` (`ditto`), Universal `lipo`, `codesign` + `notarytool` + `stapler` | Direct `.app` bundle self-update (`.dmg`/`.pkg`/`.zip` in `/Applications` or `~/Applications`) via `renamex_np(RENAME_SWAP)` + admin fallback + quarantine clear + 1-step rollback; also per-user `-setup` | `1.1 MB` (`.tar.gz`, macOS 13.3+, static `curl[mbedtls]`) | **Natively tested on Apple Silicon** (`18/18` CTest, `57/57` ABI symbols, pause/resume & progress, live GitHub delta `.app` upgrade, Dart `18/18` + Flutter `25/25`) |
| **macOS x64** | Same as macOS ARM64 + Universal Binary slices | Same as macOS ARM64 | `1.3 MB` (`.tar.gz`, macOS 13.3+) | **`x86_64` Mach-O slice & `57/57` ABI verified on macOS ARM64** (native Intel runtime requires macOS x64 host) |
| **Linux x64** | `.distpkg`, `.distdelta`, `-setup` (GUI `zenity`/`kdialog` + folder picker), `.deb`, `.rpm` v4, `.tar.zst`, `SquashFS 4.0`, `AppImage` | Per-user `-setup` (zero `sudo`, custom dir), portable `.tar.zst` dirs, and Distributor-built `.deb`/`.rpm` (`/opt/<id>` via `pkexec` elevation, always relaunching as normal user) with atomic swap & rollback | `1.8 MB` (`.tar.gz`, static `libstdc++` + `curl[mbedtls]`) | **Natively tested on Linux x64** (`19/19` CTest, `57/57` ABI audit, pause/resume & progress, live GitHub delta upgrade, Dart `18/18` + Flutter `25/25`) |
| **Linux ARM64** | Same as Linux x64 | Same as Linux x64 | `1.7 MB` (`.tar.gz`, only `libc`/`libm`/`ld-linux`) | **Cross-compiled + QEMU verified on Linux x64** (`13/13` QEMU CTest incl. `pause_resume` + `57/57` `aarch64` ABI audit; native ARM64 hardware pending) |
| **iOS / Android / Web** | N/A (store / web managed) | Strictly check-only (`in_app_install_supported = false`, zero desktop binaries bundled, never auto-opens links) | `0 B` native assets | **Unit tested** across Linux, Windows, and macOS |

---

## Security & Reliability Summary

Full details and test mappings are documented in [docs/threat-model.md](docs/threat-model.md) and [SECURITY.md](SECURITY.md).

- **Cryptographic trust:** DSSE v1 PAE envelopes with Ed25519 (`libsodium`) over `root`, `release`, `manifest`, and `delta` payloads; SHA-256 is verified in addition to signatures, never as a substitute.
- **Key compromise recovery:** Offline `root.key` rotates online `release.key` via chained `root.json` (`N -> N+1`).
- **Replay & freeze protection:** Monotonic `release_metadata_version` persisted in `state/install.json` plus RFC 3339 `expires` checks on `root.json` and `release.<channel>.json`.
- **Hostile archive hardening:** Path traversal / Zip Slip rejection, parent-before-child ordering, escaping symlink and hard-link rejection, `O_NOFOLLOW`/`O_EXCL` extraction into `0700` staging dirs, Zstd window capped at `2^27`, bounded extraction limits, and a 2,000+ mutation deterministic parser fuzz suite (`distributor.fuzz_parsers`).
- **Process & privilege hygiene:** Every child process is spawned via `argv` vectors (`posix_spawn` / `CreateProcessW`), never through a shell. On Linux `/opt` updates, only the privileged swap step invokes `pkexec`; the updated application is always relaunched as the original non-root user.
- **Safe read-only handling:** Running from a mounted `.dmg` (`/Volumes/`), macOS Gatekeeper `AppTranslocation`, or a read-only mount automatically disables in-place patching and falls back to `check_only`.

---

## Objective Comparison & Trade-Offs

No packaging/update tool is best for every team. The table below compares Distributor candidly against common alternatives:

| Criterion | Distributor | Velopack | Sparkle / WinSparkle | OS Package Managers / App Stores |
| --- | --- | --- | --- | --- |
| **Core stack & ABI** | Native C++26 core, single 57-symbol ISO C11 ABI (`libdistributor`, ABI v1) | C# / .NET CLI + Rust/C# client runtimes | Obj-C/Swift (macOS) + C++/Win32 (Windows); separate projects | OS-managed (APT/DNF/Homebrew/Store) |
| **Zero-dependency native packagers** | Native `.deb`, `.rpm`, `SquashFS`, `AppImage`, `-setup`, `.distpkg`, `.distdelta`; uses native Apple tools on macOS | Relies on .NET CLI / platform helpers; `.AppImage` on Linux | Archive-only (bring your own DMG/MSI/NSIS packager) | Native to OS ecosystem |
| **Self-managed UI & custom backend API** | First-class (`evaluate_update` accepts typed params; Core-computed progress/speed/ETA/stage; zero UI lock-in; `auto_update = false` default) | Feed/GitHub/S3 oriented; partial custom source support | Appcast XML feed oriented; built-in UI dialogs | Managed by store/repo |
| **Linux in-app self-update** | `-setup` (zero `sudo`), portable dirs, and Distributor `.deb`/`.rpm` (`/opt` via `pkexec`) | AppImage self-replacement | Not supported natively | Handled externally by OS |
| **macOS `.app` in-app update** | `.app` atomic swap (`renamex_np`) + rollback (`.dmg`/`.pkg`/`.zip`) | `.app` update via Velopack helper | Gold-standard macOS UX & XPC privilege separation | Handled externally by App Store / Brew |
| **Ecosystem maturity** | **New (`v1.0.4`)**, small community, battle-tested on initial production apps | Mature, active community, broad language SDKs | Decades of production hardening on macOS | Universal OS trust & discovery |

**When Distributor is a strong fit:** You ship a native C/C++/Qt/Dart/Flutter desktop app across Windows, macOS, and Linux, want a single lightweight C ABI with zero UI lock-in, want to keep your own backend API/auth instead of fixed feed schemas, and want unified packaging + binary deltas + rollback.

**When another tool may fit better:** You only target macOS (Sparkle is battle-tested with XPC), you want a mature .NET/Electron ecosystem with built-in hosted uploaders (Velopack), or you distribute exclusively through App Stores / Linux distro repos where in-app self-updaters are discouraged.

---

## Known Limitations & Honest Caveats

1. **OS code-signing is still required for trust:** Without an Authenticode certificate (EV or Azure Trusted Signing) on Windows, SmartScreen displays *"Unknown publisher"* for downloaded `.exe` installers; without an Apple Developer ID + notarization on macOS, Gatekeeper blocks downloaded `.dmg`/`.pkg` files until explicitly allowed. Distributor automates invoking signing tools (`distributor sign`), not obtaining publisher trust.
2. **Ubuntu 24.04+ `.deb` double-click UX:** Canonical's Snap App Center on Ubuntu 24.04+ does not register as a local `.deb` handler in GNOME Files (double-clicking opens Archive Manager for all local `.deb` files, including Chrome/VS Code). On Linux, either instruct users to run `sudo apt install ./App.deb` / `gdebi`, or ship Distributor's per-user `-setup` GUI installer (no `sudo` required).
3. **macOS host required for Apple formats:** While `.distpkg`, `.distdelta`, `.deb`, `.rpm`, `SquashFS`, `AppImage`, and `.zip` are generated cross-platform in pure C++, building `.dmg` (`hdiutil`), `.pkg` (`pkgbuild`/`productbuild`), `lipo`, and Apple signing/notarization requires a macOS host.
4. **Remote uploaders in `distributor publish`:** `distributor publish` currently validates checksums/manifests and publishes to a local staging directory (`provider: local`); uploading to GitHub Releases, S3, or a CDN is performed by CI or `gh release upload`.
5. **Single-file delta cap:** Zstandard prefix-based binary deltas cap individual modified files at `64 MiB` to bound RAM usage; files larger than `64 MiB` are stored cleanly as compressed full entries (streaming HDiffPatch for >64 MiB files is on the roadmap).
6. **Building Distributor itself requires C++26 + vcpkg:** Consumers of prebuilt SDKs (`GitHub Releases`, `pub.dev`) need **neither** C++26 nor vcpkg — only contributors building Distributor from source do.

---

## Quick Start

### 1. Consume Prebuilt SDK (Recommended — Zero C++ Build Required)

**Flutter (`pub.dev`):**
```yaml
dependencies:
  distributor_flutter: ^1.0.8
```
Desktop builds automatically download the SHA-256-pinned `libdistributor` binary for the target OS/arch via Dart Native Assets (`hook/build.dart`) and cache it locally for offline reuse; iOS, Android, and Web bundle zero native binaries. Flutter projects also get the built-in Dart CLI directly with zero separate install:

```sh
dart run distributor_flutter:distributor --help
dart run distributor_flutter:distributor init --app-id com.example.myapp --name "MyApp"
dart run distributor_flutter:distributor keygen
dart run distributor_flutter:distributor package --input ./build/linux/x64/release/bundle --version 1.0.0 \
  --format distpkg --format setup --format deb --format portable
```

See [integrations/flutter/README.md](integrations/flutter/README.md) and [docs/flutter-integration.md](docs/flutter-integration.md).

**C / C++17+ / Qt (CMake):**
Download and extract the matching `distributor-sdk-1.0.8-<os>-<arch>.{tar.gz,zip}` (and optional `distributor-cli-1.0.8-<os>-<arch>.{tar.gz,zip}`) archive from [GitHub Releases](https://github.com/vantu03/distributor/releases/latest) (verified against `SHA256SUMS.txt`), then point `CMAKE_PREFIX_PATH` at it:

```cmake
find_package(Distributor CONFIG REQUIRED)
target_link_libraries(my_app PRIVATE Distributor::Distributor)
```

### 2. Package & Generate Signed Binary Deltas (`distributor` CLI)

```sh
# Initialize project config and offline/online Ed25519 keys
distributor init --app-id com.example.myapp --name "MyApp"
distributor keygen

# Package v1.0.0 (filenames default to sanitized app.name, e.g. MyApp-1.0.0-...)
distributor package --input ./build/v1.0.0 --version 1.0.0 \
  --format distpkg --format setup --format deb --format rpm --format portable
distributor release --version 1.0.0 --notes "Initial release"

# Package v1.1.0 and produce a signed binary delta from v1.0.0 -> v1.1.0
distributor package --input ./build/v1.1.0 --version 1.1.0 \
  --format distpkg --format setup --format deb --format rpm --format portable
distributor delta \
  --from dist/1.0.0/MyApp-1.0.0-linux-x64-full.distpkg \
  --to   dist/1.1.0/MyApp-1.1.0-linux-x64-full.distpkg
distributor release --version 1.1.0 --notes "Patch release"
distributor verify dist/1.1.0/MyApp-1.1.0-linux-x64-full.distpkg
```

### 3. Headless Update Check via ISO C11 ABI (App-Owned API)

```c
#include <distributor/distributor.h>

distributor_context_options opts;
distributor_context_options_init(&opts);
distributor_context* ctx = NULL;
distributor_context_create(&opts, &ctx);

// Confirm healthy boot (cancels trial mode; prevents automatic rollback)
int32_t changed = 0;
distributor_mark_healthy(ctx, &changed);

// Pass typed release fields fetched from your own backend API (no manifest.json required)
distributor_remote_release remote;
distributor_remote_release_init(&remote);
remote.version = "1.1.0";
remote.download_url = "https://cdn.example.com/MyApp-1.1.0-linux-x64-full.distpkg";
remote.sha256 = "<64-hex-full-sha256>";
remote.delta_url = "https://cdn.example.com/MyApp-1.1.0-from-1.0.0-linux-x64.distdelta";
remote.delta_sha256 = "<64-hex-delta-sha256>";

distributor_update_info info;
distributor_update_info_init(&info);
if (distributor_evaluate_update(ctx, &remote, &info) == DISTRIBUTOR_OK && info.available) {
    if (info.in_app_install_supported) {
        // Show your own UI; only download & apply after user confirms
    } else {
        // Non-installer platform: present info.download_url however your app prefers
    }
}
distributor_update_info_free(&info);
distributor_context_destroy(ctx);
```

See runnable examples in [examples/c/hello_update.c](examples/c/hello_update.c), [examples/cpp/hello_cpp.cpp](examples/cpp/hello_cpp.cpp), and [examples/dart/main.dart](examples/dart/main.dart).

### 4. Build & Verify Distributor from Source

Requires a C++26 compiler (GCC 15+, Apple Clang 21+, or MSVC 19.44+), CMake >= 3.30, Ninja, and bootstrapped `vcpkg`:

```sh
export VCPKG_ROOT=/opt/vcpkg
cmake --preset linux-x64-release
cmake --build --preset linux-x64-release
ctest --preset linux-x64-release --output-on-failure
```

Cross-compilation presets are included for `linux-arm64-release`, `windows-x64-release`, `windows-arm64-release`, `macos-arm64-release`, and `macos-x64-release`. See [docs/build.md](docs/build.md).

---

## Measured Footprint & Performance (Linux, macOS & Windows)

- **Progress engine throttling & speed accuracy (`distributor_benchmark`):** Monotonic ~100 ms throttling cuts synthetic callbacks by **`99.90%`** (`100,000 → 101`, `9–42 ns/chunk`) and real loopback HTTP callbacks by **`89%–95%`** while maintaining **`0.1%–2.9%`** wire-speed accuracy on both fresh and 50% Range-resumed transfers across Linux (`libcurl`), macOS (`libcurl`), and Windows (`WinHTTP`).
- **32 MiB mixed app tree (`distributor_benchmark`):** `.distpkg` pack up to `111.4 MiB/s`, Ed25519 verify + extract up to `188.9 MiB/s`, 4 KiB binary patch delta size `5.31 KiB` (`0.03%` of full package), delta verify + apply up to `191.7 MiB/s`. See [docs/benchmarks.md](docs/benchmarks.md).

---

## Documentation

- **Design & Specs:** [Architecture](docs/architecture.md) · [ADRs](docs/adrs/0001-cpp26-and-strict-vcpkg.md) · [Package Format (`.distpkg`)](docs/specs/package-format.md) · [Delta Format (`.distdelta`)](docs/specs/delta-format.md) · [Update Protocol](docs/specs/update-protocol.md)
- **Reference:** [Public C ABI & Native SDK](docs/c-abi.md) · [CLI Reference](docs/cli.md) · [Flutter Integration](docs/flutter-integration.md) · [Build Instructions](docs/build.md)
- **Verification & Security:** [Platform Support Matrix](docs/platform-support.md) · [Verification & Test Report](docs/test-report.md) · [Benchmarks](docs/benchmarks.md) · [Threat Model](docs/threat-model.md) · [SECURITY.md](SECURITY.md)
- **Project:** [Changelog](CHANGELOG.md) · [Roadmap](ROADMAP.md) · [Releasing](RELEASING.md) · [Contributing](CONTRIBUTING.md) · [Third-Party Notices](THIRD_PARTY_NOTICES.md) · [License (MIT)](LICENSE)
