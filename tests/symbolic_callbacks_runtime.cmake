# *** CALLBACK INSPECTION: A FUNCTION HANDED TO C IS RUN BEFORE IT IS CALLED. ***
#
# tests/fixtures/symbolic_callbacks_guest.lua is a toy VM whose virtual program
# gives virtual functions to coroutine.wrap and never calls them -- a VM
# registering an event handler. With symbolic.callbacks(1, count, nesting_max)
# each one is run with no arguments, speculatively, as soon as it is handed
# over, and what it does is part of the listing:
#
#   - handlerA (level 1) has a branch of its own: with jcc(count, 1) both sides
#     are explored inside the probe, and it registers handlerB (level 2), which
#     is probed too. handlerB registers handlerC (level 3): past nesting_max 1
#     (one level nested in the run's own), never run.
#   - handlerErr fails part-way: its probe ends there and the run goes on.
#   - a plain function with nothing symbolic in it is an empty function.
#   - nothing a probe does is real: the program's output is unchanged.
#
# Then the same run with callbacks(0): no probe at all.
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

function(traced_run out_var listing_var count)
    string(REPLACE "CALLBACK_COUNT" "${count}" text "${setup_text}")
    file(WRITE "${WORK_DIR}/setup_${count}.luau" "${text}")
    run(traced --debugger "${WORK_DIR}/setup_${count}.luau" --executor "${GUEST}")
    string(FIND "${traced}" "[sym] listing begin" at)
    if(at EQUAL -1)
        message(FATAL_ERROR "no listing:\n${traced}")
    endif()
    string(SUBSTRING "${traced}" 0 ${at} before)
    string(REGEX REPLACE "\\[(fend|explored)\\][^\n]*\n" "" guest_output "${before}")
    if(NOT guest_output STREQUAL plain)
        message(FATAL_ERROR "callback inspection changed what the program did:\n${plain}\n---\n${guest_output}")
    endif()
    string(SUBSTRING "${traced}" ${at} -1 listing)
    set(${out_var} "${traced}" PARENT_SCOPE)
    set(${listing_var} "${listing}" PARENT_SCOPE)
endfunction()

run(plain --executor "${GUEST}")
traced_run(traced listing 2000)

foreach(expected
        "kind=callback level=1 parent=0 ended=completed"
        "kind=callback level=1 parent=0 ended=error"
        "kind=callback level=2 ")
    string(FIND "${traced}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR "no exploration '${expected}':\n${traced}")
    endif()
endforeach()
if(traced MATCHES "kind=callback level=3")
    message(FATAL_ERROR "a callback past nesting_max was examined:\n${traced}")
endif()
# the jump inside handlerA, explored inside handlerA's probe
if(NOT traced MATCHES "kind=jcc level=1 parent=[1-9]")
    message(FATAL_ERROR "the branch inside the callback was not explored inside its probe:\n${traced}")
endif()

foreach(expected
        "= R3(function(...)\n"
        "if R2 < R1 then"
        "R7(function(...)\n"
        "local R1 = 30"
        "local R2 = R1 + R1"
        "callback probe ended: error"
        "R3(function(...) end)"
        "-- (probe: not performed)")
    string(FIND "${listing}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR "the listing is missing '${expected}':\n${listing}")
    endif()
endforeach()
# handlerC (R1 = 99) is level 3: never run
string(FIND "${listing}" "= 99" found)
if(NOT found EQUAL -1)
    message(FATAL_ERROR "handlerC, past nesting_max, is in the listing:\n${listing}")
endif()

# the end-of-run handler wrote it with writefile (rooted at workspace/), and it is Luau
file(READ "${WORK_DIR}/workspace/decompiled.lua" written)
string(REPLACE "\r\n" "\n" written "${written}")
string(FIND "${listing}" "${written}" same)
if(same EQUAL -1)
    message(FATAL_ERROR "decompiled.lua is not the printed listing:\n${written}")
endif()
run(parsed --decompile "${WORK_DIR}/workspace/decompiled.lua")

# callbacks(0): no probe, and no function in the listing
traced_run(off off_listing 0)
if(off MATCHES "kind=callback")
    message(FATAL_ERROR "callbacks(0) still probed:\n${off}")
endif()
string(FIND "${off_listing}" "function(...)" found)
if(NOT found EQUAL -1)
    message(FATAL_ERROR "callbacks(0) still put a callback in the listing:\n${off_listing}")
endif()
message(STATUS "symbolic callbacks: probes, nesting limit, errors and the empty callback all hold")
