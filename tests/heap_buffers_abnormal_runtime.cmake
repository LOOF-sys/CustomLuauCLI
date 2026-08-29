if(NOT DEFINED EXECUTABLE OR NOT DEFINED SOURCE OR NOT DEFINED DEADLINE_SOURCE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, SOURCE, DEADLINE_SOURCE, and WORK_DIR are required")
endif()


# A missing fixture otherwise fails with NO output at all -- ctest reports the test
# red and prints four blank lines, which is indistinguishable from a real
# regression. These files are referenced by CMakeLists.txt; if any are untracked
# and a clean checkout drops them, this message is what tells you so.
foreach(_required SOURCE  DEADLINE_SOURCE)
    if(DEFINED ${_required} AND NOT EXISTS "${${_required}}")
        message(FATAL_ERROR
            "${_required} does not exist:
  ${${_required}}
"
            "This test's fixture is missing. If this is a fresh checkout, the file "
            "is referenced by CMakeLists.txt but may not be tracked by git.")
    endif()
endforeach()

# The heap dump must survive an ABNORMAL exit, because that is the only kind the
# interesting runs have: a protected sample is stopped by --run-seconds or dies on
# its own anti-tamper check. If heap.jsonl were written only on a normal return,
# --capture-heap would be useless for exactly the runs worth dumping.
#
# The two cases need SEPARATE fixtures. One script cannot both error and reach a
# deadline -- an earlier single-fixture version called error() at the end, so the
# deadline never fired and the test checked the error path twice.

function(check_case label source extra payload min_seconds)
    set(work "${WORK_DIR}-${label}")
    file(REMOVE_RECURSE "${work}")
    file(MAKE_DIRECTORY "${work}")

    string(TIMESTAMP before "%s")
    execute_process(
        COMMAND "${EXECUTABLE}" --capture-heap ${extra} --capture-dir "${work}" "${source}"
        WORKING_DIRECTORY "${work}"
        OUTPUT_VARIABLE stdout
        ERROR_VARIABLE stderr
    )
    string(TIMESTAMP after "%s")
    # The exit code is deliberately NOT asserted: both runs fail, which is the point.

    if(NOT EXISTS "${work}/heap.jsonl")
        message(FATAL_ERROR
            "heap-buffers-abnormal: no heap.jsonl after a ${label} exit -- "
            "--capture-heap is useless for the runs worth dumping\n${stdout}\n${stderr}")
    endif()
    file(READ "${work}/heap.jsonl" heap)
    string(FIND "${heap}" "${payload}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR
            "heap-buffers-abnormal: the upvalue-held buffer was lost on a ${label} exit")
    endif()

    # PROVE THE CASE ACTUALLY EXERCISED WHAT IT CLAIMS. The deadline run has to
    # take at least as long as the deadline; if it returns instantly the script
    # died some other way and this case is testing nothing.
    math(EXPR elapsed "${after} - ${before}")
    if(elapsed LESS min_seconds)
        message(FATAL_ERROR
            "heap-buffers-abnormal: the ${label} run finished in ${elapsed}s but should "
            "have taken at least ${min_seconds}s -- it exited by some other path, so this "
            "case is not testing what it claims")
    endif()
    message(STATUS "heap-buffers-abnormal: ${label} exit kept the buffer (${elapsed}s)")
endfunction()

# HEX payloads, so the bytes are pinned rather than the mere shape of a record.
check_case(error    "${SOURCE}"          ""                "53555256495645532d41424e4f524d4c" 0)
# --executor supplies the scheduler; without it task.spawn does not exist and the
# script dies by error, which is the OTHER case and would silently test nothing.
check_case(deadline "${DEADLINE_SOURCE}" "--executor;--run-seconds;2" "53555256495645532d444541444c494e" 2)

message(STATUS "heap-buffers-abnormal regression passed")
