if(NOT DEFINED EXECUTABLE OR NOT DEFINED SOURCE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, SOURCE, and WORK_DIR are required")
endif()

foreach(_required SOURCE)
    if(DEFINED ${_required} AND NOT EXISTS "${${_required}}")
        message(FATAL_ERROR "${_required} does not exist:\n  ${${_required}}\n"
            "This test's fixture is missing. If this is a fresh checkout, the file "
            "is referenced by CMakeLists.txt but may not be tracked by git.")
    endif()
endforeach()

file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")

# NO --run-seconds: the run has to end BY ITSELF. TIMEOUT is the assertion --
# with the bug the scheduler waits out the full 480s delay of a CLOSED thread,
# so execute_process reports a timeout string rather than a number.
execute_process(
    COMMAND "${EXECUTABLE}" --executor "${SOURCE}"
    WORKING_DIRECTORY "${WORK_DIR}"
    TIMEOUT 30
    RESULT_VARIABLE result
    OUTPUT_VARIABLE stdout
    ERROR_VARIABLE stderr
)
if(NOT result EQUAL 0)
    message(FATAL_ERROR
        "a CLOSED task.delay thread still held the run open (result: ${result}). "
        "A dead thread is not pending work; the scheduler must not wait out its "
        "delay.\nstdout:\n${stdout}\nstderr:\n${stderr}")
endif()

string(FIND "${stdout}" "dead-delay-status dead" found)
if(found EQUAL -1)
    message(FATAL_ERROR "the fixture did not close the thread\n${stdout}\n${stderr}")
endif()
# The closed callback must never run.
string(FIND "${stdout}" "dead-delay-FIRED" fired)
if(NOT fired EQUAL -1)
    message(FATAL_ERROR "a closed task.delay callback FIRED\n${stdout}\n${stderr}")
endif()
# ...and a live timer must still be honoured.
string(FIND "${stdout}" "dead-delay-live-fired" live)
if(live EQUAL -1)
    message(FATAL_ERROR
        "the LIVE task.delay never fired: skipping dead threads must not skip "
        "live ones\n${stdout}\n${stderr}")
endif()
# The scheduler must not have tried to resume the dead thread at all.
string(FIND "${stderr}" "cannot resume dead coroutine" resumedDead)
if(NOT resumedDead EQUAL -1)
    message(FATAL_ERROR
        "the scheduler tried to resume the closed thread\n${stdout}\n${stderr}")
endif()
message(STATUS "dead-delay regression passed")
