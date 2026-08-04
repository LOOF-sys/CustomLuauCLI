if(NOT DEFINED EXECUTABLE OR NOT DEFINED SOURCE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, SOURCE, and WORK_DIR are required")
endif()

file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")

execute_process(
    COMMAND "${EXECUTABLE}" --symbolize [true,true,false] -O0 -g2 "${SOURCE}"
    WORKING_DIRECTORY "${WORK_DIR}"
    RESULT_VARIABLE result
    OUTPUT_VARIABLE stdout
    ERROR_VARIABLE stderr
)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "pure symbolizer failed (${result})\nstdout:\n${stdout}\nstderr:\n${stderr}")
endif()

set(trace "${WORK_DIR}/symbolization-pure.bin")
set(disassembly "${WORK_DIR}/symbolization-pure.luauasm")
set(decompiled "${WORK_DIR}/decompiled.lua")
foreach(path IN ITEMS "${trace}" "${disassembly}" "${decompiled}")
    if(NOT EXISTS "${path}")
        message(FATAL_ERROR "expected pure-symbolizer artifact is missing: ${path}")
    endif()
endforeach()

file(READ "${trace}" magic OFFSET 0 LIMIT 8 HEX)
string(TOUPPER "${magic}" magic)
if(NOT magic STREQUAL "434C505552453100")
    message(FATAL_ERROR "unexpected pure trace magic: ${magic}")
endif()

file(READ "${disassembly}" assembly)
string(REGEX MATCHALL "\tMUL " multiply_records "${assembly}")
list(LENGTH multiply_records multiply_count)
if(multiply_count LESS 6)
    message(FATAL_ERROR "pure disassembly did not retain repeated function/coroutine executions")
endif()
foreach(fragment IN ITEMS "function-enter" "function-definition" "local-definition" "numeric-for" "loop-backedge")
    string(FIND "${assembly}" "${fragment}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR "pure disassembly is missing structural marker: ${fragment}")
    endif()
endforeach()

file(READ "${decompiled}" source)
foreach(fragment IN ITEMS "function(value)" "for " "while " "pure-trace-total")
    string(FIND "${source}" "${fragment}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR "pure full decompilation is missing: ${fragment}")
    endif()
endforeach()
foreach(fragment IN ITEMS "__frames" "__pc" "MULTRET call width")
    string(FIND "${source}" "${fragment}" found)
    if(NOT found EQUAL -1)
        message(FATAL_ERROR "prototype reconstruction contains synthetic output: ${fragment}")
    endif()
endforeach()
string(FIND "${source}" "assert(coroutine.resume(worker))" nested_call)
if(nested_call EQUAL -1)
    message(FATAL_ERROR "nested MULTRET call was not reconstructed directly")
endif()

execute_process(
    COMMAND "${EXECUTABLE}" "${decompiled}"
    WORKING_DIRECTORY "${WORK_DIR}"
    RESULT_VARIABLE replay_result
    OUTPUT_VARIABLE replay_stdout
    ERROR_VARIABLE replay_stderr
)
if(NOT replay_result EQUAL 0)
    message(FATAL_ERROR "decompiled pure output did not replay (${replay_result})\nstdout:\n${replay_stdout}\nstderr:\n${replay_stderr}")
endif()

# False output switches leave only the mandatory compact trace and remove
# stale text artifacts from the preceding invocation.
execute_process(
    COMMAND "${EXECUTABLE}" --symbolize [false,false,false] -O0 "${SOURCE}"
    WORKING_DIRECTORY "${WORK_DIR}"
    RESULT_VARIABLE binary_only_result
    OUTPUT_VARIABLE binary_only_stdout
    ERROR_VARIABLE binary_only_stderr
)
if(NOT binary_only_result EQUAL 0)
    message(FATAL_ERROR "binary-only pure symbolizer failed (${binary_only_result})\n${binary_only_stderr}")
endif()
if(NOT EXISTS "${trace}")
    message(FATAL_ERROR "binary-only pure symbolizer did not retain its compact trace")
endif()
if(EXISTS "${disassembly}" OR EXISTS "${decompiled}")
    message(FATAL_ERROR "binary-only pure symbolizer left stale optional text artifacts")
endif()

message(STATUS "pure symbolizer runtime regression passed")
