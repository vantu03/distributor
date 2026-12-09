distributor_add_test(NAME foundation SOURCES FoundationTests.cpp LIBS Distributor::Foundation LABELS unit)
distributor_add_test(NAME fuzz_parsers SOURCES FuzzParserTests.cpp LIBS Distributor::Core LABELS "security;fuzz")
distributor_add_test(NAME package SOURCES PackageTests.cpp LIBS Distributor::Package LABELS "unit;security")
distributor_add_test(NAME metadata SOURCES MetadataTests.cpp LIBS Distributor::Package LABELS "unit;security")
distributor_add_test(NAME state SOURCES StateTests.cpp LIBS Distributor::Core LABELS "unit;reliability")
distributor_add_test(NAME c_api SOURCES CApiTests.cpp LIBS Distributor::Core Distributor::Distributor LABELS "abi;integration")
set_target_properties(distributor_test_c_api PROPERTIES BUILD_RPATH "$<TARGET_FILE_DIR:distributor_c_api>")

# Pure C11 client test: verifies distributor.h compiles cleanly as ISO C11.
add_executable(distributor_test_c_api_client CApiClientTest.c)
target_link_libraries(distributor_test_c_api_client PRIVATE Distributor::Distributor)
set_target_properties(distributor_test_c_api_client PROPERTIES
    C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF
    BUILD_RPATH "$<TARGET_FILE_DIR:distributor_c_api>")
add_test(NAME distributor.c_api_client COMMAND distributor_test_c_api_client)
set_tests_properties(distributor.c_api_client PROPERTIES LABELS abi)

if(DISTRIBUTOR_BUILD_CLI)
    distributor_add_test(NAME delta_packagers SOURCES DeltaAndPackagersTests.cpp
        LIBS Distributor::Core Distributor::Packagers LABELS "unit;packagers;delta")
    distributor_add_test(NAME e2e SOURCES EndToEndTests.cpp LIBS Distributor::Core LABELS "e2e;reliability")
    target_compile_definitions(distributor_test_e2e PRIVATE
        DISTRIBUTOR_TEST_BIN_DIR="${PROJECT_BINARY_DIR}/bin"
        DISTRIBUTOR_TEST_EXAMPLES_DIR="${PROJECT_BINARY_DIR}/examples")
    add_dependencies(distributor_test_e2e distributor distributor-launcher distributor-updater
        hello_update_v1 hello_update_v2 hello_update_broken)
endif()

# Verify exported dynamic symbols on Linux match distributor.map strictly.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    get_property(_expected GLOBAL PROPERTY DISTRIBUTOR_EXPORTED_SYMBOLS)
    list(SORT _expected)
    list(JOIN _expected ";" _expected_list)
    add_test(NAME distributor.abi_symbols
        COMMAND ${CMAKE_COMMAND}
            -DLIBRARY=$<TARGET_FILE:distributor_c_api>
            "-DEXPECTED=${_expected_list}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/CheckLinuxSymbols.cmake")
    set_tests_properties(distributor.abi_symbols PROPERTIES LABELS abi)
endif()

configure_file(cmake/InstalledSdkTest.cmake.in "${CMAKE_CURRENT_BINARY_DIR}/InstalledSdkTest.cmake" @ONLY)
add_test(NAME distributor.installed_sdk
    COMMAND ${CMAKE_COMMAND} -P "${CMAKE_CURRENT_BINARY_DIR}/InstalledSdkTest.cmake")
set_tests_properties(distributor.installed_sdk PROPERTIES LABELS "sdk;integration" RUN_SERIAL TRUE)
