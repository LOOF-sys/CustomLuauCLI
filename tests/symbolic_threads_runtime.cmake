# *** EACH THREAD HAS ITS OWN ENGINE, AND IT DIES WITH THE THREAD. ***
#
# Engine state is per thread (shadows, pending results, frame records), keyed
# by the lua_State. It used to be kept forever: a coroutine allocated at a dead
# one's address inherited its shadows, and a sample spawning thousands of
# coroutines kept a stack mirror for each. tests/fixtures/symbolic_threads_guest.luau
# runs 300 coroutines through the VM and lets them be collected; afterwards only
# the main thread may still have an engine -- while what the dead threads
# symbolized (300 vwrites) must still be in the one, shared output.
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

if(NOT plain MATCHES "collected\ttrue")
    message(FATAL_ERROR "the guest's coroutines were never collected, so this test proves nothing:\n${plain}")
endif()
string(FIND "${traced}" "[threads] " at)
if(at EQUAL -1)
    message(FATAL_ERROR "no engine report:\n${traced}")
endif()
string(SUBSTRING "${traced}" 0 ${at} guest_output)
if(NOT guest_output STREQUAL plain)
    message(FATAL_ERROR "the engine changed what the program did:\n${plain}\n---\n${guest_output}")
endif()
if(NOT traced MATCHES "\\[threads\\] ([0-9]+)")
    message(FATAL_ERROR "unreadable engine report:\n${traced}")
endif()
if(CMAKE_MATCH_1 GREATER 5)
    message(FATAL_ERROR "${CMAKE_MATCH_1} thread engines survive 300 collected coroutines:\n${traced}")
endif()
if(NOT traced MATCHES "\\[vwrites\\] 300\n")
    message(FATAL_ERROR "the dead threads' output did not survive them:\n${traced}")
endif()
message(STATUS "symbolic threads: ${CMAKE_MATCH_1} engine(s) left after 300 coroutines; their 300 vwrites kept")
