# SPDX-License-Identifier: MIT
# CMake toolchain for building Linux ARM64 (aarch64) artifacts on a Linux x64
# host via GNU cross-compilers, chained under vcpkg Manifest Mode via
# VCPKG_CHAINLOAD_TOOLCHAIN_FILE.
#
# On a native Linux ARM64 host this file is a no-op so the same preset
# (`linux-arm64-debug` / `linux-arm64-release`) works both natively and when
# cross-compiling from x86_64.

if(CMAKE_HOST_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64|ARM64)$")
    return()
endif()

set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)

find_program(_distributor_aarch64_gcc NAMES aarch64-linux-gnu-gcc)
find_program(_distributor_aarch64_gxx NAMES aarch64-linux-gnu-g++)
if(NOT _distributor_aarch64_gcc OR NOT _distributor_aarch64_gxx)
    message(FATAL_ERROR
        "Linux ARM64 cross-compiler (aarch64-linux-gnu-gcc / aarch64-linux-gnu-g++) not found.\n"
        "Install it on Ubuntu/Debian with:\n"
        "  sudo apt update && sudo apt install -y gcc-aarch64-linux-gnu g++-aarch64-linux-gnu\n"
        "Optional (to run ARM64 CTest binaries on Linux x64):\n"
        "  sudo apt install -y qemu-user qemu-user-binfmt")
endif()

set(CMAKE_C_COMPILER "${_distributor_aarch64_gcc}")
set(CMAKE_CXX_COMPILER "${_distributor_aarch64_gxx}")

find_program(_distributor_aarch64_ar NAMES aarch64-linux-gnu-ar)
find_program(_distributor_aarch64_ranlib NAMES aarch64-linux-gnu-ranlib)
find_program(_distributor_aarch64_strip NAMES aarch64-linux-gnu-strip)
find_program(_distributor_aarch64_nm NAMES aarch64-linux-gnu-nm)
find_program(_distributor_aarch64_objcopy NAMES aarch64-linux-gnu-objcopy)
if(_distributor_aarch64_ar)
    set(CMAKE_AR "${_distributor_aarch64_ar}" CACHE FILEPATH "Archiver" FORCE)
endif()
if(_distributor_aarch64_ranlib)
    set(CMAKE_RANLIB "${_distributor_aarch64_ranlib}" CACHE FILEPATH "Ranlib" FORCE)
endif()
if(_distributor_aarch64_strip)
    set(CMAKE_STRIP "${_distributor_aarch64_strip}" CACHE FILEPATH "Strip" FORCE)
endif()
if(_distributor_aarch64_nm)
    set(CMAKE_NM "${_distributor_aarch64_nm}" CACHE FILEPATH "NM" FORCE)
endif()
if(_distributor_aarch64_objcopy)
    set(CMAKE_OBJCOPY "${_distributor_aarch64_objcopy}" CACHE FILEPATH "Objcopy" FORCE)
endif()

# Append rather than overwrite so vcpkg and caller-provided CMAKE_FIND_ROOT_PATH
# entries (e.g. InstalledSdkTest staging prefixes) remain searchable.
list(APPEND CMAKE_FIND_ROOT_PATH /usr/aarch64-linux-gnu)
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)

# Auto-detect QEMU user-mode emulator so CTest can run ARM64 tests on x64 hosts.
if(NOT DEFINED CMAKE_CROSSCOMPILING_EMULATOR)
    find_program(_distributor_qemu NAMES qemu-aarch64 qemu-aarch64-static)
    if(_distributor_qemu)
        set(CMAKE_CROSSCOMPILING_EMULATOR "${_distributor_qemu};-L;/usr/aarch64-linux-gnu"
            CACHE STRING "Emulator for running Linux ARM64 test executables on host" FORCE)
    endif()
endif()
