# Distributor Architecture

Distributor is designed around four invariants inspired by MC Engine:

1. **Native Core independence:** All packaging, cryptography, networking,
   installation, staging, delta patching, and rollback logic lives in C++26
   static libraries (`Foundation` -> `Package` -> `Core`).
2. **Single public runtime boundary:** Applications link exactly one shared
   library (`libdistributor`) exposing an ISO C11 ABI (`distributor.h`). All
   internal C++ and third-party symbols are hidden (`-fvisibility=hidden` +
   linker version script / Apple export list / Windows `.def`). No C++
   exception ever crosses the C ABI.
3. **Zero duplicate Core linkage:** Flutter/Dart integrations load
   `libdistributor` once via Dart Native Assets. They never compile or statically
   link a second copy of Core, and never bundle the CLI or packaging writers.
4. **Strict vcpkg Manifest Mode:** Every third-party native library is pinned in
   `vcpkg.json` + `vcpkg-configuration.json` and built statically via custom
   `*-distributor` triplets. System and Homebrew third-party paths are rejected
   at configure time (`cmake/DistributorVcpkg.cmake`).

## Layer Responsibilities

| Target | Linkage | Contents |
| --- | --- | --- |
| `Distributor::Foundation` | Static | `Error` (`std::expected`), durable `Fs` (atomic writes + `FileLock`), `Crypto` (libsodium Ed25519 + SHA-256), SemVer 2.0 `Version`, `Logger` & `CancelToken`, argv-only `Process`, `Http` (`file://`, Linux `libcurl`+Mbed TLS, Windows `WinHTTP`). |
| `Distributor::Package` | Static | Streaming Zstd pipes, strict pax/ustar `Tar`, DSSE `Signing`, TUF-lite `Metadata` (`root.json`, `release.<ch>.json`), `.distpkg`, `.distdelta`, self-extracting `Bundle`. |
| `Distributor::Core` | Static | Versioned `Layout`, atomic `InstallState` machine, `UpdateClient`, `install`/`uninstall`/`verify_installation`, OS desktop integration. |
| `Distributor::Packagers` | Static (CLI-only) | Clean-room `.deb`, `.rpm` v4, SquashFS 4.0, and AppImage Type-2 writers. Never linked into `libdistributor` or runtime stubs. |
| `Distributor::Distributor` | Shared (`libdistributor`) | Single C ABI entry point for C, C++, Qt, Dart, and Flutter consumers. |
| `distributor-launcher` | Executable | Stable entry point (`<root>/<app>`), activates pending updates, supervises trial runs, automatically rolls back crashes. |
| `distributor-updater` | Executable | Self-extracting setup installer (when payload appended), detached update applier (`apply`), and uninstaller (`uninstall`). |
| `distributor` | Executable | Developer CLI orchestrating builds, packaging, delta generation, signing, release publishing, verification, and repair. |

## Runtime Process Model

In-app checks, downloads, signature verification, and delta/full staging run in
background threads inside the application process via `libdistributor`. The
running version directory is never modified in place. When the application is
ready to apply, it saves user data, calls `distributor_apply()`, and exits
normally. `distributor-updater` waits for the application PID (never kills it),
atomically flips `state/install.json` to activate the staged version in trial
mode, and starts `distributor-launcher`, which supervises the first run and
rolls back automatically if the new build crashes before calling
`distributor_mark_healthy()`.
