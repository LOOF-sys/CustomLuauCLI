# *** symbolic.jcc(1, count, nested_max): JUMPS ON EXPLORED PATHS ARE EXPLORED. ***
#
# tests/fixtures/symbolic_jccnest_guest.lua has branches that are only reached
# down branches the run does not take, three levels deep. The run's own jumps
# are always explored; nested_max counts the levels of jumps met ON explored
# paths that are explored in turn, and past it a path takes its jumps as they
# fall. So nested_max 0 sees one level, 1 sees two, and 2 the whole virtual
# program -- and the program runs exactly as it does without the engine every
# time.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED GUEST OR NOT DEFINED SETUP OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, GUEST, SETUP and WORK_DIR are required")
endif()
file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")
file(READ "${SETUP}" setup_text)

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

# nested_max -> lines the listing must have, and lines it must not
set(present_0 "the run went where R1 < R2 (the other side was not explored)" "local R5 = R2 + R2")
set(absent_0 "R1 + R1" "R2 + R1" "level=2")
set(present_1 "local R4 = R1 + R1" "local R6 = R2 + R1" "local R8 = R6 + R1" "level=2 parent=1")
set(absent_1 "R6 + R6" "level=3")
set(present_2 "local R7 = R6 + R6" "local R8 = R6 + R1" "level=3 parent=3")
set(absent_2 "the other side was not explored")

foreach(nested 0 1 2)
    string(REPLACE "NESTED_MAX" "${nested}" text "${setup_text}")
    string(REPLACE "SHARED" "nil" text "${text}")
    file(WRITE "${WORK_DIR}/setup_${nested}.luau" "${text}")
    file(REMOVE "${WORK_DIR}/workspace/decompiled.lua")
    run(traced --debugger "${WORK_DIR}/setup_${nested}.luau" --executor "${GUEST}")
    string(REGEX REPLACE "\\[explored\\][^\n]*\n" "" without "${traced}")
    string(FIND "${without}" "[sym] listing begin" at)
    string(SUBSTRING "${without}" 0 ${at} guest_output)
    if(NOT guest_output STREQUAL plain)
        message(FATAL_ERROR "nested_max ${nested} changed what the program did:\n${plain}\n---\n${guest_output}")
    endif()
    foreach(expected IN LISTS present_${nested})
        string(FIND "${traced}" "${expected}" found)
        if(found EQUAL -1)
            message(FATAL_ERROR "nested_max ${nested}: missing '${expected}':\n${traced}")
        endif()
    endforeach()
    foreach(unexpected IN LISTS absent_${nested})
        string(FIND "${traced}" "${unexpected}" found)
        if(NOT found EQUAL -1)
            message(FATAL_ERROR "nested_max ${nested}: has '${unexpected}', past the limit:\n${traced}")
        endif()
    endforeach()
    run(parsed --decompile "${WORK_DIR}/workspace/decompiled.lua")
endforeach()
# shared = true on the register file: the same program, its registers indexed
string(REPLACE "NESTED_MAX" "2" text "${setup_text}")
string(REPLACE "SHARED" "true" text "${text}")
file(WRITE "${WORK_DIR}/setup_shared.luau" "${text}")
run(shared --debugger "${WORK_DIR}/setup_shared.luau" --executor "${GUEST}")
foreach(expected "R[3] = R[1] + R[2]" "R[7] = R[6] + R[6]" "-- returns R[3]")
    string(FIND "${shared}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR "shared = true: missing '${expected}':\n${shared}")
    endif()
endforeach()
if(shared MATCHES "local R[0-9]")
    message(FATAL_ERROR "shared = true: a register is still a local:\n${shared}")
endif()
run(parsed --decompile "${WORK_DIR}/workspace/decompiled.lua")
message(STATUS "symbolic jccnest: nested_max 0, 1 and 2 each explore exactly as deep as they may; shared = true indexes")
