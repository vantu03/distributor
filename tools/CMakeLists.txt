# Native executables. Each one is a separate process, so each may statically
# link the Core layers it needs (no shared library at runtime).

add_executable(distributor-launcher launcher/main.cpp)
target_link_libraries(distributor-launcher PRIVATE Distributor::Core)
distributor_set_warnings(distributor-launcher)
distributor_harden_executable(distributor-launcher)

add_executable(distributor-cli-shim cli_shim/main.cpp)
target_link_libraries(distributor-cli-shim PRIVATE Distributor::Core)
distributor_set_warnings(distributor-cli-shim)
distributor_harden_executable(distributor-cli-shim)

add_executable(distributor-updater updater/main.cpp)
target_link_libraries(distributor-updater PRIVATE Distributor::Core nlohmann_json::nlohmann_json)
target_compile_definitions(distributor-updater PRIVATE DISTRIBUTOR_VERSION_STRING="${PROJECT_VERSION}")
distributor_set_warnings(distributor-updater)
distributor_harden_executable(distributor-updater)

if(WIN32)
    function(distributor_apply_win_metadata target desc orig_filename)
        set(DIST_RC_COMPANY "Distributor")
        set(DIST_RC_PRODUCT "Distributor")
        set(DIST_RC_DESCRIPTION "${desc}")
        set(DIST_RC_INTERNAL_NAME "${target}")
        set(DIST_RC_ORIGINAL_FILENAME "${orig_filename}")
        set(_rc_out "${CMAKE_CURRENT_BINARY_DIR}/${target}_version.rc")
        configure_file("${CMAKE_CURRENT_SOURCE_DIR}/windows/version.rc.in" "${_rc_out}" @ONLY)
        target_sources(${target} PRIVATE "${_rc_out}")
        if(MSVC)
            target_link_options(${target} PRIVATE
                "/MANIFEST:EMBED"
                "/MANIFESTUAC:NO"
                "/MANIFESTINPUT:${CMAKE_CURRENT_SOURCE_DIR}/windows/distributor.manifest")
        endif()
    endfunction()

    # GUI executables must not flash a black console window when double-clicked from Explorer.
    # distributor-cli-shim and distributor deliberately remain console executables to preserve stdio/exit codes.
    set_target_properties(distributor-launcher PROPERTIES WIN32_EXECUTABLE ON)
    set_target_properties(distributor-updater PROPERTIES WIN32_EXECUTABLE ON)
    target_link_libraries(distributor-launcher PRIVATE shell32 user32)
    target_link_libraries(distributor-updater PRIVATE shell32 user32 comctl32 ole32)
    target_link_libraries(distributor-cli-shim PRIVATE shell32)

    distributor_apply_win_metadata(distributor-launcher "Distributor Application Launcher" "distributor-launcher.exe")
    distributor_apply_win_metadata(distributor-updater "Distributor Setup and Updater" "distributor-updater.exe")
    distributor_apply_win_metadata(distributor-cli-shim "Distributor CLI Shim" "distributor-cli-shim.exe")
endif()

if(DISTRIBUTOR_BUILD_CLI)
    add_executable(distributor cli/main.cpp cli/Config.cpp)
    target_link_libraries(distributor PRIVATE Distributor::Core Distributor::Packagers nlohmann_json::nlohmann_json yaml-cpp::yaml-cpp)
    target_compile_definitions(distributor PRIVATE DISTRIBUTOR_VERSION_STRING="${PROJECT_VERSION}")
    distributor_set_warnings(distributor)
    distributor_harden_executable(distributor)
    if(WIN32)
        distributor_apply_win_metadata(distributor "Distributor Packaging CLI" "distributor.exe")
    endif()
    # The CLI finds the stubs next to itself in the build tree.
    add_dependencies(distributor distributor-launcher distributor-cli-shim distributor-updater)
    set_target_properties(distributor PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/bin")
endif()

set_target_properties(distributor-launcher distributor-cli-shim distributor-updater PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/bin")
