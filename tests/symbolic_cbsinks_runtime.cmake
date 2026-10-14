# *** A FUNCTION IS A CALLBACK ONLY IF A C FUNCTION KEEPS IT TO CALL LATER. ***
# (owner, 2026-10-13; O5)
#
# tests/fixtures/symbolic_cbsinks_guest.lua hands one virtual function each to
# setfenv, table.insert and debug.info -- which store or read it and never
# call it -- and to coroutine.wrap, which keeps it. With callback probes on,
# only the one coroutine.wrap keeps is probed. Every one used to be: on
# unknown-obfuscated every closure Luraph made was probed as it went to
# setfenv, before its upvalues were filled, and most probes died in Luraph's
# own code.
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
set(expected "guest done
[probe]\t1\tcompleted
[callbacks] probed\t1
")
if(NOT stdout STREQUAL expected)
    message(FATAL_ERROR "only the function coroutine.wrap keeps may be probed:\n--- expected\n${expected}--- got\n${stdout}")
endif()
message(STATUS "symbolic callback sinks: setfenv, table.insert and debug.info are not callback sinks; coroutine.wrap is")
