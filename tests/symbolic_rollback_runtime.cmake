# *** A SPECULATIVE PATH MUST LEAVE NO TRACE. ***
#
# symbolic.jcc runs the side of a branch the program did not take, inside the
# debugger's step hook, and then restores the thread and every table, buffer
# and upvalue the path touched. tests/fixtures/symbolic_rollback_guest.luau
# branches on values the setup registers as virtual context, so every branch is
# explored, and each untaken side mutates a different kind of state: table
# contents and layout (a #t border and pairs order depend on it), globals, open
# and closed upvalues, a buffer, a metatable, closures capturing locals, the RNG
# and the scheduler. Its printed trace must be byte-identical to a run with no
# debugger, and the explorations must actually have happened -- a path that
# aborted at its first instruction would pass the comparison and prove nothing.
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
        TIMEOUT 300
    )
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "run (${ARGN}) failed (${result})\n${stdout}\n${stderr}")
    endif()
    string(REPLACE "\r\n" "\n" stdout "${stdout}")
    set(${out_var} "${stdout}" PARENT_SCOPE)
endfunction()

run(plain --executor "${GUEST}")
run(speculated --debugger "${SETUP}" --executor "${GUEST}")

string(REGEX MATCH "\\[sym\\] explorations ([0-9]+) ([^\n]*)" summary "${speculated}")
if(summary STREQUAL "")
    message(FATAL_ERROR "the setup printed no exploration summary\n${speculated}")
endif()
set(explorations "${CMAKE_MATCH_1}")
set(endings "${CMAKE_MATCH_2}")
if(explorations LESS 20)
    message(FATAL_ERROR "only ${explorations} explorations ran (${endings}); the branches were not explored\n${speculated}")
endif()
# Paths must get somewhere: run to the virtual function's return, or fail the
# way the program would.
foreach(required "return=" "error=")
    string(FIND "${endings}" "${required}" at)
    if(at EQUAL -1)
        message(FATAL_ERROR "no exploration ended by '${required}' (${endings})")
    endif()
endforeach()
string(REGEX MATCH "\\[sym\\] speculative entries ([0-9]+)" entries "${speculated}")
if(CMAKE_MATCH_1 LESS 50)
    message(FATAL_ERROR "the explorations symbolized almost nothing (${CMAKE_MATCH_1} entries)")
endif()

# The program's own output, with the setup's summary lines removed.
string(REGEX REPLACE "\\[sym\\][^\n]*\n" "" guest_output "${speculated}")
if(NOT guest_output STREQUAL plain)
    message(FATAL_ERROR "a speculative path changed what the program did:\n"
        "--- without the debugger:\n${plain}\n--- with symbolic.jcc:\n${guest_output}")
endif()
string(FIND "${speculated}" "speculative print must never appear" leaked)
if(NOT leaked EQUAL -1)
    message(FATAL_ERROR "an impure call on a speculative path was performed")
endif()
message(STATUS "symbolic rollback: ${explorations} explorations (${endings}); output identical")
