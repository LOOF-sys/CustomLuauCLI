# *** WHICH CALLS ARE CONCRETE, AND NO WAY AROUND THE ENGINE THROUGH debug.* ***
#
# tests/fixtures/symbolic_calls_guest.luau checks two rules (docs/DEBUGGER.md,
# "What becomes symbolic"):
#
#   - A call is a concrete event only when it reaches a C closure with at least
#     one T-symbolized register. print(x) with x symbolic is output; print with
#     a constant is not; a Lua call whose result goes nowhere is not; a Lua call
#     whose result feeds a vwrite appears inside that vwrite.
#   - debug.getlocal/getupvalue of a symbolized register carry its symbol, and
#     debug.setlocal/setupvalue into a symbolized one are concrete events --
#     before this, debug.setlocal changed a register no instruction had written.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED GUEST OR NOT DEFINED SETUP OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, GUEST, SETUP and WORK_DIR are required")
endif()
file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")

function(run out_var)
    execute_process(
        COMMAND "${EXECUTABLE}" ${ARGN}
        WORKING_DIRECTORY "${WORK_DIR}"
        RESULT_VARIABLE result
        OUTPUT_VARIABLE stdout
        ERROR_VARIABLE stderr
        TIMEOUT 120
    )
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "run (${ARGN}) failed (${result})\n${stdout}\n${stderr}")
    endif()
    string(REPLACE "\r\n" "\n" stdout "${stdout}")
    set(${out_var} "${stdout}" PARENT_SCOPE)
endfunction()

run(plain --executor "${GUEST}")
run(traced --debugger "${SETUP}" --executor "${GUEST}")

string(FIND "${traced}" "[sym] listing begin" at)
if(at EQUAL -1)
    message(FATAL_ERROR "no listing:\n${traced}")
endif()
string(SUBSTRING "${traced}" 0 ${at} guest_output)
if(NOT guest_output STREQUAL plain)
    message(FATAL_ERROR "the engine changed what the program did:\n${plain}\n---\n${guest_output}")
endif()
string(SUBSTRING "${traced}" ${at} -1 listing)

foreach(expected
        "local V3 = V1 * 2"
        "debug.setlocal(b, V1 + 1)"
        "local V4 = V1 + 1"
        "local V5 = V2"
        "debug.setupvalue(U1, 7)"
        "\nprint(V1)\n"
        "local V6 = helper(V1)")
    string(FIND "${listing}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR "the listing is missing '${expected}':\n${listing}")
    endif()
endforeach()
foreach(absent "constant only" "\nhelper(")
    string(FIND "${listing}" "${absent}" found)
    if(NOT found EQUAL -1)
        message(FATAL_ERROR "the listing has '${absent}', which the call rule keeps out:\n${listing}")
    endif()
endforeach()
string(REGEX MATCHALL "helper\\(" helpers "${listing}")
list(LENGTH helpers helper_count)
if(NOT helper_count EQUAL 1)
    message(FATAL_ERROR "expected the helper call once (V6's value), found ${helper_count}:\n${listing}")
endif()
message(STATUS "symbolic calls: C-closure rule and debug-library symbolization hold")
