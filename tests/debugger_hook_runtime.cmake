if(NOT DEFINED EXECUTABLE OR NOT DEFINED CALLBACK OR NOT DEFINED SOURCE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, CALLBACK, SOURCE, and WORK_DIR are required")
endif()


# A missing fixture otherwise fails with NO output at all -- ctest reports the test
# red and prints four blank lines, which is indistinguishable from a real
# regression. These files are referenced by CMakeLists.txt; if any are untracked
# and a clean checkout drops them, this message is what tells you so.
foreach(_required SOURCE  CALLBACK)
    if(DEFINED ${_required} AND NOT EXISTS "${${_required}}")
        message(FATAL_ERROR
            "${_required} does not exist:
  ${${_required}}
"
            "This test's fixture is missing. If this is a fresh checkout, the file "
            "is referenced by CMakeLists.txt but may not be tracked by git.")
    endif()
endforeach()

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

# The GUEST's own debug.getconstants is answered for the original proto too, not
# just the debugger's -- concealment is not a debugger-side-only courtesy.
#
# (This comment used to describe xdebug.lock/unlock/islocked, which it does not
# check and which nothing else checked either. Those three now have real
# coverage in custom-luau-debugger-lock-runtime.)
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
