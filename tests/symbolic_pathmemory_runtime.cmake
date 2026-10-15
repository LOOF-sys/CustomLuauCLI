# *** AN EXPLORED PATH STORES ITS HISTORY TO DISK, AND STOPS ONLY ON THE LUA
# HEAP. *** (owner, 2026-10-13 O3; 2026-10-14: "accesses can wait for it to be
# read back to ram")
#
# tests/fixtures/symbolic_pathmemory_guest.lua has a key check the run fails;
# the setup explores the other side whole (50,000,000 instructions allowed)
# under options({ pathmemory = 256 MB }), four times:
#   - 300,000 steps making only garbage: the path frees it and returns;
#   - 300,000 steps keeping every table it makes: the history it keeps live
#     goes to disk past options.memory, as the run's does -- the path returns
#     (it used to end "memory": history counted against pathmemory);
#   - 300,000 steps keeping 10 KB strings: the Lua heap, which a path cannot
#     free, is what pathmemory measures -- the path ends "memory";
#   - 40,000 steps whose sum the path's write of R[2] walks back whole: the
#     walk reads back what went to disk where it meets it.
# Run twice: with 8 MB of history in memory (stored to disk and read back)
# and with 4 GB (nothing stored). Both end the paths alike, and C-symbolize
# the same entries in the same order (only a builtin's address differs from
# process to process). What the run prints is untouched either way.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED GUEST OR NOT DEFINED SETUP OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, GUEST, SETUP and WORK_DIR are required")
endif()
file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")
file(READ "${SETUP}" setup_text)

function(pathmemory_run name memory stored)
    file(MAKE_DIRECTORY "${WORK_DIR}/${name}")
    string(REPLACE "HISTORY_MEMORY" "${memory}" text "${setup_text}")
    file(WRITE "${WORK_DIR}/${name}/setup.luau" "${text}")
    execute_process(
        COMMAND "${EXECUTABLE}" --debugger "${WORK_DIR}/${name}/setup.luau" --executor "${GUEST}"
        WORKING_DIRECTORY "${WORK_DIR}/${name}"
        RESULT_VARIABLE result
        OUTPUT_VARIABLE stdout
        ERROR_VARIABLE stderr
        TIMEOUT 300
    )
    string(REPLACE "\r\n" "\n" stdout "${stdout}")
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "${name}: the run failed (${result}):\n${stdout}\n${stderr}")
    endif()
    string(REGEX REPLACE "\\[entries\\]\t[0-9]+\n" "" without "${stdout}")
    set(expected "garbage\t0
tables\t0
strings\t0
chain\t0
[path]\treturn
[path]\treturn
[path]\tmemory
[path]\treturn
[pathmemory]\t268435456
[stored]\t${stored}\t[read back]\t${stored}
")
    if(NOT without STREQUAL expected)
        message(FATAL_ERROR "${name}:\n--- expected\n${expected}--- got\n${stdout}\n${stderr}")
    endif()
    file(READ "${WORK_DIR}/${name}/workspace/symbolized.txt" symbolized)
    string(REGEX REPLACE "@[0-9A-F]+" "@ADDR" symbolized "${symbolized}")
    set(symbolized_${name} "${symbolized}" PARENT_SCOPE)
endfunction()

pathmemory_run(stored "8 * 1048576" true)
pathmemory_run(memory "4096 * 1048576" false)
if(NOT symbolized_stored STREQUAL symbolized_memory)
    file(WRITE "${WORK_DIR}/stored.txt" "${symbolized_stored}")
    file(WRITE "${WORK_DIR}/memory.txt" "${symbolized_memory}")
    message(FATAL_ERROR "history read back from disk must C-symbolize the same entries in the same order: see ${WORK_DIR}/stored.txt and memory.txt")
endif()
string(LENGTH "${symbolized_stored}" length)
if(length LESS 1000000)
    message(FATAL_ERROR "the chain's walk C-symbolized too little to test anything (${length} characters)")
endif()
message(STATUS "symbolic path memory: a path stores its history to disk and reads it back in order; only the Lua heap ends it")
