# *** SCRIPTS THAT INVOKE FLAGS THE PARSER NO LONGER ACCEPTS. ***
#
# custom-luau-help-covers-parser guards flags -> --help. Nothing guarded the
# other consumer: the PowerShell scripts in scripts/, which invoke the binary
# with flags that can be removed out from under them. Six of the eight are
# BROKEN AS WRITTEN today -- every custom-luau call in them answers
# "error: unknown option" -- and nothing said so.
#
# The six are listed below and are NOT failures here: what to do with them is a
# decision (delete the scripts, or restore the features they exercise) and this
# test does not make it. What it does is stop a SEVENTH appearing silently:
# remove a flag tomorrow and any script still using it fails this immediately.
#
# When one is resolved, delete its entry. When the list empties, delete the
# allowance and every script flag must simply exist.
if(NOT DEFINED SOURCE OR NOT DEFINED SCRIPT_DIR)
    message(FATAL_ERROR "SOURCE and SCRIPT_DIR are required")
endif()

file(READ "${SOURCE}" parser_source)
string(REGEX MATCHALL "argument == \"--[a-z0-9-]+\"" raw "${parser_source}")
if(raw STREQUAL "")
    message(FATAL_ERROR "no flag literals found in ${SOURCE}; the extraction drifted")
endif()
set(parser_flags "")
foreach(entry IN LISTS raw)
    string(REGEX REPLACE "argument == \"(--[a-z0-9-]+)\"" "\1" flag "${entry}")
    list(APPEND parser_flags "${flag}")
endforeach()
list(REMOVE_DUPLICATES parser_flags)
list(LENGTH parser_flags parser_count)
if(parser_count LESS 30)
    message(FATAL_ERROR "only ${parser_count} parser flags extracted; expected ~53")
endif()

# Flags that belong to OTHER commands the scripts run (git, cmake) or to the
# scripts' own param() blocks -- not to custom-luau.
set(not_ours --branch --build --depth --parallel --preset --timeout)

# Known dead, already reported. Each is a custom-luau flag the parser dropped.
set(known_dead --disassemble --disassemble-with-source --reassemble-pure
               --symbolize --symbolize-max-events --symbolize-output)

file(GLOB script_files "${SCRIPT_DIR}/*.ps1")
list(LENGTH script_files script_count)
if(script_count LESS 4)
    message(FATAL_ERROR "only ${script_count} scripts found in ${SCRIPT_DIR}")
endif()

set(unknown "")
set(dead_seen "")
foreach(script IN LISTS script_files)
    file(READ "${script}" script_text)
    # Only scripts that actually run the binary can misuse its flags.
    string(FIND "${script_text}" "custom-luau" runs_binary)
    if(runs_binary EQUAL -1)
        continue()
    endif()
    string(REGEX MATCHALL "--[a-z][a-z0-9-]+" used "${script_text}")
    foreach(flag IN LISTS used)
        list(FIND parser_flags "${flag}" in_parser)
        list(FIND not_ours "${flag}" in_other)
        list(FIND known_dead "${flag}" in_dead)
        if(NOT in_dead EQUAL -1)
            get_filename_component(name "${script}" NAME)
            list(APPEND dead_seen "${name}: ${flag}")
        elseif(in_parser EQUAL -1 AND in_other EQUAL -1)
            get_filename_component(name "${script}" NAME)
            list(APPEND unknown "${name}: ${flag}")
        endif()
    endforeach()
endforeach()

if(NOT unknown STREQUAL "")
    list(REMOVE_DUPLICATES unknown)
    string(REPLACE ";" "\n  " pretty "${unknown}")
    message(FATAL_ERROR
        "these scripts pass flags the parser does not accept:\n  ${pretty}\n"
        "Either the flag was removed and the script is now broken as written, or "
        "it belongs to another command and should be added to the not_ours list "
        "in this file.")
endif()

# The known-dead set must still be DEAD. If a flag comes back, the entry is
# stale and should be removed rather than left claiming a working flag is broken.
foreach(flag IN LISTS known_dead)
    list(FIND parser_flags "${flag}" revived)
    if(NOT revived EQUAL -1)
        message(FATAL_ERROR
            "${flag} is listed here as removed, but the parser accepts it again. "
            "Delete it from known_dead -- a stale entry hides a real regression.")
    endif()
endforeach()

list(REMOVE_DUPLICATES dead_seen)
list(LENGTH dead_seen dead_count)
message(STATUS
    "script flags check: ${parser_count} parser flags, ${dead_count} known-dead uses still present")
