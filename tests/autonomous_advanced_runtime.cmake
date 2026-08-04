if(NOT DEFINED EXECUTABLE OR NOT DEFINED SOURCE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, SOURCE, and WORK_DIR are required")
endif()

file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")

execute_process(
    COMMAND "${EXECUTABLE}" --symbolize [false,true,true,1000] -O0 -g2 "${SOURCE}"
    WORKING_DIRECTORY "${WORK_DIR}"
    RESULT_VARIABLE result
    OUTPUT_VARIABLE stdout
    ERROR_VARIABLE stderr
)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "advanced autonomous reconstruction failed (${result})\nstdout:\n${stdout}\nstderr:\n${stderr}")
endif()

set(decompiled "${WORK_DIR}/decompiled.lua")
if(NOT EXISTS "${decompiled}")
    message(FATAL_ERROR "advanced autonomous reconstruction did not publish decompiled.lua")
endif()
file(READ "${decompiled}" source)
foreach(fragment IN ITEMS "__frames" "__pc" "error(\"invalid" "function:C-function" "userdata:")
    string(FIND "${source}" "${fragment}" found)
    if(NOT found EQUAL -1)
        message(FATAL_ERROR "advanced autonomous output retained unreplayable scaffolding: ${fragment}")
    endif()
endforeach()
string(FIND "${source}" "coroutine.yield(" yield_event)
if(yield_event EQUAL -1)
    message(FATAL_ERROR "advanced autonomous output lost the coroutine.yield C-closure event")
endif()
string(REGEX MATCHALL "ar_v[0-9]+" output_locals "${source}")
list(REMOVE_DUPLICATES output_locals)
list(LENGTH output_locals local_count)
if(local_count GREATER 32)
    message(FATAL_ERROR "advanced autonomous output did not reuse live-value slots (${local_count})")
endif()
string(FIND "${source}" "3.14159" pi_reference)
if(pi_reference EQUAL -1)
    message(FATAL_ERROR "advanced autonomous output lost the optimized PI value")
endif()

execute_process(
    COMMAND "${EXECUTABLE}" --disassemble "${decompiled}"
    WORKING_DIRECTORY "${WORK_DIR}"
    RESULT_VARIABLE compile_result
    OUTPUT_VARIABLE compile_stdout
    ERROR_VARIABLE compile_stderr
)
if(NOT compile_result EQUAL 0 OR NOT EXISTS "${WORK_DIR}/disassembly.txt")
    message(FATAL_ERROR "advanced autonomous output did not compile (${compile_result})\nstdout:\n${compile_stdout}\nstderr:\n${compile_stderr}")
endif()
foreach(fragment IN ITEMS
    "Queued %s"
    "Queue depth: %d"
    "executing step %d/%d"
    "Worker '%s' completed"
    "Original verbose: %s | Copy verbose: %s"
    "Safe divide result: %s, error: %s"
    "Scheduler finished. PI"
)
    string(FIND "${source}" "${fragment}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR "advanced autonomous dependency output is missing: ${fragment}")
    endif()
endforeach()

message(STATUS "advanced autonomous reconstruction regression passed")
