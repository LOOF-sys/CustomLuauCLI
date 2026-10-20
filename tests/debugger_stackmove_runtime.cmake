# A stop whose callback reallocates the stopped thread's stack must not leave
# the step hook reading the old one. Fails with an access violation on the code
# before the fix (2026-10-18: verified 3/3 by restoring the old reads).
if(NOT DEFINED EXECUTABLE OR NOT DEFINED FIXTURES OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, FIXTURES and WORK_DIR are required")
endif()
foreach(_fixture debugger_stackmove_setup.luau debugger_stackmove_guest.lua)
    if(NOT EXISTS "${FIXTURES}/${_fixture}")
        message(FATAL_ERROR "fixture missing: ${FIXTURES}/${_fixture} (untracked in a fresh checkout?)")
    endif()
endforeach()
file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")
execute_process(
    COMMAND "${EXECUTABLE}" --debugger "${FIXTURES}/debugger_stackmove_setup.luau" --roblox server ServerScriptService "${FIXTURES}/debugger_stackmove_guest.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    RESULT_VARIABLE result
    OUTPUT_VARIABLE stdout
    ERROR_VARIABLE stderr
    TIMEOUT 300
)
string(REPLACE "\r\n" "\n" stdout "${stdout}")
if(NOT result EQUAL 0)
    message(FATAL_ERROR "the run failed (${result}):\n${stdout}\n${stderr}")
endif()
set(expected "ok\t100\n[setup] stops\t200\twrites\t200\tbad values\t0\n")
if(NOT stdout STREQUAL expected)
    message(FATAL_ERROR "stops that move the stack:\n--- expected\n${expected}--- got\n${stdout}\n${stderr}")
endif()
message(STATUS "debugger: a stop that reallocates the stack leaves the step hook whole")
