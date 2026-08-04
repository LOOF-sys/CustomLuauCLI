if(NOT DEFINED EXECUTABLE OR NOT DEFINED SOURCE OR
   NOT DEFINED EXPECTED OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, SOURCE, EXPECTED, and WORK_DIR are required")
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

set(assembly "${WORK_DIR}/autonomous-reconstruction.luauasm")
set(bytecode "${WORK_DIR}/autonomous-reconstruction.luauc")
set(decompiled "${WORK_DIR}/decompiled.lua")
foreach(path IN ITEMS "${assembly}" "${bytecode}" "${decompiled}")
    if(NOT EXISTS "${path}")
        message(FATAL_ERROR "expected autonomous artifact is missing: ${path}")
    endif()
endforeach()

file(READ "${assembly}" assembly_source)
file(READ "${decompiled}" decompiled_source)
foreach(needle IN ITEMS "function()" "pcall(" ".values" ".key" "[v3]" " + " "assert(" "print(" "${EXPECTED}")
    string(FIND "${assembly_source}" "${needle}" assembly_found)
    if(assembly_found EQUAL -1)
        message(FATAL_ERROR "autonomous dependency graph is missing '${needle}'\n${assembly_source}")
    endif()
endforeach()
foreach(needle IN ITEMS "function()" "pcall(" ".values" ".key" "[v3]" " + " "assert(" "print(" "${EXPECTED}")
    string(FIND "${decompiled_source}" "${needle}" decompiled_found)
    if(decompiled_found EQUAL -1)
        message(FATAL_ERROR "decompiled dependency graph is missing '${needle}'\n${decompiled_source}")
    endif()
endforeach()

execute_process(
    COMMAND "${EXECUTABLE}" "${decompiled}"
    WORKING_DIRECTORY "${WORK_DIR}"
    RESULT_VARIABLE replay_result
    OUTPUT_VARIABLE replay_stdout
    ERROR_VARIABLE replay_stderr
)
if(NOT replay_result EQUAL 0)
    message(FATAL_ERROR "native callback survivor did not replay (${replay_result})\nstdout:\n${replay_stdout}\nstderr:\n${replay_stderr}")
endif()
string(FIND "${replay_stdout}" "${EXPECTED}" replay_found)
if(replay_found EQUAL -1)
    message(FATAL_ERROR "native callback survivor changed observable output\n${replay_stdout}")
endif()

message(STATUS "autonomous native callback dependency regression passed: ${EXPECTED}")
