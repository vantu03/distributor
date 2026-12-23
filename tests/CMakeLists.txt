distributor_add_test(NAME foundation SOURCES FoundationTests.cpp LIBS Distributor::Foundation LABELS unit)
distributor_add_test(NAME fuzz_parsers SOURCES FuzzParserTests.cpp LIBS Distributor::Core LABELS "security;fuzz")
distributor_add_test(NAME package SOURCES PackageTests.cpp LIBS Distributor::Package LABELS "unit;security")
distributor_add_test(NAME metadata SOURCES MetadataTests.cpp LIBS Distributor::Package LABELS "unit;security")
distributor_add_test(NAME state SOURCES StateTests.cpp LIBS Distributor::Core LABELS "unit;reliability")
distributor_add_test(NAME progress SOURCES ProgressTests.cpp LIBS Distributor::Core Distributor::Distributor LABELS "unit;abi;integration")
set_target_properties(distributor_test_progress PROPERTIES BUILD_RPATH "$<TARGET_FILE_DIR:distributor_c_api>")
if(WIN32)
    target_link_libraries(distributor_test_progress PRIVATE ws2_32)
    set_tests_properties(distributor.progress PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:distributor_c_api>")
endif()
distributor_add_test(NAME preflight SOURCES PreflightTests.cpp LIBS Distributor::Core Distributor::Distributor LABELS "unit;abi;integration")
set_target_properties(distributor_test_preflight PROPERTIES BUILD_RPATH "$<TARGET_FILE_DIR:distributor_c_api>")
if(WIN32)
    target_link_libraries(distributor_test_preflight PRIVATE ws2_32)
    set_tests_properties(distributor.preflight PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:distributor_c_api>")
endif()
distributor_add_test(NAME events SOURCES EventsTests.cpp LIBS Distributor::Core Distributor::Distributor LABELS "unit;abi;integration")
set_target_properties(distributor_test_events PROPERTIES BUILD_RPATH "$<TARGET_FILE_DIR:distributor_c_api>")
if(WIN32)
    target_link_libraries(distributor_test_events PRIVATE ws2_32)
    set_tests_properties(distributor.events PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:distributor_c_api>")
endif()
distributor_add_test(NAME pause_resume SOURCES PauseResumeTests.cpp LIBS Distributor::Core Distributor::Distributor LABELS "unit;abi;integration")
set_target_properties(distributor_test_pause_resume PROPERTIES BUILD_RPATH "$<TARGET_FILE_DIR:distributor_c_api>")
if(WIN32)
    target_link_libraries(distributor_test_pause_resume PRIVATE ws2_32)
    set_tests_properties(distributor.pause_resume PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:distributor_c_api>")
endif()
distributor_add_test(NAME c_api SOURCES CApiTests.cpp LIBS Distributor::Core Distributor::Distributor LABELS "abi;integration")
set_target_properties(distributor_test_c_api PROPERTIES BUILD_RPATH "$<TARGET_FILE_DIR:distributor_c_api>")
if(WIN32)
    target_link_libraries(distributor_test_c_api PRIVATE ws2_32)
    set_tests_properties(distributor.c_api PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:distributor_c_api>")
endif()

# Pure C11 client test: verifies distributor.h compiles cleanly as ISO C11.
add_executable(distributor_test_c_api_client CApiClientTest.c)
target_link_libraries(distributor_test_c_api_client PRIVATE Distributor::Distributor)
set_target_properties(distributor_test_c_api_client PROPERTIES
    C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF
    BUILD_RPATH "$<TARGET_FILE_DIR:distributor_c_api>")
add_test(NAME distributor.c_api_client COMMAND distributor_test_c_api_client)
set_tests_properties(distributor.c_api_client PROPERTIES LABELS abi)
if(WIN32)
    set_tests_properties(distributor.c_api_client PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:distributor_c_api>")
endif()

if(DISTRIBUTOR_BUILD_CLI)
    distributor_add_test(NAME delta_packagers SOURCES DeltaAndPackagersTests.cpp
        LIBS Distributor::Core Distributor::Packagers LABELS "unit;packagers;delta")
    target_compile_definitions(distributor_test_delta_packagers PRIVATE
        DISTRIBUTOR_TEST_BIN_DIR="${PROJECT_BINARY_DIR}/bin")
    add_dependencies(distributor_test_delta_packagers distributor-updater)
    if(WIN32)
        target_link_libraries(distributor_test_delta_packagers PRIVATE version)
    endif()
    distributor_add_test(NAME universal_macos SOURCES UniversalMacosTests.cpp
        LIBS Distributor::Core Distributor::Packagers LABELS "unit;packagers;universal")
    if(WIN32)
        target_link_libraries(distributor_test_universal_macos PRIVATE ws2_32)
    endif()
    target_compile_definitions(distributor_test_universal_macos PRIVATE
        DISTRIBUTOR_TEST_BIN_DIR="${PROJECT_BINARY_DIR}/bin")
    add_dependencies(distributor_test_universal_macos distributor)
    distributor_add_test(NAME cli_shim SOURCES CliShimAndOptionalCliTests.cpp
        LIBS Distributor::Core Distributor::Packagers LABELS "unit;e2e;cli")
    target_compile_definitions(distributor_test_cli_shim PRIVATE
        DISTRIBUTOR_TEST_BIN_DIR="${PROJECT_BINARY_DIR}/bin")
    add_dependencies(distributor_test_cli_shim distributor distributor-launcher distributor-cli-shim distributor-updater)
    distributor_add_test(NAME url_schemes SOURCES UrlSchemesTests.cpp
        LIBS Distributor::Core Distributor::Packagers Distributor::Distributor LABELS "unit;e2e;url_schemes")
    set_target_properties(distributor_test_url_schemes PROPERTIES BUILD_RPATH "$<TARGET_FILE_DIR:distributor_c_api>")
    target_compile_definitions(distributor_test_url_schemes PRIVATE
        DISTRIBUTOR_TEST_BIN_DIR="${PROJECT_BINARY_DIR}/bin")
    add_dependencies(distributor_test_url_schemes distributor distributor-launcher distributor-updater)
    if(WIN32)
        target_link_libraries(distributor_test_url_schemes PRIVATE advapi32)
        set_tests_properties(distributor.url_schemes PROPERTIES
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:distributor_c_api>")
    endif()
    distributor_add_test(NAME custom_install_dir SOURCES CustomInstallDirTests.cpp
        LIBS Distributor::Core Distributor::Distributor nlohmann_json::nlohmann_json LABELS "unit;e2e;custom_dir")
    set_target_properties(distributor_test_custom_install_dir PROPERTIES BUILD_RPATH "$<TARGET_FILE_DIR:distributor_c_api>")
    target_compile_definitions(distributor_test_custom_install_dir PRIVATE
        DISTRIBUTOR_TEST_BIN_DIR="${PROJECT_BINARY_DIR}/bin")
    add_dependencies(distributor_test_custom_install_dir distributor distributor-launcher distributor-updater)
    if(WIN32)
        target_link_libraries(distributor_test_custom_install_dir PRIVATE advapi32)
        set_tests_properties(distributor.custom_install_dir PROPERTIES
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:distributor_c_api>")
    endif()
    distributor_add_test(NAME e2e SOURCES EndToEndTests.cpp LIBS Distributor::Core LABELS "e2e;reliability")
    if(WIN32)
        target_link_libraries(distributor_test_e2e PRIVATE ws2_32)
    endif()
    target_compile_definitions(distributor_test_e2e PRIVATE
        DISTRIBUTOR_TEST_BIN_DIR="${PROJECT_BINARY_DIR}/bin"
        DISTRIBUTOR_TEST_EXAMPLES_DIR="${PROJECT_BINARY_DIR}/examples")
    add_dependencies(distributor_test_e2e distributor distributor-launcher distributor-updater
        hello_update_v1 hello_update_v2 hello_update_broken)
endif()

# Verify exported dynamic symbols and target machine header on Linux and Windows.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    get_property(_expected GLOBAL PROPERTY DISTRIBUTOR_EXPORTED_SYMBOLS)
    list(SORT _expected)
    list(JOIN _expected ";" _expected_list)
    set(_expected_machine "")
    if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64|ARM64)$")
        set(_expected_machine "AArch64")
    elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$")
        set(_expected_machine "Advanced Micro Devices X86-64")
    endif()
    add_test(NAME distributor.abi_symbols
        COMMAND ${CMAKE_COMMAND}
            -DLIBRARY=$<TARGET_FILE:distributor_c_api>
            "-DEXPECTED=${_expected_list}"
            "-DNM=${CMAKE_NM}"
            "-DEXPECTED_MACHINE=${_expected_machine}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/CheckLinuxSymbols.cmake")
    set_tests_properties(distributor.abi_symbols PROPERTIES LABELS abi)
elseif(WIN32)
    get_property(_expected GLOBAL PROPERTY DISTRIBUTOR_EXPORTED_SYMBOLS)
    list(SORT _expected)
    list(JOIN _expected ";" _expected_list)
    set(_expected_machine "8664 machine (x64)")
    if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64|ARM64)$" OR VCPKG_TARGET_TRIPLET MATCHES "^arm64-")
        set(_expected_machine "AA64 machine (ARM64)")
    endif()
    add_test(NAME distributor.abi_symbols
        COMMAND ${CMAKE_COMMAND}
            -DLIBRARY=$<TARGET_FILE:distributor_c_api>
            "-DEXPECTED=${_expected_list}"
            "-DEXPECTED_MACHINE=${_expected_machine}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/CheckWindowsSymbols.cmake")
    set_tests_properties(distributor.abi_symbols PROPERTIES LABELS abi)
endif()

configure_file(cmake/InstalledSdkTest.cmake.in "${CMAKE_CURRENT_BINARY_DIR}/InstalledSdkTest.cmake" @ONLY)
add_test(NAME distributor.installed_sdk
    COMMAND ${CMAKE_COMMAND} -P "${CMAKE_CURRENT_BINARY_DIR}/InstalledSdkTest.cmake")
set_tests_properties(distributor.installed_sdk PROPERTIES LABELS "sdk;integration" RUN_SERIAL TRUE)
