if(NOT DEFINED EXECUTABLE OR NOT DEFINED CALLBACK OR NOT DEFINED SOURCE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, CALLBACK, SOURCE, and WORK_DIR are required")
endif()


# A missing fixture otherwise fails with NO output at all -- ctest reports the test
# red and prints four blank lines, which is indistinguishable from a real
# regression. These files are referenced by CMakeLists.txt; if any are untracked
# and a clean checkout drops them, this message is what tells you so.
foreach(_required SOURCE  CALLBACK)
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
    COMMAND "${EXECUTABLE}" --executor --debugger "${CALLBACK}" "${SOURCE}"
    WORKING_DIRECTORY "${WORK_DIR}"
    RESULT_VARIABLE result
    OUTPUT_VARIABLE stdout
    ERROR_VARIABLE stderr
)

# Tearing the run down is a failure of the run, so a zero status would mean
# fexit() did not actually stop anything.
if(result EQUAL 0)
    message(FATAL_ERROR "fexit() left the run succeeding\nstdout:\n${stdout}\nstderr:\n${stderr}")
endif()

string(FIND "${stdout}" "fexit() tore the whole run down" reason)
if(reason EQUAL -1)
    message(FATAL_ERROR "fexit() reason was not reported\n${stdout}\n${stderr}")
endif()

# Everything after the stop must be dead: the coroutine that called it, and the
# main thread that would otherwise have resumed.
foreach(marker "MAIN-STILL-RUNNING" "fexit-target-finished")
    string(FIND "${stdout}" "${marker}" found)
    if(NOT found EQUAL -1)
        message(FATAL_ERROR "fexit() did not stop execution: '${marker}' still ran\n${stdout}")
    endif()
endforeach()

message(STATUS "debugger fexit regression passed")
