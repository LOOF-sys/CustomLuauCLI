# *** A NEW TABLE'S SLOTS START AFRESH, WHEREVER THE ALLOCATOR PUTS IT. ***
#
# A table slot's write history is kept by the slot's address. A table made at
# the address of one the collector freed has an object id of its own, and its
# slots must start a history of their own: its first write of a slot is index
# 0, and a read of it never links to a write the freed table's slot had. They
# did not: the slot's index went on from the freed table's (found on an
# IronBrew 2 run, where whether it showed depended on where the allocator put a
# table -- on the setup's own allocations).
#
# tests/fixtures/symbolic_reuse_guest.luau makes 3000 short-lived tables with a
# concrete value read back into the context, and enough garbage that their
# addresses are reused: every one is a table of its own, and every slot write
# the walks surface is index 0 (the build before the fix reached 97).
if(NOT DEFINED EXECUTABLE OR NOT DEFINED GUEST OR NOT DEFINED SETUP OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, GUEST, SETUP and WORK_DIR are required")
endif()
file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")

execute_process(
    COMMAND "${EXECUTABLE}" --debugger "${SETUP}" --executor "${GUEST}"
    WORKING_DIRECTORY "${WORK_DIR}"
    RESULT_VARIABLE result
    OUTPUT_VARIABLE out
    ERROR_VARIABLE err
    TIMEOUT 120
)
string(REPLACE "\r\n" "\n" out "${out}")
if(NOT result EQUAL 0 OR NOT out MATCHES "b\t6001\n")
    message(FATAL_ERROR "the run failed or changed what the program did (${result}):\n${out}\n${err}")
endif()
if(NOT out MATCHES "\\[reuse\\] writes=([0-9]+) tables=([0-9]+) highest=([0-9]+)")
    message(FATAL_ERROR "no report:\n${out}")
endif()
if(NOT CMAKE_MATCH_1 EQUAL 3000 OR NOT CMAKE_MATCH_2 EQUAL 3000)
    message(FATAL_ERROR "expected 3000 slot writes of 3000 tables, got ${CMAKE_MATCH_1} of ${CMAKE_MATCH_2}")
endif()
if(NOT CMAKE_MATCH_3 EQUAL 0)
    message(FATAL_ERROR "a new table's first slot write is index ${CMAKE_MATCH_3}, not 0: it went on from a freed table's slot")
endif()
