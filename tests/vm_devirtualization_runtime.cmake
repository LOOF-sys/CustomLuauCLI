if(NOT DEFINED EXECUTABLE OR NOT DEFINED SOURCE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, SOURCE, and WORK_DIR are required")
endif()

file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")

execute_process(
    COMMAND "${EXECUTABLE}" --devirtualize [ironbrew2] -O0 -g2 "${SOURCE}"
    WORKING_DIRECTORY "${WORK_DIR}"
    RESULT_VARIABLE result
    OUTPUT_VARIABLE stdout
    ERROR_VARIABLE stderr
)
if(NOT result EQUAL 0)
    message(FATAL_ERROR
        "VM devirtualization failed (${result})\nstdout:\n${stdout}\nstderr:\n${stderr}")
endif()

foreach(fragment IN ITEMS "vm-alpha")
    string(FIND "${stdout}" "${fragment}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR "VM devirtualization output is missing: ${fragment}\n${stdout}")
    endif()
endforeach()
foreach(fragment IN ITEMS "detected ironbrew2" "recovered 5 virtual instruction")
    string(FIND "${stderr}" "${fragment}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR "VM devirtualization diagnostics are missing: ${fragment}\n${stderr}")
    endif()
endforeach()

set(recovered "${WORK_DIR}/devirtualized.lua")
set(bytecode "${WORK_DIR}/devirtualized.luauc")
set(semantic_ir "${WORK_DIR}/devirtualization.ir")
set(report "${WORK_DIR}/devirtualization-report.txt")
foreach(path IN ITEMS "${recovered}" "${bytecode}" "${semantic_ir}" "${report}")
    if(NOT EXISTS "${path}")
        message(FATAL_ERROR "expected VM devirtualization artifact is missing: ${path}")
    endif()
    file(SIZE "${path}" artifact_size)
    if(artifact_size EQUAL 0)
        message(FATAL_ERROR "VM devirtualization artifact is empty: ${path}")
    endif()
endforeach()

file(READ "${recovered}" recovered_source)
foreach(fragment IN ITEMS "local registers = {}" "print(registers[1], registers[2])" "vm-alpha")
    string(FIND "${recovered_source}" "${fragment}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR "recovered VM source is missing: ${fragment}\n${recovered_source}")
    endif()
endforeach()
foreach(fragment IN ITEMS "local instructions" "local opcode" "virtual_pc" "__pc")
    string(FIND "${recovered_source}" "${fragment}" found)
    if(NOT found EQUAL -1)
        message(FATAL_ERROR "recovered VM source retained host interpreter code: ${fragment}")
    endif()
endforeach()

file(READ "${report}" report_text)
foreach(fragment IN ITEMS
        "detected_profile: ironbrew2"
        "virtual_functions: 1"
        "virtual_instructions: 5"
        "coverage: concrete executed paths only")
    string(FIND "${report_text}" "${fragment}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR "VM detection report is missing: ${fragment}\n${report_text}")
    endif()
endforeach()

execute_process(
    COMMAND "${EXECUTABLE}" "${recovered}"
    WORKING_DIRECTORY "${WORK_DIR}"
    RESULT_VARIABLE replay_result
    OUTPUT_VARIABLE replay_stdout
    ERROR_VARIABLE replay_stderr
)
if(NOT replay_result EQUAL 0)
    message(FATAL_ERROR
        "recovered VM source did not replay (${replay_result})\nstdout:\n${replay_stdout}\nstderr:\n${replay_stderr}")
endif()
string(FIND "${replay_stdout}" "vm-alpha" replay_label)
string(FIND "${replay_stdout}" "7" replay_value)
if(replay_label EQUAL -1 OR replay_value EQUAL -1)
    message(FATAL_ERROR "recovered VM source changed observable output\n${replay_stdout}")
endif()

message(STATUS "VM devirtualization runtime regression passed")
