if(NOT DEFINED EXECUTABLE OR NOT DEFINED SOURCE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, SOURCE, and WORK_DIR are required")
endif()

file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")
execute_process(
    COMMAND "${EXECUTABLE}" --symbolize [false,true,true,1] -O0 -g2 "${SOURCE}"
    WORKING_DIRECTORY "${WORK_DIR}"
    RESULT_VARIABLE result
    OUTPUT_VARIABLE stdout
    ERROR_VARIABLE stderr
)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "same-frame call reconstruction failed (${result})\nstdout:\n${stdout}\nstderr:\n${stderr}")
endif()

set(decompiled "${WORK_DIR}/decompiled.lua")
file(READ "${decompiled}" source)
string(REGEX MATCHALL "print\\(" reconstructed_calls "${source}")
list(LENGTH reconstructed_calls reconstructed_count)
if(NOT reconstructed_count EQUAL 3)
    message(FATAL_ERROR "same-frame calls were collapsed (${reconstructed_count} instead of 3)\n${source}")
endif()

execute_process(
    COMMAND "${EXECUTABLE}" "${decompiled}"
    WORKING_DIRECTORY "${WORK_DIR}"
    RESULT_VARIABLE replay_result
    OUTPUT_VARIABLE replay_stdout
    ERROR_VARIABLE replay_stderr
)
if(NOT replay_result EQUAL 0)
    message(FATAL_ERROR "same-frame call replay failed (${replay_result})\nstdout:\n${replay_stdout}\nstderr:\n${replay_stderr}")
endif()
string(REGEX MATCHALL "same-frame-call" replay_calls "${replay_stdout}")
list(LENGTH replay_calls replay_count)
if(NOT replay_count EQUAL 3)
    message(FATAL_ERROR "same-frame replay changed the call count (${replay_count} instead of 3)\n${replay_stdout}")
endif()

message(STATUS "same-frame repeated native-call reconstruction regression passed")
