# Distributor triplet: Linux arm64. Every third-party dependency is a static PIC
# archive so libdistributor.so, the CLI and the runtime stub are self-contained.
set(VCPKG_TARGET_ARCHITECTURE arm64)
set(VCPKG_CRT_LINKAGE dynamic)
set(VCPKG_LIBRARY_LINKAGE static)
set(VCPKG_CMAKE_SYSTEM_NAME Linux)
set(VCPKG_C_FLAGS "-fPIC -fvisibility=hidden -ffunction-sections -fdata-sections")
set(VCPKG_CXX_FLAGS "-fPIC -fvisibility=hidden -ffunction-sections -fdata-sections")
