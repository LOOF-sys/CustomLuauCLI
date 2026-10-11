# *** THE DEBUGGER HEARS EVERY THREAD END, AND THE RUN END ONCE. ***
#
# xdebug.end/onend(cb [, thread]) calls cb(ok, err, thread) when a thread ends:
# finished, errored, or still suspended when the run is over. xdebug.fend(cb)
# calls cb(ok, reason) once, after the scheduler has run everything it had.
# xdebug.fexit(reason) interrupts every thread, calls the fend handlers with
# the reason, and then unloads and terminates the script.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED GUEST OR NOT DEFINED SETUP OR NOT DEFINED SPIN OR NOT DEFINED FEXIT_SETUP OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, GUEST, SETUP, SPIN, FEXIT_SETUP and WORK_DIR are required")
endif()
file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")

function(run out_var result_var)
    execute_process(
        COMMAND "${EXECUTABLE}" ${ARGN}
        WORKING_DIRECTORY "${WORK_DIR}"
        RESULT_VARIABLE result
        OUTPUT_VARIABLE stdout
        ERROR_VARIABLE stderr
        TIMEOUT 60
    )
    string(REPLACE "\r\n" "\n" stdout "${stdout}")
    set(${out_var} "${stdout}" PARENT_SCOPE)
    set(${result_var} "${result}" PARENT_SCOPE)
endfunction()

# Each needle must come after the one before it.
function(expect_in_order text)
    set(from 0)
    foreach(needle IN LISTS ARGN)
        string(SUBSTRING "${text}" ${from} -1 rest)
        string(FIND "${rest}" "${needle}" at)
        if(at EQUAL -1)
            message(FATAL_ERROR "missing, or out of order: '${needle}'\n${text}")
        endif()
        string(LENGTH "${needle}" length)
        math(EXPR from "${from} + ${at} + ${length}")
    endforeach()
endfunction()

function(expect_count text needle count)
    string(REGEX MATCHALL "${needle}" found "${text}")
    list(LENGTH found n)
    if(NOT n EQUAL ${count})
        message(FATAL_ERROR "'${needle}' appears ${n} times, expected ${count}:\n${text}")
    endif()
endfunction()

# A normal run: the guest's own output is unchanged.
run(plain plain_result --executor "${GUEST}")
run(traced traced_result --debugger "${SETUP}" --executor "${GUEST}")
if(NOT traced_result EQUAL 0)
    message(FATAL_ERROR "the debugged run failed (${traced_result}):\n${traced}")
endif()
string(REGEX REPLACE "\\[(end|fend)\\][^\n]*\n" "" guest_output "${traced}")
if(NOT guest_output STREQUAL plain)
    message(FATAL_ERROR "the handlers changed what the program did:\n${plain}\n---\n${guest_output}")
endif()
expect_in_order("${traced}"
    "a body"
    "[end] coroutine\ttrue\tnil"
    "[end] coroutine\tfalse\t"
    ": boom"
    "guest done"
    "[end] main\ttrue\tnil\tthread"
    "[end] main via end\ttrue"
    "deferred ran"
    "[fend]\ttrue")
# c was left suspended: it ends with the run, before fend
expect_in_order("${traced}" "[end] coroutine\tfalse\tthe run ended before the thread finished" "[fend]")
expect_count("${traced}" "\\[fend\\]" 1)
expect_count("${traced}" "\\[end\\] coroutine" 3)

# fexit from a timer: fend gets the reason, once, and the endless guest stops.
run(stopped stopped_result --debugger "${FEXIT_SETUP}" --executor "${SPIN}")
if(stopped_result MATCHES "timeout|Process terminated")
    message(FATAL_ERROR "fexit never stopped the run")
endif()
if(stopped_result EQUAL 0)
    message(FATAL_ERROR "the run ended cleanly, but the guest never returns:\n${stopped}")
endif()
expect_in_order("${stopped}" "[fend]\tfalse\tstopped by the setup")
expect_count("${stopped}" "\\[fend\\]" 1)
message(STATUS "debugger lifecycle: thread ends, run end and fexit all reported")
