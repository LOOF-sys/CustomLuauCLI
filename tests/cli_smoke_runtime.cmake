if(NOT DEFINED EXECUTABLE OR NOT DEFINED SOURCE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, SOURCE, and WORK_DIR are required")
endif()


# A missing fixture otherwise fails with NO output at all -- ctest reports the test
# red and prints four blank lines, which is indistinguishable from a real
# regression. These files are referenced by CMakeLists.txt; if any are untracked
# and a clean checkout drops them, this message is what tells you so.
foreach(_required SOURCE )
    if(DEFINED ${_required} AND NOT EXISTS "${${_required}}")
        message(FATAL_ERROR
            "${_required} does not exist:
  ${${_required}}
"
            "This test's fixture is missing. If this is a fresh checkout, the file "
            "is referenced by CMakeLists.txt but may not be tracked by git.")
    endif()
endforeach()

# The smoke script gates its own sections on what the mode installs, so the same
# file is a valid run for all three. Executor mode is the widest of them.
if(NOT DEFINED MODE)
    set(MODE "executor")
endif()

file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")

# -O0 is pinned HERE, and only here. The shipped default is -O2 because Roblox
# compiles at -O2, but a handful of these checks assert that debug.setlocal and
# debug.setstack WRITES are observable from inside the frame they wrote to --
# and at -O2 the compiler constant-folds the subsequent read, so the write lands
# in the stack slot and the source-level read never looks at it again. That is
# legal optimisation rather than a broken API: the reads all still pass at -O2,
# only the write-then-observe pairs cannot work. Pinning the level keeps the
# introspection contract under test instead of deleting the assertions; the -O2
# default is covered by the debug.info level probes.
if(MODE STREQUAL "executor")
    set(mode_arguments --executor -O0)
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
