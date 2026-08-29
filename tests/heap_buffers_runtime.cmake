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
    COMMAND "${EXECUTABLE}" --capture-heap --capture-dir "${WORK_DIR}" "${SOURCE}"
    WORKING_DIRECTORY "${WORK_DIR}"
    RESULT_VARIABLE result
    OUTPUT_VARIABLE stdout
    ERROR_VARIABLE stderr
)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "heap-buffers run failed (${result})\nstdout:\n${stdout}\nstderr:\n${stderr}")
endif()
if(NOT EXISTS "${WORK_DIR}/heap.jsonl")
    message(FATAL_ERROR "no heap.jsonl was written\n${stdout}\n${stderr}")
endif()
file(READ "${WORK_DIR}/heap.jsonl" heap)

# The payloads are checked as HEX, so this pins the bytes and not merely the fact
# that something buffer-shaped was emitted.
#   HIDDEN-UPVALUE!!  reachable from no table at all -- the case that regressed
#   BARE-LOCAL!!      a bare local, likewise unreachable from any table
#   INTABLE!          the only placement that worked before
function(require_buffer hex description)
    string(FIND "${heap}" "${hex}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR "heap-buffers: ${description} (looked for ${hex})")
    endif()
endfunction()

require_buffer("48494444454e2d555056414c55452121" "an upvalue-only buffer was not dumped")
require_buffer("424152452d4c4f43414c2121"         "a bare-local buffer was not dumped")
require_buffer("494e5441424c4521"                 "a buffer held in a table was not dumped")

# Buffers are labelled so a consumer can tell them from tables without guessing
# at which keys are present.
string(FIND "${heap}" "\"kind\":\"buffer\"" kinded)
if(kinded EQUAL -1)
    message(FATAL_ERROR "heap-buffers: buffer records are not labelled with a kind")
endif()

# Exactly three: the zero-length buffer must be skipped, as an empty table is.
string(REGEX MATCHALL "\"kind\":\"buffer\"" all "${heap}")
list(LENGTH all count)
if(NOT count EQUAL 3)
    message(FATAL_ERROR "heap-buffers: expected 3 buffers, got ${count} -- a zero-length buffer should be skipped")
endif()

# Tables must still be dumped; this changed shared code and the table path is
# what every existing consumer of heap.jsonl reads.
string(FIND "${heap}" "\"a\":[" tables)
if(tables EQUAL -1)
    message(FATAL_ERROR "heap-buffers: no table records survived the change")
endif()

# --capture-buffer-limit bounds what is written, because hex DOUBLES the payload
# and a protected sample holds several large buffers at once. Truncation must
# never be silent: "len" stays the TRUE length and a "clipped" field says how much
# actually reached the file, so a short record cannot be mistaken for a whole one.
#
# A limit of 10 is chosen so it SEPARATES the three fixture buffers -- 16 and 12
# clip, 8 does not. A limit below all three would clip everything and could not
# tell a working comparison from a broken one.
set(limited "${WORK_DIR}-limited")
file(REMOVE_RECURSE "${limited}")
file(MAKE_DIRECTORY "${limited}")
execute_process(
    COMMAND "${EXECUTABLE}" --capture-heap --capture-buffer-limit 10 --capture-dir "${limited}" "${SOURCE}"
    WORKING_DIRECTORY "${limited}"
    RESULT_VARIABLE lresult
    OUTPUT_VARIABLE lstdout
    ERROR_VARIABLE lstderr
)
if(NOT lresult EQUAL 0)
    message(FATAL_ERROR "heap-buffers: limited run failed (${lresult})
${lstdout}
${lstderr}")
endif()
file(READ "${limited}/heap.jsonl" lheap)

# 16-byte "HIDDEN-UPVALUE!!" clips to 10 = "HIDDEN-UPV".
string(FIND "${lheap}" "\"len\":16,\"clipped\":10,\"b\":\"48494444454e2d555056\"" a)
if(a EQUAL -1)
    message(FATAL_ERROR "heap-buffers: the 16-byte buffer did not clip to its first 10 bytes
${lheap}")
endif()

# 12-byte "BARE-LOCAL!!" clips to 10 = "BARE-LOCAL".
string(FIND "${lheap}" "\"len\":12,\"clipped\":10,\"b\":\"424152452d4c4f43414c\"" b)
if(b EQUAL -1)
    message(FATAL_ERROR "heap-buffers: the 12-byte buffer did not clip to its first 10 bytes
${lheap}")
endif()

# 8-byte "INTABLE!" is UNDER the limit: whole, and not marked clipped.
string(FIND "${lheap}" "\"len\":8,\"b\":\"494e5441424c4521\"" c)
if(c EQUAL -1)
    message(FATAL_ERROR "heap-buffers: a buffer under the limit was not written whole
${lheap}")
endif()

# The full 16-byte payload must not survive anywhere.
string(FIND "${lheap}" "48494444454e2d555056414c55452121" whole)
if(NOT whole EQUAL -1)
    message(FATAL_ERROR "heap-buffers: the full payload survived --capture-buffer-limit 10")
endif()

message(STATUS "heap-buffers regression passed")
