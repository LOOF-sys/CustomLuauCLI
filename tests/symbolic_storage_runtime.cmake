# *** THE C-SYMBOLIC OUTPUT AND THE HISTORY ARE STORED TO DISK AND READ BACK
# THE SAME. *** (owner, 2026-10-11)
#
# The output is held in segments (outputsegment, 50 MB); past outputmemory
# (1 GB, as history) in memory the oldest is written to disk, and a stored entry is read
# back with its whole segment into a read-in region (outputreadin, 50 MB).
# An entry is stored as its instruction's bytes and its symbol information;
# its text is made from them when it is read. (History's own budget and
# read-in region: tests/symbolic_spill_runtime.cmake.)
#
# tests/fixtures/symbolic_repeat_guest.lua is run twice: with the defaults,
# where nothing reaches disk, and with segments and regions of a few KB, where
# nearly every entry is stored and read back again and again. symbolized(), csymlist() of the oldest entries, the listing and
# the assembly must be byte for byte the same, and the spill directory empty
# once the process is gone.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED GUEST OR NOT DEFINED SETUP OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, GUEST, SETUP and WORK_DIR are required")
endif()
file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")
file(READ "${SETUP}" setup_text)

execute_process(
    COMMAND "${EXECUTABLE}" --executor "${GUEST}"
    WORKING_DIRECTORY "${WORK_DIR}"
    RESULT_VARIABLE result
    OUTPUT_VARIABLE plain
    ERROR_VARIABLE err
    TIMEOUT 60
)
string(REPLACE "\r\n" "\n" plain "${plain}")
if(NOT result EQUAL 0)
    message(FATAL_ERROR "the plain run failed (${result}):\n${plain}\n${err}")
endif()

foreach(mode memory disk)
    if(mode STREQUAL "memory")
        set(sizes "{ spilldir = \"spill\" }")
    else()
        set(sizes "{ spilldir = \"spill\", outputmemory = 8192, outputwritebuffer = 0, outputsegment = 4096, outputreadin = 4096 }")
    endif()
    string(REPLACE "SIZES" "${sizes}" text "${setup_text}")
    set(dir "${WORK_DIR}/${mode}")
    file(MAKE_DIRECTORY "${dir}/spill")
    file(WRITE "${dir}/setup.luau" "${text}")
    execute_process(
        COMMAND "${EXECUTABLE}" --debugger "${dir}/setup.luau" --executor "${GUEST}"
        WORKING_DIRECTORY "${dir}"
        RESULT_VARIABLE result
        OUTPUT_VARIABLE out
        ERROR_VARIABLE err
        TIMEOUT 120
    )
    string(REPLACE "\r\n" "\n" out "${out}")
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "${mode}: the run failed (${result}):\n${out}\n${err}")
    endif()
    string(FIND "${out}" "[storage]" at)
    if(at EQUAL -1)
        message(FATAL_ERROR "${mode}: no report:\n${out}\n${err}")
    endif()
    string(SUBSTRING "${out}" 0 ${at} guest_output)
    if(NOT guest_output STREQUAL plain)
        message(FATAL_ERROR "${mode}: the engine changed what the program did:\n${plain}\n---\n${guest_output}")
    endif()
    string(REGEX MATCH "\\[storage\\] entries=([0-9]+) segments=([0-9]+) stored=([0-9]+) loads=([0-9]+) spilled=([0-9]+) segmentloads=([0-9]+)" report "${out}")
    if(report STREQUAL "")
        message(FATAL_ERROR "${mode}: unreadable report:\n${out}")
    endif()
    set(entries_${mode} ${CMAKE_MATCH_1})
    set(segments_${mode} ${CMAKE_MATCH_2})
    set(stored_${mode} ${CMAKE_MATCH_3})
    set(loads_${mode} ${CMAKE_MATCH_4})
    set(spilled_${mode} ${CMAKE_MATCH_5})
    set(segmentloads_${mode} ${CMAKE_MATCH_6})
    # (an address is the process's own: the two runs differ there)
    foreach(file symbolized.txt csymlist.txt decompiled.lua assembly.txt)
        file(READ "${dir}/workspace/${file}" content)
        string(REGEX REPLACE "[0-9A-Fa-f][0-9A-Fa-f][0-9A-Fa-f][0-9A-Fa-f][0-9A-Fa-f][0-9A-Fa-f][0-9A-Fa-f][0-9A-Fa-f][0-9A-Fa-f][0-9A-Fa-f][0-9A-Fa-f][0-9A-Fa-f]+" "<address>" content "${content}")
        set(content_${mode}_${file} "${content}")
    endforeach()
    # the files go with the process
    file(GLOB_RECURSE left "${dir}/spill/*")
    if(left)
        message(FATAL_ERROR "${mode}: the stored segments outlived the process:\n${left}")
    endif()
    message(STATUS "${mode}: ${report}")
endforeach()

if(entries_memory LESS 500)
    message(FATAL_ERROR "the guest made only ${entries_memory} entries: too few to fill segments")
endif()
if(NOT stored_memory EQUAL 0 OR NOT spilled_memory EQUAL 0)
    message(FATAL_ERROR "with the defaults something of this small run reached disk: ${stored_memory} segments, ${spilled_memory} history records")
endif()
if(stored_disk LESS 4 OR loads_disk LESS 4)
    message(FATAL_ERROR "with segments of 4 KB the output was not stored and read back: ${segments_disk} segments, ${stored_disk} stored, ${loads_disk} read back")
endif()
if(NOT entries_disk EQUAL entries_memory)
    message(FATAL_ERROR "the runs made ${entries_memory} and ${entries_disk} entries")
endif()
foreach(file symbolized.txt csymlist.txt decompiled.lua assembly.txt)
    if(NOT content_disk_${file} STREQUAL content_memory_${file})
        file(WRITE "${WORK_DIR}/memory.${file}" "${content_memory_${file}}")
        file(WRITE "${WORK_DIR}/disk.${file}" "${content_disk_${file}}")
        message(FATAL_ERROR "${file} differs once stored to disk and read back: see ${WORK_DIR}/memory.${file} and disk.${file}")
    endif()
endforeach()
string(LENGTH "${content_memory_symbolized.txt}" length)
if(length LESS 10000)
    message(FATAL_ERROR "symbolized.txt is too short to have read anything back:\n${content_memory_symbolized.txt}")
endif()
