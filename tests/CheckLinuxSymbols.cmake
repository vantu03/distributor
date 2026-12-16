# Verifies that libdistributor.so exports ONLY the symbols listed in
# distributor.map and does not leak C++ STL, zstd, libsodium, or libcurl
# symbols or development RPATHs.
if(NOT NM)
    set(NM nm)
endif()
execute_process(
    COMMAND "${NM}" -D --defined-only --format=posix "${LIBRARY}"
    RESULT_VARIABLE rc
    OUTPUT_VARIABLE out
    ERROR_VARIABLE err)
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "nm failed: ${err}")
endif()

set(actual "")
string(REPLACE "\n" ";" lines "${out}")
foreach(line IN LISTS lines)
    if(line MATCHES "^([A-Za-z0-9_]+)(@@[A-Za-z0-9_]+)? [TDBR]")
        set(sym "${CMAKE_MATCH_1}")
        set(ver "${CMAKE_MATCH_2}")
        if(NOT sym MATCHES "^(_init|_fini|__bss_start|_edata|_end|DISTRIBUTOR_C_ABI_1)$")
            if(NOT ver STREQUAL "@@DISTRIBUTOR_C_ABI_1")
                message(FATAL_ERROR "Symbol '${sym}' has unexpected version tag '${ver}' (expected @@DISTRIBUTOR_C_ABI_1)")
            endif()
            list(APPEND actual "${sym}")
        endif()
    endif()
endforeach()
list(SORT actual)

set(expected "${EXPECTED}")
list(SORT expected)
if(NOT actual STREQUAL expected)
    message(FATAL_ERROR "Exported symbol mismatch!\nExpected: ${expected}\nActual:   ${actual}")
endif()

# Also verify libdistributor.so does not link against non-system third-party
# shared libraries (everything third-party is statically absorbed).
execute_process(
    COMMAND readelf -d "${LIBRARY}"
    RESULT_VARIABLE rrc
    OUTPUT_VARIABLE rout)
if(NOT rrc EQUAL 0)
    message(FATAL_ERROR "readelf failed")
endif()
string(REPLACE "\n" ";" rlines "${rout}")
foreach(line IN LISTS rlines)
    if(line MATCHES "\\(NEEDED\\).*\\[([^\\]]+)\\]")
        set(soname "${CMAKE_MATCH_1}")
        if(NOT soname MATCHES "^(libc\\.so|libm\\.so|libpthread\\.so|libdl\\.so|librt\\.so|ld-linux|libgcc_s\\.so)")
            message(FATAL_ERROR "Unexpected shared library dependency in libdistributor.so: ${soname}")
        endif()
    endif()
    if(line MATCHES "\\(RPATH|RUNPATH\\).*\\[(.*)\\]")
        set(rpath "${CMAKE_MATCH_2}")
        if(rpath MATCHES "/home/|/opt/|/usr/local|vcpkg")
            message(FATAL_ERROR "Build/host path leaked into RPATH: ${rpath}")
        endif()
    endif()
endforeach()
if(EXPECTED_MACHINE)
    execute_process(
        COMMAND readelf -h "${LIBRARY}"
        RESULT_VARIABLE hrc
        OUTPUT_VARIABLE hout)
    if(NOT hrc EQUAL 0)
        message(FATAL_ERROR "readelf -h failed")
    endif()
    string(FIND "${hout}" "${EXPECTED_MACHINE}" _mpos)
    if(_mpos EQUAL -1)
        message(FATAL_ERROR "ELF machine mismatch in ${LIBRARY} (expected '${EXPECTED_MACHINE}'):\n${hout}")
    endif()
endif()
message(STATUS "ABI audit passed: ${actual}")
