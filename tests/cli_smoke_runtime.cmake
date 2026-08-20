if(NOT DEFINED EXECUTABLE OR NOT DEFINED SOURCE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, SOURCE, and WORK_DIR are required")
endif()

# The smoke script gates its own sections on what the mode installs, so the same
# file is a valid run for all three. Executor mode is the widest of them.
if(NOT DEFINED MODE)
    set(MODE "executor")
endif()

file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")

if(MODE STREQUAL "executor")
    set(mode_arguments --executor)
elseif(MODE STREQUAL "plain")
    set(mode_arguments)
else()
    message(FATAL_ERROR "unknown MODE '${MODE}'")
endif()

execute_process(
    COMMAND "${EXECUTABLE}" ${mode_arguments} "${SOURCE}"
    WORKING_DIRECTORY "${WORK_DIR}"
    RESULT_VARIABLE result
    OUTPUT_VARIABLE stdout
    ERROR_VARIABLE stderr
)

if(NOT result EQUAL 0)
    message(FATAL_ERROR "CLI smoke run (${MODE}) failed (${result})\nstdout:\n${stdout}\nstderr:\n${stderr}")
endif()

# The script prints its own tally; a failing check makes it exit non-zero, but
# assert the marker too so a silent early return cannot pass.
string(FIND "${stdout}" "custom-luau-smoke-ok" marker)
if(marker EQUAL -1)
    message(FATAL_ERROR "CLI smoke marker is missing (${MODE})\n${stdout}")
endif()

if(NOT stdout MATCHES "failed 0")
    message(FATAL_ERROR "CLI smoke reported failures (${MODE})\n${stdout}")
endif()

message(STATUS "CLI smoke (${MODE}) passed")
