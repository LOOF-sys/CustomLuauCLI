# *** THE CAPTURE FLAGS, NONE OF WHICH ANY TEST PASSED. ***
#
# An audit of the 53 parsed flags against every argument any test supplies found
# 25 that nothing had ever passed, and most of them were --capture-*. One of the
# 25 turned out to be broken outright (--stop-on-chunk, inert unless another
# capture flag was present -- see custom-luau-flag-behaviour-runtime), which is
# reason enough to exercise the rest.
#
# These are also the flags the sample-analysis side actually drives: a prelude
# installing a loadstring hook, __cap_dump writing records, an input file, and
# an epilogue reading the result back out. A silent regression in any of them
# looks like "the sample did nothing", which is indistinguishable from a sample
# that really did nothing.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE and WORK_DIR are required")
endif()

file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")

file(WRITE "${WORK_DIR}/pre.luau" [==[
print("PRELUDE-RAN")
]==])
file(WRITE "${WORK_DIR}/post.luau" [==[
print("EPILOGUE-RAN")
]==])
file(WRITE "${WORK_DIR}/in.txt" [==[
input-file-contents
]==])
file(WRITE "${WORK_DIR}/main.luau" [==[
print("MAIN-RAN")
local t = {}
for i = 1, 50 do t[i] = "unique-string-" .. i end
pcall(function() error("swallowed") end)
if __cap_dump then
    __cap_dump("marker", {1, 2})
    print("DUMP-CALLED")
end
if __cap_input then
    print("INPUT " .. #__cap_input .. " " .. tostring(__cap_input[1]):sub(1, 10))
end

-- *** A DEEPLY NESTED TABLE USED TO SEGFAULT THE PROCESS. ***
-- encodeValue recurses through lua_next, which leaves a key AND a value on the
-- stack at every level, so a table nested N deep holds 2N slots at once.
-- Nothing reserved them, so the pushes ran past the allocated stack and the
-- host DIED at roughly 50 levels -- before kMaxDumpDepth (96) could truncate.
-- Unpacked payloads are nested tables, so this sat directly in the path of a
-- capture run.
local deep = {}
local node = deep
for i = 1, 300 do node.child = {} node = node.child end
if __cap_dump then
    __cap_dump("deep", deep)
    print("DEEP-SURVIVED")
end
print("MAIN-DONE " .. #t)
]==])

execute_process(
    COMMAND "${EXECUTABLE}"
            --capture-prelude "${WORK_DIR}/pre.luau"
            --capture-epilogue "${WORK_DIR}/post.luau"
            --capture-input "${WORK_DIR}/in.txt"
            --capture-values --capture-chunks --capture-strings
            --capture-errors --capture-heap
            "${WORK_DIR}/main.luau"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE res TIMEOUT 120)
if(NOT res EQUAL 0)
    message(FATAL_ERROR "capture run failed (${res}):\n${out}${err}")
endif()
set(all "${out}${err}")

# *** ORDER IS THE POINT OF A PRELUDE. *** It exists to install hooks BEFORE the
# guest runs; one that ran afterwards would be useless and would still print.
string(FIND "${all}" "PRELUDE-RAN" at_prelude)
string(FIND "${all}" "MAIN-RAN" at_main)
string(FIND "${all}" "EPILOGUE-RAN" at_epilogue)
if(at_prelude EQUAL -1 OR at_main EQUAL -1 OR at_epilogue EQUAL -1)
    message(FATAL_ERROR "prelude/main/epilogue did not all run:\n${all}")
endif()
if(NOT at_prelude LESS at_main)
    message(FATAL_ERROR "--capture-prelude ran AFTER the script:\n${all}")
endif()
if(NOT at_main LESS at_epilogue)
    message(FATAL_ERROR "--capture-epilogue ran BEFORE the script finished:\n${all}")
endif()

if(NOT all MATCHES "DUMP-CALLED")
    message(FATAL_ERROR "--capture-values did not expose __cap_dump:\n${all}")
endif()
if(NOT all MATCHES "INPUT 1 input-file")
    message(FATAL_ERROR "--capture-input did not fill __cap_input:\n${all}")
endif()

# Each flag's documented artefact must exist and have content. An empty file is
# the failure mode that looks like success.
foreach(pair "dump.jsonl@--capture-values" "chunks.json@--capture-chunks"
             "strings.txt@--capture-strings" "errors.txt@--capture-errors"
             "heap.jsonl@--capture-heap")
    string(REGEX REPLACE "^([^@]+)@.*$" "\1" artefact "${pair}")
    string(REGEX REPLACE "^[^@]+@(.*)$" "\1" flag "${pair}")
    if(NOT EXISTS "${WORK_DIR}/${artefact}")
        message(FATAL_ERROR "${flag} wrote no ${artefact}")
    endif()
    file(SIZE "${WORK_DIR}/${artefact}" artefact_size)
    if(artefact_size EQUAL 0)
        message(FATAL_ERROR "${flag} wrote an EMPTY ${artefact}")
    endif()
endforeach()

# The record has to carry the key the script dumped, not merely exist.
file(READ "${WORK_DIR}/dump.jsonl" dump_text)
if(NOT dump_text MATCHES "marker")
    message(FATAL_ERROR "dump.jsonl does not contain the dumped key:\n${dump_text}")
endif()
# --capture-errors records errors raised inside protected calls, BEFORE they are
# swallowed -- the pcall above must appear even though nothing propagated.
file(READ "${WORK_DIR}/errors.txt" errors_text)
if(NOT errors_text MATCHES "swallowed")
    message(FATAL_ERROR
        "--capture-errors missed an error swallowed by pcall, which is the only "
        "kind it exists to record:\n${errors_text}")
endif()

# --- however it stopped ----------------------------------------------------------
# --capture-epilogue is documented to run after the script stops HOWEVER IT
# STOPPED. Three paths reach it through different code, and the yield one is the
# path that was broken before for --capture-frames.
file(WRITE "${WORK_DIR}/loop.luau" [==[
local i = 0 while true do i = i + 1 end
]==])
execute_process(
    COMMAND "${EXECUTABLE}" --capture-epilogue "${WORK_DIR}/post.luau"
            --run-instructions 100 "${WORK_DIR}/loop.luau"
    WORKING_DIRECTORY "${WORK_DIR}" OUTPUT_VARIABLE b_out ERROR_VARIABLE b_err TIMEOUT 60)
if(NOT "${b_out}${b_err}" MATCHES "EPILOGUE-RAN")
    message(FATAL_ERROR "the epilogue did not run after a --run-instructions stop:\n${b_out}${b_err}")
endif()

file(WRITE "${WORK_DIR}/bad.luau" [==[
error("guest died")
]==])
execute_process(
    COMMAND "${EXECUTABLE}" --capture-epilogue "${WORK_DIR}/post.luau" "${WORK_DIR}/bad.luau"
    WORKING_DIRECTORY "${WORK_DIR}" OUTPUT_VARIABLE e_out ERROR_VARIABLE e_err TIMEOUT 60)
if(NOT "${e_out}${e_err}" MATCHES "EPILOGUE-RAN")
    message(FATAL_ERROR "the epilogue did not run after the guest errored:\n${e_out}${e_err}")
endif()

# The YIELD path: a script that waits is stopped by the SCHEDULER, not by the
# interrupt hook, and that is a separate exit that once skipped the capture
# epilogue entirely.
file(WRITE "${WORK_DIR}/yield.luau" [==[
while true do wait(0.01) end
]==])
execute_process(
    COMMAND "${EXECUTABLE}" --roblox server . --capture-epilogue "${WORK_DIR}/post.luau"
            --run-seconds 1 "${WORK_DIR}/yield.luau"
    WORKING_DIRECTORY "${WORK_DIR}" OUTPUT_VARIABLE y_out ERROR_VARIABLE y_err TIMEOUT 60)
if(NOT "${y_out}${y_err}" MATCHES "EPILOGUE-RAN")
    message(FATAL_ERROR
        "the epilogue did not run after a deadline reached on the YIELD path. "
        "That exit is separate from the interrupt one and has skipped the "
        "capture epilogue before:\n${y_out}${y_err}")
endif()

# The nesting crash. Reaching MAIN-DONE at all is the assertion: the process
# used to die mid-dump, so nothing after it ran.
if(NOT all MATCHES "DEEP-SURVIVED")
    message(FATAL_ERROR
        "__cap_dump did not survive a 300-deep table. It used to SEGFAULT there: "
        "lua_next leaves a key and value per level and nothing reserved the "
        "stack, so the host died before kMaxDumpDepth could truncate:
${all}")
endif()
# And the depth guard must actually truncate rather than serialise it all.
file(READ "${WORK_DIR}/dump.jsonl" deep_dump)
if(NOT deep_dump MATCHES "\"cut\":true")
    message(FATAL_ERROR
        "the 300-deep dump was not truncated; kMaxDumpDepth is no longer "
        "bounding the recursion")
endif()

message(STATUS "capture prelude/epilogue/input/values/chunks/strings/errors/heap all behave")
