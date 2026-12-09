# ADR-0001: C++26 Native Core and Strict vcpkg Manifest Mode

- **Status:** Accepted
- **Date:** 2026-12-09

## Decision

1. Require `CMAKE_CXX_STANDARD=26` (`CMAKE_CXX_STANDARD_REQUIRED=ON`,
   `CMAKE_CXX_EXTENSIONS=OFF`) across all Distributor-owned native code.
2. Manage all third-party C/C++ dependencies exclusively through vcpkg Manifest
   Mode (`vcpkg.json` + pinned baseline in `vcpkg-configuration.json`) with
   dedicated static PIC triplets (`vcpkg/triplets/*-distributor.cmake`).
3. Reject system/Homebrew third-party discovery in `cmake/DistributorVcpkg.cmake`
   and verify every imported target resolves inside `${VCPKG_INSTALLED_DIR}`.
4. Separate CLI-only dependencies (`yaml-cpp`, `zlib`) into a vcpkg manifest
   feature (`cli`) and a separate CMake library (`Distributor::Packagers`) so
   runtime SDK consumers never pay for packaging tools.
5. Keep the header-only C++ convenience wrapper (`include/distributor/distributor.hpp`)
   compatible with C++17+ so existing C++ and Qt applications can adopt the SDK
   without upgrading their own language standard.

## Consequences

- `libdistributor.so` has zero non-glibc dynamic library dependencies and is
  relocatable across Linux distributions.
- Consumers using prebuilt SDKs (`find_package(Distributor CONFIG REQUIRED)` or
  Dart Native Assets) never need vcpkg or CMake to install Distributor.
