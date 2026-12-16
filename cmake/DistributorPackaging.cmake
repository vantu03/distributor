# Native SDK installation, CMake package export, SDK manifest and CPack.
include_guard(GLOBAL)

set(DISTRIBUTOR_INSTALL_CMAKEDIR "${CMAKE_INSTALL_LIBDIR}/cmake/Distributor" CACHE STRING
    "Installation directory for CMake package configuration files")

set(_os_slug "linux")
if(WIN32)
    set(_os_slug "windows")
elseif(APPLE)
    set(_os_slug "macos")
endif()
set(_arch_slug "x64")
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64|ARM64)$" OR VCPKG_TARGET_TRIPLET MATCHES "^arm64-")
    set(_arch_slug "arm64")
endif()

# Install native stubs and CLI alongside libdistributor.
install(TARGETS distributor-launcher distributor-cli-shim distributor-updater
    RUNTIME DESTINATION "${CMAKE_INSTALL_LIBDIR}/distributor/stubs/${_os_slug}-${_arch_slug}")
if(TARGET distributor)
    install(TARGETS distributor RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
endif()

# CMake package config for C/C++/Qt consumers: find_package(Distributor CONFIG REQUIRED).
configure_package_config_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/DistributorConfig.cmake.in"
    "${CMAKE_CURRENT_BINARY_DIR}/DistributorConfig.cmake"
    INSTALL_DESTINATION "${DISTRIBUTOR_INSTALL_CMAKEDIR}")
write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/DistributorConfigVersion.cmake"
    VERSION "${PROJECT_VERSION}"
    COMPATIBILITY SameMinorVersion)
install(EXPORT DistributorTargets
    NAMESPACE Distributor::
    DESTINATION "${DISTRIBUTOR_INSTALL_CMAKEDIR}")
install(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/DistributorConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/DistributorConfigVersion.cmake"
    DESTINATION "${DISTRIBUTOR_INSTALL_CMAKEDIR}")

# Third-party license notices from vcpkg.
if(EXISTS "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/share")
    file(GLOB _vcpkg_copyrights "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/share/*/copyright")
    foreach(_c IN LISTS _vcpkg_copyrights)
        get_filename_component(_dir "${_c}" DIRECTORY)
        get_filename_component(_pkg "${_dir}" NAME)
        if(_pkg STREQUAL "catch2")
            continue()  # test-only dependency; never shipped in SDK binaries
        endif()
        install(FILES "${_c}" DESTINATION "${CMAKE_INSTALL_DATADIR}/licenses/Distributor/vcpkg/${_pkg}")
    endforeach()
endif()
foreach(_notice LICENSE THIRD_PARTY_NOTICES.md)
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/${_notice}")
        install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/${_notice}"
            DESTINATION "${CMAKE_INSTALL_DATADIR}/licenses/Distributor")
    endif()
endforeach()

# Generate share/Distributor/sdk-manifest.json.
set(_git_rev "unknown")
find_package(Git QUIET)
if(Git_FOUND)
    execute_process(COMMAND "${GIT_EXECUTABLE}" rev-parse --short=12 HEAD
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        RESULT_VARIABLE _git_rc OUTPUT_VARIABLE _git_out OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
    if(_git_rc EQUAL 0 AND NOT _git_out STREQUAL "")
        set(_git_rev "${_git_out}")
    endif()
endif()
set(_vcpkg_baseline "unknown")
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/vcpkg-configuration.json")
    file(READ "${CMAKE_CURRENT_SOURCE_DIR}/vcpkg-configuration.json" _vc_json)
    string(JSON _vcpkg_baseline ERROR_VARIABLE _vc_err GET "${_vc_json}" default-registry baseline)
endif()

set(_manifest "{}")
string(JSON _manifest SET "${_manifest}" name "\"Distributor\"")
string(JSON _manifest SET "${_manifest}" version "\"${PROJECT_VERSION}\"")
string(JSON _manifest SET "${_manifest}" abi_version "1")
string(JSON _manifest SET "${_manifest}" git_revision "\"${_git_rev}\"")
string(JSON _manifest SET "${_manifest}" os "\"${_os_slug}\"")
string(JSON _manifest SET "${_manifest}" arch "\"${_arch_slug}\"")
string(JSON _manifest SET "${_manifest}" cxx_standard "\"${DISTRIBUTOR_CXX_STANDARD_LABEL}\"")
string(JSON _manifest SET "${_manifest}" compiler "\"${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}\"")
string(JSON _manifest SET "${_manifest}" vcpkg_triplet "\"${VCPKG_TARGET_TRIPLET}\"")
string(JSON _manifest SET "${_manifest}" vcpkg_baseline "\"${_vcpkg_baseline}\"")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/sdk-manifest.json" "${_manifest}\n")
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/sdk-manifest.json"
    DESTINATION "${CMAKE_INSTALL_DATADIR}/Distributor")

if(PROJECT_IS_TOP_LEVEL)
    set(CPACK_PACKAGE_NAME "distributor-sdk")
    set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}")
    set(CPACK_PACKAGE_FILE_NAME "distributor-sdk-${PROJECT_VERSION}-${_os_slug}-${_arch_slug}")
    set(CPACK_INCLUDE_TOPLEVEL_DIRECTORY ON)
    if(WIN32)
        set(CPACK_GENERATOR "ZIP")
    else()
        set(CPACK_GENERATOR "TGZ")
    endif()
    include(CPack)
endif()
