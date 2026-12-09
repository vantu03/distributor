# Strict vcpkg Manifest Mode contract for Distributor.
#
# Included BEFORE project() so the vcpkg toolchain sees the manifest features
# and the custom triplet. Third-party native libraries may only come from the
# vcpkg manifest; Homebrew, /usr/local, user package registries and system
# copies of zstd/libsodium/curl/... are never consulted. Official operating
# system APIs and frameworks (Win32, Cocoa, glibc, pthreads) remain allowed.
include_guard(GLOBAL)

option(DISTRIBUTOR_BUILD_CLI "Build the native packaging CLI" ON)
option(DISTRIBUTOR_BUILD_TESTS "Build native tests" ON)

if(NOT DEFINED CMAKE_TOOLCHAIN_FILE OR NOT CMAKE_TOOLCHAIN_FILE MATCHES "vcpkg\\.cmake$")
    message(FATAL_ERROR
        "Distributor requires vcpkg Manifest Mode. Configure with a preset, e.g.\n"
        "  cmake --preset linux-x64-release\n"
        "or pass -DCMAKE_TOOLCHAIN_FILE=$VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake.\n"
        "See docs/build.md.")
endif()
if(DEFINED VCPKG_MANIFEST_MODE AND NOT VCPKG_MANIFEST_MODE)
    message(FATAL_ERROR "Distributor requires VCPKG_MANIFEST_MODE=ON.")
endif()
set(VCPKG_MANIFEST_MODE ON CACHE BOOL "" FORCE)

if(NOT DEFINED VCPKG_TARGET_TRIPLET)
    message(FATAL_ERROR
        "VCPKG_TARGET_TRIPLET is not set. Use one of the *-distributor triplets "
        "in vcpkg/triplets (the presets select the right one).")
endif()
if(NOT VCPKG_TARGET_TRIPLET MATCHES "-distributor$")
    message(FATAL_ERROR
        "Unsupported triplet '${VCPKG_TARGET_TRIPLET}'. Distributor links static, "
        "hidden-visibility dependencies from its own *-distributor triplets.")
endif()

# Manifest features follow the CMake options so a runtime-only SDK build never
# installs yaml-cpp, zlib or Catch2.
set(_distributor_features "")
if(DISTRIBUTOR_BUILD_CLI)
    list(APPEND _distributor_features cli)
endif()
if(DISTRIBUTOR_BUILD_TESTS)
    list(APPEND _distributor_features tests)
endif()
set(VCPKG_MANIFEST_NO_DEFAULT_FEATURES ON CACHE BOOL "" FORCE)
set(VCPKG_MANIFEST_FEATURES "${_distributor_features}" CACHE STRING "" FORCE)

if(UNIX)
    list(APPEND CMAKE_IGNORE_PREFIX_PATH "/opt/homebrew" "/usr/local" "/opt/local")
    list(REMOVE_DUPLICATES CMAKE_IGNORE_PREFIX_PATH)
endif()
set(CMAKE_FIND_USE_PACKAGE_REGISTRY OFF)
set(CMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY OFF)
set(CMAKE_FIND_PACKAGE_NO_PACKAGE_REGISTRY ON)
set(CMAKE_FIND_PACKAGE_NO_SYSTEM_PACKAGE_REGISTRY ON)

# Called after project(): every imported third-party target must resolve to the
# vcpkg installed tree of the active triplet.
function(distributor_assert_vcpkg_target target)
    if(NOT TARGET ${target})
        message(FATAL_ERROR "Dependency target ${target} was not found in the vcpkg manifest.")
    endif()
    set(_prefix "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}")
    get_target_property(_type ${target} TYPE)
    if(_type STREQUAL "INTERFACE_LIBRARY")
        get_target_property(_inc ${target} INTERFACE_INCLUDE_DIRECTORIES)
        set(_locations ${_inc})
    else()
        set(_locations "")
        foreach(_prop IMPORTED_LOCATION IMPORTED_LOCATION_RELEASE IMPORTED_LOCATION_DEBUG
                IMPORTED_LOCATION_RELWITHDEBINFO IMPORTED_LOCATION_NOCONFIG)
            get_target_property(_loc ${target} ${_prop})
            if(_loc)
                list(APPEND _locations "${_loc}")
            endif()
        endforeach()
    endif()
    foreach(_loc IN LISTS _locations)
        if(_loc MATCHES "^\\$<")
            continue()
        endif()
        cmake_path(IS_PREFIX _prefix "${_loc}" NORMALIZE _inside)
        if(NOT _inside)
            message(FATAL_ERROR
                "${target} resolved to '${_loc}', outside the vcpkg tree '${_prefix}'. "
                "Distributor does not fall back to system or Homebrew libraries.")
        endif()
    endforeach()
endfunction()
