# *** HISTORY PAST THE MEMORY BUDGET GOES TO DISK, AND NOTHING IS LOST. ***
#
# tests/fixtures/symbolic_spill_guest.luau gives one vwrite a 90000-entry
# history. With options({ memory = 2 MB, spillsegment = 64 KB }) most of it is
# written to segment files while the loop runs and read back, a segment at a
# time, when the vwrite's C-sym walk reaches it. What that run emits must be
# exactly what a run keeping everything in memory emits; the history must have
# gone to disk (records, several segments, loads); live history must have
# stayed near the budget, and history read back within its read-in region
# (`readin`, 128 KB here); and the segment files must be gone after the run.
#
# The disk run also holds its C-symbolic output in 256 KB segments, 1 MB in
# memory: most of its 90000+ entries are stored to disk too, and read back
# when symbolized() hands them out -- the same entries, byte for byte.
#
# The setup declares the same context at a second VM level too. Every level
# keeps its own history -- in its own segments -- and history is native at
# every level, so L2 must C-symbolize exactly what L1 does, on disk or not.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED GUEST OR NOT DEFINED SETUP OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, GUEST, SETUP and WORK_DIR are required")
endif()
file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")
file(READ "${SETUP}" setup_text)

set(store "${WORK_DIR}/store")
string(REPLACE "SPILL_OPTIONS" "memory = 2097152, spillsegment = 65536, readin = 131072, outputmemory = 1048576, outputwritebuffer = 0, outputsegment = 262144, outputreadin = 262144, spilldir = \"${store}\"" disk_text "${setup_text}")
string(REPLACE "SPILL_OPTIONS" "spill = false, horizon = 0" memory_text "${setup_text}")
file(WRITE "${WORK_DIR}/setup_disk.luau" "${disk_text}")
file(WRITE "${WORK_DIR}/setup_memory.luau" "${memory_text}")

foreach(mode disk memory)
    execute_process(
        COMMAND "${EXECUTABLE}" --debugger "${WORK_DIR}/setup_${mode}.luau" --executor "${GUEST}"
        WORKING_DIRECTORY "${WORK_DIR}"
        RESULT_VARIABLE result
        OUTPUT_VARIABLE out_${mode}
        ERROR_VARIABLE err_${mode}
        TIMEOUT 300
    )
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "the ${mode} run failed (${result})\n${out_${mode}}\n${err_${mode}}")
    endif()
    string(REPLACE "\r\n" "\n" out_${mode} "${out_${mode}}")
    string(REGEX MATCHALL "E [^\n]*" entries_${mode} "${out_${mode}}")
    list(SORT entries_${mode})
    string(REGEX MATCHALL "F [^\n]*" level2_${mode} "${out_${mode}}")
    list(SORT level2_${mode})
    string(REGEX REPLACE "(^|;)F " "\\1E " level2_${mode} "${level2_${mode}}")
    if(NOT level2_${mode} STREQUAL entries_${mode})
        message(FATAL_ERROR "the ${mode} run: level 2, with the same context, C-symbolized something other than level 1")
    endif()
endforeach()

if(NOT out_disk MATCHES "\\[stats 2\\] symbolized=[0-9]+ spilled=([0-9]+) segments=([0-9]+)" OR CMAKE_MATCH_1 LESS 10000 OR CMAKE_MATCH_2 LESS 2)
    message(FATAL_ERROR "level 2's history did not go to disk:\n${out_disk}")
endif()
if(NOT out_disk MATCHES "\\[stats 1\\] symbolized=([0-9]+) spilled=([0-9]+) segments=([0-9]+) loads=([0-9]+) livebytes=([0-9]+) readin=([0-9]+) outputstored=([0-9]+) outputloads=([0-9]+)")
    message(FATAL_ERROR "no stats:\n${out_disk}")
endif()
set(spilled ${CMAKE_MATCH_2})
set(segments ${CMAKE_MATCH_3})
set(loads ${CMAKE_MATCH_4})
set(livebytes ${CMAKE_MATCH_5})
set(readin ${CMAKE_MATCH_6})
set(outputstored ${CMAKE_MATCH_7})
set(outputloads ${CMAKE_MATCH_8})
if(readin GREATER 131072)
    message(FATAL_ERROR "history read back is ${readin} bytes, past its 128 KB read-in region")
endif()
if(outputstored LESS 4 OR outputloads LESS 4)
    message(FATAL_ERROR "the C-symbolic output was not stored and read back: ${outputstored} segments stored, ${outputloads} read back")
endif()
if(spilled LESS 10000 OR segments LESS 2 OR loads LESS 1)
    message(FATAL_ERROR "the history did not go to disk and back: ${spilled} records, ${segments} segments, ${loads} loads")
endif()
if(livebytes GREATER 2097152)
    message(FATAL_ERROR "live history ${livebytes} bytes is past the 2 MB budget")
endif()
list(LENGTH entries_disk count_disk)
list(LENGTH entries_memory count_memory)
if(NOT count_disk EQUAL count_memory OR count_memory LESS 90000)
    message(FATAL_ERROR "the disk run emitted ${count_disk} entries, the memory run ${count_memory}")
endif()
if(NOT entries_disk STREQUAL entries_memory)
    message(FATAL_ERROR "the disk run emitted different entries than the memory run")
endif()
# The engine's own directory inside `spilldir` (custom-luau-history-<pid>) and
# its segments go with the process; `spilldir` itself is the caller's.
file(GLOB_RECURSE left "${store}/*")
file(GLOB left_dirs LIST_DIRECTORIES true "${store}/*")
if(left OR left_dirs)
    message(FATAL_ERROR "the history store was left behind: ${left} ${left_dirs}")
endif()
message(STATUS "symbolic spill: ${spilled} records in ${segments} segments, ${loads} loads, ${count_disk} entries identical to memory")
