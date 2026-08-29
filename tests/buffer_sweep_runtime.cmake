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
    COMMAND "${EXECUTABLE}" --capture-heap --capture-buffer-sweep 5000
            --capture-status "${WORK_DIR}/status.json" --capture-dir "${WORK_DIR}" "${SOURCE}"
    WORKING_DIRECTORY "${WORK_DIR}"
    RESULT_VARIABLE result
    OUTPUT_VARIABLE stdout
    ERROR_VARIABLE stderr
)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "buffer-sweep run failed (${result})\n${stdout}\n${stderr}")
endif()

# THE CONTROL, and the whole point of the feature. Every stage is dropped before
# the run ends, so the end-of-run snapshot must contain NO buffers at all. If this
# ever starts finding one, the fixture stopped dropping them and the test below
# would pass for the wrong reason.
file(READ "${WORK_DIR}/heap.jsonl" heap)
string(FIND "${heap}" "\"kind\":\"buffer\"" leftover)
if(NOT leftover EQUAL -1)
    message(FATAL_ERROR
        "buffer-sweep: heap.jsonl found a live buffer at the end of the run. The "
        "fixture is supposed to drop all three, so the sweep is no longer the only "
        "thing that could have caught them and this test proves nothing.")
endif()

# ...and the sweep must have caught all three anyway.
if(NOT EXISTS "${WORK_DIR}/buffers.jsonl")
    message(FATAL_ERROR "buffer-sweep: no buffers.jsonl was written\n${stdout}\n${stderr}")
endif()
file(READ "${WORK_DIR}/buffers.jsonl" swept)

# HEX of "STAGE-n-PAYLOAD\0", so the bytes are pinned rather than the record shape.
foreach(pair "1;53544147452d312d5041594c4f414400"
             "2;53544147452d322d5041594c4f414400"
             "3;53544147452d332d5041594c4f414400")
    list(GET pair 0 n)
    list(GET pair 1 hex)
    string(FIND "${swept}" "${hex}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR "buffer-sweep: stage ${n} was never swept\n${swept}")
    endif()
endforeach()

# Records carry the sweep index they came from, so a consumer can order them.
string(FIND "${swept}" "\"sweep\":" indexed)
if(indexed EQUAL -1)
    message(FATAL_ERROR "buffer-sweep: records do not carry a sweep index")
endif()

# Deduplication by CONTENT: a buffer that never changes must be written once, not
# once per sweep. Three stages over many sweeps must be exactly three records.
string(REGEX MATCHALL "\"sweep\":" all "${swept}")
list(LENGTH all count)
if(NOT count EQUAL 3)
    message(FATAL_ERROR
        "buffer-sweep: expected exactly 3 records, got ${count} -- content "
        "deduplication is not working, so a long-lived buffer is being re-emitted "
        "on every sweep")
endif()

message(STATUS "buffer-sweep regression passed")
