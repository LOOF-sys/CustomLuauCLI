# *** A HOOK BODY'S FILES ARE THE DEBUGGER'S, ON WHATEVER THREAD IT RUNS. ***
#
# writefile/readfile/isfile pick a filesystem by who is calling: the debugger
# gets real files under ./workspace, the guest the in-memory one. A hook body is
# the debugger's code, but when the hooked function was called on a GUEST
# COROUTINE (coroutine.wrap), the caller test looked at the session thread,
# found it was not that thread, and sent the hook's writefile to the GUEST's
# filesystem: the guest could then read the debugger's file, the file never
# reached disk, and fend could not see it. Found 2026-10-16 by the Luraph v15.1
# agent (devirt_work/devirt/151-99ba879f8b2ec51c/repro_hookwrite).
#
# The fix decides by the running closure: the nearest Lua frame whose prototype
# is in the debugger's memory category is the debugger's.
#
#   - both hook calls see their own file
#   - the guest sees neither file and cannot read one
#   - fend sees both, and both are on disk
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
set(expected "[setup] hook call 1: isfile -> true
[setup] hook call 2: isfile -> true
guest: isfile hook1/hook2\tfalse\tfalse
guest: readfile hook1\tfalse
[setup] fend: isfile hook1/hook2:\ttrue\ttrue
")
if(NOT stdout STREQUAL expected)
    message(FATAL_ERROR "--- expected\n${expected}--- got\n${stdout}\n${stderr}")
endif()
foreach(name hook1.txt hook2.txt)
    if(NOT EXISTS "${WORK_DIR}/workspace/${name}")
        message(FATAL_ERROR "${name} is not on disk under ${WORK_DIR}/workspace")
    endif()
endforeach()
message(STATUS "debugger hook writefile: a hook body's files are the debugger's on a guest coroutine too")
