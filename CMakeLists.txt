cmake_minimum_required(VERSION 3.30)

if(CMAKE_HOST_APPLE AND NOT DEFINED CMAKE_OSX_DEPLOYMENT_TARGET AND "$ENV{MACOSX_DEPLOYMENT_TARGET}" STREQUAL "")
    set(CMAKE_OSX_DEPLOYMENT_TARGET "12.0" CACHE STRING "Minimum macOS deployment target")
endif()

include(cmake/DistributorVcpkg.cmake)

project(Distributor VERSION 0.1.0 LANGUAGES C CXX)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_BINARY_DIR)
    message(FATAL_ERROR "In-source builds are disabled; use a preset (cmake --preset linux-x64-debug).")
endif()

set(CMAKE_CXX_STANDARD 26)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_CXX_VISIBILITY_PRESET hidden)
set(CMAKE_C_VISIBILITY_PRESET hidden)
set(CMAKE_VISIBILITY_INLINES_HIDDEN ON)
if(MSVC)
    # Static CRT: setup/launcher/updater must run without the VC++ redistributable.
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)
include(cmake/DistributorBuild.cmake)

# Third-party dependencies: vcpkg manifest only (see vcpkg.json).
find_package(zstd CONFIG REQUIRED)
find_package(unofficial-sodium CONFIG REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)
if(TARGET zstd::libzstd_static)
    set(DISTRIBUTOR_ZSTD_TARGET zstd::libzstd_static)
else()
    set(DISTRIBUTOR_ZSTD_TARGET zstd::libzstd)
endif()
distributor_assert_vcpkg_target(${DISTRIBUTOR_ZSTD_TARGET})
distributor_assert_vcpkg_target(unofficial-sodium::sodium)
distributor_assert_vcpkg_target(nlohmann_json::nlohmann_json)

set(DISTRIBUTOR_HTTP_BACKEND "none")
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    find_package(CURL CONFIG REQUIRED)
    distributor_assert_vcpkg_target(CURL::libcurl)
    set(DISTRIBUTOR_HTTP_BACKEND "curl")
endif()

if(DISTRIBUTOR_BUILD_CLI)
    find_package(yaml-cpp CONFIG REQUIRED)
    find_package(ZLIB REQUIRED)
    distributor_assert_vcpkg_target(yaml-cpp::yaml-cpp)
endif()

add_subdirectory(src)
add_subdirectory(bindings/c)
add_subdirectory(tools)
add_subdirectory(examples)

if(DISTRIBUTOR_BUILD_TESTS)
    enable_testing()
    find_package(Catch2 3 CONFIG REQUIRED)
    distributor_assert_vcpkg_target(Catch2::Catch2)
    add_subdirectory(tests)
endif()

option(DISTRIBUTOR_BUILD_BENCHMARKS "Build Distributor benchmark executable" OFF)
if(DISTRIBUTOR_BUILD_BENCHMARKS AND DISTRIBUTOR_BUILD_CLI)
    add_executable(distributor_benchmark benchmarks/DistributorBenchmark.cpp)
    target_link_libraries(distributor_benchmark PRIVATE Distributor::Core Distributor::Packagers)
    distributor_set_warnings(distributor_benchmark)
endif()

include(cmake/DistributorPackaging.cmake)
