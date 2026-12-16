# SPDX-License-Identifier: MIT
# CMake toolchain for cross-compiling Windows ARM64 binaries on a Windows x64
# host using MSVC (`vcvarsall.bat amd64_arm64`), chained under vcpkg Manifest
# Mode via VCPKG_CHAINLOAD_TOOLCHAIN_FILE.
#
# Also works natively on a Windows ARM64 host (where CMAKE_HOST_SYSTEM_PROCESSOR
# is already ARM64, so CMAKE_CROSSCOMPILING becomes FALSE automatically).

set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR ARM64)

if(CMAKE_HOST_SYSTEM_NAME STREQUAL "Windows" AND
   NOT CMAKE_HOST_SYSTEM_PROCESSOR MATCHES "^(ARM64|arm64|aarch64)$")
    find_program(_distributor_msvc_cl NAMES cl)
    set(_tgt_arch "$ENV{VSCMD_ARG_TGT_ARCH}")
    string(TOLOWER "${_tgt_arch}" _tgt_arch_lower)

    set(_is_arm64_cl FALSE)
    if(_tgt_arch_lower STREQUAL "arm64")
        set(_is_arm64_cl TRUE)
    elseif(_distributor_msvc_cl AND _distributor_msvc_cl MATCHES "[\\\\/](arm64|ARM64)[\\\\/]cl\\.exe$")
        set(_is_arm64_cl TRUE)
    endif()

    if(NOT _distributor_msvc_cl OR NOT _is_arm64_cl)
        message(FATAL_ERROR
            "Windows ARM64 MSVC cross-compiler (Hostx64\\arm64\\cl.exe) is not active in this shell.\n"
            "Resolved cl.exe: '${_distributor_msvc_cl}', VSCMD_ARG_TGT_ARCH='${_tgt_arch}'.\n\n"
            "Prerequisites (Visual Studio Installer -> Individual Components):\n"
            "  - MSVC C++ ARM64/ARM64EC build tools (Microsoft.VisualStudio.Component.VC.Tools.ARM64)\n"
            "  - Windows 11 SDK\n\n"
            "Recommended one-command build from any PowerShell window:\n"
            "  .\\scripts\\build-windows-arm64.ps1\n\n"
            "Or manually initialize the cross-compile shell first:\n"
            "  \"<VS_INSTALL_DIR>\\VC\\Auxiliary\\Build\\vcvarsall.bat\" amd64_arm64\n"
            "  cmake --preset windows-arm64-release\n"
            "  cmake --build --preset windows-arm64-release")
    endif()

    set(CMAKE_C_COMPILER "${_distributor_msvc_cl}")
    set(CMAKE_CXX_COMPILER "${_distributor_msvc_cl}")
endif()
