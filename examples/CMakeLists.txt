# Example applications. hello_update is built in three versions; each build
# output directory is a complete application tree ready for
# `distributor package --input <dir>`.

function(distributor_hello_variant suffix version)
    set(out "${PROJECT_BINARY_DIR}/examples/hello-${suffix}")
    add_executable(hello_update_${suffix} c/hello_update.c)
    target_link_libraries(hello_update_${suffix} PRIVATE Distributor::Distributor)
    target_compile_definitions(hello_update_${suffix} PRIVATE HELLO_VERSION="${version}" ${ARGN})
    set_target_properties(hello_update_${suffix} PROPERTIES
        OUTPUT_NAME hello_update
        RUNTIME_OUTPUT_DIRECTORY "${out}"
        BUILD_RPATH "$ORIGIN"
        BUILD_WITH_INSTALL_RPATH ON
        INSTALL_RPATH "$ORIGIN")
    if(APPLE)
        set_target_properties(hello_update_${suffix} PROPERTIES BUILD_RPATH "@loader_path" INSTALL_RPATH "@loader_path")
    endif()
    # Ship the runtime library next to the executable (dereferenced, SONAME name on Unix).
    # Use a file-level custom command depending on distributor_c_api so incremental
    # rebuilds of libdistributor always refresh the copied runtime library.
    if(WIN32)
        set(_runtime_lib_name "$<TARGET_FILE_NAME:distributor_c_api>")
    else()
        set(_runtime_lib_name "$<TARGET_SONAME_FILE_NAME:distributor_c_api>")
    endif()
    add_custom_target(hello_update_${suffix}_runtime ALL
        COMMAND ${CMAKE_COMMAND} -E make_directory "${out}"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:distributor_c_api>" "${out}/${_runtime_lib_name}"
        DEPENDS distributor_c_api
        VERBATIM)
    add_dependencies(hello_update_${suffix} hello_update_${suffix}_runtime)
endfunction()

distributor_hello_variant(v1 1.0.0)
distributor_hello_variant(v2 1.1.0)
distributor_hello_variant(broken 1.2.0 HELLO_BROKEN=1)

add_executable(hello_cpp cpp/hello_cpp.cpp)
target_link_libraries(hello_cpp PRIVATE Distributor::Distributor)
target_compile_features(hello_cpp PRIVATE cxx_std_17)
set_target_properties(hello_cpp PROPERTIES BUILD_RPATH "$<TARGET_FILE_DIR:distributor_c_api>")
distributor_set_warnings(hello_cpp)
