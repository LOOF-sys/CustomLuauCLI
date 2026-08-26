if(NOT DEFINED EXECUTABLE OR NOT DEFINED CALLBACK OR NOT DEFINED SOURCE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, CALLBACK, SOURCE, and WORK_DIR are required")
endif()

file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")

execute_process(
    COMMAND "${EXECUTABLE}" --executor --debugger "${CALLBACK}" "${SOURCE}"
    WORKING_DIRECTORY "${WORK_DIR}"
    RESULT_VARIABLE result
    OUTPUT_VARIABLE stdout
    ERROR_VARIABLE stderr
)

if(NOT result EQUAL 0)
    message(FATAL_ERROR "debugger hook run failed (${result})\nstdout:\n${stdout}\nstderr:\n${stderr}")
endif()

# A failed assert inside a callback is reported and the run still exits 0, so
# the callback's own markers have to be checked rather than the exit code.
if(NOT stderr STREQUAL "" AND stderr MATCHES "debugger callback error")
    message(FATAL_ERROR "debugger hook: the callback raised\n${stderr}")
endif()

function(require_output needle description)
    string(FIND "${stdout}" "${needle}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR "debugger hook: ${description} (looked for '${needle}')\n${stdout}\n${stderr}")
    endif()
endfunction()

require_output("hook-target-ok" "target did not run to completion")

# xdebug.lock/unlock/islocked, including that a holder never sees its own lock.
require_output("GUEST-CONCEAL-OK" "the guest's getconstants was not concealed to the original")

# xdebug.hookfunc installs, and ishooked/isdbghooked both report it.
require_output("HOOK-OK" "hookfunc/ishooked/isdbghooked did not agree")

# The debug queries answer for the original proto, not the hook's.
require_output("CONCEAL-OK" "hookfunc did not conceal the hook from debug.getconstants")

# restorefunction undoes a debugger hook when called from debugger level.
require_output("RESTORE-OK" "restorefunction did not undo a debugger hook")

# The hook is really in effect for the debugged script.
require_output("TARGET-CALL\tHOOKED-RESULT" "the hooked function did not run the hook")

# ...and a plain script can neither undo it nor learn that it failed.
require_output("SCRIPT-RESTORE-RETURN\tnil" "restorefunction leaked a result to the script")
require_output("AFTER-SCRIPT-RESTORE\tHOOKED-RESULT" "a script undid a debugger-installed hook")

# The function the debugger restored runs its original body again.
require_output("AFTER-DEBUGGER-RESTORE\tSECOND-ORIGINAL" "the restored function did not run its original body")

message(STATUS "debugger hook/lock regression passed")
