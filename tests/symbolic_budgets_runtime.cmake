# *** HISTORY AND THE C-SYMBOLIC OUTPUT STAY WITHIN THEIR MEMORY BUDGETS. ***
# (owner, 2026-10-12: history 1.5 GB + 100 MB read-in, the output 1.5 GB +
# 100 MB read-in; neither "1.5 GB plus what it never gives back")
#
# History: tests/fixtures/symbolic_budgets_chain_guest.lua keeps one value's
# whole history live -- 1.2 M entries -- under a 16 MB budget. What history
# holds in memory (its live entries and its free slots) must stay within it.
# (Free slots were never given back, and each collection's trigger was set
# from a total that counted them: the same loop held 221 MB at 1 M
# instructions and 2.4 GB at 12 M.)
#
# The output: tests/fixtures/symbolic_budgets_threads_guest.lua has three
# coroutines take turns emitting entries, ~420,000 in all, interleaved. Under
# a 4 MB output budget, what the output holds in memory but its read-in region
# -- its segments and its index (where each entry is, its thread, the seq
# index) -- must stay within it; the index used to stay in memory whatever
# the budget (20 MB here, 1.2 GB at 33 M entries). Each thread's program must
# be byte for byte what a run keeping everything in memory makes -- the
# thread of each entry read back from the index's stored pages -- and the
# files must be gone after the run.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED WORK_DIR OR NOT DEFINED FIXTURES)
    message(FATAL_ERROR "EXECUTABLE, WORK_DIR and FIXTURES are required")
endif()
file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")

# ---- history
set(dir "${WORK_DIR}/history")
file(MAKE_DIRECTORY "${dir}/spill")
file(READ "${FIXTURES}/symbolic_budgets_chain_setup.luau" text)
string(REPLACE "SPILLDIR" "spill" text "${text}")
file(WRITE "${dir}/setup.luau" "${text}")
execute_process(
    COMMAND "${EXECUTABLE}" --debugger "${dir}/setup.luau" --executor "${FIXTURES}/symbolic_budgets_chain_guest.lua"
    WORKING_DIRECTORY "${dir}"
    RESULT_VARIABLE result
    OUTPUT_VARIABLE out
    ERROR_VARIABLE err
    TIMEOUT 120
)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "history: the run failed (${result}):\n${out}\n${err}")
endif()
string(REGEX MATCH "\\[history\\] peak=([0-9]+) spilled=([0-9]+) instructions=([0-9]+)" report "${out}")
if(report STREQUAL "")
    message(FATAL_ERROR "history: no report:\n${out}\n${err}")
endif()
set(peak ${CMAKE_MATCH_1})
set(spilled ${CMAKE_MATCH_2})
if(spilled LESS 1000000)
    message(FATAL_ERROR "history: only ${spilled} entries went to disk; the live history was not past the budget")
endif()
if(peak GREATER 16777216)
    message(FATAL_ERROR "history held ${peak} bytes in memory under a 16 MB budget")
endif()
file(GLOB_RECURSE left "${dir}/spill/*")
if(left)
    message(FATAL_ERROR "history: the segments outlived the process:\n${left}")
endif()
message(STATUS "history: ${report}")

# ---- the output
file(READ "${FIXTURES}/symbolic_budgets_threads_setup.luau" setup_text)
foreach(mode memory disk)
    if(mode STREQUAL "memory")
        set(options "{ spilldir = \"spill\" }")
    else()
        set(options "{ spilldir = \"spill\", memory = 8388608, spillsegment = 262144, readin = 1048576, outputmemory = 4194304, outputwritebuffer = 262144, outputsegment = 262144, outputreadin = 2097152 }")
    endif()
    string(REPLACE "OPTIONS" "${options}" text "${setup_text}")
    set(dir "${WORK_DIR}/${mode}")
    file(MAKE_DIRECTORY "${dir}/spill")
    file(WRITE "${dir}/setup.luau" "${text}")
    execute_process(
        COMMAND "${EXECUTABLE}" --debugger "${dir}/setup.luau" --executor "${FIXTURES}/symbolic_budgets_threads_guest.lua"
        WORKING_DIRECTORY "${dir}"
        RESULT_VARIABLE result
        OUTPUT_VARIABLE out
        ERROR_VARIABLE err
        TIMEOUT 300
    )
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "${mode}: the run failed (${result}):\n${out}\n${err}")
    endif()
    string(REGEX MATCH "\\[output\\] threads=([0-9]+) entries=([0-9]+) peakheld=([0-9]+) peakindex=([0-9]+) stored=([0-9]+) storedbytes=([0-9]+)" report "${out}")
    if(report STREQUAL "")
        message(FATAL_ERROR "${mode}: no report:\n${out}\n${err}")
    endif()
    set(threads_${mode} ${CMAKE_MATCH_1})
    set(entries_${mode} ${CMAKE_MATCH_2})
    set(held_${mode} ${CMAKE_MATCH_3})
    set(index_${mode} ${CMAKE_MATCH_4})
    set(stored_${mode} ${CMAKE_MATCH_5})
    foreach(i 1 2 3 4)
        if(NOT EXISTS "${dir}/workspace/t${i}.lua")
            message(FATAL_ERROR "${mode}: no program for thread ${i}:\n${out}")
        endif()
        file(READ "${dir}/workspace/t${i}.lua" source_${mode}_${i})
    endforeach()
    file(GLOB_RECURSE left "${dir}/spill/*")
    if(left)
        message(FATAL_ERROR "${mode}: the stored files outlived the process:\n${left}")
    endif()
    message(STATUS "${mode}: ${report}")
endforeach()

if(entries_memory LESS 400000)
    message(FATAL_ERROR "the guest made only ${entries_memory} entries: too few to store the index's pages")
endif()
if(NOT entries_disk EQUAL entries_memory OR NOT threads_memory EQUAL 4 OR NOT threads_disk EQUAL 4)
    message(FATAL_ERROR "the runs made ${entries_memory} and ${entries_disk} entries in ${threads_memory} and ${threads_disk} threads (4 expected)")
endif()
if(NOT stored_memory EQUAL 0)
    message(FATAL_ERROR "with the defaults the output went to disk (${stored_memory} segments)")
endif()
if(index_memory LESS 8388608)
    message(FATAL_ERROR "with everything in memory the index was ${index_memory} bytes: too small for its pages to have had to go")
endif()
# the budget and its write buffer (outputwritebuffer, 256 KB here): what is past
# the budget gathers there before it is written
if(held_disk GREATER 4456448)
    message(FATAL_ERROR "the output held ${held_disk} bytes in memory (its index ${index_disk}) under a 4 MB budget and a 256 KB write buffer")
endif()
foreach(i 1 2 3)
    math(EXPR other "${i} % 3 + 1")
    string(FIND "${source_memory_${i}}" "OUT = ${i}000004" own)
    string(FIND "${source_memory_${i}}" "OUT = ${other}0000" foreign)
    if(own EQUAL -1 OR NOT foreign EQUAL -1)
        message(FATAL_ERROR "thread ${i}'s program is not its own writes:\n${source_memory_${i}}")
    endif()
endforeach()
foreach(i 1 2 3 4)
    if(NOT source_disk_${i} STREQUAL source_memory_${i})
        file(WRITE "${WORK_DIR}/memory.t${i}.lua" "${source_memory_${i}}")
        file(WRITE "${WORK_DIR}/disk.t${i}.lua" "${source_disk_${i}}")
        message(FATAL_ERROR "thread ${i}'s program differs with the output and its index on disk: see ${WORK_DIR}/memory.t${i}.lua and disk.t${i}.lua")
    endif()
endforeach()
