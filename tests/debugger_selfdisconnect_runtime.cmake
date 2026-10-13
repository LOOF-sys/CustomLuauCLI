# *** A REGISTRATION DISCONNECTED OR CONNECTED FROM A CALLBACK. *** (owner,
# 2026-10-13; D2)
#
# tests/fixtures/debugger_selfdisconnect_setup.luau registers, once the guest
# has defined A and B:
#   - a `calls` monitor on A that disconnects ITSELF on its first call, and one
#     after it: the second sees all three calls. xdebug.disconnect used to erase
#     the registration while the dispatch walk was still on it: the walk skipped
#     the registration moved into the freed slot (afterA=2) and then read past
#     the end of the list (a segfault, in the agents' Luraph setups);
#   - a `calls` monitor on B that, on its first call, disconnects the one
#     registered after it (which then never fires) and connects a new one (which
#     is live from the NEXT call: newB=2, not 3);
#   - the same self-disconnect for `error` monitors (afterErr=2, was 1).
# A registration already disconnected answers false.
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

set(expected "[disconnect later]\ttrue
errors\tfalse\tfalse\tsecond
guest done
[hits] selfA=1 afterA=3 keepB=3 cutB=0 newB=2 selfErr=1 afterErr=2
[again]\tfalse
[end]\ttrue
")
if(NOT stdout STREQUAL expected)
    message(FATAL_ERROR "disconnect / connect from a callback:\n--- expected\n${expected}--- got\n${stdout}\n${stderr}")
endif()
message(STATUS "debugger self-disconnect: a registration disconnected or connected from a callback leaves the walk intact")
