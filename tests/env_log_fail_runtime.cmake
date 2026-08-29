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

file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")

execute_process(
    COMMAND "${EXECUTABLE}" --executor --envdump --capture-dir "${WORK_DIR}" "${SOURCE}"
    WORKING_DIRECTORY "${WORK_DIR}"
    RESULT_VARIABLE result
    OUTPUT_VARIABLE stdout
    ERROR_VARIABLE stderr
)
# The script dies on purpose, so a zero status would mean it did not.
if(result EQUAL 0)
    message(FATAL_ERROR "env-log fail target was expected to end with an error")
endif()
if(NOT EXISTS "${WORK_DIR}/log.txt")
    message(FATAL_ERROR "env-log produced no log.txt for a failing run")
endif()
file(READ "${WORK_DIR}/log.txt" log)

# Both kinds of error have to be there: the one pcall swallowed, and the
# unprotected one that actually stopped the run.
string(FIND "${log}" "caught-and-swallowed" swallowed)
if(swallowed EQUAL -1)
    message(FATAL_ERROR "env-log: the swallowed error is missing\n${log}")
endif()
string(FIND "${log}" "RUN ENDED WITH AN ERROR" ended)
if(ended EQUAL -1)
    message(FATAL_ERROR "env-log: the unprotected error that ended the run is missing\n${log}")
endif()
string(FIND "${log}" "attempt to index nil" reason)
if(reason EQUAL -1)
    message(FATAL_ERROR "env-log: the run error text is missing\n${log}")
endif()

# The traceback keeps its label: shortening paths must not merge a line break
# into the token that follows it.
string(FIND "${log}" "stack backtrace:" trace)
if(trace EQUAL -1)
    message(FATAL_ERROR "env-log: the traceback label was lost while shortening paths\n${log}")
endif()

# Still the summary, even though the run failed.
string(FIND "${log}" "environment call totals" totals)
if(totals EQUAL -1)
    message(FATAL_ERROR "env-log: no summary was written for a failing run\n${log}")
endif()

message(STATUS "env-log failing-run regression passed")
