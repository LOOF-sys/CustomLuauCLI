if(NOT DEFINED EXECUTABLE OR NOT DEFINED SOURCE OR NOT DEFINED WORK_DIR OR
   NOT DEFINED PROFILE OR NOT DEFINED EXPECTED)
    message(FATAL_ERROR "EXECUTABLE, SOURCE, WORK_DIR, PROFILE, and EXPECTED are required")
endif()

file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")

execute_process(
    COMMAND "${EXECUTABLE}" --devirtualize "[${PROFILE}]" -O0 -g2 "${SOURCE}"
    WORKING_DIRECTORY "${WORK_DIR}"
    RESULT_VARIABLE result
    OUTPUT_VARIABLE stdout
    ERROR_VARIABLE stderr
)
if(NOT result EQUAL 0)
    message(FATAL_ERROR
        "${PROFILE} VM devirtualization failed (${result})\nstdout:\n${stdout}\nstderr:\n${stderr}")
endif()

string(FIND "${stdout}" "${EXPECTED}" original_output)
if(original_output EQUAL -1)
    message(FATAL_ERROR "input VM did not produce ${EXPECTED}\n${stdout}")
endif()
string(FIND "${stdout}" "Wrote VM devirtualization to " publication_marker)
if(publication_marker EQUAL -1)
    message(FATAL_ERROR "VM devirtualization did not announce its artifact\n${stdout}")
endif()
string(SUBSTRING "${stdout}" 0 ${publication_marker} original_program_stdout)
string(FIND "${stderr}" "detected ${DETECTED}" detected_output)
if(detected_output EQUAL -1)
    message(FATAL_ERROR "profile detection diagnostic is missing\n${stderr}")
endif()

set(recovered "${WORK_DIR}/devirtualized.lua")
set(bytecode "${WORK_DIR}/devirtualized.luauc")
set(semantic_ir "${WORK_DIR}/devirtualization.ir")
set(report "${WORK_DIR}/devirtualization-report.txt")
foreach(path IN ITEMS "${recovered}" "${bytecode}" "${semantic_ir}" "${report}")
    if(NOT EXISTS "${path}")
        message(FATAL_ERROR "expected ${PROFILE} artifact is missing: ${path}")
    endif()
    file(SIZE "${path}" artifact_size)
    if(artifact_size EQUAL 0)
        message(FATAL_ERROR "expected ${PROFILE} artifact is empty: ${path}")
    endif()
endforeach()

file(READ "${recovered}" recovered_source)
string(FIND "${recovered_source}" "${EXPECTED}" recovered_label)
if(recovered_label EQUAL -1)
    message(FATAL_ERROR "recovered source omitted ${EXPECTED}\n${recovered_source}")
endif()

file(READ "${report}" report_text)
foreach(fragment IN ITEMS
        "detected_profile: ${DETECTED}"
        "llvm_optimized: true"
        "coverage: concrete executed paths only")
    string(FIND "${report_text}" "${fragment}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR "${PROFILE} report is missing ${fragment}\n${report_text}")
    endif()
endforeach()
if(DETECTED STREQUAL "prometheus")
    foreach(fragment IN ITEMS "scalar_dispatchers:" "scalar_dispatch_register:" "selected_scalar_vregs:")
        string(FIND "${report_text}" "${fragment}" found)
        if(found EQUAL -1)
            message(FATAL_ERROR "Prometheus report is missing ${fragment}\n${report_text}")
        endif()
    endforeach()
elseif(DETECTED STREQUAL "luraph")
    string(FIND "${report_text}" "cross_frame_vreg_tables:" found)
    if(found EQUAL -1)
        message(FATAL_ERROR "Luraph report omitted cross-frame vreg analysis\n${report_text}")
    endif()
endif()

execute_process(
    COMMAND "${EXECUTABLE}" "${recovered}"
    WORKING_DIRECTORY "${WORK_DIR}"
    RESULT_VARIABLE replay_result
    OUTPUT_VARIABLE replay_stdout
    ERROR_VARIABLE replay_stderr
)
if(NOT replay_result EQUAL 0)
    message(FATAL_ERROR
        "recovered ${PROFILE} source did not replay (${replay_result})\nstdout:\n${replay_stdout}\nstderr:\n${replay_stderr}")
endif()
string(FIND "${replay_stdout}" "${EXPECTED}" replay_label)
if(replay_label EQUAL -1)
    message(FATAL_ERROR "recovered ${PROFILE} source changed observable output\n${replay_stdout}")
endif()
string(REPLACE "\r\n" "\n" original_program_stdout "${original_program_stdout}")
string(REPLACE "\r\n" "\n" replay_stdout "${replay_stdout}")
string(REGEX REPLACE "[\r\n]+$" "" original_program_stdout "${original_program_stdout}")
string(REGEX REPLACE "[\r\n]+$" "" replay_stdout "${replay_stdout}")
if(NOT original_program_stdout STREQUAL replay_stdout)
    message(FATAL_ERROR
        "recovered ${PROFILE} source did not exactly replay the concrete trace"
        "\noriginal:\n${original_program_stdout}\nreplay:\n${replay_stdout}")
endif()

message(STATUS "${PROFILE} VM effect devirtualization regression passed")
