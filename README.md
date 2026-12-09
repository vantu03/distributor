# Distributor

**Distributor** is an independent, MIT-licensed, C++26 cross-platform
application packaging, installation, and secure in-app auto-update framework.

It combines Fastforge-style local build/package/release workflows with
Velopack/Sparkle-style native in-app auto-updates — with **zero dependency** on
Velopack, .NET, Rust/Cargo, Inno Setup, WiX, NSIS, Fastforge, Node.js, Python,
`dpkg-deb`, `rpmbuild`, or `mksquashfs`.

Flutter is one consumer of Distributor's public C ABI (`libdistributor`), not its
architectural foundation. C, C++, Qt, Dart, and other native applications use
the same SDK directly.

## Architecture at a Glance

```text
Strict vcpkg Manifest Mode (static PIC dependencies)
  ├── Distributor::Foundation   C++26: Error, Fs, Crypto (libsodium), Version, Process, Http
  ├── Distributor::Package      C++26: Zstd streams, strict pax/ustar, DSSE signing,
  │                             TUF-lite root/release metadata, .distpkg, .distdelta, SFX bundles
  ├── Distributor::Core         C++26: versioned layout, atomic state, trial/rollback,
  │                             UpdateClient, Install/Uninstall/Repair, OS integration
  └── Distributor::Packagers    C++26 (CLI-only): native .deb, .rpm v4, SquashFS 4.0, AppImage
        │
        ├── libdistributor.{so,dylib,dll}   Single public C ABI (27 exported symbols)
        │     ├── include/distributor/distributor.h     (ISO C11 ABI)
        │     ├── include/distributor/distributor.hpp   (header-only C++17+ wrapper)
        │     ├── bindings/dart/                        (pure Dart FFI + Native Assets)
        │     └── integrations/flutter/                 (thin headless Flutter SDK)
        └── Standalone Native Executables
              ├── distributor            Build, package, delta, release, publish, verify CLI
              ├── distributor-launcher   Stable entry point, trial supervision, auto-rollback
              └── distributor-updater    SFX setup bootstrapper, detached applier, uninstaller
```

## Quick Start (Linux x64)

### 1. Build Distributor from source

```sh
export VCPKG_ROOT=/opt/vcpkg
cmake --preset linux-x64-release
cmake --build build/linux-x64-release
ctest --preset linux-x64-release --output-on-failure
```

### 2. Package and release any prebuilt application

```sh
distributor init --app-id com.example.myapp --name "My App"
distributor keygen
distributor package --input ./build/release --version 1.0.0 --format distpkg --format setup --format deb --format rpm
distributor release --version 1.0.0 --notes "Initial release"
distributor publish
```

### 3. Generate a signed binary delta between two releases

```sh
distributor delta \
  --from dist/1.0.0/com.example.myapp-1.0.0-linux-x64-full.distpkg \
  --to   dist/1.1.0/com.example.myapp-1.1.0-linux-x64-full.distpkg
distributor release --version 1.1.0 --notes "Patch release"
distributor publish
```

### 4. Integrate into a C/C++ or Qt application

```cmake
find_package(Distributor CONFIG REQUIRED)
target_link_libraries(my_app PRIVATE Distributor::Distributor)
```

See [examples/c/hello_update.c](examples/c/hello_update.c),
[examples/cpp/hello_cpp.cpp](examples/cpp/hello_cpp.cpp), and
[examples/dart/main.dart](examples/dart/main.dart).

## Documentation

- [Architecture](docs/architecture.md) and [ADRs](docs/adrs/0001-cpp26-and-strict-vcpkg.md)
- [Package Format (.distpkg)](docs/specs/package-format.md),
  [Delta Format (.distdelta)](docs/specs/delta-format.md),
  [Update Protocol](docs/specs/update-protocol.md)
- [Public C ABI & Native SDK](docs/c-abi.md)
- [CLI Reference](docs/cli.md)
- [Build Instructions](docs/build.md)
- [Threat Model](docs/threat-model.md) and [SECURITY.md](SECURITY.md)
- [Platform Support Matrix](docs/platform-support.md)
- [Flutter Integration](docs/flutter-integration.md)
- [Benchmarks](docs/benchmarks.md) and [Test Report](docs/test-report.md)
- [Third-Party Notices](THIRD_PARTY_NOTICES.md) and [Roadmap](ROADMAP.md)
