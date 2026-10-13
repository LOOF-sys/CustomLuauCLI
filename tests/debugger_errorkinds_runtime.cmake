# *** THE ERROR MONITOR SEES EVERY ERROR OF THE GUEST'S, NONE OF THE HOST'S. ***
# (owner, 2026-10-12; D6)
#
# tests/fixtures/debugger_errorkinds_guest.lua raises, each under pcall: a VM
# error, error(), a missing member (in an Instance's __index) and a refused
# assignment (in its __newindex) -- the last two where the thread could not
# yield, which Luau never handed to debugprotectederror -- and calls a function
# the debugger hooked whose hook body raises. The monitor stops on the first
# four and not on the hook body's: that error is raised under the host.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED FIXTURES OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, FIXTURES and WORK_DIR are required")
endif()
file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")
execute_process(
    COMMAND "${EXECUTABLE}" --debugger "${FIXTURES}/debugger_errorkinds_setup.luau" --executor "${FIXTURES}/debugger_errorkinds_guest.lua"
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
set(expected "[stop]\tarith\tattempt to concatenate nil with string
1\tfalse\tattempt to concatenate nil with string
[stop]\tcall\tplain error
2\tfalse\tplain error
[stop]\tgettable\tNoSuchMember is not a valid member of DataModel \"Place1\"
3\tfalse\tNoSuchMember is not a valid member of DataModel \"Place1\"
[stop]\tsettable\tUnable to assign property ClassName. Property is read only
4\tfalse\tUnable to assign property ClassName. Property is read only
5\tfalse\traised by the hook body
")
if(NOT stdout STREQUAL expected)
    message(FATAL_ERROR "error monitor:\n--- expected\n${expected}--- got\n${stdout}\n${stderr}")
endif()
message(STATUS "debugger error kinds: VM, error(), __index and __newindex errors stop; a hook body's does not")
