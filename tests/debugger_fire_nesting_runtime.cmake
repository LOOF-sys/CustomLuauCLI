# *** xdebug.fire_event NEVER NESTS. *** (owner, 2026-10-12; D3)
#
# A 5 ms clock timer asks for a BindableEvent's fire, over and over, while the
# handler of the previous fire is still running. A fire used to run at the end
# of the step that asked for it, on the running thread's native stack: each
# one landed inside the last handler, about 3.3 KB deeper, and near 300 the
# process ended in a native stack overflow -- and a fire landing between two
# instructions of a Luraph VM's lazy decoding ran the handlers on a
# half-decoded instruction. A fire now waits for the scheduler's next step:
# every handler starts on a thread of its own with nothing under it, its
# traceback one line, and the run lasts.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED FIXTURES OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, FIXTURES and WORK_DIR are required")
endif()
file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")
execute_process(
    COMMAND "${EXECUTABLE}" --debugger "${FIXTURES}/debugger_fire_nesting_setup.luau" --executor "${FIXTURES}/debugger_fire_nesting_guest.lua"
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
if(NOT stdout MATCHES "ran\ttrue\tdeepest\t1\n" OR NOT stdout MATCHES "\\[fired\\]\ttrue\n")
    message(FATAL_ERROR "fires nested or did not run:\n${stdout}\n${stderr}")
endif()
message(STATUS "debugger fire nesting: every fire at the scheduler's step, none inside another")
