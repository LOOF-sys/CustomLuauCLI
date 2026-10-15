# *** A CALLBACK PROBE RUNS ON A THREAD OF ITS OWN, WITH THE ARGUMENTS ITS
# CALLBACK GIVES. *** (owner, 2026-10-12)
#
# tests/fixtures/symbolic_cbthread_guest.lua hands a virtual function that takes
# two arguments to coroutine.wrap and then calls the wrapper for real; a second
# virtual function is handed over only on the side of a jump the run does not
# take. The setup gives symbolic.callbacks(1, 2000, -1, JCC_IN_CB, cb) a callback
# that returns 40, 2 and, for the probe only, changes a constant the function
# closes over; and symbolic.jcc(1, 300, CB_NEST, -1, cb) a callback that says on
# which thread each jump it is asked about runs.
#
#   - the probe runs on a thread that is not the registering thread, and its
#     stack holds only the function: the outermost frame of the probe's jump
#     is the virtual function's closure (guest line 29)
#   - it gets the callback's arguments (R3 = R1 + R2) and the changed constant
#     (R4 = 1000); the real call afterwards prints 49 -- the change was put
#     back -- and the program's output is the plain run's
#   - JCC_IN_CB 1 explores the probe's own jump inside it; -1 does not
#   - CB_NEST 1 probes the function handed over on the jcc path (with the
#     jcc's limit, 300); -1 does not (a mode's digit 0 passes -1)
#   - per-thread output: the run is thread 1, with the probes inline; the
#     coroutine coroutine.wrap made, where the real call ran, is thread 2
if(NOT DEFINED EXECUTABLE OR NOT DEFINED GUEST OR NOT DEFINED SETUP OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, GUEST, SETUP and WORK_DIR are required")
endif()
file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")
file(READ "${SETUP}" setup_text)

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

function(require text what)
    string(FIND "${text}" "${what}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR "missing '${what}':\n${text}")
    endif()
endfunction()

function(forbid text what)
    string(FIND "${text}" "${what}" found)
    if(NOT found EQUAL -1)
        message(FATAL_ERROR "has '${what}':\n${text}")
    endif()
endfunction()

run(plain --executor "${GUEST}")

foreach(mode 11 01 10)
    string(SUBSTRING "${mode}" 0 1 cb_nest)
    string(SUBSTRING "${mode}" 1 1 jcc_in_cb)
    # a nesting maximum: -1 none, 1 one level
    set(cb_value 1)
    set(jcc_value 1)
    if(cb_nest STREQUAL "0")
        set(cb_value -1)
    endif()
    if(jcc_in_cb STREQUAL "0")
        set(jcc_value -1)
    endif()
    string(REPLACE "CB_NEST" "${cb_value}" text "${setup_text}")
    string(REPLACE "JCC_IN_CB" "${jcc_value}" text "${text}")
    file(WRITE "${WORK_DIR}/setup_${mode}.luau" "${text}")
    run(traced --debugger "${WORK_DIR}/setup_${mode}.luau" --executor "${GUEST}")

    string(FIND "${traced}" "[sym] threads" at)
    if(at EQUAL -1)
        message(FATAL_ERROR "mode ${mode}: no listing:\n${traced}")
    endif()
    string(SUBSTRING "${traced}" 0 ${at} before)
    string(REGEX REPLACE "\\[(callback|jcc|explored)\\][^\n]*\n" "" guest_output "${before}")
    if(NOT guest_output STREQUAL plain)
        message(FATAL_ERROR "mode ${mode}: the probes changed what the program did:\n${plain}\n---\n${guest_output}")
    endif()
    string(FIND "${traced}" "[sym] listing begin" listing_at)
    string(FIND "${traced}" "[sym] listing end" listing_end)
    math(EXPR listing_length "${listing_end} - ${listing_at}")
    string(SUBSTRING "${traced}" ${listing_at} ${listing_length} listing)
    string(FIND "${traced}" "[sym] thread 2 begin" second_at)
    string(SUBSTRING "${traced}" ${second_at} -1 second)

    # the run's own probe: asked with the callbacks' settings, on the
    # registering thread, and it runs with the arguments it returned
    require("${traced}" "[callback] argument=1 level=0 limit=2000 cb_nested_max=-1 jcc_nested_max=${jcc_value} main=true func=function\n")
    require("${traced}" "[explored] id=1 kind=callback level=1 parent=0 ended=completed thread=1\n")
    require("${traced}" "[sym] threads 2\n")
    require("${listing}" "local R5 = R4(function(...)\n\tlocal R3 = R1 + R2\n\tlocal R4 = 1000\n")
    # the real call, on coroutine.wrap's coroutine: its own output table, the
    # constant as the program has it
    require("${second}" "local R4 = 7\n")
    forbid("${second}" "1000")
    forbid("${listing}" "local R4 = 7\n")

    if(jcc_in_cb STREQUAL "1")
        # the probe's jump: on a thread of its own whose stack starts at the
        # virtual function's closure, before the real call prints 49
        string(REGEX MATCH "\\[jcc\\] pc=48 main=false outermost=29 cb_nested_max=-1 jcc_nested_max=-1\n49\n" probe_jump "${traced}")
        if(NOT probe_jump)
            message(FATAL_ERROR "mode ${mode}: the probe's jump was not asked about on a thread of its own:\n${traced}")
        endif()
        require("${traced}" "kind=jcc level=1 parent=1 ended=return thread=1\n")
        require("${listing}" "if R5 < R4 then\n\t\tlocal R7 = 100")
    else()
        forbid("${traced}" "parent=1 ended")
        forbid("${listing}" "local R7 = 100")
    endif()

    if(cb_nest STREQUAL "1")
        require("${traced}" "[callback] argument=1 level=0 limit=300 cb_nested_max=-1 jcc_nested_max=-1 main=true func=function\n")
        require("${listing}" "local R8 = R4(function(...)\n\t\tlocal R1 = 3\n")
    else()
        forbid("${traced}" "limit=300 cb_nested_max")
        forbid("${listing}" "local R1 = 3")
    endif()
endforeach()
message(STATUS "symbolic cbthread: a probe runs on its own thread with its callback's arguments, its changes put back; cb_nested_max and jcc_nested_max gate each kind")
