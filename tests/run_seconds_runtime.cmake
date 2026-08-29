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

# The deadline is 3s. TIMEOUT is 30s purely as a backstop: if the fix regresses
# the run never ends on its own and execute_process reports a timeout string in
# RESULT_VARIABLE rather than a number, which is what this asserts against.
execute_process(
    COMMAND "${EXECUTABLE}" --executor --run-seconds 3 "${SOURCE}"
    WORKING_DIRECTORY "${WORK_DIR}"
    TIMEOUT 30
    RESULT_VARIABLE result
    OUTPUT_VARIABLE stdout
    ERROR_VARIABLE stderr
)
if(NOT result EQUAL 0)
    message(FATAL_ERROR
        "--run-seconds did not stop a run whose script finished but whose "
        "scheduler stayed busy (result: ${result})\nstdout:\n${stdout}\nstderr:\n${stderr}")
endif()
string(FIND "${stdout}" "run-seconds-fixture-started" found)
if(found EQUAL -1)
    message(FATAL_ERROR "the fixture did not run\nstdout:\n${stdout}\nstderr:\n${stderr}")
endif()

# --capture-frames MUST fire on this deadline too, and this fixture is exactly
# the shape that broke it: the chunk RETURNS and the scheduler stays busy, so the
# SCHEDULER notices the deadline, not the VM interrupt hook. Only the interrupt
# path used to call VmCapture::stop(), so frames-N.json was silently never
# written -- for the runs it is most wanted on, a script that stops making
# progress rather than one that loops hot. The failure is invisible without this
# check: the process still exits on time and still returns 0, there is just no
# file. Reported from the field as "--capture-frames produced no frames-N.json on
# a --run-seconds deadline".
file(REMOVE_RECURSE "${WORK_DIR}/frames")
file(MAKE_DIRECTORY "${WORK_DIR}/frames")
execute_process(
    COMMAND "${EXECUTABLE}" --executor --run-seconds 3 --capture-frames
            --capture-dir "${WORK_DIR}/frames" "${SOURCE}"
    WORKING_DIRECTORY "${WORK_DIR}"
    TIMEOUT 30
    RESULT_VARIABLE framesResult
    OUTPUT_VARIABLE framesStdout
    ERROR_VARIABLE framesStderr
)
if(NOT framesResult EQUAL 0)
    message(FATAL_ERROR "--capture-frames run failed (${framesResult})\n"
        "${framesStdout}\n${framesStderr}")
endif()
file(GLOB framesDumps "${WORK_DIR}/frames/frames-*.json")
if(framesDumps STREQUAL "")
    message(FATAL_ERROR
        "--capture-frames wrote no frames-N.json on a --run-seconds deadline. "
        "The scheduler-side deadline path must dump frames; only the VM interrupt "
        "path does, so a script that parks in the scheduler produces nothing.")
endif()
list(GET framesDumps 0 framesFirst)
file(READ "${framesFirst}" framesBody)
string(FIND "${framesBody}" "\"reason\":\"__deadline__\"" framesReason)
if(framesReason EQUAL -1)
    message(FATAL_ERROR
        "the frames dump is not attributed to the deadline stop:\n${framesBody}")
endif()

# THE PENDING COROUTINES ARE THE POINT OF THE DUMP ON THIS SHAPE. This fixture's
# main chunk RETURNS, so its own frame list is empty; everything worth seeing is
# the task.spawn'd thread the scheduler is still holding. Without the pending
# array the dump is a correct but useless {"frames":[]} -- which is exactly what
# it was before, and looks identical to a working capture unless you read it.
string(FIND "${framesBody}" "\"pending\":[" framesPending)
if(framesPending EQUAL -1)
    message(FATAL_ERROR
        "the frames dump has no \"pending\" array, so a run kept alive by a parked "
        "coroutine reports nothing about what is keeping it alive:\n${framesBody}")
endif()
# The fixture parks in task.wait, so the parked thread is a TIMER and it must
# carry the deadline that identifies it. A signal waiter would say "signal"
# instead; reporting neither (the old suspendedCount view) cannot tell them apart.
string(FIND "${framesBody}" "\"reason\":\"timer\"" framesTimer)
if(framesTimer EQUAL -1)
    message(FATAL_ERROR
        "the parked task.wait coroutine was not reported as a timer:\n${framesBody}")
endif()
string(FIND "${framesBody}" "\"resumeAt\":" framesResume)
if(framesResume EQUAL -1)
    message(FATAL_ERROR
        "a pending timer carries no resumeAt, so its wait DURATION cannot be "
        "recovered -- that duration is what identifies a long task.delay:\n${framesBody}")
endif()
