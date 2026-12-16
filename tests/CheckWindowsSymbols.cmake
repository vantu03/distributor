# SPDX-License-Identifier: MIT
# Verifies on Windows (both native x64 and x64->ARM64 cross-compile) that
# distributor.dll:
#   1. targets the expected PE machine architecture (x64 vs ARM64),
#   2. exports ONLY the exact symbols listed in distributor.def / distributor.map,
#   3. links the static CRT (/MT) with zero VCRUNTIME*.dll / MSVCP*.dll imports.
find_program(DUMPBIN NAMES dumpbin dumpbin.exe)
if(NOT DUMPBIN)
    message(FATAL_ERROR "dumpbin.exe not found in PATH; run from an MSVC Developer environment")
endif()

if(EXPECTED_MACHINE)
    execute_process(
        COMMAND "${DUMPBIN}" /nologo /headers "${LIBRARY}"
        RESULT_VARIABLE hrc
        OUTPUT_VARIABLE hout
        ERROR_VARIABLE herr)
    if(NOT hrc EQUAL 0)
        message(FATAL_ERROR "dumpbin /headers failed: ${herr}")
    endif()
    string(FIND "${hout}" "${EXPECTED_MACHINE}" _mpos)
    if(_mpos EQUAL -1)
        message(FATAL_ERROR "PE machine mismatch in ${LIBRARY} (expected '${EXPECTED_MACHINE}')")
    endif()
endif()

execute_process(
    COMMAND "${DUMPBIN}" /nologo /exports "${LIBRARY}"
    RESULT_VARIABLE erc
    OUTPUT_VARIABLE eout
    ERROR_VARIABLE eerr)
if(NOT erc EQUAL 0)
    message(FATAL_ERROR "dumpbin /exports failed: ${eerr}")
endif()

set(actual "")
string(REPLACE "\r\n" "\n" eout "${eout}")
string(REPLACE "\n" ";" lines "${eout}")
foreach(line IN LISTS lines)
    # Match export rows: "    1    0 00001234 distributor_abi_version"
    if(line MATCHES "^[ \t]+[0-9]+[ \t]+[0-9A-Fa-f]+[ \t]+[0-9A-Fa-f]+[ \t]+([A-Za-z0-9_]+)")
        list(APPEND actual "${CMAKE_MATCH_1}")
    endif()
endforeach()
list(SORT actual)

set(expected "${EXPECTED}")
list(SORT expected)
if(NOT actual STREQUAL expected)
    message(FATAL_ERROR "Exported symbol mismatch in ${LIBRARY}!\nExpected: ${expected}\nActual:   ${actual}")
endif()

execute_process(
    COMMAND "${DUMPBIN}" /nologo /dependents "${LIBRARY}"
    RESULT_VARIABLE drc
    OUTPUT_VARIABLE dout
    ERROR_VARIABLE derr)
if(NOT drc EQUAL 0)
    message(FATAL_ERROR "dumpbin /dependents failed: ${derr}")
endif()
string(TOUPPER "${dout}" dout_upper)
foreach(forbidden IN ITEMS "VCRUNTIME" "MSVCP" "UCRTBASED")
    string(FIND "${dout_upper}" "${forbidden}" _fpos)
    if(NOT _fpos EQUAL -1)
        message(FATAL_ERROR "Unexpected dynamic CRT dependency (${forbidden}) in ${LIBRARY}:\n${dout}")
    endif()
endforeach()

message(STATUS "Windows PE/ABI audit passed (${EXPECTED_MACHINE}): ${actual}")
