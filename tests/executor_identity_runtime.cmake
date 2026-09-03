# *** THE GAME ID MUST DIFFER BETWEEN TWO RUNS. ***
#
# This is the property the change was FOR, and it is the one an in-process test
# cannot see: the id is a function-local static, so within one process every
# call returns the same value BY DESIGN -- which is what executor_identity.cpp
# asserts. A generator that had quietly become a constant again would satisfy
# every check in that file and still be a fingerprint.
#
# Only a second process can tell the two apart. So: run the test binary twice
# with --print and require the two ids to differ.
if(NOT DEFINED IDENTITY_TEST)
    message(FATAL_ERROR "IDENTITY_TEST is required")
endif()

execute_process(COMMAND "${IDENTITY_TEST}" --print
    OUTPUT_VARIABLE first ERROR_VARIABLE firsterr RESULT_VARIABLE firstres)
execute_process(COMMAND "${IDENTITY_TEST}" --print
    OUTPUT_VARIABLE second ERROR_VARIABLE seconderr RESULT_VARIABLE secondres)

if(NOT firstres EQUAL 0 OR NOT secondres EQUAL 0)
    message(FATAL_ERROR
        "--print run failed (${firstres}/${secondres}):\n${firsterr}${seconderr}")
endif()

string(STRIP "${first}" first)
string(STRIP "${second}" second)

# If --print ever stops printing, two empty strings compare EQUAL and this test
# would report the failure it is meant to catch -- but for the wrong reason.
# Insist on a plausible guid first so the comparison below means something.
if(NOT first MATCHES "^[0-9a-f]+-[0-9a-f]+-4[0-9a-f]+-[89ab][0-9a-f]+-[0-9a-f]+$")
    message(FATAL_ERROR
        "--print did not produce a v4 guid, so the comparison is vacuous:\n'${first}'")
endif()

if(first STREQUAL second)
    message(FATAL_ERROR
        "two separate runs produced the SAME game id:\n  ${first}\n"
        "The id is meant to be generated per process. Identical across runs "
        "means it is still a fingerprint -- every copy of this binary, and "
        "every run of it, identifiable by one string.")
endif()

message(STATUS "game id differs across runs (${first} / ${second})")

# --- the header assembly, which no test can call ------------------------------
# `Roblox-Game-Id` is written in orderedHeaders() in RawHttpTransport.cpp, which
# lives in an anonymous namespace and needs a live socket to reach, so the C++
# test cannot observe it. A literal guid re-introduced THERE would ship the old
# fingerprint while every check in executor_identity.cpp still passed, because
# that file only ever sees executorGameId().
#
# So assert the invariant at the source level: neither file may contain a guid
# literal. That holds regardless of which function re-introduces one.
if(DEFINED HTTP_SOURCES)
    # Passed @-separated: a ";" inside a -D value splits the add_test COMMAND
    # itself at generate time, so the paths cannot travel as a native list.
    string(REPLACE "@" ";" HTTP_SOURCES "${HTTP_SOURCES}")
    foreach(source IN LISTS HTTP_SOURCES)
        if(NOT EXISTS "${source}")
            message(FATAL_ERROR "identity source ${source} not found")
        endif()
        file(READ "${source}" text)

        # Eight hex digits then a dash, inside a string literal: the opening of
        # any 8-4-4-4-12 guid. CMake regex has no {n} repetition, hence the
        # spelled-out run.
        set(hex "[0-9a-fA-F]")
        if(text MATCHES "\"${hex}${hex}${hex}${hex}${hex}${hex}${hex}${hex}-")
            message(FATAL_ERROR
                "${source} contains a hardcoded guid literal.\n"
                "The outgoing game id must come from executorGameId(), which is "
                "generated per run. A literal here ships the same id from every "
                "copy of the binary -- the fingerprint this was fixed to remove.")
        endif()
    endforeach()

    # The header must actually be fed from the generator.
    file(READ "${RAW_TRANSPORT}" raw_text)
    if(NOT raw_text MATCHES "Roblox-Game-Id\"[ \t]*,[ \t]*executorGameId\(\)")
        message(FATAL_ERROR
            "the Roblox-Game-Id header is no longer fed from executorGameId(). "
            "Whatever now supplies it is not covered by the per-run guarantee.")
    endif()
    message(STATUS "no guid literals in the http sources; header uses the generator")
endif()
