# *** A FUNCTION HOOKED WHILE IT RUNS CARRIES ON AS ITSELF. ***
#
# Hooking a Lua function swaps its prototype for the trampoline's. A frame of
# it that was live at that moment -- the caller a hook reached with
# debug.info(2, "f"), or a coroutine suspended inside it -- used to resume its
# saved pc against the trampoline's code and constants, and the guest died with
# "attempt to call missing method '__hook_dispatch' of table". The live frames
# now continue in the original body; only later calls reach the hook.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED GUEST OR NOT DEFINED PLAIN OR NOT DEFINED SETUP OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, GUEST, PLAIN, SETUP and WORK_DIR are required")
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
        TIMEOUT 60
    )
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "run (${ARGN}) failed (${result})\n${stdout}\n${stderr}")
    endif()
    string(REPLACE "\r\n" "\n" stdout "${stdout}")
    set(${out_var} "${stdout}" PARENT_SCOPE)
endfunction()

# The guest hooks itself: work(1) is hooked mid-call and finishes as itself
# (a = 11, b = 22, upv = 11); work(2) goes through the hook (a = 13, b = 26,
# upv = 12); the coroutine suspended in `suspended` resumes into its own body
# (5 + 12) although `suspended` was hooked meanwhile.
run(self_hooked --executor "${GUEST}")
set(expected "first\t33\t11\nsecond\t38\t13\nyield\ttrue\t5\nresume\ttrue\t17\nlog\thook\tupv\t12\n")
if(NOT self_hooked STREQUAL expected)
    message(FATAL_ERROR "a function hooked while running did not carry on as itself:\n${self_hooked}\n--- expected ---\n${expected}")
endif()

# The debugger pattern: xdebug.hookfunc on the routine that called a hooked
# library function, from inside that hook. The guest's output is unchanged and
# the second call reaches the hook.
run(plain --executor "${PLAIN}")
run(debugged --debugger "${SETUP}" --executor "${PLAIN}")
string(REGEX REPLACE "\\[setup\\][^\n]*\n" "" guest_output "${debugged}")
if(NOT guest_output STREQUAL plain)
    message(FATAL_ERROR "hooking the running caller changed what the program did:\n${plain}\n---\n${guest_output}")
endif()
string(FIND "${debugged}" "[setup] hooked calls 1" at)
if(at EQUAL -1)
    message(FATAL_ERROR "the later call did not reach the hook:\n${debugged}")
endif()
message(STATUS "hook live frame: live frames carry on, later calls are hooked")
