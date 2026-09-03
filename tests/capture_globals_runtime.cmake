# *** WHAT --capture-values ADDS TO THE GUEST'S WORLD. ***
#
# Passing it installs FIVE globals a real client does not have. That is a
# fingerprint the guest can branch on -- `if __cap_dump then` is all it takes --
# so the set has to be written down and has to stay accurate.
#
# It was not. None of the six __cap_* names appeared in any document, and
# --help promised only three of the five: __cap_gc and __cap_mem existed with no
# mention anywhere.
#
# This asserts three things that together keep it honest:
#   1. the passive capture flags add NOTHING (they are invisible, and that is
#      the property that makes them the right default for an evasive sample)
#   2. --capture-values adds exactly the documented set, no more
#   3. every name it adds appears in SAMPLING.md
if(NOT DEFINED EXECUTABLE OR NOT DEFINED FIXTURE OR NOT DEFINED DOC OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, FIXTURE, DOC and WORK_DIR are required")
endif()

file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")

function(count_globals out_var)
    execute_process(COMMAND "${EXECUTABLE}" --executor ${ARGN} "${FIXTURE}"
        WORKING_DIRECTORY "${WORK_DIR}"
        OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE res TIMEOUT 60)
    if(NOT res EQUAL 0)
        message(FATAL_ERROR "probe failed (${res}):\n${out}${err}")
    endif()
    if(NOT out MATCHES "GLOBAL-COUNT ([0-9]+)")
        message(FATAL_ERROR "probe printed no count:\n${out}${err}")
    endif()
    set(${out_var} "${CMAKE_MATCH_1}" PARENT_SCOPE)
endfunction()

count_globals(baseline)
if(baseline LESS 150)
    message(FATAL_ERROR "baseline is only ${baseline} globals; the probe is broken")
endif()

# --- the passive flags must add nothing ------------------------------------------
foreach(flag "--capture-chunks" "--capture-heap" "--capture-errors" "--capture-strings")
    count_globals(with_flag ${flag})
    if(NOT with_flag EQUAL baseline)
        message(FATAL_ERROR
            "${flag} changed the global count (${baseline} -> ${with_flag}). The "
            "passive capture flags are invisible to the guest, and that is what "
            "makes them usable on a sample that gates on being observed.")
    endif()
endforeach()

# --- --capture-values adds exactly the documented five ---------------------------
count_globals(with_values --capture-values)
math(EXPR added "${with_values} - ${baseline}")
if(NOT added EQUAL 5)
    message(FATAL_ERROR
        "--capture-values added ${added} globals, not the 5 documented in ${DOC} "
        "(__cap_dump, __cap_note, __cap_strings, __cap_gc, __cap_mem). A name "
        "added here is visible to every guest and must be written down.")
endif()

# --- and each one is documented ---------------------------------------------------
file(READ "${DOC}" doc_text)
foreach(name __cap_dump __cap_note __cap_strings __cap_gc __cap_mem __cap_input)
    string(FIND "${doc_text}" "${name}" at)
    if(at EQUAL -1)
        message(FATAL_ERROR
            "${name} is installed for the guest but absent from ${DOC}. Two of "
            "these (__cap_gc, __cap_mem) were undocumented everywhere, including "
            "--help, which is how this check came to exist.")
    endif()
endforeach()

# --- and the same five appear under --roblox, where they are LOUDER ------------
# --roblox is the faithful mode: the executor surface is gated out of it, so a
# script there sees a client-shaped world. --capture-values puts five globals no
# client has straight through that boundary, and there they are the ONLY thing
# out of place. Asserted separately because the count probe above cannot run
# here -- getgenv does not exist in this mode, so the names are checked directly.
file(WRITE "${WORK_DIR}/rbx.luau"
[==[
local names = {"__cap_dump","__cap_note","__cap_strings","__cap_gc","__cap_mem"}
local present = {}
for _, n in ipairs(names) do
    if getfenv(0)[n] ~= nil then table.insert(present, n) end
end
print("VISIBLE " .. #present)
]==])

execute_process(COMMAND "${EXECUTABLE}" --roblox server . "${WORK_DIR}/rbx.luau"
    WORKING_DIRECTORY "${WORK_DIR}" OUTPUT_VARIABLE rbx_plain TIMEOUT 60)
execute_process(COMMAND "${EXECUTABLE}" --roblox server . --capture-values "${WORK_DIR}/rbx.luau"
    WORKING_DIRECTORY "${WORK_DIR}" OUTPUT_VARIABLE rbx_values TIMEOUT 60)

if(NOT rbx_plain MATCHES "VISIBLE 0")
    message(FATAL_ERROR
        "a __cap_* global is present under --roblox WITHOUT --capture-values. "
        "Nothing should install these unless the flag asks for them:
${rbx_plain}")
endif()
if(NOT rbx_values MATCHES "VISIBLE 5")
    message(FATAL_ERROR
        "--capture-values under --roblox no longer installs the documented five. "
        "If that set changed, docs/SAMPLING.md must change with it -- these are "
        "the only client-impossible names in an otherwise faithful mode:
${rbx_values}")
endif()

# --- __cap_strings needs --capture-strings too -----------------------------------
# Installed by --capture-values, but the sweep behind it returns immediately
# unless --capture-strings opened the output file. Calling it with only
# --capture-values does nothing: no file, no error. That is the third feature
# found this way, after --stop-on-chunk and --spoof-source, so it is pinned
# rather than left as a gotcha -- and documented, since --help reads as though
# exposing the function is enough.
file(WRITE "${WORK_DIR}/sweep.luau"
[==[
__cap_strings()
print("SWEPT")
]==])

file(REMOVE "${WORK_DIR}/strings.txt")
execute_process(COMMAND "${EXECUTABLE}" --executor --capture-values "${WORK_DIR}/sweep.luau"
    WORKING_DIRECTORY "${WORK_DIR}" OUTPUT_VARIABLE alone_out TIMEOUT 60)
if(NOT alone_out MATCHES "SWEPT")
    message(FATAL_ERROR "the sweep probe did not run:
${alone_out}")
endif()
if(EXISTS "${WORK_DIR}/strings.txt")
    message(FATAL_ERROR
        "__cap_strings wrote strings.txt with only --capture-values. If that is "
        "now intended, docs/SAMPLING.md says the opposite and must change too.")
endif()

file(REMOVE "${WORK_DIR}/strings.txt")
execute_process(
    COMMAND "${EXECUTABLE}" --executor --capture-values --capture-strings
            "${WORK_DIR}/sweep.luau"
    WORKING_DIRECTORY "${WORK_DIR}" OUTPUT_VARIABLE both_out TIMEOUT 60)
if(NOT EXISTS "${WORK_DIR}/strings.txt")
    message(FATAL_ERROR
        "__cap_strings wrote nothing even WITH --capture-strings, so the "
        "documented pairing no longer works:
${both_out}")
endif()

# --- --capture-input is visible too, from a SECOND flag ---------------------------
# __cap_input is installed by --capture-input rather than --capture-values, so it
# is a sixth client-impossible name and it was missing from the check above --
# a test that pinned five while a sixth crossed the same boundary.
file(WRITE "${WORK_DIR}/in.txt" [==[
content
]==])
file(WRITE "${WORK_DIR}/inprobe.luau"
[==[
print("INPUT " .. tostring(getfenv(0)["__cap_input"] ~= nil))
]==])
foreach(mode "--executor" "--roblox;server;.")
    execute_process(COMMAND "${EXECUTABLE}" ${mode} "${WORK_DIR}/inprobe.luau"
        WORKING_DIRECTORY "${WORK_DIR}" OUTPUT_VARIABLE no_flag TIMEOUT 60)
    if(NOT no_flag MATCHES "INPUT false")
        message(FATAL_ERROR
            "__cap_input exists without --capture-input under '${mode}':
${no_flag}")
    endif()
    execute_process(
        COMMAND "${EXECUTABLE}" ${mode} --capture-input "${WORK_DIR}/in.txt"
                "${WORK_DIR}/inprobe.luau"
        WORKING_DIRECTORY "${WORK_DIR}" OUTPUT_VARIABLE with_flag TIMEOUT 60)
    if(NOT with_flag MATCHES "INPUT true")
        message(FATAL_ERROR
            "--capture-input no longer installs __cap_input under '${mode}':
${with_flag}")
    endif()
endforeach()

message(STATUS
    "passive flags invisible; --capture-values adds 5 and --capture-input a 6th, "
    "in BOTH modes; __cap_strings needs --capture-strings, all documented")
