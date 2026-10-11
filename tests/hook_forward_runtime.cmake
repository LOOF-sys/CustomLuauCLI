# *** A CONCEALED HOOK PASSING THE CALL ON IS THE GUEST'S CALL. ***
#
# A hook body is debugger code, so the stealth getfenv/setfenv/debug.info gave
# it the operator's stack: when a concealed hook on one of them forwarded the
# guest's call with `return orig(...)`, level 1 was the HOOK BODY. Every guest
# getfenv() got the debugger's environment, setfenv(2, e) reached the wrong
# function, debug.info(1, "n") named the hook, and error/assert prefixed the
# hook body's chunk and line -- the debugger's file name -- to the guest's
# message. The original a concealed hook was handed now answers a call from
# that hook as the guest's own.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED GUEST OR NOT DEFINED SETUP OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, GUEST, SETUP and WORK_DIR are required")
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

run(plain --executor "${GUEST}")
foreach(line "getfenv\t123\t123\t123\t123" "setfenv\t456\t123" "debug.info\twho\tcaller")
    string(FIND "${plain}" "${line}" at)
    if(at EQUAL -1)
        message(FATAL_ERROR "the plain run is not the baseline this test expects (${line}):\n${plain}")
    endif()
endforeach()

file(READ "${SETUP}" setup_template)
set(failures "")
foreach(TARGET getfenv setfenv debug.info debug.getinfo debug.traceback error assert)
    string(REPLACE "HOOK_TARGET" "${TARGET}" setup "${setup_template}")
    file(WRITE "${WORK_DIR}/setup_${TARGET}.luau" "${setup}")
    # Not run(): a guest the hook broke (setfenv(2, e) landing on the C
    # dispatcher raises) is one failure among seven, not the end of the test.
    execute_process(
        COMMAND "${EXECUTABLE}" --debugger "${WORK_DIR}/setup_${TARGET}.luau" --executor "${GUEST}"
        WORKING_DIRECTORY "${WORK_DIR}"
        RESULT_VARIABLE result
        OUTPUT_VARIABLE debugged
        ERROR_VARIABLE stderr
        TIMEOUT 60
    )
    string(REPLACE "\r\n" "\n" debugged "${debugged}")
    if(NOT result EQUAL 0)
        string(APPEND failures "${TARGET}: the guest died (${result})\n${debugged}\n${stderr}\n")
        continue()
    endif()
    string(FIND "${debugged}" "[setup] hooked ${TARGET}" at)
    if(at EQUAL -1)
        string(APPEND failures "${TARGET}: the hook never ran\n${debugged}\n")
        continue()
    endif()
    string(REGEX REPLACE "\\[setup\\][^\n]*\n" "" guest_output "${debugged}")
    if(NOT guest_output STREQUAL plain)
        string(APPEND failures "${TARGET}: the guest saw the hook\n${guest_output}\n")
    endif()
endforeach()
if(failures)
    message(FATAL_ERROR "a forwarding concealed hook changed what the guest saw:\n${failures}--- plain ---\n${plain}")
endif()
message(STATUS "hook forward: seven level-taking functions answer a forwarded call as the guest's")
