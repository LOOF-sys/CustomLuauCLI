# *** NO SYMBOLIC EVENT COMES FROM HOST STATE. *** (owner, 2026-10-16)
#
# The setup hooks guest exports (hookfunction(print), hookmetamethod(game))
# at setup time and from a callback, makes, connects and parents instances
# from a callback, and changes workspace while the guest is stopped at a
# FindFirstChild. None of it is guest state: no instance event, no SC event,
# no watched instance, nothing C-symbolized, no probe asked. (Before the fix
# the host's change to workspace made both guest queries read as C-symbolic
# calls that changed it: 2 instance events, 6 entries.)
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
set(expected "[stats]\t0\t0\t0\t0
")
if(NOT stdout STREQUAL expected)
    message(FATAL_ERROR "--- expected\n${expected}--- got\n${stdout}\n${stderr}")
endif()
message(STATUS "symbolic hoststate: nothing the debugger does is a symbolic event")
