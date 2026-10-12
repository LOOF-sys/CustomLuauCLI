# *** symbolic.tsym_reset(LX): THE CALLING THREAD'S T-SYMBOLS GO. *** (owner, 2026-10-12)
#
# tests/fixtures/symbolic_tsymreset_guest.lua reads a value out of a declared
# context (T-sym), keeps it in a register and a table slot, and prints it
# twice; the setup clears the main thread's T-symbols between the two prints.
# The first print is a C-symbolic event, the second is not -- neither the
# register nor the table slot is T-sym any more -- and a fresh read of the
# context, still declared, is T-sym again. A coroutine holding a T-sym register
# and table slot of its own across the reset keeps them: every thread runs an
# engine of its own, so its print after the reset is still an event (in its
# own output table). The control run, with no reset, has all four.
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

foreach(reset true false)
    string(REPLACE "DO_RESET" "${reset}" text "${setup_text}")
    file(WRITE "${WORK_DIR}/setup_${reset}.luau" "${text}")
    run(traced --debugger "${WORK_DIR}/setup_${reset}.luau" --executor "${GUEST}")
    string(FIND "${traced}" "[sym] listing begin" at)
    if(at EQUAL -1)
        message(FATAL_ERROR "no listing:\n${traced}")
    endif()
    string(FIND "${traced}" "[sym] other begin" other_at)
    math(EXPR listing_length "${other_at} - ${at}")
    string(SUBSTRING "${traced}" ${at} ${listing_length} listing)
    string(SUBSTRING "${traced}" ${other_at} -1 other)
    string(FIND "${other}" "print(\"other\", R3, R3)\n" found)
    if(found EQUAL -1)
        message(FATAL_ERROR "reset=${reset}: the other thread lost its T-symbols:\n${traced}")
    endif()
    foreach(expected "print(\"first\", R1, R1)\n" "print(\"third\", R2)\n")
        string(FIND "${listing}" "${expected}" found)
        if(found EQUAL -1)
            message(FATAL_ERROR "reset=${reset}: missing '${expected}':\n${traced}")
        endif()
    endforeach()
    string(FIND "${listing}" "print(\"second\"" second)
    if(reset STREQUAL "true")
        string(FIND "${traced}" "[reset]\ttrue\n" said)
        if(said EQUAL -1)
            message(FATAL_ERROR "tsym_reset cleared nothing:\n${traced}")
        endif()
        if(NOT second EQUAL -1)
            message(FATAL_ERROR "a print after tsym_reset is still an event:\n${listing}")
        endif()
    elseif(second EQUAL -1)
        message(FATAL_ERROR "the control has no second print: the test cannot tell a reset from nothing:\n${listing}")
    endif()
endforeach()
message(STATUS "symbolic tsym_reset: nothing of the calling thread is T-sym after it until the context is read again; another thread keeps its own; the control keeps them")
