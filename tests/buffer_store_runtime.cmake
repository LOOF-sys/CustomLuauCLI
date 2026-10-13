# *** GUEST BUFFERS: IN MEMORY UP TO A BUDGET, THE REST IN A FILE. *** (owner,
# 2026-10-11: 1 GB in memory, 50 MB read in.)
#
# tests/fixtures/buffer_store_guest.luau makes 8 buffers of 3 MB, lets half go
# (and 20 throwaway ones, so the collector frees them), makes new ones in the
# file space they left, copies between buffers and
# through a string, waits for the read-in region to let pages go, and reads
# every one back. With --buffer-memory 4 --buffer-write 1 --buffer-readin 1 most of them are
# views of the file: the program must print exactly what it prints with every
# buffer in memory, and the file must be gone after the run.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED GUEST OR NOT DEFINED SETUP OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, GUEST, SETUP and WORK_DIR are required")
endif()
file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")

function(run out_var)
    execute_process(
        COMMAND "${EXECUTABLE}" ${ARGN}
        WORKING_DIRECTORY "${WORK_DIR}"
        RESULT_VARIABLE result
        OUTPUT_VARIABLE stdout
        ERROR_VARIABLE stderr
        TIMEOUT 120
    )
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "run (${ARGN}) failed (${result})\n${stdout}\n${stderr}")
    endif()
    string(REPLACE "\r\n" "\n" stdout "${stdout}")
    set(${out_var} "${stdout}" PARENT_SCOPE)
endfunction()

run(memory --debugger "${SETUP}" --executor "${GUEST}")
run(disk --buffer-memory 4 --buffer-write 1 --buffer-readin 1 --debugger "${SETUP}" --executor "${GUEST}")

foreach(mode memory disk)
    string(FIND "${${mode}}" "[buffers]" at)
    if(at EQUAL -1)
        message(FATAL_ERROR "${mode}: no report:\n${${mode}}")
    endif()
    string(SUBSTRING "${${mode}}" 0 ${at} program_${mode})
    if(NOT "${${mode}}" MATCHES "\\[buffers\\] memory=([0-9]+) disk=([0-9]+) views=([0-9]+) stored=([0-9]+) trims=([0-9]+)")
        message(FATAL_ERROR "${mode}: unreadable report:\n${${mode}}")
    endif()
    set(disk_${mode} ${CMAKE_MATCH_2})
    set(views_${mode} ${CMAKE_MATCH_3})
    set(stored_${mode} ${CMAKE_MATCH_4})
    set(trims_${mode} ${CMAKE_MATCH_5})
    message(STATUS "${mode}: memory=${CMAKE_MATCH_1} disk=${CMAKE_MATCH_2} views=${CMAKE_MATCH_3} stored=${CMAKE_MATCH_4} trims=${CMAKE_MATCH_5}")
endforeach()

if(NOT program_memory MATCHES "first\t1\t" OR NOT program_memory MATCHES "second\t8\t" OR NOT program_memory MATCHES "string\t[0-9]+\ttrue")
    message(FATAL_ERROR "the guest did not run through:\n${program_memory}")
endif()
if(NOT program_disk STREQUAL program_memory)
    message(FATAL_ERROR "with the buffers in a file the program printed something else:\n${program_memory}\n---\n${program_disk}")
endif()
if(NOT stored_memory EQUAL 0)
    message(FATAL_ERROR "with the default budget ${stored_memory} buffers went to the file")
endif()
# 8 + 20 + 4 + the string's copy: past 4 MB in memory all but one go to the file
if(stored_disk LESS 30 OR views_disk LESS 5)
    message(FATAL_ERROR "with a 4 MB budget only ${stored_disk} buffers went to the file (${views_disk} there at the end)")
endif()
if(trims_disk LESS 1)
    message(FATAL_ERROR "the read-in region never let the file's pages go")
endif()
file(GLOB left "$ENV{TEMP}/custom-luau-buffers-*.bin")
foreach(path IN LISTS left)
    # (another run may be going on: only a file nobody holds open is left over)
    file(REMOVE "${path}")
    if(EXISTS "${path}")
        continue()
    endif()
    message(FATAL_ERROR "a buffer file outlived its process: ${path}")
endforeach()
