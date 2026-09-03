# *** THE EXAMPLES MUST ACTUALLY RUN. ***
#
# Nothing referenced examples/ -- not CMakeLists, not the docs, not the README --
# so nothing could tell you when one stopped working. Three of six were broken
# when this was written:
#
#   roblox_scene.luau  calls Instance.new on line 1 and needs --roblox; run
#                      plainly it fails "attempt to index nil with 'new'", which
#                      reads as a broken example rather than a missing flag
#   limit.luau         an infinite loop with no budget flag: it just hangs. The
#                      loop is the POINT (it demonstrates __deadline__ and
#                      __budget__) but nothing said so
#   symbolize.luau     carried a "Run with:" line for `--symbolize`, a flag that
#                      NO LONGER EXISTS anywhere in the parser or --help
#
# The last one is the instructive case: it was the only example that already
# documented its own invocation, and that invocation was the one that had rotted.
#
# *** A NEW EXAMPLE FORCES AN UPDATE HERE. *** The file count is asserted, so
# dropping a .luau into examples/ without giving it a known-good invocation
# fails this test rather than silently going unchecked -- which is exactly how
# the three above went unnoticed.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED EXAMPLES_DIR)
    message(FATAL_ERROR "EXECUTABLE and EXAMPLES_DIR are required")
endif()

file(GLOB example_files "${EXAMPLES_DIR}/*.luau")
list(LENGTH example_files example_count)
if(NOT example_count EQUAL 6)
    message(FATAL_ERROR
        "examples/ holds ${example_count} .luau files, this test knows 6.\n"
        "Add the new one below with an invocation that works, or it goes "
        "unchecked the way roblox_scene, limit and symbolize did.")
endif()

# name@extra arguments (pipe-separated). NOT semicolon: a CMake list is itself
# semicolon-separated, so ";" inside an element silently splits it -- "hello;"
# became two entries and the first case ran with no script at all.
set(cases
    "hello@"
    "arguments@"
    "types@"
    "symbolize@"
    "roblox_scene@--roblox|server|ServerScriptService"
    "limit@--run-seconds|2"
)

foreach(case IN LISTS cases)
    string(REGEX REPLACE "^([a-z_]+)@.*$" "\1" name "${case}")
    string(REGEX REPLACE "^[a-z_]+@(.*)$" "\1" argstr "${case}")
    set(extra "")
    if(NOT argstr STREQUAL "")
        string(REPLACE "|" ";" extra "${argstr}")
    endif()

    execute_process(
        COMMAND "${EXECUTABLE}" ${extra} "${EXAMPLES_DIR}/${name}.luau"
        OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE res
        TIMEOUT 30)
    set(all "${out}${err}")

    # limit.luau is SUPPOSED to be stopped by the budget, so a non-zero exit and
    # a __deadline__ marker are the passing outcome for it.
    if(name STREQUAL "limit")
        if(NOT all MATCHES "__deadline__")
            message(FATAL_ERROR
                "limit.luau no longer demonstrates the deadline stop:\n${all}")
        endif()
    else()
        if(NOT res EQUAL 0)
            message(FATAL_ERROR
                "example ${name}.luau failed (${res}) with the invocation its "
                "header documents:\n${all}")
        endif()
        if(all MATCHES "attempt to index nil" OR all MATCHES "unknown option")
            message(FATAL_ERROR
                "example ${name}.luau ran but reported a broken environment or "
                "a removed flag:\n${all}")
        endif()
    endif()
endforeach()

message(STATUS "all ${example_count} examples run")
