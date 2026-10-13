# *** A CHAIN DEEPER THAN maxhistory LOSES ITS TAIL, NOT ITS HEAD. *** (owner,
# 2026-10-12; E2)
#
# tests/fixtures/symbolic_maxhistory_guest.lua accumulates 5000 steps into OUT
# (declared), under maxhistory = 1000. The newest node used to become the
# origin, dropping the chain behind it: the vwrite's walk was 5 entries and
# the listing read OUT = _<seq>. Now the chain is cut maxhistory/2 back, again
# as it grows: the walk keeps between half of maxhistory and maxhistory of the
# newest entries of each chain it follows (the accumulator and the loop index:
# 1,000 to 4,000 entries), the cuts are counted, and OUT reads its value.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED FIXTURES OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, FIXTURES and WORK_DIR are required")
endif()
file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")
execute_process(
    COMMAND "${EXECUTABLE}" --debugger "${FIXTURES}/symbolic_maxhistory_setup.luau" --executor "${FIXTURES}/symbolic_maxhistory_guest.lua"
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
if(NOT stdout MATCHES "\\[history\\]\t([0-9]+)\t([0-9]+)\n")
    message(FATAL_ERROR "no history line:\n${stdout}")
endif()
set(walked ${CMAKE_MATCH_1})
set(cuts ${CMAKE_MATCH_2})
if(walked LESS 1000 OR walked GREATER 4000)
    message(FATAL_ERROR "the walk kept ${walked} entries, not 1,000 to 4,000:\n${stdout}")
endif()
if(cuts LESS 1)
    message(FATAL_ERROR "maxhistory cut nothing:\n${stdout}")
endif()
if(NOT stdout MATCHES "\nOUT = 12502500\n" OR stdout MATCHES "OUT = _")
    message(FATAL_ERROR "the listing lost OUT's value:\n${stdout}")
endif()
message(STATUS "symbolic maxhistory: ${walked} entries walked, ${cuts} cuts, the newest history kept")
