# *** EACH THREAD HAS ITS OWN C-SYMBOLIC OUTPUT TABLE. *** (owner, 2026-10-12)
#
# tests/fixtures/symbolic_threadout_guest.lua runs one toy VM three times: on
# two coroutines resumed in turn, so their virtual instructions alternate one
# by one, and then on the main thread. In one log the two coroutines' programs
# were interleaved instruction by instruction. symbolic.decompile(1) returns a
# program per thread, numbered in the order the threads first C-symbolized
# something -- {alpha's, beta's, the main thread's} -- each whole and in its own
# order, with nothing of the others; every entry of symbolized(1) carries that
# number as `thread`.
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

run(plain --executor "${GUEST}")
run(traced --debugger "${SETUP}" --executor "${GUEST}")
string(FIND "${traced}" "[sym] threads" at)
if(at EQUAL -1)
    message(FATAL_ERROR "no listing:\n${traced}")
endif()
string(SUBSTRING "${traced}" 0 ${at} guest_output)
if(NOT guest_output STREQUAL plain)
    message(FATAL_ERROR "the engine changed what the program did:\n${plain}\n---\n${guest_output}")
endif()
string(FIND "${traced}" "[sym] threads 3 3\n" found)
if(found EQUAL -1)
    message(FATAL_ERROR "not three programs, one per thread:\n${traced}")
endif()

set(names alpha beta gamma)
foreach(thread 1 2 3)
    math(EXPR index "${thread} - 1")
    list(GET names ${index} name)
    string(FIND "${traced}" "[sym] thread ${thread} begin" from)
    string(FIND "${traced}" "[sym] thread ${thread} end" to)
    math(EXPR length "${to} - ${from}")
    string(SUBSTRING "${traced}" ${from} ${length} listing)
    # its own program, whole and in order
    set(own "local R1 = \"${name}\"\nlocal R2 = \"!\"\nlocal R3 = R1 .. R2\nlocal R4 = R3 .. R3\n")
    string(FIND "${listing}" "${own}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR "thread ${thread} is not ${name}'s program, whole and in order:\n${listing}")
    endif()
    string(FIND "${listing}" "-- symbolic.decompile(): thread ${thread}: " found)
    if(found EQUAL -1)
        message(FATAL_ERROR "thread ${thread}'s header does not name it:\n${listing}")
    endif()
    # and nothing of the others
    foreach(other ${names})
        if(NOT other STREQUAL name)
            string(FIND "${listing}" "\"${other}\"" found)
            if(NOT found EQUAL -1)
                message(FATAL_ERROR "thread ${thread} (${name}) has ${other}'s work in it:\n${listing}")
            endif()
        endif()
    endforeach()
    # symbolized(1) tags the same entries with the same number
    string(REGEX MATCH "\\[sym\\] thread ${thread} entries=([0-9]+)" tagged "${traced}")
    if(NOT tagged OR CMAKE_MATCH_1 EQUAL 0)
        message(FATAL_ERROR "no entry of symbolized(1) says thread ${thread}:\n${traced}")
    endif()
    string(FIND "${listing}" ": ${CMAKE_MATCH_1} entries," found)
    if(found EQUAL -1)
        message(FATAL_ERROR "thread ${thread}: symbolized(1) tags ${CMAKE_MATCH_1} entries, the program says otherwise:\n${listing}")
    endif()
endforeach()
# the main thread's own statement is in its program only
string(FIND "${traced}" "[sym] thread 3 begin" from)
string(SUBSTRING "${traced}" ${from} -1 third)
string(FIND "${third}" "print(" found)
if(found EQUAL -1)
    message(FATAL_ERROR "the main thread's print is not in its program:\n${third}")
endif()
message(STATUS "symbolic threadout: one program per thread, each whole, in order and alone; symbolized() tags the same")
