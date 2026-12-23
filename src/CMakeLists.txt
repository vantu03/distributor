# Internal static libraries. They are linked into exactly one shared library
# (libdistributor, the public C ABI) and into standalone executables; they are
# not installed as a public C++ SDK (their API is not stable).

add_library(distributor_foundation STATIC
    foundation/Error.cpp
    foundation/Fs.cpp
    foundation/Crypto.cpp
    foundation/Version.cpp
    foundation/Runtime.cpp
    foundation/Process.cpp
    foundation/Http.cpp
    platform/macos/DsStore.cpp
)
add_library(Distributor::Foundation ALIAS distributor_foundation)
target_include_directories(distributor_foundation PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
if("cxx_std_26" IN_LIST CMAKE_CXX_COMPILE_FEATURES)
    target_compile_features(distributor_foundation PUBLIC cxx_std_26)
elseif(MSVC)
    target_compile_options(distributor_foundation PUBLIC $<$<COMPILE_LANGUAGE:CXX>:/std:c++latest>)
else()
    target_compile_features(distributor_foundation PUBLIC cxx_std_26)
endif()
target_link_libraries(distributor_foundation PRIVATE unofficial-sodium::sodium)
if(DISTRIBUTOR_HTTP_BACKEND STREQUAL "curl")
    target_link_libraries(distributor_foundation PRIVATE CURL::libcurl)
    target_compile_definitions(distributor_foundation PRIVATE DISTRIBUTOR_HAS_CURL=1)
endif()
if(WIN32)
    target_sources(distributor_foundation PRIVATE platform/windows/HttpWin.cpp)
    target_link_libraries(distributor_foundation PRIVATE shell32 ole32 winhttp)
elseif(APPLE)
    target_sources(distributor_foundation PRIVATE platform/macos/PlatformApple.cpp)
endif()
distributor_set_warnings(distributor_foundation)

add_library(distributor_package STATIC
    package/Streams.cpp
    package/Tar.cpp
    package/Signing.cpp
    package/CodeSign.cpp
    package/Metadata.cpp
    package/Package.cpp
    package/Plist.cpp
    package/Delta.cpp
    package/Bundle.cpp
)
add_library(Distributor::Package ALIAS distributor_package)
target_link_libraries(distributor_package
    PUBLIC Distributor::Foundation
    PRIVATE ${DISTRIBUTOR_ZSTD_TARGET} nlohmann_json::nlohmann_json)
if(WIN32)
    target_link_libraries(distributor_package PRIVATE wintrust)
endif()
distributor_set_warnings(distributor_package)

add_library(distributor_core STATIC
    core/State.cpp
    core/Update.cpp
    core/Install.cpp
    core/Integration.cpp
)
if(WIN32)
    target_sources(distributor_core PRIVATE platform/windows/IntegrationWin.cpp)
    target_link_libraries(distributor_core PRIVATE advapi32 ole32 propsys shell32)
endif()
add_library(Distributor::Core ALIAS distributor_core)
target_link_libraries(distributor_core
    PUBLIC Distributor::Package
    PRIVATE nlohmann_json::nlohmann_json)
distributor_set_warnings(distributor_core)

if(DISTRIBUTOR_BUILD_CLI)
    # Packaging-only writers (DEB, RPM, SquashFS/AppImage, ZIP, macOS Universal lipo).
    # Never linked into libdistributor or the runtime launcher/updater stubs.
    add_library(distributor_packagers STATIC
        package/DebWriter.cpp
        package/RpmWriter.cpp
        package/SquashFs.cpp
        package/ZipWriter.cpp
        package/UniversalMacos.cpp
        package/PeResources.cpp
    )
    add_library(Distributor::Packagers ALIAS distributor_packagers)
    target_link_libraries(distributor_packagers
        PUBLIC Distributor::Package
        PRIVATE ${DISTRIBUTOR_ZSTD_TARGET} ZLIB::ZLIB nlohmann_json::nlohmann_json)
    distributor_set_warnings(distributor_packagers)
endif()
