# Native executables. Each one is a separate process, so each may statically
# link the Core layers it needs (no shared library at runtime).

add_executable(distributor-launcher launcher/main.cpp)
target_link_libraries(distributor-launcher PRIVATE Distributor::Core)
distributor_set_warnings(distributor-launcher)
distributor_harden_executable(distributor-launcher)

add_executable(distributor-updater updater/main.cpp)
target_link_libraries(distributor-updater PRIVATE Distributor::Core nlohmann_json::nlohmann_json)
target_compile_definitions(distributor-updater PRIVATE DISTRIBUTOR_VERSION_STRING="${PROJECT_VERSION}")
distributor_set_warnings(distributor-updater)
distributor_harden_executable(distributor-updater)

if(WIN32)
    # The launcher must not flash a console window when started from a shortcut.
    set_target_properties(distributor-launcher PROPERTIES WIN32_EXECUTABLE ON)
endif()

if(DISTRIBUTOR_BUILD_CLI)
    add_executable(distributor cli/main.cpp cli/Config.cpp)
    target_link_libraries(distributor PRIVATE Distributor::Core Distributor::Packagers nlohmann_json::nlohmann_json yaml-cpp::yaml-cpp)
    target_compile_definitions(distributor PRIVATE DISTRIBUTOR_VERSION_STRING="${PROJECT_VERSION}")
    distributor_set_warnings(distributor)
    distributor_harden_executable(distributor)
    # The CLI finds the stubs next to itself in the build tree.
    add_dependencies(distributor distributor-launcher distributor-updater)
    set_target_properties(distributor PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/bin")
endif()

set_target_properties(distributor-launcher distributor-updater PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/bin")
