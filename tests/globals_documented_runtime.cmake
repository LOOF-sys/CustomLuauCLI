# *** EVERY GLOBAL THE HOST EXPOSES MUST BE DOCUMENTED SOMEWHERE. ***
#
# The mirror of custom-luau-help-covers-parser, which does this for CLI flags.
# That one exists because --capture-buffer-sweep worked, was documented in prose,
# and was missing from --help. This one exists because the same drift happened to
# the Lua surface, in the direction that is hardest to notice:
#
#   InstanceHandle   deliberately ADDED after a real-client capture, with a full
#                    test of its own -- and mentioned in no document at all
#   Delay Spawn Wait ElapsedTime Version
#                    the capitalised legacy aliases, present since forever; the
#                    RobloxGlobals table listed only the lowercase forms
#
# Nothing fails when a working feature goes undocumented. The cost is paid by the
# reader, silently, which is why it needs a test rather than a review.
#
# A new global is therefore a DELIBERATE act here: add it, and this test fails
# until it is written down (or added to the standard-library allowlist below).
if(NOT DEFINED EXECUTABLE OR NOT DEFINED FIXTURE OR NOT DEFINED DOC_DIR)
    message(FATAL_ERROR "EXECUTABLE, FIXTURE and DOC_DIR are required")
endif()

execute_process(
    COMMAND "${EXECUTABLE}" --executor "${FIXTURE}"
    OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE res TIMEOUT 60)
if(NOT res EQUAL 0)
    message(FATAL_ERROR "global dump failed (${res}):\n${out}${err}")
endif()

# The dump walks an __index chain; if that ever breaks it returns almost nothing
# and every check below passes vacuously. Insist on a plausible surface first.
if(NOT out MATCHES "GLOBAL-COUNT ([0-9]+)")
    message(FATAL_ERROR "the dump printed no count:\n${out}${err}")
endif()
set(count "${CMAKE_MATCH_1}")
if(count LESS 150)
    message(FATAL_ERROR
        "only ${count} globals were enumerated; the executor surface is ~218, so "
        "the __index walk has broken and this test is checking nothing")
endif()

# Lua/Luau standard-library names. The docs describe what this host ADDS and
# changes; they do not restate the language, and should not have to.
set(standard
    _G _VERSION assert bit32 buffer collectgarbage coroutine debug dofile error
    gcinfo getfenv getmetatable ipairs loadfile loadstring math newproxy next os
    pairs pcall print rawequal rawget rawlen rawset require select setfenv
    setmetatable shared string table task tonumber tostring type typeof unpack
    utf8 vector xpcall)

file(GLOB doc_files "${DOC_DIR}/*.md")
list(APPEND doc_files "${DOC_DIR}/../README.md")
set(prose "")
foreach(doc IN LISTS doc_files)
    if(EXISTS "${doc}")
        file(READ "${doc}" chunk)
        string(APPEND prose "${chunk}")
    endif()
endforeach()
if(prose STREQUAL "")
    message(FATAL_ERROR "no documentation was read from ${DOC_DIR}")
endif()

string(REGEX MATCHALL "GLOBAL [A-Za-z_][A-Za-z0-9_]*" found "${out}")
set(missing "")
foreach(entry IN LISTS found)
    string(REGEX REPLACE "^GLOBAL " "" name "${entry}")
    # list(FIND) rather than IN_LIST: this runs under -P, where the policy
    # IN_LIST needs is not set and the operator is an "Unknown arguments" error.
    list(FIND standard "${name}" standard_index)
    if(NOT standard_index EQUAL -1)
        continue()
    endif()
    string(FIND "${prose}" "${name}" at)
    if(at EQUAL -1)
        list(APPEND missing "${name}")
    endif()
endforeach()

if(NOT missing STREQUAL "")
    list(REMOVE_DUPLICATES missing)
    string(REPLACE ";" "\n  " pretty "${missing}")
    message(FATAL_ERROR
        "these globals exist in the binary but appear in NO document:\n  ${pretty}\n"
        "A working global nobody wrote down is invisible to whoever needs it -- "
        "and an unintended one is a surface no real client has. Document it, or "
        "add it to the standard-library allowlist in this file if it is Lua's.")
endif()

message(STATUS "all ${count} globals are documented or standard")
