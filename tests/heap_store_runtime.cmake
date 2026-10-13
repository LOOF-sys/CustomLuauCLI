# *** THE LUAU HEAP: IN MEMORY UP TO A BUDGET, THE REST IN A FILE. *** (owner,
# 2026-10-12; D8)
#
# tests/fixtures/heap_store_guest.luau builds tables, strings and closures well
# past 8 MB, frees two thirds, grows the rest and reads everything back. With
# the default budget (1.4 GB) none of it goes to the file. With --heap-memory 8
# --heap-write 1 --heap-readin 1 most of it is placed in views of the file,
# whose pages the trimmer lets go: the program must print exactly what it
# prints with the heap in memory, and the file must go with the process.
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
    string(REPLACE "\r\n" "\n" stdout "${stdout}")
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "${out_var}: the run failed (${result}):\n${stdout}\n${stderr}")
    endif()
    set(${out_var} "${stdout}" PARENT_SCOPE)
endfunction()

run(memory --debugger "${SETUP}" --executor "${GUEST}")
run(disk --heap-memory 8 --heap-write 1 --heap-readin 1 --debugger "${SETUP}" --executor "${GUEST}")

foreach(mode memory disk)
    string(FIND "${${mode}}" "[heap]" at)
    if(at EQUAL -1)
        message(FATAL_ERROR "${mode}: no report:\n${${mode}}")
    endif()
    string(SUBSTRING "${${mode}}" 0 ${at} program_${mode})
    if(NOT "${${mode}}" MATCHES "\\[heap\\] memory=([0-9]+) disk=([0-9]+) views=([0-9]+) stored=([0-9]+) trims=([0-9]+)")
        message(FATAL_ERROR "${mode}: unreadable report:\n${${mode}}")
    endif()
    set(memory_${mode} ${CMAKE_MATCH_1})
    set(views_${mode} ${CMAKE_MATCH_3})
    set(stored_${mode} ${CMAKE_MATCH_4})
    set(trims_${mode} ${CMAKE_MATCH_5})
    message(STATUS "${mode}: memory=${CMAKE_MATCH_1} disk=${CMAKE_MATCH_2} views=${CMAKE_MATCH_3} stored=${CMAKE_MATCH_4} trims=${CMAKE_MATCH_5}")
endforeach()

if(NOT program_memory MATCHES "first\t[0-9]+\nsecond\t[0-9]+\nclosures\t1400070000\nbig\t400000\t1.5\n")
    message(FATAL_ERROR "the guest did not run through:\n${program_memory}")
endif()
if(NOT program_disk STREQUAL program_memory)
    message(FATAL_ERROR "with the heap in a file the program printed something else:\n${program_memory}\n---\n${program_disk}")
endif()
if(NOT stored_memory EQUAL 0)
    message(FATAL_ERROR "with the default budget ${stored_memory} allocations went to the file")
endif()
if(stored_disk LESS 1000 OR views_disk LESS 1)
    message(FATAL_ERROR "with an 8 MB budget only ${stored_disk} allocations went to the file (${views_disk} views)")
endif()
# (the budget counts what is in memory; Luau's own pages fill it to the edge)
if(memory_disk GREATER 9437184)
    message(FATAL_ERROR "with an 8 MB budget ${memory_disk} bytes stayed in memory")
endif()
if(trims_disk LESS 1)
    message(FATAL_ERROR "the read-in region never let the file's pages go")
endif()
file(GLOB left "$ENV{TEMP}/custom-luau-heap-*.bin")
foreach(path IN LISTS left)
    # (another run may be going on: only a file nobody holds open is left over)
    file(REMOVE "${path}")
    if(EXISTS "${path}")
        continue()
    endif()
    message(FATAL_ERROR "a heap file outlived its process: ${path}")
endforeach()
message(STATUS "heap store: past the budget the Luau heap goes to a file, the program unchanged")
