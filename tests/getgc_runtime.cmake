if(NOT DEFINED EXECUTABLE OR NOT DEFINED SOURCE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, SOURCE, and WORK_DIR are required")
endif()

# A missing fixture otherwise fails with NO output at all -- ctest reports the test
# red and prints four blank lines, which is indistinguishable from a real
# regression.
foreach(_required SOURCE)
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
    COMMAND "${EXECUTABLE}" --executor "${SOURCE}"
    WORKING_DIRECTORY "${WORK_DIR}"
    RESULT_VARIABLE result
    OUTPUT_VARIABLE stdout
    ERROR_VARIABLE stderr
)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "getgc run failed (${result})\nstdout:\n${stdout}\nstderr:\n${stderr}")
endif()
if(NOT stdout MATCHES "getgc-target-ok")
    message(FATAL_ERROR "the fixture did not run to completion\nstdout:\n${stdout}\nstderr:\n${stderr}")
endif()

function(require_line pattern description)
    if(NOT stdout MATCHES "${pattern}")
        message(FATAL_ERROR "getgc: ${description}\nstdout:\n${stdout}\nstderr:\n${stderr}")
    endif()
endfunction()

# *** THE STUB REGRESSION. *** getgc used to return a single-element table holding
# _G. That is present-but-dead: callers walked it, found one object, and concluded
# the heap was empty instead of getting an error. Any real environment has hundreds
# of live closures, so a two-digit count means the walk is not reaching the pages.
if(NOT stdout MATCHES "getgc-count ([0-9]+)")
    message(FATAL_ERROR "getgc: no count line at all\nstdout:\n${stdout}")
endif()
set(total "${CMAKE_MATCH_1}")
if(total LESS 100)
    message(FATAL_ERROR
        "getgc returned only ${total} object(s). It is back to the stub (or the page "
        "walk is not running): the executor environment alone defines hundreds of "
        "closures.\nstdout:\n${stdout}")
endif()

if(NOT stdout MATCHES "getgc-functions ([0-9]+)")
    message(FATAL_ERROR "getgc: no function count\nstdout:\n${stdout}")
endif()
set(functions "${CMAKE_MATCH_1}")
if(functions LESS 100)
    message(FATAL_ERROR
        "getgc found only ${functions} function(s); closures are the whole point of "
        "the call.\nstdout:\n${stdout}")
endif()

# Tables are opt-in. If they leak into the default result the call gets far more
# expensive for every caller that only wanted closures.
if(NOT stdout MATCHES "getgc-tables-default ([0-9]+)")
    message(FATAL_ERROR "getgc: no default table count\nstdout:\n${stdout}")
endif()
if(NOT CMAKE_MATCH_1 EQUAL 0)
    message(FATAL_ERROR
        "getgc() returned ${CMAKE_MATCH_1} table(s) without being asked; tables must "
        "require the boolean argument.\nstdout:\n${stdout}")
endif()

if(NOT stdout MATCHES "getgc-tables-optin ([0-9]+)")
    message(FATAL_ERROR "getgc: no opt-in table count\nstdout:\n${stdout}")
endif()
if(CMAKE_MATCH_1 LESS 1)
    message(FATAL_ERROR
        "getgc(true) returned no tables, so the boolean is not reaching the "
        "filter.\nstdout:\n${stdout}")
endif()

# *** THE CAPABILITY THIS EXISTS FOR. *** Reaching a closure that is reachable but
# NOT on the call stack, and reading the state it captured. The sampler's "u" array
# covers on-stack frames only; this is the other half. If either assertion breaks,
# getgc is decoration.
require_line("getgc-found-closure true"
    "a closure that is reachable but not on the stack was not found by identity")
require_line("getgc-upvalue-matches true"
    "the upvalue of a getgc-returned closure did not read back, so the returned "
    "function is not usable as a real reference")

# A dead object handed to the guest is a use-after-free once the sweep runs, and
# would most likely surface as a value outside the promised set.
require_line("getgc-unexpected-types 0"
    "an entry was not a function, userdata or table -- the walk is returning "
    "objects it should have filtered or already-freed memory")

# The walk iterates the allocator's own pages, so it must survive heavy allocation
# happening between calls.
require_line("getgc-survives-alloc true"
    "the closure was no longer findable after allocation, so the walk is caching a "
    "stale page list")

message(STATUS "getgc regression passed (${total} objects, ${functions} functions)")
