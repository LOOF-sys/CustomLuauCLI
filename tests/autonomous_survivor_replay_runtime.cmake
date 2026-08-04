if(NOT DEFINED EXECUTABLE OR NOT DEFINED BYTECODE_EXECUTABLE OR
   NOT DEFINED SOURCE OR NOT DEFINED EXPECTED OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, BYTECODE_EXECUTABLE, SOURCE, EXPECTED, and WORK_DIR are required")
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
    message(FATAL_ERROR "autonomous reconstruction failed (${result})\nstdout:\n${stdout}\nstderr:\n${stderr}")
endif()
string(FIND "${stdout}" "${EXPECTED}" primary_found)
if(primary_found EQUAL -1)
    message(FATAL_ERROR "primary execution is missing ${EXPECTED}\n${stdout}")
endif()

set(bytecode "${WORK_DIR}/autonomous-reconstruction.luauc")
set(decompiled "${WORK_DIR}/decompiled.lua")
foreach(path IN ITEMS "${bytecode}" "${decompiled}")
    if(NOT EXISTS "${path}")
        message(FATAL_ERROR "expected autonomous artifact is missing: ${path}")
    endif()
endforeach()

execute_process(
    COMMAND "${BYTECODE_EXECUTABLE}" --execute-bytecode "${bytecode}"
    WORKING_DIRECTORY "${WORK_DIR}"
    RESULT_VARIABLE bytecode_result
    OUTPUT_VARIABLE bytecode_stdout
    ERROR_VARIABLE bytecode_stderr
)
if(NOT bytecode_result EQUAL 0)
    message(FATAL_ERROR "survivor bytecode did not replay (${bytecode_result})\nstdout:\n${bytecode_stdout}\nstderr:\n${bytecode_stderr}")
endif()
string(FIND "${bytecode_stdout}" "${EXPECTED}" bytecode_found)
if(bytecode_found EQUAL -1)
    message(FATAL_ERROR "survivor bytecode changed observable output\n${bytecode_stdout}")
endif()

execute_process(
    COMMAND "${EXECUTABLE}" "${decompiled}"
    WORKING_DIRECTORY "${WORK_DIR}"
    RESULT_VARIABLE replay_result
    OUTPUT_VARIABLE replay_stdout
    ERROR_VARIABLE replay_stderr
)
if(NOT replay_result EQUAL 0)
    message(FATAL_ERROR "decompiled survivor did not replay (${replay_result})\nstdout:\n${replay_stdout}\nstderr:\n${replay_stderr}")
endif()
string(FIND "${replay_stdout}" "${EXPECTED}" replay_found)
if(replay_found EQUAL -1)
    message(FATAL_ERROR "decompiled survivor changed observable output\n${replay_stdout}")
endif()

message(STATUS "autonomous survivor replay regression passed: ${EXPECTED}")
