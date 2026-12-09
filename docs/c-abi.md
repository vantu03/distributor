# Public C ABI and Native SDK

Distributor exports a single shared runtime library (`libdistributor.so.1`,
`libdistributor.1.dylib`, `distributor.dll`) defined by
[bindings/c/include/distributor/distributor.h](../bindings/c/include/distributor/distributor.h)
and exported strictly through
[bindings/c/distributor.map](../bindings/c/distributor.map).

## ABI Contract (`DISTRIBUTOR_ABI_VERSION == 1`)

- **ISO C11 header:** Verified by `distributor_test_c_api_client` (`C_STANDARD 11`,
  `C_EXTENSIONS OFF`).
- **27 exported symbols only:** Verified by `distributor.abi_symbols` using
  `nm -D` and `readelf -d`. Zero C++ STL, `zstd`, `libsodium`, `libcurl`, or
  `Mbed TLS` symbols are exported; zero host paths appear in `RPATH`.
- **Forward-compatible versioned structs:** Caller-filled structs begin with
  `uint32_t struct_size` initialized via `*_init()`.
- **No exceptions across C ABI:** Every entry point translates errors into
  `distributor_status` codes plus thread-local `distributor_last_error()` and
  per-operation `distributor_operation_error()` (safe for cross-thread Dart
  `NativeCallable.listener` consumers).
- **Explicit ownership:** Output strings inside `distributor_install_info` and
  `distributor_update_info` are released by `distributor_*_free()`.

## CMake Native SDK Consumption (C, C++17+, Qt)

Install or extract `distributor-sdk-<version>-<os>-<arch>.tar.gz` and point
`CMAKE_PREFIX_PATH` at it (no vcpkg or C++26 required by consumers):

```cmake
find_package(Distributor CONFIG REQUIRED)
target_link_libraries(my_app PRIVATE Distributor::Distributor)
```

C++ consumers can include `<distributor/distributor.hpp>` for an inline
header-only RAII wrapper (`distributor::sdk::Updater`) compatible with C++17+.
