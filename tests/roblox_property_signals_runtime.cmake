# *** PROPERTY SIGNALS: NO FIRE FOR THE SAME VALUE, 80 RE-ENTRANT FIRES AT
# MOST. *** (owner, 2026-10-12; E1, measured in Studio)
#
# tests/fixtures/roblox_property_signals.lua: Name written to "A" three times
# fires Changed and the Name signal once; a Transparency handler that keeps
# setting a new value runs 80 times, then Roblox's "Maximum event re-entrancy
# depth exceeded for Object.TransparencyChanged when calling anonymous function
# on line N in ..." is reported and nothing more runs; a DevEnableMouseLock
# handler writing true back (Infinite Yield's enableshiftlock) runs for the
# change to false and for its own change back to true, then stops (2).
# Without the debugger: this is the environment's own behaviour (it ended in a
# native stack overflow).
if(NOT DEFINED EXECUTABLE OR NOT DEFINED SOURCE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, SOURCE and WORK_DIR are required")
endif()
file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")
execute_process(
    COMMAND "${EXECUTABLE}" --executor "${SOURCE}"
    WORKING_DIRECTORY "${WORK_DIR}"
    RESULT_VARIABLE result
    OUTPUT_VARIABLE stdout
    ERROR_VARIABLE stderr
    TIMEOUT 60
)
string(REPLACE "\r\n" "\n" stdout "${stdout}")
string(REPLACE "\r\n" "\n" stderr "${stderr}")
if(NOT result EQUAL 0)
    message(FATAL_ERROR "the run failed (${result}):\n${stdout}\n${stderr}")
endif()
set(expected "same value\t1\t1
re-entrant\t80
shiftlock\t2
")
if(NOT stdout STREQUAL expected)
    message(FATAL_ERROR "property signals:\n--- expected\n${expected}--- got\n${stdout}\n${stderr}")
endif()
if(NOT stderr MATCHES "Maximum event re-entrancy depth exceeded for Object.TransparencyChanged when calling anonymous function on line [0-9]+ in ")
    message(FATAL_ERROR "no re-entrancy error:\n${stderr}")
endif()
message(STATUS "property signals: a same-value write fires nothing, re-entrant fires stop at 80")
