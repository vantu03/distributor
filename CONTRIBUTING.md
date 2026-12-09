# Contributing to Distributor

## Architectural Rules

1. **C++26 everywhere in Native Core and tools:** Keep `CMAKE_CXX_STANDARD=26`
   and zero warnings under `-Wall -Wextra -Wpedantic -Wshadow -Wconversion` (or `/W4`).
2. **Strict vcpkg Manifest Mode:** Never add system/Homebrew fallbacks or
   unpinned third-party dependencies. Update `THIRD_PARTY_NOTICES.md` whenever
   a dependency changes.
3. **Zero external packaging toolchains:** Do not add runtime or packaging
   dependencies on Velopack, .NET, Rust, Inno Setup, WiX, NSIS, Fastforge,
   Node.js, Python, `dpkg-deb`, `rpmbuild`, or `mksquashfs`.
4. **Single public C ABI (`libdistributor`):** Never export C++ STL symbols,
   never let exceptions cross `extern "C"`, and keep `distributor.map` in sync
   with `distributor.h`.
5. **No duplicate Core linkage:** Flutter/Dart integrations must consume only
   `libdistributor` via FFI and Native Assets.
6. **Evidence over claims:** Every feature must ship with automated tests that
   actually execute the behavior. Never claim native support for an OS/arch
   that was only source-reviewed or cross-compiled.

## Local Verification Commands

```sh
export VCPKG_ROOT=/opt/vcpkg
cmake --preset linux-x64-release
cmake --build build/linux-x64-release
ctest --preset linux-x64-release --output-on-failure

cd bindings/dart && dart analyze && dart test
cd ../../integrations/flutter && flutter analyze && flutter test
```
