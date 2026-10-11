# *** EVERY connect KIND MUST WORK, AND BE IN THE REFERENCE TABLE. ***
#
# xdebug.connect accepts four kinds. The reference table under
# `#### xdebug.connect(kind, callback, ...)` listed only THREE -- it omitted
# "watch", which is the one most setup scripts reach for first and the one the
# test fixtures in this repo actually use. The kind worked the whole time; it
# appeared in the index table at the top of DEBUGGER.md and in the examples
# lower down, so the reference table was the single place that disagreed.
#
# That is the understating direction, and nothing fails when it happens: the
# feature works, the tests pass, and only a reader consulting the reference is
# told it does not exist.
#
# The kind list is read from RobloxDebugger.cpp rather than written here, so a
# NEW kind is covered the moment it is dispatched -- a hand-kept list would be
# subject to exactly the drift being guarded against.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED SOURCE OR NOT DEFINED DOC OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, SOURCE, DOC and WORK_DIR are required")
endif()

file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")

file(READ "${SOURCE}" debugger_source)
string(REGEX MATCHALL "kindText == \"[a-z]+\"" raw "${debugger_source}")
if(raw STREQUAL "")
    message(FATAL_ERROR
        "no connect kinds matched in ${SOURCE}; the dispatch is written some "
        "other way now and this test would check nothing")
endif()
set(kinds "")
foreach(entry IN LISTS raw)
    string(REGEX REPLACE "kindText == \"([a-z]+)\"" "\1" kind "${entry}")
    list(APPEND kinds "${kind}")
endforeach()
list(REMOVE_DUPLICATES kinds)
list(LENGTH kinds kind_count)
if(kind_count LESS 3)
    message(FATAL_ERROR "only ${kind_count} kinds extracted; expected 4")
endif()

# Each kind needs its own extra arguments, so the probe is assembled per kind.
set(probe "local results = {}\n")
foreach(kind IN LISTS kinds)
    if(kind STREQUAL "watch")
        set(extra "\"someGlobal\", \"write\"")
    elseif(kind STREQUAL "execution")
        set(extra "\"line\"")
    elseif(kind STREQUAL "operation")
        set(extra "\"concat\"")
    elseif(kind STREQUAL "monitor")
        set(extra "\"calls\", print")
    elseif(kind STREQUAL "timer")
        set(extra "\"count\", 1000000")
    else()
        # A kind the extraction found that this test does not know how to drive.
        # Failing loudly beats silently skipping it.
        message(FATAL_ERROR
            "connect kind '${kind}' is dispatched by the source but this test "
            "does not know its extra arguments. Add them here so the new kind "
            "is actually exercised.")
    endif()
    string(APPEND probe
        "do local ok, err = pcall(xdebug.connect, \"${kind}\", function(c) if c and c.resume then c.resume() end end, ${extra})\n"
        "print(\"KIND ${kind} \" .. tostring(ok) .. \" \" .. tostring(err)) end\n")
endforeach()
# The operation list is DERIVED in the source (from opcodeOperationName over
# every opcode) while the doc keeps a static copy, so a new mapping would leave
# the published "full set" quietly incomplete. Ask the binary for its list by
# triggering the refusal, which prints it.
string(APPEND probe
    "do local ok, err = pcall(xdebug.connect, \"operation\", function() end, \"nosuchop\")\n"
    "print(\"OPS \" .. tostring(err)) end\n")
string(APPEND probe
    "do local ok, err = pcall(xdebug.connect, \"nonsense\", function() end)\n"
    "print(\"UNKNOWN \" .. tostring(ok) .. \" \" .. tostring(err)) end\n"
    "print(\"PROBE-DONE\")\n")
file(WRITE "${WORK_DIR}/kinds.luau" "${probe}")
file(WRITE "${WORK_DIR}/guest.luau" [==[
print("guest-ok")
]==])

execute_process(
    COMMAND "${EXECUTABLE}" --executor --debugger "${WORK_DIR}/kinds.luau"
            "${WORK_DIR}/guest.luau"
    OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE res TIMEOUT 60)
if(NOT res EQUAL 0)
    message(FATAL_ERROR "connect-kinds run failed (${res}):\n${out}${err}")
endif()
set(all "${out}${err}")
if(NOT all MATCHES "PROBE-DONE")
    message(FATAL_ERROR "the probe did not finish:\n${all}")
endif()

file(READ "${DOC}" doc_text)
foreach(kind IN LISTS kinds)
    if(NOT all MATCHES "KIND ${kind} true")
        message(FATAL_ERROR
            "xdebug.connect rejected the kind '${kind}', which its own dispatch "
            "accepts:\n${all}")
    endif()
    # And the reference table must name it. This is the half that was wrong.
    # A literal substring search: the row contains pipes and backticks, and
    # escaping those through a regex is how this check silently broke once.
    set(needle "| `\"${kind}\"` |")
    string(FIND "${doc_text}" "${needle}" kind_at)
    if(kind_at EQUAL -1)
        message(FATAL_ERROR
            "connect kind '${kind}' works but is absent from the reference table "
            "in ${DOC}. A working kind nobody wrote down is invisible to whoever "
            "needs it -- which is exactly what happened to \"watch\".")
    endif()
endforeach()

# The documented refusal, verbatim.
if(NOT all MATCHES "UNKNOWN false .*unknown kind 'nonsense'")
    message(FATAL_ERROR
        "an unknown kind is no longer refused with the documented message:\n${all}")
endif()

# --- the operation names DEBUGGER.md publishes as "the full set" -------------
if(NOT all MATCHES "OPS [^\n]*expected one of: ([^\n]*)")
    message(FATAL_ERROR
        "could not read the operation list from the refusal, so the published "
        "list is unchecked:\n${all}")
endif()
set(ops_line "${CMAKE_MATCH_1}")
string(REPLACE ", " ";" binary_ops "${ops_line}")
list(REMOVE_DUPLICATES binary_ops)
list(LENGTH binary_ops binary_op_count)
if(binary_op_count LESS 10)
    message(FATAL_ERROR "only ${binary_op_count} operations parsed; the message format changed")
endif()

# The doc keeps its list in a fenced block under "The full set".
string(FIND "${doc_text}" "The full set" full_set_at)
if(full_set_at EQUAL -1)
    message(FATAL_ERROR "could not find the published operation list in ${DOC}")
endif()
string(SUBSTRING "${doc_text}" ${full_set_at} 400 doc_ops_region)
string(REGEX MATCHALL "[a-z]+" doc_ops_raw "${doc_ops_region}")

foreach(op IN LISTS binary_ops)
    string(STRIP "${op}" op)
    list(FIND doc_ops_raw "${op}" op_at)
    if(op_at EQUAL -1)
        message(FATAL_ERROR
            "connect accepts the operation '${op}' but DEBUGGER.md's published "
            "full set omits it. The source DERIVES its list from "
            "opcodeOperationName, so adding a mapping silently outdates the doc.")
    endif()
endforeach()

message(STATUS
    "${kind_count} connect kinds documented, ${binary_op_count} operations match")
