# *** THE JCC CALLBACK AND THE CALLBACKS CALLBACK ARE HANDED THE EVENT'S WALK.
# *** (owner, 2026-10-14)
#
# symbolic.jcc's callback is callback(context, instructions, register_history)
# and symbolic.callbacks' is callback(context, instruction_history,
# register_history, func) -> true | false, ...: each is handed the walk of what
# it decides about, as symbolic.vip's callback is a write's -- the
# instructions in csymcb's shape, the event first, and the pathway, the same
# tables, every index naming what it says.
#
# tests/fixtures/symbolic_cbhistory_guest.lua hands two functions to the
# Connect of a BindableEvent made in workspace (so each Connect is a C-symbolic
# registration: instance tracing, 2026-10-16) and takes two symbolic jumps on
# R[1].
#   - the jcc callback reads, from what it is handed, that each jump compares
#     R[1] (a vread in the walk) with a constant, and explores only the one
#     against "secret": one jump explored of two;
#   - the callbacks callback is handed each Connect call (an event: a copy
#     of its walk) with the function fourth, runs the first
#     with an argument (true, 7) and declines the second (false): one probe of
#     two;
#   - nothing is handed twice: what a callback was handed is used up.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED GUEST OR NOT DEFINED SETUP OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, GUEST, SETUP and WORK_DIR are required")
endif()
file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")
execute_process(
    COMMAND "${EXECUTABLE}" --debugger "${SETUP}" --executor "${GUEST}"
    WORKING_DIRECTORY "${WORK_DIR}"
    RESULT_VARIABLE result
    OUTPUT_VARIABLE stdout
    ERROR_VARIABLE stderr
    TIMEOUT 120
)
string(REPLACE "\r\n" "\n" stdout "${stdout}")
if(NOT result EQUAL 0)
    message(FATAL_ERROR "the run failed (${result}):\n${stdout}\n${stderr}")
endif()
set(expected "[callback]\t1\tfunction\tcall\ttrue\ttrue\ttrue
[callback]\t2\tfunction\tcall\ttrue\ttrue\ttrue
[jcc]\tJUMPXEQKS\ttrue\ttrue\t\"secret\"\ttrue
[jcc]\tJUMPXEQKS\ttrue\ttrue\t\"other\"\ttrue
run\t0
[explored]\t1\t1
[handed twice]\t0
")
if(NOT stdout STREQUAL expected)
    message(FATAL_ERROR "--- expected\n${expected}--- got\n${stdout}\n${stderr}")
endif()
message(STATUS "symbolic cbhistory: the jcc and callbacks callbacks are handed the event's walk and decide from it")
