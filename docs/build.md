# Building Distributor

## Prerequisites (For Building Distributor Itself)

- C++26-capable compiler (tested: GCC 15.2.0 on Linux x64; Clang 21+ / MSVC 19.44+ targeted).
- CMake >= 3.30 and Ninja.
- Bootstrapped vcpkg (`VCPKG_ROOT` pointing at a vcpkg checkout covering baseline
  `0e54c56a29db185d784a3afeb864b8ca822c1866`).
- Optional for Dart/Flutter bindings: Dart SDK >= 3.14.0 / Flutter >= 3.24.0.

End-user application developers consuming prebuilt Distributor SDK/CLI releases
do **not** need vcpkg, CMake, or a C++26 compiler.

## Configure, Build, Test, and Package

```sh
export VCPKG_ROOT=/opt/vcpkg

# Debug
cmake --preset linux-x64-debug
cmake --build build/linux-x64-debug
ctest --preset linux-x64-debug --output-on-failure

# Release + benchmarks + Native SDK archive
cmake --preset linux-x64-release -DDISTRIBUTOR_BUILD_BENCHMARKS=ON
cmake --build build/linux-x64-release
ctest --preset linux-x64-release --output-on-failure
./build/linux-x64-release/distributor_benchmark
(cd build/linux-x64-release && cpack -G TGZ)
```

### Cross-Compiling Linux ARM64 (`aarch64`) on Linux x64

Install the GNU `aarch64` cross-compiler (and optionally `qemu-user` + `qemu-user-binfmt` to run ARM64 CTest suites directly on Linux x64):

```sh
sudo apt update && sudo apt install -y gcc-aarch64-linux-gnu g++-aarch64-linux-gnu
# Optional (run ARM64 tests on x64 host):
sudo apt install -y qemu-user qemu-user-binfmt
```

Then configure, build, and test with the `linux-arm64-*` presets (vcpkg automatically builds all static dependencies for `arm64-linux-distributor`):

```sh
export VCPKG_ROOT=/opt/vcpkg
cmake --preset linux-arm64-release
cmake --build --preset linux-arm64-release
ctest --preset linux-arm64-release --output-on-failure
```

### Cross-Compiling Windows ARM64 on Windows x64

Install the **MSVC C++ ARM64/ARM64EC build tools** (`Microsoft.VisualStudio.Component.VC.Tools.ARM64`) component in Visual Studio Installer, then run the helper script from any PowerShell window:

```powershell
.\scripts\build-windows-arm64.ps1              # Release + ARM64 PE/ABI & SDK audit
.\scripts\build-windows-arm64.ps1 -Package     # Also produce distributor-sdk-*-windows-arm64.zip
```

Or manually from a shell initialized with `vcvarsall.bat amd64_arm64`:

```powershell
cmake --preset windows-arm64-release
cmake --build --preset windows-arm64-release
ctest --preset windows-arm64-cross --output-on-failure
```

### Runtime-Only SDK Build (Minimal Dependencies)

To build only `libdistributor` and the runtime stubs without `yaml-cpp`,
`zlib`, or `Catch2`:

```sh
cmake --preset linux-x64-release -DDISTRIBUTOR_BUILD_CLI=OFF -DDISTRIBUTOR_BUILD_TESTS=OFF
cmake --build build/linux-x64-release --target distributor_c_api distributor-launcher distributor-updater
```

### Dart & Flutter Verification

```sh
cd bindings/dart && dart pub get && dart analyze && dart test -r expanded
cd ../../integrations/flutter && flutter pub get && flutter analyze && flutter test -r expanded
```
