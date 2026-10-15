# *** xdebug.set_readonly_property. *** (owner, 2026-10-12; xdebug.fire_event,
# which this test also pinned, was removed 2026-10-14 -- firesignal fires a
# signal)
#
# tests/fixtures/debugger_readonlyprop_guest.lua connects a Part's Changed and
# GetPropertyChangedSignal("Name"). Where it writes SET_HERE, the setup sets
# game.PlaceId, the part's ClassName and Name, and a member the part does not
# have, with xdebug.set_readonly_property:
#   - the script reads exactly what was set, whatever the member;
#   - the script's own write takes over (and fires Changed, as a write does);
#   - a write the client refuses leaves the set value;
#   - a wrong target is an error naming what was given.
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

set(expected "[bad]\tfalse\txdebug.set_readonly_property: expected an Instance, got table
after set
placeid\t4242\tnumber
classname\tFake
name\tForced
member\tanything
part changed\tName
name signal
name\tMine
write classname\tfalse\tUnable to assign property ClassName. Property is read only
classname\tFake
")
if(NOT stdout STREQUAL expected)
    message(FATAL_ERROR "set_readonly_property:\n--- expected\n${expected}--- got\n${stdout}\n${stderr}")
endif()
message(STATUS "debugger set_readonly_property: any member reads what was set until the script's own write")
