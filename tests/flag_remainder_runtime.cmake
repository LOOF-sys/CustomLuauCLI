# *** THE LAST OF THE 53 FLAGS. ***
#
# Completes the audit begun in custom-luau-flag-behaviour-runtime: 25 of the 53
# flags the parser accepts had never been passed by any test. TWO of those 25
# turned out to be broken outright, both inert unless another flag happened to
# be on the same command line -- --stop-on-chunk and --spoof-source. That hit
# rate is why the remainder got the same treatment instead of being assumed fine.
#
# These are the ones that needed more setup than a smoke run: a REPL driven from
# a pipe, and a chunk substitution keyed by the sha256 of the chunk it replaces.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE and WORK_DIR are required")
endif()

file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")

# --- --sandbox / --no-sandbox ----------------------------------------------------
# The Luau sandbox freezes the library tables. That is the observable difference;
# executor function AVAILABILITY is not affected either way, which is what makes
# this look untestable at first.
file(WRITE "${WORK_DIR}/sandbox.luau" [==[
print("WRITE_STRING " .. tostring(pcall(function() string.zzz = 1 end)))
]==])
foreach(case "default@" "sandbox@--sandbox" "nosandbox@--no-sandbox")
    string(REGEX REPLACE "^([a-z]+)@.*$" "\1" name "${case}")
    string(REGEX REPLACE "^[a-z]+@(.*)$" "\1" flag "${case}")
    set(extra "")
    if(NOT flag STREQUAL "")
        set(extra "${flag}")
    endif()
    execute_process(COMMAND "${EXECUTABLE}" ${extra} "${WORK_DIR}/sandbox.luau"
        OUTPUT_VARIABLE sb_out ERROR_VARIABLE sb_err TIMEOUT 60)
    set(sandbox_${name} "${sb_out}${sb_err}")
endforeach()

# Sandboxing is ON by default (CUSTOM_LUAU_DEFAULT_SANDBOX), so a write to a
# library table is refused; --sandbox agrees with the default.
if(NOT sandbox_default MATCHES "WRITE_STRING false")
    message(FATAL_ERROR "the default is no longer sandboxed:\n${sandbox_default}")
endif()
if(NOT sandbox_sandbox MATCHES "WRITE_STRING false")
    message(FATAL_ERROR "--sandbox no longer sandboxes:\n${sandbox_sandbox}")
endif()
# *** THE ONE THAT PROVES THE FLAGS DO ANYTHING. *** If --no-sandbox also
# refused the write, all three cases would agree and none of this would be
# measuring the flag.
if(NOT sandbox_nosandbox MATCHES "WRITE_STRING true")
    message(FATAL_ERROR
        "--no-sandbox did not lift the sandbox; a write to a library table is "
        "still refused, so the flag is doing nothing:\n${sandbox_nosandbox}")
endif()

# --- --interactive / -i ----------------------------------------------------------
# The REPL reads stdin, so it can be driven from a file. Both spellings, and the
# -e source must run BEFORE the REPL opens.
file(WRITE "${WORK_DIR}/repl_input.txt" [==[
print("FROM-REPL")
]==])
foreach(flag "-i" "--interactive")
    execute_process(
        COMMAND "${EXECUTABLE}" ${flag} -e "print(\"FROM-E\")"
        INPUT_FILE "${WORK_DIR}/repl_input.txt"
        OUTPUT_VARIABLE r_out ERROR_VARIABLE r_err RESULT_VARIABLE r_res TIMEOUT 60)
    set(r_all "${r_out}${r_err}")
    if(NOT r_res EQUAL 0)
        message(FATAL_ERROR "${flag} exited ${r_res}:\n${r_all}")
    endif()
    if(NOT r_all MATCHES "FROM-E")
        message(FATAL_ERROR "${flag}: the -e source did not run:\n${r_all}")
    endif()
    if(NOT r_all MATCHES "FROM-REPL")
        message(FATAL_ERROR "${flag}: the REPL did not evaluate its input:\n${r_all}")
    endif()
    string(FIND "${r_all}" "FROM-E" at_e)
    string(FIND "${r_all}" "FROM-REPL" at_repl)
    if(NOT at_e LESS at_repl)
        message(FATAL_ERROR
            "${flag}: the REPL ran BEFORE the -e source; --help documents it as "
            "entering the REPL AFTER executing source:\n${r_all}")
    endif()
endforeach()

# --- --capture-substitute --------------------------------------------------------
# A chunk is replaced by sha256. The hash is taken from chunks.json rather than
# hardcoded, because that IS the workflow: capture once to learn the hashes,
# then substitute.
file(WRITE "${WORK_DIR}/sub_main.luau" [==[
local f = loadstring("return 111")
print("RESULT " .. tostring(f()))
]==])
file(WRITE "${WORK_DIR}/sub_replacement.lua" [==[
return 999
]==])

execute_process(
    COMMAND "${EXECUTABLE}" --executor --capture-chunks "${WORK_DIR}/sub_main.luau"
    WORKING_DIRECTORY "${WORK_DIR}" OUTPUT_VARIABLE c_out ERROR_VARIABLE c_err TIMEOUT 60)
if(NOT c_out MATCHES "RESULT 111")
    message(FATAL_ERROR "the substitution baseline did not run:\n${c_out}${c_err}")
endif()
if(NOT EXISTS "${WORK_DIR}/chunks.json")
    message(FATAL_ERROR "--capture-chunks wrote no chunks.json")
endif()
file(READ "${WORK_DIR}/chunks.json" chunk_index)
# The payload is the 10-byte chunk; the main script is the other one. Keying on
# the size avoids depending on which order they were compiled in.
if(NOT chunk_index MATCHES "\"sha256\":\"([0-9a-f]+)\",\"bytes\":10")
    message(FATAL_ERROR
        "could not find the payload chunk's hash in chunks.json; the index "
        "format changed and the substitution workflow depends on it:\n${chunk_index}")
endif()
set(payload_hash "${CMAKE_MATCH_1}")

file(WRITE "${WORK_DIR}/sub_map.json" "{\"${payload_hash}\": \"sub_replacement.lua\"}\n")
execute_process(
    COMMAND "${EXECUTABLE}" --executor --capture-substitute "${WORK_DIR}/sub_map.json"
            --capture-chunks "${WORK_DIR}/sub_main.luau"
    WORKING_DIRECTORY "${WORK_DIR}" OUTPUT_VARIABLE s_out ERROR_VARIABLE s_err TIMEOUT 60)
if(NOT s_out MATCHES "RESULT 999")
    message(FATAL_ERROR
        "--capture-substitute did not replace the chunk matching its hash "
        "(expected 999, the replacement's value):\n${s_out}${s_err}")
endif()
file(READ "${WORK_DIR}/chunks.json" substituted_index)
if(NOT substituted_index MATCHES "\"substituted\":true")
    message(FATAL_ERROR
        "chunks.json did not record that a chunk was substituted, so a capture "
        "cannot tell which chunks were real:\n${substituted_index}")
endif()

# And it must work with NO other capture flag -- the failure mode that made
# --stop-on-chunk and --spoof-source inert.
execute_process(
    COMMAND "${EXECUTABLE}" --executor --capture-substitute "${WORK_DIR}/sub_map.json"
            "${WORK_DIR}/sub_main.luau"
    WORKING_DIRECTORY "${WORK_DIR}" OUTPUT_VARIABLE a_out ERROR_VARIABLE a_err TIMEOUT 60)
if(NOT a_out MATCHES "RESULT 999")
    message(FATAL_ERROR
        "--capture-substitute did nothing when passed ALONE:\n${a_out}${a_err}")
endif()

# --- modifiers -------------------------------------------------------------------
# --capture-watch, --capture-sample-frames and --capture-string-limit are
# documented as qualifying OTHER flags, so having no effect alone is correct.
# What must hold is that each is accepted and does not break the run -- a
# rejected or crashing modifier would be caught here rather than in a long
# capture session.
foreach(modifier "--capture-watch" "--capture-sample-frames@3" "--capture-string-limit@10")
    string(REPLACE "@" ";" parts "${modifier}")
    execute_process(COMMAND "${EXECUTABLE}" --executor ${parts} "${WORK_DIR}/sub_main.luau"
        WORKING_DIRECTORY "${WORK_DIR}"
        OUTPUT_VARIABLE m_out ERROR_VARIABLE m_err RESULT_VARIABLE m_res TIMEOUT 60)
    if(NOT m_res EQUAL 0 OR NOT "${m_out}${m_err}" MATCHES "RESULT")
        message(FATAL_ERROR "${modifier} broke an otherwise clean run (${m_res}):\n${m_out}${m_err}")
    endif()
endforeach()

message(STATUS "sandbox pair, interactive, substitute and the modifiers all behave")
