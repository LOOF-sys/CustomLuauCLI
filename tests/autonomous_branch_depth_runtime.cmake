if(NOT DEFINED EXECUTABLE OR NOT DEFINED SOURCE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, SOURCE, and WORK_DIR are required")
endif()

file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}/depth1" "${WORK_DIR}/depth2")

foreach(depth IN ITEMS 1 2)
    execute_process(
        COMMAND "${EXECUTABLE}" --symbolize [false,true,false,${depth}] -O0 -g2 "${SOURCE}"
        WORKING_DIRECTORY "${WORK_DIR}/depth${depth}"
        RESULT_VARIABLE result
        OUTPUT_VARIABLE stdout
        ERROR_VARIABLE stderr
    )
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "depth ${depth} reconstruction failed (${result})\nstdout:\n${stdout}\nstderr:\n${stderr}")
    endif()
    string(FIND "${stderr}" "secondary symbolic pass" secondary_found)
    if(secondary_found EQUAL -1)
        message(FATAL_ERROR "depth ${depth} did not run provenance in the secondary VM\n${stderr}")
    endif()
    string(REGEX MATCH "and ([0-9]+) exact dynamic dependency location" retained_match "${stderr}")
    if(NOT retained_match)
        message(FATAL_ERROR "depth ${depth} did not report its retained instruction count\n${stderr}")
    endif()
    set(retained_${depth} "${CMAKE_MATCH_1}")

    set(slice "${WORK_DIR}/depth${depth}/autonomous-reconstruction.luauasm")
    set(output "${WORK_DIR}/depth${depth}/decompiled.lua")
    foreach(path IN ITEMS "${slice}" "${output}")
        if(NOT EXISTS "${path}")
            message(FATAL_ERROR "depth ${depth} artifact is missing: ${path}")
        endif()
    endforeach()
    if(EXISTS "${output}.autonomous-stage1.lua")
        message(FATAL_ERROR "depth ${depth} retained its first-pass temporary source")
    endif()
    file(READ "${slice}" reconstructed)
    set(reconstructed_${depth} "${reconstructed}")
    foreach(fragment IN ITEMS "computedKey" "computedValue" "print(" "branch-depth" "function(arg1, arg2)")
        string(FIND "${reconstructed}" "${fragment}" found)
        if(found EQUAL -1)
            message(FATAL_ERROR "depth ${depth} omitted ${fragment}\n${reconstructed}")
        endif()
    endforeach()
    execute_process(
        COMMAND "${EXECUTABLE}" "${output}"
        WORKING_DIRECTORY "${WORK_DIR}/depth${depth}"
        RESULT_VARIABLE replay_result
        OUTPUT_VARIABLE replay_stdout
        ERROR_VARIABLE replay_stderr
    )
    if(NOT replay_result EQUAL 0)
        message(FATAL_ERROR "depth ${depth} replay failed (${replay_result})\nstdout:\n${replay_stdout}\nstderr:\n${replay_stderr}")
    endif()
    string(FIND "${replay_stdout}" "branch-depth" replay_label)
    string(FIND "${replay_stdout}" "15" replay_value)
    if(replay_label EQUAL -1 OR replay_value EQUAL -1)
        message(FATAL_ERROR "depth ${depth} changed the selected value\n${replay_stdout}")
    endif()
endforeach()

if(retained_2 LESS retained_1)
    message(FATAL_ERROR "depth 2 retained fewer dependencies than depth 1 (${retained_1} vs ${retained_2} locations)")
endif()

message(STATUS "autonomous branch-depth regression passed")
