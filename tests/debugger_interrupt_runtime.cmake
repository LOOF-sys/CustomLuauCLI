# *** xdebug.interrupt(thread | nil, callback). *** (owner, 2026-10-12)
#
# tests/fixtures/debugger_interrupt_guest.lua has a coroutine suspended in a
# yield, another one, and a task parked in the scheduler when the main thread
# writes INTERRUPT_HERE. There the setup interrupts every thread, then the
# first coroutine alone (rewriting one of its locals), then the second (asking
# it to exit).
#
#   - nothing stops until the setup's callback has returned
#   - nil: every thread stops, the asking one first, where it stands -- the
#     main thread on its instruction, each other one where it waits -- and the
#     callback sees its frame and locals
#   - a local written from a suspended thread's interrupt is what the thread
#     sees when it is resumed
#   - exit() from a suspended thread's interrupt unwinds it when it next runs:
#     its resumer gets the error
#   - every thread then goes on as it would have; a wrong argument is an error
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
if(NOT result EQUAL 0)
    message(FATAL_ERROR "the run failed (${result})\n${stdout}\n${stderr}")
endif()
string(REPLACE "\r\n" "\n" stdout "${stdout}")

# the suspended threads stop in the order the heap holds them: compared as a set
set(suspended "[stop] suspended line=18 locals=parked\n[stop] suspended line=12 locals=alive\n[stop] suspended line=6 locals=a,inside\n")
set(before "co yielded\ttrue\t42
[interrupt all]\t1
[interrupt co]\t2
[interrupt doomed]\t3
[bad]\tfalse\txdebug.interrupt: expected a thread or nil, got number
[bad]\tfalse\txdebug.interrupt: expected a callback function, got number
[queued]
[stop] running line=22 locals=co,doomed
")
set(after "[co stop]\tsuspended\tfalse\ttrue\tinterrupt\tinterrupt
main continues
co resumed\t99
co\ttrue
doomed: exited by an interrupt
doomed\tfalse\tdoomed: exited by an interrupt
done
parked resumed\tyes
")
string(LENGTH "${before}" before_length)
string(FIND "${stdout}" "[co stop]" after_at)
if(after_at EQUAL -1)
    message(FATAL_ERROR "the coroutine's own interrupt never came:\n${stdout}\n${stderr}")
endif()
string(SUBSTRING "${stdout}" 0 ${before_length} head)
math(EXPR middle_length "${after_at} - ${before_length}")
string(SUBSTRING "${stdout}" ${before_length} ${middle_length} middle)
string(SUBSTRING "${stdout}" ${after_at} -1 tail)
if(NOT head STREQUAL before OR NOT tail STREQUAL after)
    message(FATAL_ERROR "xdebug.interrupt:\n--- expected\n${before}<the suspended threads>\n${after}--- got\n${stdout}\n${stderr}")
endif()
string(REGEX REPLACE "\n$" "" middle_lines "${middle}")
string(REPLACE "\n" ";" middle_lines "${middle_lines}")
list(SORT middle_lines)
string(REGEX REPLACE "\n$" "" expected_lines "${suspended}")
string(REPLACE "\n" ";" expected_lines "${expected_lines}")
list(SORT expected_lines)
if(NOT middle_lines STREQUAL expected_lines)
    message(FATAL_ERROR "the suspended threads did not each stop once, where they wait:\n${middle}\n--- expected, in any order\n${suspended}")
endif()
message(STATUS "debugger interrupt: every thread stops after the callback, the running one first; a suspended thread's locals and exit() reach it when it runs")
