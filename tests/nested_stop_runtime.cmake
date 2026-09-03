# *** THE NESTED-STOP CAP, WHICH NOTHING EXERCISED. ***
#
# Debugger::Impl::fire caps re-entrant stops at kMaxNestedStops = 4, so a handler
# that re-triggers itself through the guest stops rather than "recursing until
# the stack gives out". That is the same failure mode that DID happen elsewhere:
# __cap_dump segfaulted on a nested table because its depth guard was set to 96
# while the stack died at ~50. A guard nobody exercises is a guard nobody knows
# is placed correctly.
#
# This one IS placed correctly -- measured, not assumed: nesting reaches exactly
# 4 and the fifth is suppressed.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED CALLBACK OR NOT DEFINED TARGET_SCRIPT)
    message(FATAL_ERROR "EXECUTABLE, CALLBACK and TARGET_SCRIPT are required")
endif()

execute_process(
    COMMAND "${EXECUTABLE}" --executor --debugger "${CALLBACK}" "${TARGET_SCRIPT}"
    OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE res TIMEOUT 60)
set(all "${out}${err}")
if(NOT res EQUAL 0)
    message(FATAL_ERROR
        "the nested-stop run did not survive (${res}). A handler re-triggering "
        "itself must be capped, not allowed to exhaust the stack:\n${all}")
endif()
if(NOT all MATCHES "SETUP-DONE" OR NOT all MATCHES "TARGET-DONE")
    message(FATAL_ERROR "the session did not complete:\n${all}")
endif()

if(NOT all MATCHES "MAXDEPTH ([0-9]+)")
    message(FATAL_ERROR "the callback reported no nesting depth:\n${all}")
endif()
set(reached "${CMAKE_MATCH_1}")

# *** BOTH BOUNDS MATTER. *** Too high means the cap stopped working. Exactly 1
# means nothing nested at all, and the test would be asserting nothing -- which
# is what two earlier probes did before the guest-call route was found.
if(reached GREATER 4)
    message(FATAL_ERROR
        "nested stops reached depth ${reached}; kMaxNestedStops is 4, so the cap "
        "is no longer holding:\n${all}")
endif()
if(reached LESS 2)
    message(FATAL_ERROR
        "nesting never happened (depth ${reached}), so this test proves nothing "
        "about the cap. A handler calling guest code must re-enter -- if that "
        "stopped being true, this fixture needs a new way to nest:\n${all}")
endif()

message(STATUS "nested stops capped at ${reached} (kMaxNestedStops = 4)")
