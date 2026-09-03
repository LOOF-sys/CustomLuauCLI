# *** EVERY FLAG THE PARSER ACCEPTS MUST APPEAR IN --help. ***
#
# `--capture-buffer-sweep` was accepted, worked, and had a documented section in
# ENV_LOG.md with tuning guidance -- and was absent from `--help`, which is the
# first and often only place anyone looks. One flag of 53 had drifted, and
# nothing could have noticed: the parser is happy, the feature works, the prose
# documentation describes it, and the help text simply does not mention it.
#
# That is the same shape as `firesignal` being documented as a no-op: a working
# feature made invisible by its own documentation surface. This test closes the
# CLI half of that class.
#
# It reads the flag literals straight out of CommandLine.cpp rather than keeping
# a list here, so a NEW flag is covered the moment it is parsed -- a hand-written
# list would itself drift, which is the defect being guarded against.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED SOURCE)
    message(FATAL_ERROR "EXECUTABLE and SOURCE are required")
endif()

execute_process(
    COMMAND "${EXECUTABLE}" --help
    OUTPUT_VARIABLE help_text ERROR_VARIABLE help_err RESULT_VARIABLE res)
set(help_all "${help_text}${help_err}")
if(help_all STREQUAL "")
    message(FATAL_ERROR "--help produced no output (${res})")
endif()

file(READ "${SOURCE}" parser_source)

# Flag literals as the parser compares them: argument == "--name"
string(REGEX MATCHALL "argument == \"--[a-z0-9-]+\"" raw "${parser_source}")
if(raw STREQUAL "")
    message(FATAL_ERROR
        "no flag literals found in ${SOURCE} -- the extraction pattern no longer "
        "matches how the parser is written, so this test would pass vacuously")
endif()

set(missing "")
set(count 0)
foreach(entry IN LISTS raw)
    string(REGEX REPLACE "argument == \"(--[a-z0-9-]+)\"" "\\1" flag "${entry}")
    math(EXPR count "${count} + 1")
    string(FIND "${help_all}" "${flag}" found)
    if(found EQUAL -1)
        list(APPEND missing "${flag}")
    endif()
endforeach()

# A sanity floor: if the extraction silently started matching almost nothing,
# an empty `missing` list would look like success.
if(count LESS 30)
    message(FATAL_ERROR
        "only ${count} flag literals were extracted from ${SOURCE}; the parser "
        "has ~53, so the pattern has drifted and this test is not checking them")
endif()

if(NOT missing STREQUAL "")
    list(REMOVE_DUPLICATES missing)
    string(REPLACE ";" "\n  " pretty "${missing}")
    message(FATAL_ERROR
        "these flags are accepted by the parser but absent from --help:\n  ${pretty}\n"
        "A flag that works and is not listed is invisible to whoever needs it.")
endif()

message(STATUS "--help covers all ${count} parsed flags")
