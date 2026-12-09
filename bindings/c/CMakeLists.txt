# libdistributor: the single public shared library (C ABI) for applications.
# It statically absorbs Foundation/Package/Core; only distributor_* symbols
# listed in distributor.map are exported.

add_library(distributor_c_api SHARED src/distributor_c_api.cpp)
add_library(Distributor::Distributor ALIAS distributor_c_api)
target_link_libraries(distributor_c_api PRIVATE Distributor::Core)
target_include_directories(distributor_c_api PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
target_compile_definitions(distributor_c_api
    PRIVATE DISTRIBUTOR_C_API_BUILD DISTRIBUTOR_VERSION_STRING="${PROJECT_VERSION}")
set_target_properties(distributor_c_api PROPERTIES
    OUTPUT_NAME distributor
    EXPORT_NAME Distributor
    VERSION ${PROJECT_VERSION}
    SOVERSION 1
    C_VISIBILITY_PRESET hidden
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
    LIBRARY_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/lib"
    RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/bin"
    ARCHIVE_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/lib")
distributor_set_warnings(distributor_c_api)

set(_map "${CMAKE_CURRENT_SOURCE_DIR}/distributor.map")
file(STRINGS "${_map}" _symbols REGEX "^[ \t]+distributor_[a-z0-9_]+;[ \t]*$")
list(TRANSFORM _symbols REPLACE "^[ \t]+(distributor_[a-z0-9_]+);[ \t]*$" "\\1")
set_property(GLOBAL PROPERTY DISTRIBUTOR_EXPORTED_SYMBOLS "${_symbols}")

if(APPLE)
    list(TRANSFORM _symbols PREPEND "_" OUTPUT_VARIABLE _apple)
    list(JOIN _apple "\n" _apple_text)
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/distributor.exports" "${_apple_text}\n")
    set_target_properties(distributor_c_api PROPERTIES
        INSTALL_NAME_DIR "@rpath" BUILD_RPATH "@loader_path" INSTALL_RPATH "@loader_path")
    target_link_options(distributor_c_api PRIVATE
        "LINKER:-exported_symbols_list,${CMAKE_CURRENT_BINARY_DIR}/distributor.exports" LINKER:-dead_strip)
elseif(WIN32)
    list(JOIN _symbols "\n    " _def_text)
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/distributor.def" "LIBRARY distributor\nEXPORTS\n    ${_def_text}\n")
    target_sources(distributor_c_api PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/distributor.def")
else()
    target_link_options(distributor_c_api PRIVATE
        "LINKER:--version-script=${_map}" LINKER:--gc-sections LINKER:-z,relro,-z,now LINKER:--no-undefined
        "$<$<CONFIG:Release,MinSizeRel>:LINKER:--strip-all>"
        -static-libstdc++ -static-libgcc)
    set_target_properties(distributor_c_api PROPERTIES BUILD_RPATH "$ORIGIN" INSTALL_RPATH "$ORIGIN")
endif()
set_property(TARGET distributor_c_api APPEND PROPERTY LINK_DEPENDS "${_map}")

install(TARGETS distributor_c_api EXPORT DistributorTargets
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(DIRECTORY ${PROJECT_SOURCE_DIR}/include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
