# *** AN EXPLORED PATH FREES ITS GARBAGE, AND STOPS BEFORE IT FILLS MEMORY. ***
# (owner, 2026-10-13; O3)
#
# tests/fixtures/symbolic_pathmemory_guest.lua has a key check the run fails;
# the setup explores the other side whole (50,000,000 instructions allowed)
# under options({ pathmemory = 256 MB }). That side runs 300,000 steps:
#   - making only garbage: the path runs to its return. Nothing was freed on a
#     path, so 1.2 million instructions kept 1.2 million history entries (on
#     unknown-obfuscated a path grew the process from 1.5 to 6.5 GB in 8 s);
#   - keeping every table it makes: the path ends "memory" once the engine's
#     history and the Lua heap hold 256 MB more than when it started.
# What the run prints is untouched either way.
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
set(expected "garbage\t0
kept\t0
[path]\treturn
[path]\tmemory
[pathmemory]\t268435456
")
if(NOT stdout STREQUAL expected)
    message(FATAL_ERROR "the garbage path must return and the keeping one end on its memory budget:\n--- expected\n${expected}--- got\n${stdout}")
endif()
message(STATUS "symbolic path memory: a path frees its garbage, and one that keeps what it makes ends on pathmemory")
