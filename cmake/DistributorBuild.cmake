# Shared build helpers for Distributor targets.
include_guard(GLOBAL)

function(distributor_set_warnings target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /permissive- /utf-8 /Zc:__cplusplus)
        target_compile_definitions(${target} PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -Wshadow -Wconversion
            -Wno-sign-conversion -ffunction-sections -fdata-sections)
    endif()
endfunction()

# Executables shipped to end users: no dependency on the build machine's
# libstdc++ (Linux), static CRT (Windows), dead-code elimination.
function(distributor_harden_executable target)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        target_link_options(${target} PRIVATE -static-libstdc++ -static-libgcc LINKER:--gc-sections LINKER:-z,relro,-z,now)
        target_link_options(${target} PRIVATE "$<$<CONFIG:Release,MinSizeRel>:LINKER:--strip-all>")
    elseif(APPLE)
        target_link_options(${target} PRIVATE LINKER:-dead_strip)
    elseif(WIN32)
        target_link_options(${target} PRIVATE /OPT:REF /OPT:ICF /DEPENDENTLOADFLAG:0x800)
    endif()
endfunction()

# distributor_add_test(NAME <name> SOURCES ... LIBS ...)
function(distributor_add_test)
    cmake_parse_arguments(PARSE_ARGV 0 T "" "NAME" "SOURCES;LIBS;LABELS")
    add_executable(distributor_test_${T_NAME} ${T_SOURCES})
    target_link_libraries(distributor_test_${T_NAME} PRIVATE ${T_LIBS} Catch2::Catch2WithMain)
    distributor_set_warnings(distributor_test_${T_NAME})
    add_test(NAME distributor.${T_NAME} COMMAND distributor_test_${T_NAME})
    set_tests_properties(distributor.${T_NAME} PROPERTIES LABELS "${T_LABELS}" TIMEOUT 600)
endfunction()
